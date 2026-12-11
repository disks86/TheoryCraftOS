/* mfplat.dll: byte streams. Included by mfplat.c.
 *
 *  - The byte stream of this library (IMFByteStream, IMFAttributes, IMFGetService) over a file (MFCreateFile, MFCreateTempFile, MFBeginCreateFile) or over an
 *    IStream (MFCreateMFByteStreamOnStream(Ex)). It keeps its own position; a read or write goes to that position of the file or stream under the object's
 *    lock, so several threads may use one stream. BeginRead and BeginWrite run on the platform's I/O work queue, one after the other in the order they were
 *    begun, and then invoke the caller's callback as MFInvokeCallback does.
 *  - A wrapper of any byte stream (MFCreateMFByteStreamWrapper): every call goes through to the stream it wraps, but Close closes the wrapper alone.
 *  - An IStream over any byte stream (MFCreateStreamOnMFByteStream(Ex)).
 * A file's stream has the attributes Windows documents: MF_BYTESTREAM_ORIGIN_NAME (the name it was opened by), MF_BYTESTREAM_LAST_MODIFIED_TIME (a FILETIME)
 * and, when the registry knows the extension's MIME type (HKCR\.ext, "Content Type"), MF_BYTESTREAM_CONTENT_TYPE. */

typedef struct ByteStream {
  IMFByteStream IMFByteStream_iface;
  Face attributes;      /* IMFAttributes */
  IMFGetService IMFGetService_iface;
  LONG ref;
  AttrStore store;
  CRITICAL_SECTION cs;      /* everything below */
  HANDLE file;      /* a file, or */
  IStream *stream;      /* ... a stream */
  DWORD capabilities;
  QWORD position;
  BOOL closed;
  WCHAR *delete_path;      /* a temporary file: deleted when the stream is closed */
  LONG generation;      /* raised by a seek that cancels: an operation begun before it ends with MF_E_OPERATION_CANCELLED */
} ByteStream;

static ByteStream *bytestream_of(IMFByteStream *iface) { return CONTAINING_RECORD(iface, ByteStream, IMFByteStream_iface); }

/* The file or stream is let go of. The object's lock is held (or nobody else has the object). */
static void bytestream_close_locked(ByteStream *me) {
  if (me->file != INVALID_HANDLE_VALUE) {
    CloseHandle(me->file);
    me->file = INVALID_HANDLE_VALUE;
    if (me->delete_path) DeleteFileW(me->delete_path);
  }
  if (me->stream) {
    IStream_Release(me->stream);
    me->stream = NULL;
  }
  mf_free(me->delete_path);
  me->delete_path = NULL;
  me->closed = TRUE;
}

