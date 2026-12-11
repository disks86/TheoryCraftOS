/* mfplat.dll: the source resolver (MFCreateSourceResolver) and the handlers it resolves through. Included by mfplat.c.
 *
 * A URL is resolved by its scheme's handler (IMFSchemeHandler), a byte stream by a byte stream handler (IMFByteStreamHandler) chosen by the URL's file
 * extension and by the stream's MIME type (MF_BYTESTREAM_CONTENT_TYPE). The handlers are, in the order they are tried:
 *  - those the process registered (MFRegisterLocalSchemeHandler, MFRegisterLocalByteStreamHandler), the last registered first;
 *  - the class the plug-in control prefers for the scheme, extension or MIME type (MF_Plugin_Type_MediaSource);
 *  - the classes of the registry: the names of the values of HKCU and HKLM \Software\Microsoft\Windows Media Foundation\SchemeHandlers\<scheme:> and
 *    ...\ByteStreamHandlers\<.extension or MIME type>, without those the plug-in control has disabled.
 * The file: scheme (and a plain path) needs no handler: unless one is registered for it and succeeds, the file is opened as a byte stream here, and - when a
 * media source is asked for - resolved further as a byte stream. No media source comes with this library: a stream whose type no registered handler takes
 * is MF_E_UNSUPPORTED_BYTESTREAM_TYPE, a scheme without a handler MF_E_UNSUPPORTED_SCHEME.
 * A resolution calls the handler's BeginCreateObject and waits for its callback; the Begin... methods of the resolver do the same on the platform's
 * long-function work queue and then invoke the caller's callback. */

/* (this mingw-w64's mfidl.h does not have the two handler interfaces) */
#ifndef __IMFSchemeHandler_INTERFACE_DEFINED__
#define __IMFSchemeHandler_INTERFACE_DEFINED__
DEFINE_GUID(IID_IMFSchemeHandler, 0x6d4c7b74, 0x52a0, 0x4bb7, 0xb0, 0xdb, 0x55, 0xf2, 0x9f, 0x47, 0xa6, 0x68);
typedef struct IMFSchemeHandler IMFSchemeHandler;
typedef struct IMFSchemeHandlerVtbl {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(IMFSchemeHandler *, REFIID, void **);
  ULONG (STDMETHODCALLTYPE *AddRef)(IMFSchemeHandler *);
  ULONG (STDMETHODCALLTYPE *Release)(IMFSchemeHandler *);
  HRESULT (STDMETHODCALLTYPE *BeginCreateObject)(IMFSchemeHandler *, LPCWSTR url, DWORD flags, IPropertyStore *props, IUnknown **cancel, IMFAsyncCallback *callback,
                                                 IUnknown *state);
  HRESULT (STDMETHODCALLTYPE *EndCreateObject)(IMFSchemeHandler *, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object);
  HRESULT (STDMETHODCALLTYPE *CancelObjectCreation)(IMFSchemeHandler *, IUnknown *cancel);
} IMFSchemeHandlerVtbl;
struct IMFSchemeHandler { const IMFSchemeHandlerVtbl *lpVtbl; };
#endif
#ifndef __IMFByteStreamHandler_INTERFACE_DEFINED__
#define __IMFByteStreamHandler_INTERFACE_DEFINED__
DEFINE_GUID(IID_IMFByteStreamHandler, 0xbb420aa4, 0x765b, 0x4a1f, 0x91, 0xfe, 0xd6, 0xa8, 0xa1, 0x43, 0x92, 0x4c);
typedef struct IMFByteStreamHandler IMFByteStreamHandler;
typedef struct IMFByteStreamHandlerVtbl {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(IMFByteStreamHandler *, REFIID, void **);
  ULONG (STDMETHODCALLTYPE *AddRef)(IMFByteStreamHandler *);
  ULONG (STDMETHODCALLTYPE *Release)(IMFByteStreamHandler *);
  HRESULT (STDMETHODCALLTYPE *BeginCreateObject)(IMFByteStreamHandler *, IMFByteStream *stream, LPCWSTR url, DWORD flags, IPropertyStore *props, IUnknown **cancel,
                                                 IMFAsyncCallback *callback, IUnknown *state);
  HRESULT (STDMETHODCALLTYPE *EndCreateObject)(IMFByteStreamHandler *, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object);
  HRESULT (STDMETHODCALLTYPE *CancelObjectCreation)(IMFByteStreamHandler *, IUnknown *cancel);
  HRESULT (STDMETHODCALLTYPE *GetMaxNumberOfBytesRequiredForResolution)(IMFByteStreamHandler *, QWORD *bytes);
} IMFByteStreamHandlerVtbl;
struct IMFByteStreamHandler { const IMFByteStreamHandlerVtbl *lpVtbl; };
#endif

static const WCHAR kSchemeHandlersKey[] = L"Software\\Microsoft\\Windows Media Foundation\\SchemeHandlers";
static const WCHAR kByteStreamHandlersKey[] = L"Software\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers";
#define HANDLER_KEY_CHARS 256      /* the longest scheme, extension or MIME type looked up */

/* ---- The handlers of the process ---- */

typedef struct LocalHandler {
  struct LocalHandler *next;
  WCHAR *scheme;      /* a scheme handler: "name:" */
  WCHAR *extension, *mime;      /* a byte stream handler: ".ext" and / or a MIME type */
  IMFActivate *activate;
} LocalHandler;
static CRITICAL_SECTION g_handlers_cs;
static LocalHandler *g_scheme_handlers, *g_stream_handlers;      /* the last registered first; never taken out */