static HRESULT WINAPI bytestream_QueryInterface(IMFByteStream *iface, REFIID riid, void **out) {
  ByteStream *me = bytestream_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (guid_equal(riid, &IID_IMFByteStream) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFByteStream_iface;
  else if (guid_equal(riid, &IID_IMFAttributes)) *out = &me->attributes;
  else if (guid_equal(riid, &IID_IMFGetService)) *out = &me->IMFGetService_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI bytestream_AddRef(IMFByteStream *iface) { return (ULONG)InterlockedIncrement(&bytestream_of(iface)->ref); }
static ULONG WINAPI bytestream_Release(IMFByteStream *iface) {
  ByteStream *me = bytestream_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    bytestream_close_locked(me);
    store_destroy(&me->store);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI bytestream_GetCapabilities(IMFByteStream *iface, DWORD *capabilities) {
  ByteStream *me = bytestream_of(iface);
  if (!capabilities) return E_INVALIDARG;
  *capabilities = me->capabilities;      /* (set once, when the object is made) */
  return S_OK;
}
/* The length of the file or stream. The lock is held. */
static HRESULT bytestream_length_locked(ByteStream *me, QWORD *length) {
  *length = 0;
  if (me->closed) return MF_E_INVALIDREQUEST;
  if (me->stream) {
    STATSTG stat;
    memset(&stat, 0, sizeof stat);
    const HRESULT hr = IStream_Stat(me->stream, &stat, STATFLAG_NONAME);
    if (FAILED(hr)) return hr;
    *length = stat.cbSize.QuadPart;
    return S_OK;
  }
  LARGE_INTEGER size;
  if (!GetFileSizeEx(me->file, &size)) return HRESULT_FROM_WIN32(GetLastError());
  *length = (QWORD)size.QuadPart;
  return S_OK;
}
static HRESULT WINAPI bytestream_GetLength(IMFByteStream *iface, QWORD *length) {
  ByteStream *me = bytestream_of(iface);
  if (!length) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  const HRESULT hr = bytestream_length_locked(me, length);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI bytestream_SetLength(IMFByteStream *iface, QWORD length) {
  ByteStream *me = bytestream_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->closed) hr = MF_E_INVALIDREQUEST;
  else if (me->stream) {
    ULARGE_INTEGER size;
    size.QuadPart = length;
    hr = IStream_SetSize(me->stream, size);
  } else {
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)length;
    if (at.QuadPart < 0) hr = E_INVALIDARG;
    else if (!SetFilePointerEx(me->file, at, NULL, FILE_BEGIN) || !SetEndOfFile(me->file)) hr = HRESULT_FROM_WIN32(GetLastError());
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI bytestream_GetCurrentPosition(IMFByteStream *iface, QWORD *position) {
  ByteStream *me = bytestream_of(iface);
  if (!position) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  *position = me->position;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
/* (a position past the end is allowed, as for a file: a read there gives nothing, a write extends) */
static HRESULT WINAPI bytestream_SetCurrentPosition(IMFByteStream *iface, QWORD position) {
  ByteStream *me = bytestream_of(iface);
  if ((LONGLONG)position < 0) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  me->position = position;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI bytestream_IsEndOfStream(IMFByteStream *iface, BOOL *end) {
  ByteStream *me = bytestream_of(iface);
  QWORD length;
  if (!end) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  const HRESULT hr = bytestream_length_locked(me, &length);
  if (SUCCEEDED(hr)) *end = me->position >= length;
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A read or a write at the stream's position, which moves by what was done. The lock is held. Reading at or past the end gives no bytes and is no error. */
static HRESULT bytestream_transfer_locked(ByteStream *me, BOOL write, BYTE *data, ULONG size, ULONG *done) {
  HRESULT hr = S_OK;
  *done = 0;
  if (me->closed) return MF_E_INVALIDREQUEST;
  if (me->stream) {
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)me->position;
    if (FAILED(hr = IStream_Seek(me->stream, at, STREAM_SEEK_SET, NULL))) return hr;
    hr = write ? IStream_Write(me->stream, data, size, done) : IStream_Read(me->stream, data, size, done);
    if (hr == S_FALSE) hr = S_OK;      /* (fewer bytes than asked for) */
  } else {
    LARGE_INTEGER at;
    DWORD moved = 0;
    at.QuadPart = (LONGLONG)me->position;
    if (!SetFilePointerEx(me->file, at, NULL, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
    if (!(write ? WriteFile(me->file, data, size, &moved, NULL) : ReadFile(me->file, data, size, &moved, NULL))) {
      const DWORD error = GetLastError();
      if (write || error != ERROR_HANDLE_EOF) hr = HRESULT_FROM_WIN32(error);
    }
    *done = moved;
  }
  if (SUCCEEDED(hr)) me->position += *done;
  else *done = 0;
  return hr;
}
static HRESULT WINAPI bytestream_Read(IMFByteStream *iface, BYTE *data, ULONG size, ULONG *read) {
  ByteStream *me = bytestream_of(iface);
  ULONG done = 0;
  if (!data || !read) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  const HRESULT hr = bytestream_transfer_locked(me, FALSE, data, size, &done);
  LeaveCriticalSection(&me->cs);
  *read = done;
  return hr;
}
static HRESULT WINAPI bytestream_Write(IMFByteStream *iface, const BYTE *data, ULONG size, ULONG *written) {
  ByteStream *me = bytestream_of(iface);
  ULONG done = 0;
  if (!data || !written) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  const HRESULT hr = bytestream_transfer_locked(me, TRUE, (BYTE *)(ULONG_PTR)data, size, &done);      /* (a write only reads the caller's bytes) */
  LeaveCriticalSection(&me->cs);
  *written = done;
  return hr;
}

/* ---- An asynchronous read or write: the object of the caller's result, and the callback the I/O queue runs ---- */

typedef struct StreamOp {
  IUnknown IUnknown_iface;
  IMFAsyncCallback IMFAsyncCallback_iface;
  LONG ref;
  ByteStream *stream;      /* (with a reference) */
  BOOL write;
  BYTE *data;
  ULONG size, done;
  LONG generation;
  IMFAsyncResult *caller;      /* the caller's result, until its callback is invoked (the result holds this object: the reference is given up then) */
} StreamOp;

static HRESULT WINAPI streamop_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI streamop_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, StreamOp, IUnknown_iface)->ref); }
static ULONG WINAPI streamop_Release(IUnknown *iface) {
  StreamOp *op = CONTAINING_RECORD(iface, StreamOp, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&op->ref);
  if (!ref) {
    if (op->caller) IMFAsyncResult_Release(op->caller);
    IMFByteStream_Release(&op->stream->IMFByteStream_iface);
    mf_free(op);
  }
  return (ULONG)ref;
}
static const IUnknownVtbl streamop_vtbl = {streamop_QueryInterface, streamop_AddRef, streamop_Release};

static HRESULT WINAPI streamop_cb_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI streamop_cb_AddRef(IMFAsyncCallback *iface) { return streamop_AddRef(&CONTAINING_RECORD(iface, StreamOp, IMFAsyncCallback_iface)->IUnknown_iface); }
static ULONG WINAPI streamop_cb_Release(IMFAsyncCallback *iface) { return streamop_Release(&CONTAINING_RECORD(iface, StreamOp, IMFAsyncCallback_iface)->IUnknown_iface); }
static HRESULT WINAPI streamop_cb_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI streamop_cb_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *unused) {
  StreamOp *op = CONTAINING_RECORD(iface, StreamOp, IMFAsyncCallback_iface);
  ByteStream *me = op->stream;
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  if (op->generation != me->generation) hr = MF_E_OPERATION_CANCELLED;
  else hr = bytestream_transfer_locked(me, op->write, op->data, op->size, &op->done);
  IMFAsyncResult *caller = op->caller;
  op->caller = NULL;
  LeaveCriticalSection(&me->cs);
  if (caller) {
    IMFAsyncResult_SetStatus(caller, hr);
    invoke_callback(caller);      /* (fails only when the platform has been shut down: nobody is left to tell) */
    IMFAsyncResult_Release(caller);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl streamop_cb_vtbl = {
  streamop_cb_QueryInterface, streamop_cb_AddRef, streamop_cb_Release, streamop_cb_GetParameters, streamop_cb_Invoke,
};

static HRESULT bytestream_begin(ByteStream *me, BOOL write, BYTE *data, ULONG size, IMFAsyncCallback *callback, IUnknown *state) {
  IMFAsyncResult *queued = NULL;
  HRESULT hr;
  if (!data || !callback) return E_INVALIDARG;
  StreamOp *op = mf_calloc(sizeof *op);
  if (!op) return E_OUTOFMEMORY;
  op->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&streamop_vtbl;
  op->IMFAsyncCallback_iface.lpVtbl = (IMFAsyncCallbackVtbl *)&streamop_cb_vtbl;
  op->ref = 1;
  op->stream = me;
  IMFByteStream_AddRef(&me->IMFByteStream_iface);
  op->write = write;
  op->data = data;
  op->size = size;
  EnterCriticalSection(&me->cs);
  op->generation = me->generation;
  hr = me->closed ? MF_E_INVALIDREQUEST : S_OK;
  LeaveCriticalSection(&me->cs);
  if (SUCCEEDED(hr)) hr = MFCreateAsyncResult(&op->IUnknown_iface, callback, state, &op->caller);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateAsyncResult(NULL, &op->IMFAsyncCallback_iface, NULL, &queued))) {
    if (FAILED(hr = queue_put(MFASYNC_CALLBACK_QUEUE_IO, 0, queued))) {
      /* (nothing will run it: the caller's result, which holds the operation, is let go of here) */
      IMFAsyncResult *caller = op->caller;
      op->caller = NULL;
      IMFAsyncResult_Release(caller);
    }
    IMFAsyncResult_Release(queued);
  }
  streamop_Release(&op->IUnknown_iface);
  return hr;
}
/* The outcome of an operation this stream began: the result's status, and how many bytes were moved. */
static HRESULT bytestream_end(ByteStream *me, BOOL write, IMFAsyncResult *result, ULONG *done) {
  IUnknown *object = NULL;
  HRESULT hr = E_INVALIDARG;
  if (done) *done = 0;
  if (!result || !done) return E_INVALIDARG;
  if (FAILED(IMFAsyncResult_GetObject(result, &object)) || !object) return E_INVALIDARG;
  if (object->lpVtbl == &streamop_vtbl) {
    StreamOp *op = CONTAINING_RECORD(object, StreamOp, IUnknown_iface);
    if (op->stream == me && op->write == write) {
      hr = IMFAsyncResult_GetStatus(result);
      if (SUCCEEDED(hr)) *done = op->done;
    }
  }
  IUnknown_Release(object);
  return hr;
}
static HRESULT WINAPI bytestream_BeginRead(IMFByteStream *iface, BYTE *data, ULONG size, IMFAsyncCallback *callback, IUnknown *state) {
  return bytestream_begin(bytestream_of(iface), FALSE, data, size, callback, state);
}
static HRESULT WINAPI bytestream_EndRead(IMFByteStream *iface, IMFAsyncResult *result, ULONG *read) {
  return bytestream_end(bytestream_of(iface), FALSE, result, read);
}
static HRESULT WINAPI bytestream_BeginWrite(IMFByteStream *iface, const BYTE *data, ULONG size, IMFAsyncCallback *callback, IUnknown *state) {
  return bytestream_begin(bytestream_of(iface), TRUE, (BYTE *)(ULONG_PTR)data, size, callback, state);
}
static HRESULT WINAPI bytestream_EndWrite(IMFByteStream *iface, IMFAsyncResult *result, ULONG *written) {
  return bytestream_end(bytestream_of(iface), TRUE, result, written);
}
/* Moves the position: from the start, or from where it is. MFBYTESTREAM_SEEK_FLAG_CANCEL_PENDING_IO: the reads and writes begun before, and not yet done,
 * end with MF_E_OPERATION_CANCELLED once the seek has succeeded. */
static HRESULT WINAPI bytestream_Seek(IMFByteStream *iface, MFBYTESTREAM_SEEK_ORIGIN origin, LONGLONG offset, DWORD flags, QWORD *current) {
  ByteStream *me = bytestream_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  LONGLONG target = 0;
  if (origin == msoBegin) target = offset;
  else if (origin == msoCurrent) {
    if (__builtin_add_overflow((LONGLONG)me->position, offset, &target)) hr = E_INVALIDARG;
  } else hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && target < 0) hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && me->closed) hr = MF_E_INVALIDREQUEST;
  if (SUCCEEDED(hr)) {
    me->position = (QWORD)target;
    if (flags & MFBYTESTREAM_SEEK_FLAG_CANCEL_PENDING_IO) ++me->generation;
  }
  if (current) *current = me->position;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI bytestream_Flush(IMFByteStream *iface) {
  ByteStream *me = bytestream_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->closed) hr = MF_E_INVALIDREQUEST;
  else if (me->stream) hr = IStream_Commit(me->stream, STGC_DEFAULT);
  else if ((me->capabilities & MFBYTESTREAM_IS_WRITABLE) && !FlushFileBuffers(me->file)) hr = HRESULT_FROM_WIN32(GetLastError());
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The file is closed (and a temporary one deleted), the stream released. What is asked of the object afterwards answers MF_E_INVALIDREQUEST; closing again
 * does nothing. */
static HRESULT WINAPI bytestream_Close(IMFByteStream *iface) {
  ByteStream *me = bytestream_of(iface);
  EnterCriticalSection(&me->cs);
  if (!me->closed) {
    ++me->generation;
    bytestream_close_locked(me);
  }
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static const IMFByteStreamVtbl bytestream_vtbl = {
  bytestream_QueryInterface, bytestream_AddRef, bytestream_Release, bytestream_GetCapabilities, bytestream_GetLength, bytestream_SetLength,
  bytestream_GetCurrentPosition, bytestream_SetCurrentPosition, bytestream_IsEndOfStream, bytestream_Read, bytestream_BeginRead, bytestream_EndRead,
  bytestream_Write, bytestream_BeginWrite, bytestream_EndWrite, bytestream_Seek, bytestream_Flush, bytestream_Close,
};

static HRESULT WINAPI bsattr_QueryInterface(IMFAttributes *iface, REFIID riid, void **out) {
  return bytestream_QueryInterface(&((ByteStream *)((Face *)iface)->owner)->IMFByteStream_iface, riid, out);
}
static ULONG WINAPI bsattr_AddRef(IMFAttributes *iface) { return bytestream_AddRef(&((ByteStream *)((Face *)iface)->owner)->IMFByteStream_iface); }
static ULONG WINAPI bsattr_Release(IMFAttributes *iface) { return bytestream_Release(&((ByteStream *)((Face *)iface)->owner)->IMFByteStream_iface); }
static const IMFAttributesVtbl bsattr_vtbl = {bsattr_QueryInterface, bsattr_AddRef, bsattr_Release, ATTR_METHODS(IMFAttributes)};

static ByteStream *bytestream_of_service(IMFGetService *iface) { return CONTAINING_RECORD(iface, ByteStream, IMFGetService_iface); }
static HRESULT WINAPI bsservice_QueryInterface(IMFGetService *iface, REFIID riid, void **out) {
  return bytestream_QueryInterface(&bytestream_of_service(iface)->IMFByteStream_iface, riid, out);
}
static ULONG WINAPI bsservice_AddRef(IMFGetService *iface) { return bytestream_AddRef(&bytestream_of_service(iface)->IMFByteStream_iface); }
static ULONG WINAPI bsservice_Release(IMFGetService *iface) { return bytestream_Release(&bytestream_of_service(iface)->IMFByteStream_iface); }
/* A file's or a stream's byte stream has no service to give (the services of byte streams - buffering, statistics, cache control - are those of the network
 * streams): every service is MF_E_UNSUPPORTED_SERVICE. */
static HRESULT WINAPI bsservice_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!service || !riid) return E_INVALIDARG;
  return MF_E_UNSUPPORTED_SERVICE;
}
static const IMFGetServiceVtbl bsservice_vtbl = {bsservice_QueryInterface, bsservice_AddRef, bsservice_Release, bsservice_GetService};

static ByteStream *bytestream_new(void) {
  ByteStream *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  me->IMFByteStream_iface.lpVtbl = (IMFByteStreamVtbl *)&bytestream_vtbl;
  me->attributes.vtbl = &bsattr_vtbl;
  me->attributes.store = &me->store;
  me->attributes.owner = me;
  me->IMFGetService_iface.lpVtbl = (IMFGetServiceVtbl *)&bsservice_vtbl;
  me->ref = 1;
  me->file = INVALID_HANDLE_VALUE;
  store_init(&me->store);
  InitializeCriticalSection(&me->cs);
  return me;
}

/* ---- Files ---- */

static DWORD hex_digit(WCHAR c) {
  c = wide_lower(c);
  return (DWORD)(c - '0') < 10 ? (DWORD)(c - '0') : (DWORD)(c - 'a') < 6 ? (DWORD)(c - 'a') + 10 : 16;
}
static BOOL wide_starts_nocase(const WCHAR *text, const WCHAR *prefix) {
  for (; *prefix; ++text, ++prefix)
    if (wide_lower(*text) != wide_lower(*prefix)) return FALSE;
  return TRUE;
}
/* The path of a file's name as Media Foundation takes it: a path as it is, or a file: URL - file:///C:/folder/name, file://server/share/name,
 * file://localhost/C:/..., file:C:\... - with its slashes turned and its %XX escapes resolved. A new block (mf_free). */
static WCHAR *file_path_from_url(const WCHAR *url) {
  const SIZE_T length = wide_length(url);
  WCHAR *path = mf_realloc_array(NULL, length + 3, sizeof(WCHAR));
  if (!path) return NULL;
  if (!wide_starts_nocase(url, L"file:")) {
    memcpy(path, url, (length + 1) * sizeof(WCHAR));
    return path;
  }
  const WCHAR *in = url + 5;
  SIZE_T at = 0;
  if (in[0] == '/' && in[1] == '/') {
    in += 2;
    if (wide_starts_nocase(in, L"localhost/")) in += 9;
    if (in[0] == '/') {
      /* (file:///C:/... is a drive's path; file:///folder is a path from the root) */
      if (in[1] && (in[2] == ':' || in[2] == '|')) ++in;
    } else if (in[0] && in[1] != ':' && in[1] != '|') {
      path[at++] = '\\';      /* (a server's name: \\server\share) */
      path[at++] = '\\';
    }
  }
  for (; *in; ++in) {
    WCHAR c = *in;
    if (c == '%' && hex_digit(in[1]) < 16 && hex_digit(in[2]) < 16) {
      c = (WCHAR)(hex_digit(in[1]) << 4 | hex_digit(in[2]));
      in += 2;
    } else if (c == '/') c = '\\';
    else if (c == '|' && at == 1) c = ':';      /* (the old way of writing a drive: C|) */
    path[at++] = c;
  }
  path[at] = 0;
  return path;
}
/* The extension of a path or URL (from its last dot, in its last component, without a query or fragment), or NULL. Points into the text. */
static const WCHAR *url_extension(const WCHAR *url, SIZE_T *chars) {
  const WCHAR *dot = NULL, *end = url;
  for (; *end && *end != '?' && *end != '#'; ++end) {
    if (*end == '.') dot = end;
    else if (*end == '/' || *end == '\\' || *end == ':') dot = NULL;
  }
  if (!dot || end - dot < 2) return NULL;
  *chars = (SIZE_T)(end - dot);
  return dot;
}
/* The MIME type the registry has for the extension of a name (HKEY_CLASSES_ROOT\.ext, "Content Type"), as a new block, or NULL. */
static WCHAR *content_type_of_name(const WCHAR *name) {
  WCHAR key[64];
  SIZE_T chars = 0;
  const WCHAR *extension = url_extension(name, &chars);
  DWORD bytes = 0;
  HKEY opened;
  if (!extension || chars >= sizeof key / sizeof(WCHAR)) return NULL;
  memcpy(key, extension, chars * sizeof(WCHAR));
  key[chars] = 0;
  if (RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &opened) != ERROR_SUCCESS) return NULL;
  WCHAR *type = registry_value(opened, L"Content Type", REG_SZ, &bytes);
  RegCloseKey(opened);
  if (type && !type[0]) {
    mf_free(type);
    type = NULL;
  }
  return type;
}

/* Opens a file as a byte stream. `origin` is the name the caller gave (the stream's MF_BYTESTREAM_ORIGIN_NAME); `temporary` has the file deleted when the
 * stream is closed. */
static HRESULT file_stream_open(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, const WCHAR *path, const WCHAR *origin, BOOL temporary,
                                IMFByteStream **out) {
  static const DWORD dispositions[] = {OPEN_EXISTING, CREATE_NEW, TRUNCATE_EXISTING, OPEN_ALWAYS, CREATE_ALWAYS};      /* (by MF_FILE_OPENMODE) */
  DWORD desired = 0, capabilities = MFBYTESTREAM_IS_SEEKABLE | MFBYTESTREAM_DOES_NOT_USE_NETWORK;
  DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE, attributes = FILE_ATTRIBUTE_NORMAL;
  HRESULT hr = S_OK;
  *out = NULL;
  if (access != MF_ACCESSMODE_READ && access != MF_ACCESSMODE_WRITE && access != MF_ACCESSMODE_READWRITE) return E_INVALIDARG;
  if ((DWORD)open > MF_OPENMODE_DELETE_IF_EXIST) return E_INVALIDARG;
  if ((DWORD)flags & ~(DWORD)(MF_FILEFLAGS_NOBUFFERING | MF_FILEFLAGS_ALLOW_WRITE_SHARING)) return E_INVALIDARG;
  if (access & MF_ACCESSMODE_READ) { desired |= GENERIC_READ; capabilities |= MFBYTESTREAM_IS_READABLE; }
  if (access & MF_ACCESSMODE_WRITE) { desired |= GENERIC_WRITE; capabilities |= MFBYTESTREAM_IS_WRITABLE; }
  if (flags & MF_FILEFLAGS_NOBUFFERING) attributes |= FILE_FLAG_NO_BUFFERING;
  if (flags & MF_FILEFLAGS_ALLOW_WRITE_SHARING) { share |= FILE_SHARE_WRITE; capabilities |= MFBYTESTREAM_SHARE_WRITE; }
  /* (truncating a file takes the right to write it, whatever the stream is for) */
  const DWORD disposition = dispositions[open];
  HANDLE file = CreateFileW(path, disposition == TRUNCATE_EXISTING ? desired | GENERIC_WRITE : desired, share, NULL, disposition, attributes, NULL);
  if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
  ByteStream *me = bytestream_new();
  if (!me) {
    CloseHandle(file);
    if (temporary) DeleteFileW(path);
    return E_OUTOFMEMORY;
  }
  me->file = file;
  me->capabilities = capabilities;
  if (temporary && !(me->delete_path = wide_duplicate(path))) hr = E_OUTOFMEMORY;
  /* MF_OPENMODE_APPEND_IF_EXIST: what is written goes after what the file has. */
  if (SUCCEEDED(hr) && open == MF_OPENMODE_APPEND_IF_EXIST) {
    LARGE_INTEGER size;
    if (GetFileSizeEx(file, &size)) me->position = (QWORD)size.QuadPart;
  }
  IMFAttributes *attrs = (IMFAttributes *)&me->attributes;
  if (SUCCEEDED(hr) && origin) hr = IMFAttributes_SetString(attrs, &MF_BYTESTREAM_ORIGIN_NAME, origin);
  if (SUCCEEDED(hr)) {
    FILETIME written;
    if (GetFileTime(file, NULL, NULL, &written)) hr = IMFAttributes_SetBlob(attrs, &MF_BYTESTREAM_LAST_MODIFIED_TIME, (const UINT8 *)&written, sizeof written);
  }
  if (SUCCEEDED(hr) && !temporary) {
    WCHAR *type = content_type_of_name(path);
    if (type) hr = IMFAttributes_SetString(attrs, &MF_BYTESTREAM_CONTENT_TYPE, type);
    mf_free(type);
  }
  if (FAILED(hr)) {
    if (temporary && !me->delete_path) {      /* (the object could not take the name: the file goes here) */
      CloseHandle(me->file);
      me->file = INVALID_HANDLE_VALUE;
      DeleteFileW(path);
    }
    IMFByteStream_Release(&me->IMFByteStream_iface);
    return hr;
  }
  *out = &me->IMFByteStream_iface;
  return S_OK;
}

EXPORT HRESULT WINAPI MFCreateFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, LPCWSTR url, IMFByteStream **stream) {
  if (!stream) return E_INVALIDARG;
  *stream = NULL;
  if (!url) return E_INVALIDARG;
  WCHAR *path = file_path_from_url(url);
  if (!path) return E_OUTOFMEMORY;
  const HRESULT hr = file_stream_open(access, open, flags, path, url, FALSE, stream);
  mf_free(path);
  return hr;
}

/* A byte stream over a new file in the temporary folder, which is deleted when the stream is closed or released. The file is new, so the modes that need
 * one that exists (MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_OPENMODE_RESET_IF_EXIST) fail as they do for any file that is not there. */
EXPORT HRESULT WINAPI MFCreateTempFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, IMFByteStream **stream) {
  static LONG serial;
  WCHAR folder[MAX_PATH + 1], path[MAX_PATH + 40];
  HRESULT hr = E_FAIL;
  if (!stream) return E_INVALIDARG;
  *stream = NULL;
  const DWORD folder_chars = GetTempPathW(MAX_PATH + 1, folder);
  if (!folder_chars || folder_chars > MAX_PATH) return HRESULT_FROM_WIN32(folder_chars ? ERROR_BUFFER_OVERFLOW : GetLastError());
  for (int attempt = 0; attempt < 64; ++attempt) {
    static const WCHAR digits[] = L"0123456789abcdef";
    /* <temporary folder>MF<process><tick><serial>.tmp: a name nothing else has, or the next one is tried */
    const DWORD parts[3] = {GetCurrentProcessId(), GetTickCount(), (DWORD)InterlockedIncrement(&serial)};
    SIZE_T at = folder_chars;
    memcpy(path, folder, folder_chars * sizeof(WCHAR));
    if (at && path[at - 1] != '\\') path[at++] = '\\';
    path[at++] = 'M';
    path[at++] = 'F';
    for (int part = 0; part < 3; ++part)
      for (int shift = 28; shift >= 0; shift -= 4) path[at++] = digits[(parts[part] >> shift) & 15];
    memcpy(&path[at], L".tmp", 5 * sizeof(WCHAR));
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) continue;
    hr = file_stream_open(access, open, flags, path, path, TRUE, stream);
    if (hr != HRESULT_FROM_WIN32(ERROR_FILE_EXISTS) && hr != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) break;
  }
  return hr;
}