static void handlers_module_init(void) { InitializeCriticalSection(&g_handlers_cs); }

static HRESULT local_handler_add(LocalHandler **list, const WCHAR *scheme, const WCHAR *extension, const WCHAR *mime, IMFActivate *activate) {
  LocalHandler *handler = mf_calloc(sizeof *handler);
  if (!handler) return E_OUTOFMEMORY;
  if ((scheme && !(handler->scheme = wide_duplicate(scheme))) || (extension && !(handler->extension = wide_duplicate(extension))) ||
      (mime && !(handler->mime = wide_duplicate(mime)))) {
    mf_free(handler->scheme);
    mf_free(handler->extension);
    mf_free(handler->mime);
    mf_free(handler);
    return E_OUTOFMEMORY;
  }
  handler->activate = activate;
  IMFActivate_AddRef(activate);
  EnterCriticalSection(&g_handlers_cs);
  handler->next = *list;
  *list = handler;
  LeaveCriticalSection(&g_handlers_cs);
  return S_OK;
}
/* The scheme is given with its colon ("myscheme:"); the activation object makes an IMFSchemeHandler. */
EXPORT HRESULT WINAPI MFRegisterLocalSchemeHandler(PCWSTR scheme, IMFActivate *activate) {
  if (!scheme || !scheme[0] || !activate) return E_INVALIDARG;
  return local_handler_add(&g_scheme_handlers, scheme, NULL, NULL, activate);
}
/* An extension (".ext"), a MIME type, or both; the activation object makes an IMFByteStreamHandler. */
EXPORT HRESULT WINAPI MFRegisterLocalByteStreamHandler(PCWSTR extension, PCWSTR mime, IMFActivate *activate) {
  if ((!extension && !mime) || !activate) return E_INVALIDARG;
  return local_handler_add(&g_stream_handlers, NULL, extension, mime, activate);
}

/* ---- The handlers to try for one resolution, in order ---- */

typedef struct Candidate {
  IMFActivate *activate;      /* a handler of the process (with a reference), or */
  CLSID clsid;      /* ... a registered class */
} Candidate;
typedef struct CandidateList {
  Candidate *items;
  UINT32 count, capacity;
} CandidateList;

static void candidates_free(CandidateList *list) {
  for (UINT32 i = 0; i < list->count; ++i)
    if (list->items[i].activate) IMFActivate_Release(list->items[i].activate);
  mf_free(list->items);
  memset(list, 0, sizeof *list);
}
/* Appends a handler that is not in the list yet. A failure to grow leaves the handler out. */
static void candidates_add(CandidateList *list, IMFActivate *activate, const CLSID *clsid) {
  for (UINT32 i = 0; i < list->count; ++i) {
    if (activate ? list->items[i].activate == activate : !list->items[i].activate && guid_equal(&list->items[i].clsid, clsid)) return;
  }
  if (list->count == list->capacity) {
    const UINT32 capacity = list->capacity ? list->capacity * 2 : 8;
    Candidate *grown = capacity > list->capacity ? mf_realloc_array(list->items, capacity, sizeof *grown) : NULL;
    if (!grown) return;
    list->items = grown;
    list->capacity = capacity;
  }
  Candidate *c = &list->items[list->count++];
  memset(c, 0, sizeof *c);
  if ((c->activate = activate)) IMFActivate_AddRef(activate);
  else c->clsid = *clsid;
}
/* The classes of an opened handler key: the names of its values. */
static void candidates_add_key_values(CandidateList *list, HKEY key) {
  for (DWORD index = 0;; ++index) {
    WCHAR name[64];
    DWORD chars = sizeof name / sizeof(WCHAR);
    CLSID clsid;
    const LONG enumerated = RegEnumValueW(key, index, name, &chars, NULL, NULL, NULL, NULL);
    if (enumerated == ERROR_MORE_DATA) continue;
    if (enumerated != ERROR_SUCCESS) break;
    if (guid_from_text(name, &clsid) && !plugin_disabled(MF_Plugin_Type_MediaSource, &clsid)) candidates_add(list, NULL, &clsid);
  }
}
/* The preferred class and the registered classes of a selector (a scheme with its colon, an extension with its dot, a MIME type) under a handlers key. */
static void candidates_add_registered(CandidateList *list, const WCHAR *handlers_key, const WCHAR *selector) {
  static const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
  CLSID preferred;
  if (plugin_preferred(MF_Plugin_Type_MediaSource, selector, &preferred) && !plugin_disabled(MF_Plugin_Type_MediaSource, &preferred))
    candidates_add(list, NULL, &preferred);
  if (wide_length(selector) >= HANDLER_KEY_CHARS) return;
  for (int root = 0; root < 2; ++root) {
    HKEY handlers, key;
    if (RegOpenKeyExW(roots[root], handlers_key, 0, KEY_READ, &handlers) != ERROR_SUCCESS) continue;
    if (RegOpenKeyExW(handlers, selector, 0, KEY_READ, &key) == ERROR_SUCCESS) {
      candidates_add_key_values(list, key);
      RegCloseKey(key);
    }
    RegCloseKey(handlers);
  }
}
static void candidates_for_scheme(CandidateList *list, const WCHAR *scheme) {
  EnterCriticalSection(&g_handlers_cs);
  for (LocalHandler *h = g_scheme_handlers; h; h = h->next)
    if (wide_equal_nocase(h->scheme, scheme)) candidates_add(list, h->activate, NULL);
  LeaveCriticalSection(&g_handlers_cs);
  candidates_add_registered(list, kSchemeHandlersKey, scheme);
}
/* By the URL's extension first, then by the stream's MIME type. */
static void candidates_for_stream(CandidateList *list, const WCHAR *extension, const WCHAR *mime) {
  EnterCriticalSection(&g_handlers_cs);
  for (LocalHandler *h = g_stream_handlers; h; h = h->next)
    if (extension && h->extension && wide_equal_nocase(h->extension, extension)) candidates_add(list, h->activate, NULL);
  for (LocalHandler *h = g_stream_handlers; h; h = h->next)
    if (mime && h->mime && wide_equal_nocase(h->mime, mime)) candidates_add(list, h->activate, NULL);
  LeaveCriticalSection(&g_handlers_cs);
  if (extension) candidates_add_registered(list, kByteStreamHandlersKey, extension);
  if (mime) candidates_add_registered(list, kByteStreamHandlersKey, mime);
}
/* Every byte stream handler there is (for a stream whose content need not match its name). */
static void candidates_all_stream_handlers(CandidateList *list) {
  static const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
  EnterCriticalSection(&g_handlers_cs);
  for (LocalHandler *h = g_stream_handlers; h; h = h->next) candidates_add(list, h->activate, NULL);
  LeaveCriticalSection(&g_handlers_cs);
  for (int root = 0; root < 2; ++root) {
    HKEY handlers;
    if (RegOpenKeyExW(roots[root], kByteStreamHandlersKey, 0, KEY_READ, &handlers) != ERROR_SUCCESS) continue;
    for (DWORD index = 0;; ++index) {
      WCHAR name[HANDLER_KEY_CHARS];
      DWORD chars = HANDLER_KEY_CHARS;
      HKEY key;
      const LONG enumerated = RegEnumKeyExW(handlers, index, name, &chars, NULL, NULL, NULL, NULL);
      if (enumerated == ERROR_MORE_DATA) continue;
      if (enumerated != ERROR_SUCCESS) break;
      if (RegOpenKeyExW(handlers, name, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
      candidates_add_key_values(list, key);
      RegCloseKey(key);
    }
    RegCloseKey(handlers);
  }
}
/* The handler object of a candidate. */
static HRESULT candidate_create(const Candidate *c, REFIID riid, void **handler) {
  *handler = NULL;
  if (c->activate) return IMFActivate_ActivateObject(c->activate, riid, handler);
  return CoCreateInstance(&c->clsid, NULL, CLSCTX_INPROC_SERVER, riid, handler);
}

/* ---- Waiting for a handler: the callback it is given ---- */

typedef struct HandlerWait {
  IMFAsyncCallback IMFAsyncCallback_iface;
  LONG ref;
  HANDLE done;
  IMFAsyncResult *result;      /* the result the handler invoked the callback with (written once, before `done` is set) */
} HandlerWait;
static HRESULT WINAPI wait_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
/* (in place of the result once the waiting is over: a callback that comes later is not kept) */
#define WAIT_OVER ((IMFAsyncResult *)(ULONG_PTR)1)
static ULONG WINAPI wait_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, HandlerWait, IMFAsyncCallback_iface)->ref); }
static ULONG WINAPI wait_Release(IMFAsyncCallback *iface) {
  HandlerWait *me = CONTAINING_RECORD(iface, HandlerWait, IMFAsyncCallback_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->result && me->result != WAIT_OVER) IMFAsyncResult_Release(me->result);
    CloseHandle(me->done);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* (on the multithreaded queue: the thread that waits may be the standard queue's own) */
static HRESULT WINAPI wait_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) {
  if (!flags || !queue) return E_POINTER;
  *flags = 0;
  *queue = MFASYNC_CALLBACK_QUEUE_MULTITHREADED;
  return S_OK;
}
static HRESULT WINAPI wait_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  HandlerWait *me = CONTAINING_RECORD(iface, HandlerWait, IMFAsyncCallback_iface);
  if (result && !InterlockedCompareExchangePointer((void **)&me->result, result, NULL)) {
    IMFAsyncResult_AddRef(result);
    SetEvent(me->done);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl wait_vtbl = {wait_QueryInterface, wait_AddRef, wait_Release, wait_GetParameters, wait_Invoke};
static HandlerWait *wait_new(void) {
  HandlerWait *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  if (!(me->done = CreateEventW(NULL, TRUE, FALSE, NULL))) {
    mf_free(me);
    return NULL;
  }
  me->IMFAsyncCallback_iface.lpVtbl = (IMFAsyncCallbackVtbl *)&wait_vtbl;
  me->ref = 1;
  return me;
}
/* The end of a wait. The handler's result holds this object as its callback, and this object holds the result: the result is let go of here, or neither
 * would ever be freed. */
static void wait_finish(HandlerWait *wait) {
  IMFAsyncResult *result = InterlockedExchangePointer((void **)&wait->result, WAIT_OVER);
  if (result && result != WAIT_OVER) IMFAsyncResult_Release(result);
  wait_Release(&wait->IMFAsyncCallback_iface);
}
/* Waits for the handler's callback, or for the resolution to be cancelled (`cancel_event`, NULL for a resolution nobody can cancel). TRUE when the
 * callback came; FALSE when the resolution was cancelled first. */
static BOOL wait_for_handler(HandlerWait *wait, HANDLE cancel_event) {
  HANDLE handles[2] = {wait->done, cancel_event};
  return WaitForMultipleObjects(cancel_event ? 2 : 1, handles, FALSE, INFINITE) == WAIT_OBJECT_0;
}
/* After a cancellation the handler has been told (CancelObjectCreation) and is given a while to answer, so that what it had begun can be ended. */
#define CANCEL_GRACE_MS 5000

/* ---- One resolution ---- */

typedef struct Resolution {
  IUnknown IUnknown_iface;      /* the cancellation cookie, and the object of the caller's result */
  IMFAsyncCallback IMFAsyncCallback_iface;      /* the work, on the long-function queue */
  LONG ref;
  BOOL from_url;
  WCHAR *url;
  IMFByteStream *stream;
  DWORD flags;
  IPropertyStore *props;
  HANDLE cancel_event;      /* (manual reset; NULL for a synchronous resolution) */
  IMFAsyncResult *caller;      /* (until its callback is invoked) */
  CRITICAL_SECTION cs;      /* the outcome */
  MF_OBJECT_TYPE type;
  IUnknown *object;
} Resolution;

static BOOL resolution_cancelled(const Resolution *op) { return op->cancel_event && WaitForSingleObject(op->cancel_event, 0) == WAIT_OBJECT_0; }

/* Has a byte stream handler make the object, and waits for it. */
static HRESULT run_stream_handler(Resolution *op, IMFByteStreamHandler *handler, IMFByteStream *stream, const WCHAR *url, MF_OBJECT_TYPE *type, IUnknown **object) {
  IUnknown *cookie = NULL;
  HandlerWait *wait = wait_new();
  HRESULT hr;
  if (!wait) return E_OUTOFMEMORY;
  if (SUCCEEDED(hr = handler->lpVtbl->BeginCreateObject(handler, stream, url, op->flags, op->props, &cookie, &wait->IMFAsyncCallback_iface, NULL))) {
    BOOL answered = wait_for_handler(wait, op->cancel_event);
    if (!answered) {
      if (cookie) handler->lpVtbl->CancelObjectCreation(handler, cookie);
      answered = WaitForSingleObject(wait->done, CANCEL_GRACE_MS) == WAIT_OBJECT_0;
    }
    if (answered) hr = handler->lpVtbl->EndCreateObject(handler, wait->result, type, object);
    else hr = MF_E_OPERATION_CANCELLED;
    if (SUCCEEDED(hr) && !*object) hr = E_UNEXPECTED;      /* (a handler that says it succeeded and gives nothing) */
  }
  /* (a handler that was told to stop ends with an error of its own: the resolution's is that it was cancelled) */
  if (FAILED(hr) && resolution_cancelled(op)) hr = MF_E_OPERATION_CANCELLED;
  if (cookie) IUnknown_Release(cookie);
  wait_finish(wait);
  return hr;
}
static HRESULT run_scheme_handler(Resolution *op, IMFSchemeHandler *handler, MF_OBJECT_TYPE *type, IUnknown **object) {
  IUnknown *cookie = NULL;
  HandlerWait *wait = wait_new();
  HRESULT hr;
  if (!wait) return E_OUTOFMEMORY;
  if (SUCCEEDED(hr = handler->lpVtbl->BeginCreateObject(handler, op->url, op->flags, op->props, &cookie, &wait->IMFAsyncCallback_iface, NULL))) {
    BOOL answered = wait_for_handler(wait, op->cancel_event);
    if (!answered) {
      if (cookie) handler->lpVtbl->CancelObjectCreation(handler, cookie);
      answered = WaitForSingleObject(wait->done, CANCEL_GRACE_MS) == WAIT_OBJECT_0;
    }
    if (answered) hr = handler->lpVtbl->EndCreateObject(handler, wait->result, type, object);
    else hr = MF_E_OPERATION_CANCELLED;
    if (SUCCEEDED(hr) && !*object) hr = E_UNEXPECTED;
  }
  /* (a handler that was told to stop ends with an error of its own: the resolution's is that it was cancelled) */
  if (FAILED(hr) && resolution_cancelled(op)) hr = MF_E_OPERATION_CANCELLED;
  if (cookie) IUnknown_Release(cookie);
  wait_finish(wait);
  return hr;
}

/* Tries the candidates from `first` on with a byte stream, each from the position the stream had. `*tried` says whether any handler was asked. */
static HRESULT try_stream_handlers(Resolution *op, const CandidateList *list, UINT32 first, IMFByteStream *stream, const WCHAR *url, QWORD position, BOOL *tried,
                                   MF_OBJECT_TYPE *type, IUnknown **object) {
  HRESULT hr = MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
  for (UINT32 i = first; i < list->count; ++i) {
    IMFByteStreamHandler *handler = NULL;
    if (resolution_cancelled(op)) return MF_E_OPERATION_CANCELLED;
    if (FAILED(candidate_create(&list->items[i], &IID_IMFByteStreamHandler, (void **)&handler)) || !handler) continue;      /* (a class that is not there) */
    if (*tried) IMFByteStream_SetCurrentPosition(stream, position);      /* (the handler before may have read) */
    *tried = TRUE;
    *type = MF_OBJECT_INVALID;
    *object = NULL;
    hr = run_stream_handler(op, handler, stream, url, type, object);
    handler->lpVtbl->Release(handler);
    if (SUCCEEDED(hr) || hr == MF_E_OPERATION_CANCELLED) return hr;
  }
  return hr;
}
/* A byte stream to an object: the handlers of the URL's extension and of the stream's MIME type, then - with
 * MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE - every other byte stream handler. The error is the last handler's, or
 * MF_E_UNSUPPORTED_BYTESTREAM_TYPE when there was none to ask. */
static HRESULT resolve_stream(Resolution *op, IMFByteStream *stream, const WCHAR *url, MF_OBJECT_TYPE *type, IUnknown **object) {
  CandidateList list = {NULL, 0, 0};
  WCHAR extension[HANDLER_KEY_CHARS], *mime = NULL;
  IMFAttributes *attributes = NULL;
  BOOL has_extension = FALSE, tried = FALSE;
  QWORD position = 0;
  *type = MF_OBJECT_INVALID;
  *object = NULL;
  if (url) {
    SIZE_T chars = 0;
    const WCHAR *found = url_extension(url, &chars);
    if (found && chars < HANDLER_KEY_CHARS) {
      memcpy(extension, found, chars * sizeof(WCHAR));
      extension[chars] = 0;
      has_extension = TRUE;
    }
  }
  if (SUCCEEDED(IMFByteStream_QueryInterface(stream, &IID_IMFAttributes, (void **)&attributes)) && attributes) {
    UINT32 length = 0;
    if (FAILED(IMFAttributes_GetAllocatedString(attributes, &MF_BYTESTREAM_CONTENT_TYPE, &mime, &length))) mime = NULL;
    IMFAttributes_Release(attributes);
  }
  if (FAILED(IMFByteStream_GetCurrentPosition(stream, &position))) position = 0;
  candidates_for_stream(&list, has_extension ? extension : NULL, mime && mime[0] ? mime : NULL);
  CoTaskMemFree(mime);
  HRESULT hr = try_stream_handlers(op, &list, 0, stream, url, position, &tried, type, object);
  if (FAILED(hr) && hr != MF_E_OPERATION_CANCELLED && (op->flags & MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE)) {
    const UINT32 matched = list.count;
    const HRESULT first_hr = hr;
    candidates_all_stream_handlers(&list);      /* (appends the ones not yet tried) */
    hr = try_stream_handlers(op, &list, matched, stream, url, position, &tried, type, object);
    /* (no handler took it: the answer of the one that was meant for it says most) */
    if (FAILED(hr) && hr != MF_E_OPERATION_CANCELLED && first_hr != MF_E_UNSUPPORTED_BYTESTREAM_TYPE) hr = first_hr;
  }
  candidates_free(&list);
  if (FAILED(hr)) {
    *type = MF_OBJECT_INVALID;
    *object = NULL;
  }
  return hr;
}

/* The scheme of a URL, with its colon, lower case: letters, digits, '+', '-' and '.' after a first letter, at least two characters (one letter is a drive).
 * Anything else is a path: "file:". FALSE for a scheme too long to be one that is registered. */
static BOOL url_scheme(const WCHAR *url, WCHAR scheme[HANDLER_KEY_CHARS]) {
  SIZE_T length = 0;
  while ((DWORD)(wide_lower(url[length]) - 'a') < 26 || (length && ((DWORD)(url[length] - '0') < 10 || url[length] == '+' || url[length] == '-' || url[length] == '.')))
    ++length;
  if (length < 2 || url[length] != ':') {
    memcpy(scheme, L"file:", 6 * sizeof(WCHAR));
    return TRUE;
  }
  if (length + 2 > HANDLER_KEY_CHARS) return FALSE;
  for (SIZE_T i = 0; i <= length; ++i) scheme[i] = wide_lower(url[i]);
  scheme[length + 1] = 0;
  return TRUE;
}
/* The file of a URL as an object: its byte stream, or - when a media source is wanted - what a byte stream handler makes of it. */
static HRESULT resolve_file(Resolution *op, MF_OBJECT_TYPE *type, IUnknown **object) {
  IMFByteStream *stream = NULL;
  /* MF_RESOLUTION_WRITE asks for a stream that can be written, MF_RESOLUTION_READ (or neither) for one that can be read. The file must exist: a resolution
   * never creates or empties one. */
  const MF_FILE_ACCESSMODE access = !(op->flags & MF_RESOLUTION_WRITE) ? MF_ACCESSMODE_READ : op->flags & MF_RESOLUTION_READ ? MF_ACCESSMODE_READWRITE : MF_ACCESSMODE_WRITE;
  HRESULT hr = MFCreateFile(access, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, op->url, &stream);
  if (FAILED(hr)) return hr;
  if (op->flags & MF_RESOLUTION_MEDIASOURCE) {
    hr = resolve_stream(op, stream, op->url, type, object);
    /* (both a media source and a byte stream were asked for: a file that is no media source is still a byte stream) */
    if (FAILED(hr) && hr != MF_E_OPERATION_CANCELLED && (op->flags & MF_RESOLUTION_BYTESTREAM)) {
      IMFByteStream_SetCurrentPosition(stream, 0);
      hr = S_OK;
      *type = MF_OBJECT_BYTESTREAM;
      *object = (IUnknown *)stream;
      stream = NULL;
    }
  } else {
    *type = MF_OBJECT_BYTESTREAM;
    *object = (IUnknown *)stream;
    stream = NULL;
  }
  if (stream) IMFByteStream_Release(stream);
  return hr;
}
static HRESULT resolve_url(Resolution *op, MF_OBJECT_TYPE *type, IUnknown **object) {
  CandidateList list = {NULL, 0, 0};
  WCHAR scheme[HANDLER_KEY_CHARS];
  HRESULT hr = MF_E_UNSUPPORTED_SCHEME;
  BOOL tried = FALSE;
  *type = MF_OBJECT_INVALID;
  *object = NULL;
  if (!url_scheme(op->url, scheme)) return MF_E_UNSUPPORTED_SCHEME;
  candidates_for_scheme(&list, scheme);
  for (UINT32 i = 0; i < list.count; ++i) {
    IMFSchemeHandler *handler = NULL;
    if (resolution_cancelled(op)) { hr = MF_E_OPERATION_CANCELLED; break; }
    if (FAILED(candidate_create(&list.items[i], &IID_IMFSchemeHandler, (void **)&handler)) || !handler) continue;
    tried = TRUE;
    *type = MF_OBJECT_INVALID;
    *object = NULL;
    hr = run_scheme_handler(op, handler, type, object);
    handler->lpVtbl->Release(handler);
    if (SUCCEEDED(hr) || hr == MF_E_OPERATION_CANCELLED) break;
  }
  candidates_free(&list);
  /* (the scheme this library knows itself, unless a handler registered for it has answered) */
  if ((!tried || (FAILED(hr) && hr != MF_E_OPERATION_CANCELLED)) && wide_equal_nocase(scheme, L"file:")) hr = resolve_file(op, type, object);
  if (FAILED(hr)) {
    *type = MF_OBJECT_INVALID;
    *object = NULL;
  }
  return hr;
}

static HRESULT WINAPI resolution_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI resolution_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Resolution, IUnknown_iface)->ref); }
static ULONG WINAPI resolution_Release(IUnknown *iface) {
  Resolution *op = CONTAINING_RECORD(iface, Resolution, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&op->ref);
  if (!ref) {
    if (op->caller) IMFAsyncResult_Release(op->caller);
    if (op->object) IUnknown_Release(op->object);
    if (op->stream) IMFByteStream_Release(op->stream);
    if (op->props) IPropertyStore_Release(op->props);
    if (op->cancel_event) CloseHandle(op->cancel_event);
    mf_free(op->url);
    DeleteCriticalSection(&op->cs);
    mf_free(op);
  }
  return (ULONG)ref;
}
static const IUnknownVtbl resolution_vtbl = {resolution_QueryInterface, resolution_AddRef, resolution_Release};