/* ---- MFBeginCreateFile: the file is opened on the I/O queue; the object below is the cancellation cookie ---- */

typedef struct FileOp {
  IUnknown IUnknown_iface;
  IMFAsyncCallback IMFAsyncCallback_iface;
  LONG ref;
  MF_FILE_ACCESSMODE access;
  MF_FILE_OPENMODE open;
  MF_FILE_FLAGS flags;
  WCHAR *url;
  IMFAsyncResult *caller;      /* (until the callback is invoked) */
  LONG cancelled;
} FileOp;

static HRESULT WINAPI fileop_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI fileop_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, FileOp, IUnknown_iface)->ref); }
static ULONG WINAPI fileop_Release(IUnknown *iface) {
  FileOp *op = CONTAINING_RECORD(iface, FileOp, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&op->ref);
  if (!ref) {
    if (op->caller) IMFAsyncResult_Release(op->caller);
    mf_free(op->url);
    mf_free(op);
  }
  return (ULONG)ref;
}
static const IUnknownVtbl fileop_vtbl = {fileop_QueryInterface, fileop_AddRef, fileop_Release};

static HRESULT WINAPI fileop_cb_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) { return streamop_cb_QueryInterface(iface, riid, out); }
static ULONG WINAPI fileop_cb_AddRef(IMFAsyncCallback *iface) { return fileop_AddRef(&CONTAINING_RECORD(iface, FileOp, IMFAsyncCallback_iface)->IUnknown_iface); }
static ULONG WINAPI fileop_cb_Release(IMFAsyncCallback *iface) { return fileop_Release(&CONTAINING_RECORD(iface, FileOp, IMFAsyncCallback_iface)->IUnknown_iface); }
static HRESULT WINAPI fileop_cb_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI fileop_cb_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *unused) {
  FileOp *op = CONTAINING_RECORD(iface, FileOp, IMFAsyncCallback_iface);
  IMFByteStream *stream = NULL;
  HRESULT hr = MF_E_OPERATION_CANCELLED;
  if (!InterlockedCompareExchange(&op->cancelled, 0, 0)) hr = MFCreateFile(op->access, op->open, op->flags, op->url, &stream);
  /* (cancelled while the file was being opened: the file is not handed over) */
  if (SUCCEEDED(hr) && InterlockedCompareExchange(&op->cancelled, 0, 0)) {
    IMFByteStream_Release(stream);
    stream = NULL;
    hr = MF_E_OPERATION_CANCELLED;
  }
  IMFAsyncResult *caller = (IMFAsyncResult *)InterlockedExchangePointer((void **)&op->caller, NULL);
  if (caller) {
    /* (the stream becomes the result's object: the result was made without one, and nobody has seen it yet) */
    ((AsyncResult *)caller)->object = (IUnknown *)stream;
    stream = NULL;
    IMFAsyncResult_SetStatus(caller, hr);
    invoke_callback(caller);
    IMFAsyncResult_Release(caller);
  }
  if (stream) IMFByteStream_Release(stream);
  return S_OK;
}
static const IMFAsyncCallbackVtbl fileop_cb_vtbl = {fileop_cb_QueryInterface, fileop_cb_AddRef, fileop_cb_Release, fileop_cb_GetParameters, fileop_cb_Invoke};