static HRESULT WINAPI resolution_cb_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) { return wait_QueryInterface(iface, riid, out); }
static ULONG WINAPI resolution_cb_AddRef(IMFAsyncCallback *iface) {
  return resolution_AddRef(&CONTAINING_RECORD(iface, Resolution, IMFAsyncCallback_iface)->IUnknown_iface);
}
static ULONG WINAPI resolution_cb_Release(IMFAsyncCallback *iface) {
  return resolution_Release(&CONTAINING_RECORD(iface, Resolution, IMFAsyncCallback_iface)->IUnknown_iface);
}
static HRESULT WINAPI resolution_cb_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI resolution_cb_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *unused) {
  Resolution *op = CONTAINING_RECORD(iface, Resolution, IMFAsyncCallback_iface);
  MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
  IUnknown *object = NULL;
  HRESULT hr = resolution_cancelled(op) ? MF_E_OPERATION_CANCELLED : op->from_url ? resolve_url(op, &type, &object) : resolve_stream(op, op->stream, op->url, &type, &object);
  /* (cancelled while the last handler was finishing: the object is not handed over) */
  if (SUCCEEDED(hr) && resolution_cancelled(op)) {
    IUnknown_Release(object);
    object = NULL;
    type = MF_OBJECT_INVALID;
    hr = MF_E_OPERATION_CANCELLED;
  }
  EnterCriticalSection(&op->cs);
  op->type = type;
  op->object = object;
  IMFAsyncResult *caller = op->caller;
  op->caller = NULL;
  LeaveCriticalSection(&op->cs);
  if (caller) {
    IMFAsyncResult_SetStatus(caller, hr);
    invoke_callback(caller);
    IMFAsyncResult_Release(caller);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl resolution_cb_vtbl = {
  resolution_cb_QueryInterface, resolution_cb_AddRef, resolution_cb_Release, resolution_cb_GetParameters, resolution_cb_Invoke,
};

static Resolution *resolution_new(BOOL from_url, const WCHAR *url, IMFByteStream *stream, DWORD flags, IPropertyStore *props) {
  Resolution *op = mf_calloc(sizeof *op);
  if (!op) return NULL;
  if (url && !(op->url = wide_duplicate(url))) {
    mf_free(op);
    return NULL;
  }
  op->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&resolution_vtbl;
  op->IMFAsyncCallback_iface.lpVtbl = (IMFAsyncCallbackVtbl *)&resolution_cb_vtbl;
  op->ref = 1;
  op->from_url = from_url;
  op->flags = flags;
  op->type = MF_OBJECT_INVALID;
  if ((op->stream = stream)) IMFByteStream_AddRef(stream);
  if ((op->props = props)) IPropertyStore_AddRef(props);
  InitializeCriticalSection(&op->cs);
  return op;
}

/* ---- IMFSourceResolver ---- */

typedef struct Resolver {
  IMFSourceResolver IMFSourceResolver_iface;
  LONG ref;
} Resolver;

static HRESULT WINAPI resolver_QueryInterface(IMFSourceResolver *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (riid && (guid_equal(riid, &IID_IMFSourceResolver) || guid_equal(riid, &IID_IUnknown))) {
    *out = iface;
    IMFSourceResolver_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI resolver_AddRef(IMFSourceResolver *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Resolver, IMFSourceResolver_iface)->ref); }
static ULONG WINAPI resolver_Release(IMFSourceResolver *iface) {
  Resolver *me = CONTAINING_RECORD(iface, Resolver, IMFSourceResolver_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) mf_free(me);
  return (ULONG)ref;
}
/* What a resolution may be asked for: a media source, a byte stream, or both. */
static BOOL resolution_flags_valid(DWORD flags) { return (flags & (MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_BYTESTREAM)) != 0; }

static HRESULT resolver_create(BOOL from_url, IMFByteStream *stream, const WCHAR *url, DWORD flags, IPropertyStore *props, MF_OBJECT_TYPE *type, IUnknown **object) {
  if (object) *object = NULL;
  if (type) *type = MF_OBJECT_INVALID;
  if (!type || !object) return E_POINTER;
  if (from_url ? !url : !stream) return from_url ? E_INVALIDARG : E_POINTER;
  if (!resolution_flags_valid(flags)) return E_INVALIDARG;
  Resolution *op = resolution_new(from_url, url, stream, flags, props);
  if (!op) return E_OUTOFMEMORY;
  const HRESULT hr = from_url ? resolve_url(op, type, object) : resolve_stream(op, stream, url, type, object);
  resolution_Release(&op->IUnknown_iface);
  return hr;
}
static HRESULT WINAPI resolver_CreateObjectFromURL(IMFSourceResolver *iface, const WCHAR *url, DWORD flags, IPropertyStore *props, MF_OBJECT_TYPE *type, IUnknown **object) {
  return resolver_create(TRUE, NULL, url, flags, props, type, object);
}
static HRESULT WINAPI resolver_CreateObjectFromByteStream(IMFSourceResolver *iface, IMFByteStream *stream, const WCHAR *url, DWORD flags, IPropertyStore *props,
                                                          MF_OBJECT_TYPE *type, IUnknown **object) {
  return resolver_create(FALSE, stream, url, flags, props, type, object);
}
static HRESULT resolver_begin(BOOL from_url, IMFByteStream *stream, const WCHAR *url, DWORD flags, IPropertyStore *props, IUnknown **cancel, IMFAsyncCallback *callback,
                              IUnknown *state) {
  IMFAsyncResult *queued = NULL;
  HRESULT hr;
  if (cancel) *cancel = NULL;
  if (from_url ? !url : !stream) return from_url ? E_INVALIDARG : E_POINTER;
  if (!callback || !resolution_flags_valid(flags)) return E_INVALIDARG;
  Resolution *op = resolution_new(from_url, url, stream, flags, props);
  if (!op) return E_OUTOFMEMORY;
  if (!(op->cancel_event = CreateEventW(NULL, TRUE, FALSE, NULL))) hr = HRESULT_FROM_WIN32(GetLastError());
  else hr = MFCreateAsyncResult(&op->IUnknown_iface, callback, state, &op->caller);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateAsyncResult(NULL, &op->IMFAsyncCallback_iface, NULL, &queued))) {
    if (cancel) {
      *cancel = &op->IUnknown_iface;
      IUnknown_AddRef(*cancel);
    }
    if (FAILED(hr = queue_put(MFASYNC_CALLBACK_QUEUE_LONG_FUNCTION, 0, queued))) {
      /* (nothing will run it: the caller's result, which holds the resolution, is let go of) */
      EnterCriticalSection(&op->cs);
      IMFAsyncResult *caller = op->caller;
      op->caller = NULL;
      LeaveCriticalSection(&op->cs);
      if (caller) IMFAsyncResult_Release(caller);
      if (cancel) {
        IUnknown_Release(*cancel);
        *cancel = NULL;
      }
    }
    IMFAsyncResult_Release(queued);
  }
  resolution_Release(&op->IUnknown_iface);
  return hr;
}
/* The outcome of a resolution this library began: the result's status, and with success the object (a reference each time it is asked for). */
static HRESULT resolver_end(BOOL from_url, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object) {
  IUnknown *unknown = NULL;
  HRESULT hr = E_INVALIDARG;
  if (object) *object = NULL;
  if (type) *type = MF_OBJECT_INVALID;
  if (!result || !type || !object) return E_POINTER;
  if (FAILED(IMFAsyncResult_GetObject(result, &unknown)) || !unknown) return E_INVALIDARG;
  if (unknown->lpVtbl == &resolution_vtbl) {
    Resolution *op = CONTAINING_RECORD(unknown, Resolution, IUnknown_iface);
    if (op->from_url == from_url && SUCCEEDED(hr = IMFAsyncResult_GetStatus(result))) {
      EnterCriticalSection(&op->cs);
      if (op->object) {
        *type = op->type;
        *object = op->object;
        IUnknown_AddRef(*object);
      } else hr = E_UNEXPECTED;
      LeaveCriticalSection(&op->cs);
    }
  }
  IUnknown_Release(unknown);
  return hr;
}
static HRESULT WINAPI resolver_BeginCreateObjectFromURL(IMFSourceResolver *iface, const WCHAR *url, DWORD flags, IPropertyStore *props, IUnknown **cancel,
                                                        IMFAsyncCallback *callback, IUnknown *state) {
  return resolver_begin(TRUE, NULL, url, flags, props, cancel, callback, state);
}
static HRESULT WINAPI resolver_EndCreateObjectFromURL(IMFSourceResolver *iface, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object) {
  return resolver_end(TRUE, result, type, object);
}
static HRESULT WINAPI resolver_BeginCreateObjectFromByteStream(IMFSourceResolver *iface, IMFByteStream *stream, const WCHAR *url, DWORD flags, IPropertyStore *props,
                                                               IUnknown **cancel, IMFAsyncCallback *callback, IUnknown *state) {
  return resolver_begin(FALSE, stream, url, flags, props, cancel, callback, state);
}
static HRESULT WINAPI resolver_EndCreateObjectFromByteStream(IMFSourceResolver *iface, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object) {
  return resolver_end(FALSE, result, type, object);
}
/* A resolution that has not finished ends with MF_E_OPERATION_CANCELLED (the handler it waits for is told to stop); the caller's callback is still invoked.
 * One that has finished keeps its outcome. */
static HRESULT WINAPI resolver_CancelObjectCreation(IMFSourceResolver *iface, IUnknown *cancel) {
  if (!cancel) return E_POINTER;
  if (cancel->lpVtbl != &resolution_vtbl) return E_INVALIDARG;
  Resolution *op = CONTAINING_RECORD(cancel, Resolution, IUnknown_iface);
  if (op->cancel_event) SetEvent(op->cancel_event);
  return S_OK;
}
static const IMFSourceResolverVtbl resolver_vtbl = {
  resolver_QueryInterface, resolver_AddRef, resolver_Release, resolver_CreateObjectFromURL, resolver_CreateObjectFromByteStream,
  resolver_BeginCreateObjectFromURL, resolver_EndCreateObjectFromURL, resolver_BeginCreateObjectFromByteStream, resolver_EndCreateObjectFromByteStream,
  resolver_CancelObjectCreation,
};

EXPORT HRESULT WINAPI MFCreateSourceResolver(IMFSourceResolver **resolver) {
  if (!resolver) return E_POINTER;
  *resolver = NULL;
  Resolver *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFSourceResolver_iface.lpVtbl = (IMFSourceResolverVtbl *)&resolver_vtbl;
  me->ref = 1;
  *resolver = &me->IMFSourceResolver_iface;
  return S_OK;
}