EXPORT HRESULT WINAPI MFBeginCreateFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, LPCWSTR url, IMFAsyncCallback *callback, IUnknown *state,
                                        IUnknown **cancel) {
  IMFAsyncResult *queued = NULL;
  HRESULT hr;
  if (cancel) *cancel = NULL;
  if (!url || !callback) return E_INVALIDARG;
  FileOp *op = mf_calloc(sizeof *op);
  if (!op) return E_OUTOFMEMORY;
  op->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&fileop_vtbl;
  op->IMFAsyncCallback_iface.lpVtbl = (IMFAsyncCallbackVtbl *)&fileop_cb_vtbl;
  op->ref = 1;
  op->access = access;
  op->open = open;
  op->flags = flags;
  if (!(op->url = wide_duplicate(url))) hr = E_OUTOFMEMORY;
  else hr = MFCreateAsyncResult(NULL, callback, state, &op->caller);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateAsyncResult(NULL, &op->IMFAsyncCallback_iface, NULL, &queued))) {
    /* (the cookie is given before the work is queued: the callback may run, and be answered, before this function returns) */
    if (cancel) {
      *cancel = &op->IUnknown_iface;
      IUnknown_AddRef(*cancel);
    }
    if (FAILED(hr = queue_put(MFASYNC_CALLBACK_QUEUE_IO, 0, queued)) && cancel) {
      IUnknown_Release(*cancel);
      *cancel = NULL;
    }
    IMFAsyncResult_Release(queued);
  }
  fileop_Release(&op->IUnknown_iface);
  return hr;
}
EXPORT HRESULT WINAPI MFEndCreateFile(IMFAsyncResult *result, IMFByteStream **stream) {
  IUnknown *object = NULL;
  HRESULT hr;
  if (stream) *stream = NULL;
  if (!result || !stream) return E_INVALIDARG;
  if (FAILED(hr = IMFAsyncResult_GetStatus(result))) return hr;
  if (FAILED(IMFAsyncResult_GetObject(result, &object)) || !object) return E_INVALIDARG;
  hr = IUnknown_QueryInterface(object, &IID_IMFByteStream, (void **)stream);
  IUnknown_Release(object);
  return hr;
}
/* The cookie of an MFBeginCreateFile: a file not yet opened is not opened any more, and the callback is invoked with MF_E_OPERATION_CANCELLED. One that is
 * open already stays the result's. */
EXPORT HRESULT WINAPI MFCancelCreateFile(IUnknown *cancel) {
  if (!cancel) return E_INVALIDARG;
  if (cancel->lpVtbl != &fileop_vtbl) return E_INVALIDARG;
  InterlockedExchange(&CONTAINING_RECORD(cancel, FileOp, IUnknown_iface)->cancelled, 1);
  return S_OK;
}

/* ---- A byte stream over an IStream ---- */

EXPORT HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream *stream, IMFByteStream **bytestream) {
  STATSTG stat;
  if (!bytestream) return E_INVALIDARG;
  *bytestream = NULL;
  if (!stream) return E_INVALIDARG;
  ByteStream *me = bytestream_new();
  if (!me) return E_OUTOFMEMORY;
  me->stream = stream;
  IStream_AddRef(stream);
  /* A stream can be read and positioned; it can be written when it says so (a stream that says nothing of its mode - 0 is STGM_READ - is read only). */
  me->capabilities = MFBYTESTREAM_IS_READABLE | MFBYTESTREAM_IS_SEEKABLE;
  memset(&stat, 0, sizeof stat);
  if (SUCCEEDED(IStream_Stat(stream, &stat, STATFLAG_NONAME)) && (stat.grfMode & (STGM_WRITE | STGM_READWRITE))) me->capabilities |= MFBYTESTREAM_IS_WRITABLE;
  *bytestream = &me->IMFByteStream_iface;
  return S_OK;
}
/* The same for an object that is asked for its stream. Windows takes a Windows Runtime random-access stream (IRandomAccessStream) here; there is no Windows
 * Runtime stream implementation in this system to read one with, so an object that is not an IStream is refused with the QueryInterface's E_NOINTERFACE. */
EXPORT HRESULT WINAPI MFCreateMFByteStreamOnStreamEx(IUnknown *object, IMFByteStream **bytestream) {
  IStream *stream = NULL;
  if (!bytestream) return E_INVALIDARG;
  *bytestream = NULL;
  if (!object) return E_INVALIDARG;
  HRESULT hr = IUnknown_QueryInterface(object, &IID_IStream, (void **)&stream);
  if (FAILED(hr) || !stream) return FAILED(hr) ? hr : E_NOINTERFACE;
  hr = MFCreateMFByteStreamOnStream(stream, bytestream);
  IStream_Release(stream);
  return hr;
}

/* ---- An IStream over a byte stream ---- */

typedef struct StreamOnBytes {
  IStream IStream_iface;
  LONG ref;
  IMFByteStream *bytes;
} StreamOnBytes;
static StreamOnBytes *sob_of(IStream *iface) { return CONTAINING_RECORD(iface, StreamOnBytes, IStream_iface); }
static HRESULT WINAPI sob_QueryInterface(IStream *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IStream) || guid_equal(riid, &IID_ISequentialStream) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IStream_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI sob_AddRef(IStream *iface) { return (ULONG)InterlockedIncrement(&sob_of(iface)->ref); }
static ULONG WINAPI sob_Release(IStream *iface) {
  StreamOnBytes *me = sob_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    IMFByteStream_Release(me->bytes);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* (IStream's contract: S_FALSE when fewer bytes than asked for were there) */
static HRESULT WINAPI sob_Read(IStream *iface, void *data, ULONG size, ULONG *read) {
  ULONG done = 0;
  if (read) *read = 0;
  if (!data) return STG_E_INVALIDPOINTER;
  const HRESULT hr = IMFByteStream_Read(sob_of(iface)->bytes, data, size, &done);
  if (FAILED(hr)) return hr;
  if (read) *read = done;
  return done < size ? S_FALSE : S_OK;
}
static HRESULT WINAPI sob_Write(IStream *iface, const void *data, ULONG size, ULONG *written) {
  ULONG done = 0;
  if (written) *written = 0;
  if (!data) return STG_E_INVALIDPOINTER;
  const HRESULT hr = IMFByteStream_Write(sob_of(iface)->bytes, data, size, &done);
  if (FAILED(hr)) return hr;
  if (written) *written = done;
  return done < size ? STG_E_MEDIUMFULL : S_OK;
}
static HRESULT WINAPI sob_Seek(IStream *iface, LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *position) {
  StreamOnBytes *me = sob_of(iface);
  QWORD base = 0;
  LONGLONG target;
  HRESULT hr = S_OK;
  if (position) position->QuadPart = 0;
  switch (origin) {
    case STREAM_SEEK_SET: break;
    case STREAM_SEEK_CUR: hr = IMFByteStream_GetCurrentPosition(me->bytes, &base); break;
    case STREAM_SEEK_END: hr = IMFByteStream_GetLength(me->bytes, &base); break;
    default: return STG_E_INVALIDFUNCTION;
  }
  if (FAILED(hr)) return hr;
  if (__builtin_add_overflow((LONGLONG)base, move.QuadPart, &target) || target < 0) return STG_E_INVALIDFUNCTION;
  if (FAILED(hr = IMFByteStream_SetCurrentPosition(me->bytes, (QWORD)target))) return hr;
  if (position) position->QuadPart = (ULONGLONG)target;
  return S_OK;
}
static HRESULT WINAPI sob_SetSize(IStream *iface, ULARGE_INTEGER size) { return IMFByteStream_SetLength(sob_of(iface)->bytes, size.QuadPart); }
static HRESULT WINAPI sob_CopyTo(IStream *iface, IStream *to, ULARGE_INTEGER count, ULARGE_INTEGER *read, ULARGE_INTEGER *written) {
  StreamOnBytes *me = sob_of(iface);
  ULONGLONG left = count.QuadPart, total_read = 0, total_written = 0;
  HRESULT hr = S_OK;
  if (read) read->QuadPart = 0;
  if (written) written->QuadPart = 0;
  if (!to) return STG_E_INVALIDPOINTER;
  BYTE *block = mf_alloc(0x10000);
  if (!block) return E_OUTOFMEMORY;
  while (left && SUCCEEDED(hr)) {
    const ULONG want = left > 0x10000 ? 0x10000 : (ULONG)left;
    ULONG got = 0, put = 0;
    if (FAILED(hr = IMFByteStream_Read(me->bytes, block, want, &got)) || !got) break;
    total_read += got;
    left -= got;
    hr = IStream_Write(to, block, got, &put);
    if (SUCCEEDED(hr)) {
      total_written += put;
      if (put < got) hr = STG_E_MEDIUMFULL;
    }
  }
  mf_free(block);
  if (read) read->QuadPart = total_read;
  if (written) written->QuadPart = total_written;
  return hr;
}
static HRESULT WINAPI sob_Commit(IStream *iface, DWORD flags) { return IMFByteStream_Flush(sob_of(iface)->bytes); }
/* (a byte stream has no transactions, no range locks and no second position) */
static HRESULT WINAPI sob_Revert(IStream *iface) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI sob_LockRegion(IStream *iface, ULARGE_INTEGER offset, ULARGE_INTEGER size, DWORD type) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI sob_UnlockRegion(IStream *iface, ULARGE_INTEGER offset, ULARGE_INTEGER size, DWORD type) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI sob_Stat(IStream *iface, STATSTG *stat, DWORD flags) {
  StreamOnBytes *me = sob_of(iface);
  IMFAttributes *attributes = NULL;
  DWORD capabilities = 0;
  QWORD length = 0;
  HRESULT hr;
  if (!stat) return STG_E_INVALIDPOINTER;
  if (flags & ~(DWORD)(STATFLAG_NONAME | STATFLAG_NOOPEN)) return STG_E_INVALIDFLAG;
  memset(stat, 0, sizeof *stat);
  if (FAILED(hr = IMFByteStream_GetLength(me->bytes, &length)) && hr != MF_E_BYTESTREAM_UNKNOWN_LENGTH) return hr;
  IMFByteStream_GetCapabilities(me->bytes, &capabilities);
  stat->type = STGTY_STREAM;
  stat->cbSize.QuadPart = length;
  const BOOL readable = (capabilities & MFBYTESTREAM_IS_READABLE) != 0, writable = (capabilities & MFBYTESTREAM_IS_WRITABLE) != 0;
  stat->grfMode = writable ? (readable ? STGM_READWRITE : STGM_WRITE) : STGM_READ;
  if (SUCCEEDED(IMFByteStream_QueryInterface(me->bytes, &IID_IMFAttributes, (void **)&attributes)) && attributes) {
    UINT32 size = 0;
    IMFAttributes_GetBlob(attributes, &MF_BYTESTREAM_LAST_MODIFIED_TIME, (UINT8 *)&stat->mtime, sizeof stat->mtime, &size);
    if (!(flags & STATFLAG_NONAME)) {
      /* (the name, when the byte stream knows where it came from: the task allocator's, as IStream::Stat gives it) */
      UINT32 chars = 0;
      if (FAILED(IMFAttributes_GetAllocatedString(attributes, &MF_BYTESTREAM_ORIGIN_NAME, &stat->pwcsName, &chars))) stat->pwcsName = NULL;
    }
    IMFAttributes_Release(attributes);
  }
  return S_OK;
}
static HRESULT WINAPI sob_Clone(IStream *iface, IStream **clone) {
  if (clone) *clone = NULL;
  return E_NOTIMPL;
}
static const IStreamVtbl sob_vtbl = {
  sob_QueryInterface, sob_AddRef, sob_Release, sob_Read, sob_Write, sob_Seek, sob_SetSize, sob_CopyTo, sob_Commit, sob_Revert, sob_LockRegion, sob_UnlockRegion,
  sob_Stat, sob_Clone,
};

EXPORT HRESULT WINAPI MFCreateStreamOnMFByteStream(IMFByteStream *bytestream, IStream **stream) {
  if (!stream) return E_INVALIDARG;
  *stream = NULL;
  if (!bytestream) return E_INVALIDARG;
  StreamOnBytes *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IStream_iface.lpVtbl = (IStreamVtbl *)&sob_vtbl;
  me->ref = 1;
  me->bytes = bytestream;
  IMFByteStream_AddRef(bytestream);
  *stream = &me->IStream_iface;
  return S_OK;
}
/* The same, asked for by interface. Windows gives a Windows Runtime random-access stream here; the stream of this system is the COM one (IStream,
 * ISequentialStream), and any other interface is E_NOINTERFACE. */
EXPORT HRESULT WINAPI MFCreateStreamOnMFByteStreamEx(IMFByteStream *bytestream, REFIID riid, void **stream) {
  IStream *made = NULL;
  if (!stream) return E_INVALIDARG;
  *stream = NULL;
  if (!riid) return E_INVALIDARG;
  HRESULT hr = MFCreateStreamOnMFByteStream(bytestream, &made);
  if (FAILED(hr)) return hr;
  hr = IStream_QueryInterface(made, riid, stream);
  IStream_Release(made);
  return hr;
}

/* ---- MFCreateMFByteStreamWrapper ----
 * The wrapper's methods call the wrapped stream's, and it answers for the interfaces that stream has - IMFAttributes, IMFGetService, IMFByteStreamBuffering,
 * IMFMediaEventGenerator, IMFSampleOutputStream - by passing their calls on too. Close closes the wrapper and leaves the wrapped stream open: after it the
 * wrapper's methods answer MF_E_INVALIDREQUEST. */

typedef struct Wrapper {
  IMFByteStream IMFByteStream_iface;
  IMFAttributes IMFAttributes_iface;
  IMFGetService IMFGetService_iface;
  IMFByteStreamBuffering IMFByteStreamBuffering_iface;
  IMFMediaEventGenerator IMFMediaEventGenerator_iface;
  IMFSampleOutputStream IMFSampleOutputStream_iface;
  LONG ref;
  IMFByteStream *inner;
  IMFAttributes *attributes;      /* the wrapped stream's other interfaces: NULL for one it does not have */
  IMFGetService *service;
  IMFByteStreamBuffering *buffering;
  IMFMediaEventGenerator *events;
  IMFSampleOutputStream *samples;
  LONG closed;
} Wrapper;

static HRESULT wrapper_query(Wrapper *me, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (guid_equal(riid, &IID_IMFByteStream) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFByteStream_iface;
  else if (me->attributes && guid_equal(riid, &IID_IMFAttributes)) *out = &me->IMFAttributes_iface;
  else if (me->service && guid_equal(riid, &IID_IMFGetService)) *out = &me->IMFGetService_iface;
  else if (me->buffering && guid_equal(riid, &IID_IMFByteStreamBuffering)) *out = &me->IMFByteStreamBuffering_iface;
  else if (me->events && guid_equal(riid, &IID_IMFMediaEventGenerator)) *out = &me->IMFMediaEventGenerator_iface;
  else if (me->samples && guid_equal(riid, &IID_IMFSampleOutputStream)) *out = &me->IMFSampleOutputStream_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG wrapper_addref(Wrapper *me) { return (ULONG)InterlockedIncrement(&me->ref); }
static ULONG wrapper_release(Wrapper *me) {
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->attributes) IMFAttributes_Release(me->attributes);
    if (me->service) IMFGetService_Release(me->service);
    if (me->buffering) IMFByteStreamBuffering_Release(me->buffering);
    if (me->events) IMFMediaEventGenerator_Release(me->events);
    if (me->samples) IMFSampleOutputStream_Release(me->samples);
    IMFByteStream_Release(me->inner);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The IUnknown methods of one of the wrapper's interfaces, and the opening of a method that is passed on. */
#define WRAPPER_UNKNOWN(prefix, I) \
  static Wrapper *prefix##_of(I *iface) { return CONTAINING_RECORD(iface, Wrapper, I##_iface); } \
  static HRESULT WINAPI prefix##_QueryInterface(I *iface, REFIID riid, void **out) { return wrapper_query(prefix##_of(iface), riid, out); } \
  static ULONG WINAPI prefix##_AddRef(I *iface) { return wrapper_addref(prefix##_of(iface)); } \
  static ULONG WINAPI prefix##_Release(I *iface) { return wrapper_release(prefix##_of(iface)); }
#define WRAPPER_OPEN(prefix) \
  Wrapper *me = prefix##_of(iface); \
  if (InterlockedCompareExchange(&me->closed, 0, 0)) return MF_E_INVALIDREQUEST

WRAPPER_UNKNOWN(wrap, IMFByteStream)
static HRESULT WINAPI wrap_GetCapabilities(IMFByteStream *iface, DWORD *capabilities) { WRAPPER_OPEN(wrap); return IMFByteStream_GetCapabilities(me->inner, capabilities); }
static HRESULT WINAPI wrap_GetLength(IMFByteStream *iface, QWORD *length) { WRAPPER_OPEN(wrap); return IMFByteStream_GetLength(me->inner, length); }
static HRESULT WINAPI wrap_SetLength(IMFByteStream *iface, QWORD length) { WRAPPER_OPEN(wrap); return IMFByteStream_SetLength(me->inner, length); }
static HRESULT WINAPI wrap_GetCurrentPosition(IMFByteStream *iface, QWORD *position) { WRAPPER_OPEN(wrap); return IMFByteStream_GetCurrentPosition(me->inner, position); }
static HRESULT WINAPI wrap_SetCurrentPosition(IMFByteStream *iface, QWORD position) { WRAPPER_OPEN(wrap); return IMFByteStream_SetCurrentPosition(me->inner, position); }
static HRESULT WINAPI wrap_IsEndOfStream(IMFByteStream *iface, BOOL *end) { WRAPPER_OPEN(wrap); return IMFByteStream_IsEndOfStream(me->inner, end); }
static HRESULT WINAPI wrap_Read(IMFByteStream *iface, BYTE *data, ULONG size, ULONG *read) { WRAPPER_OPEN(wrap); return IMFByteStream_Read(me->inner, data, size, read); }
static HRESULT WINAPI wrap_BeginRead(IMFByteStream *iface, BYTE *data, ULONG size, IMFAsyncCallback *callback, IUnknown *state) {
  WRAPPER_OPEN(wrap);
  return IMFByteStream_BeginRead(me->inner, data, size, callback, state);
}
static HRESULT WINAPI wrap_EndRead(IMFByteStream *iface, IMFAsyncResult *result, ULONG *read) { WRAPPER_OPEN(wrap); return IMFByteStream_EndRead(me->inner, result, read); }
static HRESULT WINAPI wrap_Write(IMFByteStream *iface, const BYTE *data, ULONG size, ULONG *written) {
  WRAPPER_OPEN(wrap);
  return IMFByteStream_Write(me->inner, data, size, written);
}
static HRESULT WINAPI wrap_BeginWrite(IMFByteStream *iface, const BYTE *data, ULONG size, IMFAsyncCallback *callback, IUnknown *state) {
  WRAPPER_OPEN(wrap);
  return IMFByteStream_BeginWrite(me->inner, data, size, callback, state);
}
static HRESULT WINAPI wrap_EndWrite(IMFByteStream *iface, IMFAsyncResult *result, ULONG *written) {
  WRAPPER_OPEN(wrap);
  return IMFByteStream_EndWrite(me->inner, result, written);
}
static HRESULT WINAPI wrap_Seek(IMFByteStream *iface, MFBYTESTREAM_SEEK_ORIGIN origin, LONGLONG offset, DWORD flags, QWORD *current) {
  WRAPPER_OPEN(wrap);
  return IMFByteStream_Seek(me->inner, origin, offset, flags, current);
}
static HRESULT WINAPI wrap_Flush(IMFByteStream *iface) { WRAPPER_OPEN(wrap); return IMFByteStream_Flush(me->inner); }
static HRESULT WINAPI wrap_Close(IMFByteStream *iface) {
  InterlockedExchange(&wrap_of(iface)->closed, 1);
  return S_OK;
}
static const IMFByteStreamVtbl wrap_vtbl = {
  wrap_QueryInterface, wrap_AddRef, wrap_Release, wrap_GetCapabilities, wrap_GetLength, wrap_SetLength, wrap_GetCurrentPosition, wrap_SetCurrentPosition,
  wrap_IsEndOfStream, wrap_Read, wrap_BeginRead, wrap_EndRead, wrap_Write, wrap_BeginWrite, wrap_EndWrite, wrap_Seek, wrap_Flush, wrap_Close,
};

WRAPPER_UNKNOWN(wrapattr, IMFAttributes)
#define A WRAPPER_OPEN(wrapattr)
#define T me->attributes
static HRESULT WINAPI wrapattr_GetItem(IMFAttributes *iface, REFGUID key, PROPVARIANT *value) { A; return IMFAttributes_GetItem(T, key, value); }
static HRESULT WINAPI wrapattr_GetItemType(IMFAttributes *iface, REFGUID key, MF_ATTRIBUTE_TYPE *type) { A; return IMFAttributes_GetItemType(T, key, type); }
static HRESULT WINAPI wrapattr_CompareItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value, BOOL *result) { A; return IMFAttributes_CompareItem(T, key, value, result); }
static HRESULT WINAPI wrapattr_Compare(IMFAttributes *iface, IMFAttributes *theirs, MF_ATTRIBUTES_MATCH_TYPE type, BOOL *result) {
  A;
  return IMFAttributes_Compare(T, theirs, type, result);
}
static HRESULT WINAPI wrapattr_GetUINT32(IMFAttributes *iface, REFGUID key, UINT32 *value) { A; return IMFAttributes_GetUINT32(T, key, value); }
static HRESULT WINAPI wrapattr_GetUINT64(IMFAttributes *iface, REFGUID key, UINT64 *value) { A; return IMFAttributes_GetUINT64(T, key, value); }
static HRESULT WINAPI wrapattr_GetDouble(IMFAttributes *iface, REFGUID key, double *value) { A; return IMFAttributes_GetDouble(T, key, value); }
static HRESULT WINAPI wrapattr_GetGUID(IMFAttributes *iface, REFGUID key, GUID *value) { A; return IMFAttributes_GetGUID(T, key, value); }
static HRESULT WINAPI wrapattr_GetStringLength(IMFAttributes *iface, REFGUID key, UINT32 *length) { A; return IMFAttributes_GetStringLength(T, key, length); }
static HRESULT WINAPI wrapattr_GetString(IMFAttributes *iface, REFGUID key, WCHAR *value, UINT32 size, UINT32 *length) {
  A;
  return IMFAttributes_GetString(T, key, value, size, length);
}
static HRESULT WINAPI wrapattr_GetAllocatedString(IMFAttributes *iface, REFGUID key, WCHAR **value, UINT32 *length) {
  A;
  return IMFAttributes_GetAllocatedString(T, key, value, length);
}
static HRESULT WINAPI wrapattr_GetBlobSize(IMFAttributes *iface, REFGUID key, UINT32 *size) { A; return IMFAttributes_GetBlobSize(T, key, size); }
static HRESULT WINAPI wrapattr_GetBlob(IMFAttributes *iface, REFGUID key, UINT8 *buffer, UINT32 size, UINT32 *blob_size) {
  A;
  return IMFAttributes_GetBlob(T, key, buffer, size, blob_size);
}
static HRESULT WINAPI wrapattr_GetAllocatedBlob(IMFAttributes *iface, REFGUID key, UINT8 **buffer, UINT32 *size) { A; return IMFAttributes_GetAllocatedBlob(T, key, buffer, size); }
static HRESULT WINAPI wrapattr_GetUnknown(IMFAttributes *iface, REFGUID key, REFIID riid, void **out) { A; return IMFAttributes_GetUnknown(T, key, riid, out); }
static HRESULT WINAPI wrapattr_SetItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value) { A; return IMFAttributes_SetItem(T, key, value); }
static HRESULT WINAPI wrapattr_DeleteItem(IMFAttributes *iface, REFGUID key) { A; return IMFAttributes_DeleteItem(T, key); }
static HRESULT WINAPI wrapattr_DeleteAllItems(IMFAttributes *iface) { A; return IMFAttributes_DeleteAllItems(T); }
static HRESULT WINAPI wrapattr_SetUINT32(IMFAttributes *iface, REFGUID key, UINT32 value) { A; return IMFAttributes_SetUINT32(T, key, value); }
static HRESULT WINAPI wrapattr_SetUINT64(IMFAttributes *iface, REFGUID key, UINT64 value) { A; return IMFAttributes_SetUINT64(T, key, value); }
static HRESULT WINAPI wrapattr_SetDouble(IMFAttributes *iface, REFGUID key, double value) { A; return IMFAttributes_SetDouble(T, key, value); }
static HRESULT WINAPI wrapattr_SetGUID(IMFAttributes *iface, REFGUID key, REFGUID value) { A; return IMFAttributes_SetGUID(T, key, value); }
static HRESULT WINAPI wrapattr_SetString(IMFAttributes *iface, REFGUID key, const WCHAR *value) { A; return IMFAttributes_SetString(T, key, value); }
static HRESULT WINAPI wrapattr_SetBlob(IMFAttributes *iface, REFGUID key, const UINT8 *buffer, UINT32 size) { A; return IMFAttributes_SetBlob(T, key, buffer, size); }
static HRESULT WINAPI wrapattr_SetUnknown(IMFAttributes *iface, REFGUID key, IUnknown *unknown) { A; return IMFAttributes_SetUnknown(T, key, unknown); }
static HRESULT WINAPI wrapattr_LockStore(IMFAttributes *iface) { A; return IMFAttributes_LockStore(T); }
static HRESULT WINAPI wrapattr_UnlockStore(IMFAttributes *iface) { A; return IMFAttributes_UnlockStore(T); }
static HRESULT WINAPI wrapattr_GetCount(IMFAttributes *iface, UINT32 *count) { A; return IMFAttributes_GetCount(T, count); }
static HRESULT WINAPI wrapattr_GetItemByIndex(IMFAttributes *iface, UINT32 index, GUID *key, PROPVARIANT *value) { A; return IMFAttributes_GetItemByIndex(T, index, key, value); }
static HRESULT WINAPI wrapattr_CopyAllItems(IMFAttributes *iface, IMFAttributes *dest) { A; return IMFAttributes_CopyAllItems(T, dest); }
#undef A
#undef T
static const IMFAttributesVtbl wrapattr_vtbl = {
  wrapattr_QueryInterface, wrapattr_AddRef, wrapattr_Release, wrapattr_GetItem, wrapattr_GetItemType, wrapattr_CompareItem, wrapattr_Compare, wrapattr_GetUINT32,
  wrapattr_GetUINT64, wrapattr_GetDouble, wrapattr_GetGUID, wrapattr_GetStringLength, wrapattr_GetString, wrapattr_GetAllocatedString, wrapattr_GetBlobSize,
  wrapattr_GetBlob, wrapattr_GetAllocatedBlob, wrapattr_GetUnknown, wrapattr_SetItem, wrapattr_DeleteItem, wrapattr_DeleteAllItems, wrapattr_SetUINT32,
  wrapattr_SetUINT64, wrapattr_SetDouble, wrapattr_SetGUID, wrapattr_SetString, wrapattr_SetBlob, wrapattr_SetUnknown, wrapattr_LockStore, wrapattr_UnlockStore,
  wrapattr_GetCount, wrapattr_GetItemByIndex, wrapattr_CopyAllItems,
};

WRAPPER_UNKNOWN(wrapservice, IMFGetService)
static HRESULT WINAPI wrapservice_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  WRAPPER_OPEN(wrapservice);
  return IMFGetService_GetService(me->service, service, riid, out);
}
static const IMFGetServiceVtbl wrapservice_vtbl = {wrapservice_QueryInterface, wrapservice_AddRef, wrapservice_Release, wrapservice_GetService};

WRAPPER_UNKNOWN(wrapbuffering, IMFByteStreamBuffering)
static HRESULT WINAPI wrapbuffering_SetBufferingParams(IMFByteStreamBuffering *iface, MFBYTESTREAM_BUFFERING_PARAMS *params) {
  WRAPPER_OPEN(wrapbuffering);
  return IMFByteStreamBuffering_SetBufferingParams(me->buffering, params);
}
static HRESULT WINAPI wrapbuffering_EnableBuffering(IMFByteStreamBuffering *iface, BOOL enable) {
  WRAPPER_OPEN(wrapbuffering);
  return IMFByteStreamBuffering_EnableBuffering(me->buffering, enable);
}
static HRESULT WINAPI wrapbuffering_StopBuffering(IMFByteStreamBuffering *iface) { WRAPPER_OPEN(wrapbuffering); return IMFByteStreamBuffering_StopBuffering(me->buffering); }
static const IMFByteStreamBufferingVtbl wrapbuffering_vtbl = {
  wrapbuffering_QueryInterface, wrapbuffering_AddRef, wrapbuffering_Release, wrapbuffering_SetBufferingParams, wrapbuffering_EnableBuffering,
  wrapbuffering_StopBuffering,
};

WRAPPER_UNKNOWN(wrapevents, IMFMediaEventGenerator)
static HRESULT WINAPI wrapevents_GetEvent(IMFMediaEventGenerator *iface, DWORD flags, IMFMediaEvent **event) {
  WRAPPER_OPEN(wrapevents);
  return IMFMediaEventGenerator_GetEvent(me->events, flags, event);
}
static HRESULT WINAPI wrapevents_BeginGetEvent(IMFMediaEventGenerator *iface, IMFAsyncCallback *callback, IUnknown *state) {
  WRAPPER_OPEN(wrapevents);
  return IMFMediaEventGenerator_BeginGetEvent(me->events, callback, state);
}
static HRESULT WINAPI wrapevents_EndGetEvent(IMFMediaEventGenerator *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  WRAPPER_OPEN(wrapevents);
  return IMFMediaEventGenerator_EndGetEvent(me->events, result, event);
}
static HRESULT WINAPI wrapevents_QueueEvent(IMFMediaEventGenerator *iface, MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value) {
  WRAPPER_OPEN(wrapevents);
  return IMFMediaEventGenerator_QueueEvent(me->events, type, extended_type, status, value);
}
static const IMFMediaEventGeneratorVtbl wrapevents_vtbl = {
  wrapevents_QueryInterface, wrapevents_AddRef, wrapevents_Release, wrapevents_GetEvent, wrapevents_BeginGetEvent, wrapevents_EndGetEvent, wrapevents_QueueEvent,
};

WRAPPER_UNKNOWN(wrapsamples, IMFSampleOutputStream)
static HRESULT WINAPI wrapsamples_BeginWriteSample(IMFSampleOutputStream *iface, IMFSample *sample, IMFAsyncCallback *callback, IUnknown *state) {
  WRAPPER_OPEN(wrapsamples);
  return IMFSampleOutputStream_BeginWriteSample(me->samples, sample, callback, state);
}
static HRESULT WINAPI wrapsamples_EndWriteSample(IMFSampleOutputStream *iface, IMFAsyncResult *result) {
  WRAPPER_OPEN(wrapsamples);
  return IMFSampleOutputStream_EndWriteSample(me->samples, result);
}
static HRESULT WINAPI wrapsamples_Close(IMFSampleOutputStream *iface) { WRAPPER_OPEN(wrapsamples); return IMFSampleOutputStream_Close(me->samples); }
static const IMFSampleOutputStreamVtbl wrapsamples_vtbl = {
  wrapsamples_QueryInterface, wrapsamples_AddRef, wrapsamples_Release, wrapsamples_BeginWriteSample, wrapsamples_EndWriteSample, wrapsamples_Close,
};

EXPORT HRESULT WINAPI MFCreateMFByteStreamWrapper(IMFByteStream *bytestream, IMFByteStream **wrapper) {
  if (!wrapper) return E_INVALIDARG;
  *wrapper = NULL;
  if (!bytestream) return E_INVALIDARG;
  Wrapper *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFByteStream_iface.lpVtbl = (IMFByteStreamVtbl *)&wrap_vtbl;
  me->IMFAttributes_iface.lpVtbl = (IMFAttributesVtbl *)&wrapattr_vtbl;
  me->IMFGetService_iface.lpVtbl = (IMFGetServiceVtbl *)&wrapservice_vtbl;
  me->IMFByteStreamBuffering_iface.lpVtbl = (IMFByteStreamBufferingVtbl *)&wrapbuffering_vtbl;
  me->IMFMediaEventGenerator_iface.lpVtbl = (IMFMediaEventGeneratorVtbl *)&wrapevents_vtbl;
  me->IMFSampleOutputStream_iface.lpVtbl = (IMFSampleOutputStreamVtbl *)&wrapsamples_vtbl;
  me->ref = 1;
  me->inner = bytestream;
  IMFByteStream_AddRef(bytestream);
  if (FAILED(IMFByteStream_QueryInterface(bytestream, &IID_IMFAttributes, (void **)&me->attributes))) me->attributes = NULL;
  if (FAILED(IMFByteStream_QueryInterface(bytestream, &IID_IMFGetService, (void **)&me->service))) me->service = NULL;
  if (FAILED(IMFByteStream_QueryInterface(bytestream, &IID_IMFByteStreamBuffering, (void **)&me->buffering))) me->buffering = NULL;
  if (FAILED(IMFByteStream_QueryInterface(bytestream, &IID_IMFMediaEventGenerator, (void **)&me->events))) me->events = NULL;
  if (FAILED(IMFByteStream_QueryInterface(bytestream, &IID_IMFSampleOutputStream, (void **)&me->samples))) me->samples = NULL;
  *wrapper = &me->IMFByteStream_iface;
  return S_OK;
}