/* ---- MFGetSupportedSchemes, MFGetSupportedMimeTypes: the names the resolver has a handler for, as a vector of strings ---- */

typedef struct NameList {
  WCHAR **names;      /* (each the task allocator's, as the vector's strings must be) */
  ULONG count, capacity;
  HRESULT status;
} NameList;
static void names_add(NameList *list, const WCHAR *name) {
  if (FAILED(list->status) || !name || !name[0]) return;
  for (ULONG i = 0; i < list->count; ++i)
    if (wide_equal_nocase(list->names[i], name)) return;
  if (list->count == list->capacity) {
    const ULONG capacity = list->capacity ? list->capacity * 2 : 16;
    WCHAR **grown = capacity > list->capacity ? mf_realloc_array(list->names, capacity, sizeof *grown) : NULL;
    if (!grown) { list->status = E_OUTOFMEMORY; return; }
    list->names = grown;
    list->capacity = capacity;
  }
  const SIZE_T bytes = (wide_length(name) + 1) * sizeof(WCHAR);
  WCHAR *copy = CoTaskMemAlloc(bytes);
  if (!copy) { list->status = E_OUTOFMEMORY; return; }
  memcpy(copy, name, bytes);
  list->names[list->count++] = copy;
}
/* The names of a handlers key's subkeys: all of them, or only the MIME types (those that are not extensions). */
static void names_add_subkeys(NameList *list, const WCHAR *handlers_key, BOOL mime_only) {
  static const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
  for (int root = 0; root < 2; ++root) {
    HKEY handlers;
    if (RegOpenKeyExW(roots[root], handlers_key, 0, KEY_READ, &handlers) != ERROR_SUCCESS) continue;
    for (DWORD index = 0;; ++index) {
      WCHAR name[HANDLER_KEY_CHARS];
      DWORD chars = HANDLER_KEY_CHARS;
      const LONG enumerated = RegEnumKeyExW(handlers, index, name, &chars, NULL, NULL, NULL, NULL);
      if (enumerated == ERROR_MORE_DATA) continue;
      if (enumerated != ERROR_SUCCESS) break;
      if (!mime_only || name[0] != '.') names_add(list, name);
    }
    RegCloseKey(handlers);
  }
}
/* The list becomes the PROPVARIANT's (VT_VECTOR | VT_LPWSTR, freed by PropVariantClear), or is freed. */
static HRESULT names_finish(NameList *list, PROPVARIANT *value) {
  if (SUCCEEDED(list->status) && list->count) {
    WCHAR **vector = CoTaskMemAlloc((SIZE_T)list->count * sizeof *vector);
    if (!vector) list->status = E_OUTOFMEMORY;
    else {
      memcpy(vector, list->names, (SIZE_T)list->count * sizeof *vector);
      value->calpwstr.pElems = vector;
      value->calpwstr.cElems = list->count;
    }
  }
  if (SUCCEEDED(list->status)) value->vt = VT_VECTOR | VT_LPWSTR;
  else
    for (ULONG i = 0; i < list->count; ++i) CoTaskMemFree(list->names[i]);
  mf_free(list->names);
  return list->status;
}
/* The schemes: file: (this library's own), the process's handlers' and the registry's. */
EXPORT HRESULT WINAPI MFGetSupportedSchemes(PROPVARIANT *schemes) {
  NameList list = {NULL, 0, 0, S_OK};
  if (!schemes) return E_POINTER;
  PropVariantInit(schemes);
  names_add(&list, L"file:");
  EnterCriticalSection(&g_handlers_cs);
  for (LocalHandler *h = g_scheme_handlers; h; h = h->next) names_add(&list, h->scheme);
  LeaveCriticalSection(&g_handlers_cs);
  names_add_subkeys(&list, kSchemeHandlersKey, FALSE);
  return names_finish(&list, schemes);
}
EXPORT HRESULT WINAPI MFGetSupportedMimeTypes(PROPVARIANT *types) {
  NameList list = {NULL, 0, 0, S_OK};
  if (!types) return E_POINTER;
  PropVariantInit(types);
  EnterCriticalSection(&g_handlers_cs);
  for (LocalHandler *h = g_stream_handlers; h; h = h->next) names_add(&list, h->mime);
  LeaveCriticalSection(&g_handlers_cs);
  names_add_subkeys(&list, kByteStreamHandlersKey, TRUE);
  return names_finish(&list, types);
}
