/* ole32: objects in other processes. A program that creates an object of a class served by another program (CLSCTX_LOCAL_SERVER: a "local server", which may be a
 * service) gets a proxy; calls on the proxy travel to the server's process, are made there on the real object, and what comes back travels home. Interfaces that are
 * passed as arguments are objects of the other side in turn (a callback is a call the other way).
 *
 * This is this system's own design, not DCOM's wire protocol - both ends are always this library:
 *
 *   endpoint     Every process that hands objects out listens on a named pipe, "\\.\pipe\tcos-com-<its process id in hexadecimal>". A thread accepts connections, and
 *                each connection has a thread of its own that reads a request, carries it out and writes the reply, one after another. A caller keeps its
 *                connections to a server open and uses a free one (or makes one more) for each call, so calls from several threads and calls inside calls
 *                do not wait for each other. All incoming calls arrive on these threads, whatever apartment made the object (as for a free-threaded object).
 *   objects      The standard marshaler (marshal.inc) writes the same OBJREF as ever; the OXID in it now ends in the process id. Unmarshaling in another process
 *                asks the owner to hand the marshaled reference over to it (kRemoteUnmarshal) and makes a proxy for the object's OID. The owner keeps what each
 *                client process holds (RemoteRef) and lets go when the client releases its proxy, or when its last connection closes (it ended).
 *   interfaces   A proxy answers QueryInterface by asking the owner. IClassFactory and IDispatch are built in. Any other interface needs a type library (the
 *                registry's Interface\{iid}\TypeLib, as an "oleautomation" interface has: Windows' universal marshaler does the same): its methods' parameters
 *                say what to send. The proxy's virtual table is the same for every interface - 64 small pieces of code that pass their slot number and the
 *                caller's arguments to remote_proxy_call. The owner's side makes the call with the arguments rebuilt (remote_stub_call, remote_invoke).
 *                IDispatch's own four methods, of IDispatch itself and of every dual interface, travel as kRemoteDispatch (remote_proxy_dispatch,
 *                remote_stub_dispatch): Invoke with its arguments, by-reference ones written back, its result, EXCEPINFO and argument error.
 *                Sent as they are: integers of every size, floating point, BSTR and text that ends in a zero, interface pointers, SAFEARRAY, DECIMAL, VARIANT
 *                (of those, by reference too), and pointers to those for results. Not: structures (VT_RECORD, user-defined types), C arrays.
 *                A result that cannot be read (an object that cannot be unmarshaled, say) fails the call: a caller never sees success with a result missing.
 *   activation   A server announces a class it registered for CLSCTX_LOCAL_SERVER in the registry (HKLM\SOFTWARE\TheoryCraftOS\COM\Running, the class and its
 *                process id; the registry is in memory and shared). CoGetClassObject looks there; if nobody serves the class it starts what the registry
 *                names - the service of the class's AppID (LocalService, with its ServiceParameters) or its LocalServer32 program - and waits for the
 *                announcement.
 *   security     Every proxy has IClientSecurity and IMultiQI of its own. Each interface keeps a blanket (RemoteBlanket) whose levels go with its calls; the
 *                owner runs each call with a call context (RemoteCall: IServerSecurity, impersonation of the caller's token, and ITcosCallInfo for rpcrt4.dll).
 *                There are no access checks: any process may call any object another one handed out. */

/* ---- oleaut32, used when it is there (BSTRs and type libraries are its) ---------------------------------------------------------------------------------- */

typedef struct Automation {
  BSTR (WINAPI *alloc_len)(const OLECHAR *, UINT);
  void (WINAPI *free_string)(BSTR);
  UINT (WINAPI *string_len)(BSTR);
  HRESULT (WINAPI *load_reg_type_lib)(REFGUID, WORD, WORD, LCID, ITypeLib **);
  HRESULT (WINAPI *variant_clear)(VARIANTARG *);
  SAFEARRAY *(WINAPI *array_create)(VARTYPE, UINT, SAFEARRAYBOUND *);
  HRESULT (WINAPI *array_destroy)(SAFEARRAY *);
  UINT (WINAPI *array_dims)(SAFEARRAY *);
  UINT (WINAPI *array_element_size)(SAFEARRAY *);
  HRESULT (WINAPI *array_lower)(SAFEARRAY *, UINT, LONG *);
  HRESULT (WINAPI *array_upper)(SAFEARRAY *, UINT, LONG *);
  HRESULT (WINAPI *array_vartype)(SAFEARRAY *, VARTYPE *);
  HRESULT (WINAPI *array_access)(SAFEARRAY *, void **);
  HRESULT (WINAPI *array_unaccess)(SAFEARRAY *);
} Automation;
static Automation g_automation;
static LONG g_automation_state;      /* 0: not looked at, 1: there, 2: not there */

static const Automation *automation(void) {
  if (g_automation_state == 0) {
    Automation a;
    HMODULE module = LoadLibraryW(W('o', 'l', 'e', 'a', 'u', 't', '3', '2', '.', 'd', 'l', 'l'));
    mem_zero(&a, sizeof(a));
    if (module) {
      a.alloc_len = (void *)GetProcAddress(module, "SysAllocStringLen");
      a.free_string = (void *)GetProcAddress(module, "SysFreeString");
      a.string_len = (void *)GetProcAddress(module, "SysStringLen");
      a.load_reg_type_lib = (void *)GetProcAddress(module, "LoadRegTypeLib");
      a.variant_clear = (void *)GetProcAddress(module, "VariantClear");
      a.array_create = (void *)GetProcAddress(module, "SafeArrayCreate");
      a.array_destroy = (void *)GetProcAddress(module, "SafeArrayDestroy");
      a.array_dims = (void *)GetProcAddress(module, "SafeArrayGetDim");
      a.array_element_size = (void *)GetProcAddress(module, "SafeArrayGetElemsize");
      a.array_lower = (void *)GetProcAddress(module, "SafeArrayGetLBound");
      a.array_upper = (void *)GetProcAddress(module, "SafeArrayGetUBound");
      a.array_vartype = (void *)GetProcAddress(module, "SafeArrayGetVartype");
      a.array_access = (void *)GetProcAddress(module, "SafeArrayAccessData");
      a.array_unaccess = (void *)GetProcAddress(module, "SafeArrayUnaccessData");
    }
    const BOOL whole = a.alloc_len && a.free_string && a.string_len && a.load_reg_type_lib && a.variant_clear && a.array_create && a.array_destroy && a.array_dims &&
                       a.array_element_size && a.array_lower && a.array_upper && a.array_vartype && a.array_access && a.array_unaccess;
    lock();
    if (g_automation_state == 0) {
      g_automation = a;
      g_automation_state = whole ? 1 : 2;
    }
    unlock();
  }
  return g_automation_state == 1 ? &g_automation : NULL;
}

/* ---- a buffer of bytes that is written to and read from ---------------------------------------------------------------------------------------------------- */

#define REMOTE_MAX_MESSAGE (16u << 20)

/* A value a by-reference VARIANT that arrived points at (VT_BYREF): it lives as long as the buffer it was read from. */
typedef struct RemoteHolder { struct RemoteHolder *next; VARIANT value; } RemoteHolder;

typedef struct RBuf {
  BYTE *data;
  DWORD size, capacity, at;
  BOOL bad;                  /* memory ran out while writing, a read went past the end, or a value could not be sent: everything after gives zeros */
  HRESULT error;             /* why, when it is known (0: memory or a short message) */
  RemoteHolder *holders;     /* what the by-reference VARIANTs read from it point at */
} RBuf;

static void rbuf_free(RBuf *b) {
  const Automation *oa = automation();
  for (RemoteHolder *h = b->holders, *following; h; h = following) {
    following = h->next;
    if (oa) oa->variant_clear(&h->value);
    mem_free(h);
  }
  mem_free(b->data);
  mem_zero(b, sizeof(*b));
}
/* The buffer is spoilt, and why (the first reason is kept). */
static void rbuf_fail(RBuf *b, HRESULT why) {
  if (!b->error) b->error = why;
  b->bad = TRUE;
}
/* What a spoilt buffer means for a call: the reason, else `otherwise`. */
static HRESULT rbuf_error(const RBuf *b, HRESULT otherwise) { return b->error ? b->error : otherwise; }
static void rbuf_put(RBuf *b, const void *bytes, DWORD n) {
  if (b->bad || n > REMOTE_MAX_MESSAGE || b->size > REMOTE_MAX_MESSAGE - n) { b->bad = TRUE; return; }
  if (b->size + n > b->capacity) {
    DWORD wanted = b->capacity ? b->capacity * 2 : 256;
    while (wanted < b->size + n) wanted *= 2;
    BYTE *grown = mem_realloc(b->data, wanted);
    if (!grown) { b->bad = TRUE; return; }
    b->data = grown;
    b->capacity = wanted;
  }
  mem_copy(b->data + b->size, bytes, n);
  b->size += n;
}
static void rbuf_put32(RBuf *b, DWORD v) { rbuf_put(b, &v, 4); }
static void rbuf_put64(RBuf *b, ULONGLONG v) { rbuf_put(b, &v, 8); }
static const BYTE *rbuf_take(RBuf *b, DWORD n) {
  if (b->bad || n > b->size - b->at) { b->bad = TRUE; return NULL; }
  const BYTE *p = b->data + b->at;
  b->at += n;
  return p;
}
static DWORD rbuf_get32(RBuf *b) { DWORD v = 0; const BYTE *p = rbuf_take(b, 4); if (p) mem_copy(&v, p, 4); return v; }
static ULONGLONG rbuf_get64(RBuf *b) { ULONGLONG v = 0; const BYTE *p = rbuf_take(b, 8); if (p) mem_copy(&v, p, 8); return v; }

/* An interface pointer as its OBJREF (a length first; 0: a null pointer), and back. */
static void rbuf_put_interface(RBuf *b, REFIID iid, IUnknown *unk) {
  IStream *stream = NULL;
  HGLOBAL memory = NULL;
  STATSTG stat;
  if (!unk) { rbuf_put32(b, 0); return; }
  HRESULT hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
  if (FAILED(hr)) { rbuf_fail(b, hr); return; }
  hr = CoMarshalInterface(stream, iid, unk, MSHCTX_LOCAL, NULL, MSHLFLAGS_NORMAL);
  if (SUCCEEDED(hr)) hr = IStream_Stat(stream, &stat, STATFLAG_NONAME);
  if (SUCCEEDED(hr)) hr = GetHGlobalFromStream(stream, &memory);
  if (SUCCEEDED(hr) && (stat.cbSize.QuadPart == 0 || stat.cbSize.QuadPart >= 4096)) hr = RPC_E_INVALID_DATAPACKET;
  if (SUCCEEDED(hr)) {
    const BYTE *bytes = GlobalLock(memory);
    rbuf_put32(b, (DWORD)stat.cbSize.QuadPart);
    if (bytes) rbuf_put(b, bytes, (DWORD)stat.cbSize.QuadPart);
    else rbuf_fail(b, E_OUTOFMEMORY);
    GlobalUnlock(memory);
  } else {
    rbuf_fail(b, hr);      /* (the object cannot be marshaled for that interface: E_NOINTERFACE and the like) */
  }
  IStream_Release(stream);
}
static HRESULT rbuf_get_interface(RBuf *b, REFIID iid, void **out) {
  IStream *stream = NULL;
  *out = NULL;
  const DWORD size = rbuf_get32(b);
  if (size == 0) return b->bad ? RPC_E_INVALID_DATAPACKET : S_OK;
  const BYTE *bytes = rbuf_take(b, size);
  if (!bytes) return RPC_E_INVALID_DATAPACKET;
  HRESULT hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
  if (FAILED(hr)) return hr;
  hr = stream_write_all(stream, bytes, size);
  if (SUCCEEDED(hr)) hr = stream_seek_to(stream, 0);
  if (SUCCEEDED(hr)) hr = CoUnmarshalInterface(stream, iid, out);
  IStream_Release(stream);
  return hr;
}

/* ---- messages ------------------------------------------------------------------------------------------------------------------------------------------------ */

#define REMOTE_MAGIC 0x4D4F4354u      /* "TCOM" */
enum {
  kRemoteUnmarshal = 1,        /* iid: the IPID of a marshaled reference, which becomes the calling process's; the reply's payload is the object's OID */
  kRemoteRelease = 2,          /* oid, method: how many references the calling process gives back */
  kRemoteQuery = 3,            /* oid, iid: does the object have that interface? */
  kRemoteCall = 4,             /* oid, iid, method (the slot of the virtual table); the payload is the arguments, the reply's the result and what the method gave back */
  kRemoteGetClass = 5,         /* iid: a class; the payload is the interface wanted; the reply's payload is the class object, marshaled */
  kRemoteCreateInstance = 6,   /* oid: a class object; the payload is the interface wanted; the reply's payload is the new object, marshaled */
  kRemoteDispatch = 7,         /* oid, iid (an interface that derives from IDispatch), method: 3-6, one of IDispatch's own (see remote_stub_dispatch) */
};

typedef struct RemoteRequest {
  DWORD magic, op, pid, size;      /* pid: who asks; size: of the payload that follows */
  ULONGLONG oid;
  GUID iid;
  DWORD method;
  DWORD security;                  /* the caller's blanket for this call: authentication level << 8 | impersonation level (remote_blanket_word) */
} RemoteRequest;
typedef struct RemoteReply {
  DWORD magic;
  HRESULT status;                  /* of carrying the request out (the result of a method is in the payload) */
  DWORD size, reserved;
} RemoteReply;

static void remote_pipe_name(DWORD pid, WCHAR *out) {
  const WCHAR *prefix = W('\\', '\\', '.', '\\', 'p', 'i', 'p', 'e', '\\', 't', 'c', 'o', 's', '-', 'c', 'o', 'm', '-');
  while (*prefix) *out++ = *prefix++;
  for (int shift = 28; shift >= 0; shift -= 4) *out++ = (WCHAR)"0123456789abcdef"[(pid >> shift) & 15];
  *out = 0;
}
static BOOL pipe_read_all(HANDLE pipe, void *buffer, DWORD n) {
  BYTE *at = buffer;
  while (n) {
    DWORD got = 0;
    if (!ReadFile(pipe, at, n, &got, NULL) || got == 0) return FALSE;
    at += got;
    n -= got;
  }
  return TRUE;
}
static BOOL pipe_write_all(HANDLE pipe, const void *buffer, DWORD n) {
  const BYTE *at = buffer;
  while (n) {
    DWORD done = 0;
    if (!WriteFile(pipe, at, n, &done, NULL) || done == 0) return FALSE;
    at += done;
    n -= done;
  }
  return TRUE;
}

/* ---- the calling side: connections ---------------------------------------------------------------------------------------------------------------------------- */

typedef struct RemoteConnection {
  struct RemoteConnection *next;
  DWORD pid;
  HANDLE pipe;
  BOOL busy;
} RemoteConnection;
static RemoteConnection *g_connections;

/* A connection to that process that no call is using: one that is open, else a new one. */
static RemoteConnection *remote_connect(DWORD pid) {
  WCHAR name[40];
  RemoteConnection *c;
  lock();
  for (c = g_connections; c; c = c->next) if (c->pid == pid && !c->busy) { c->busy = TRUE; break; }
  unlock();
  if (c) return c;
  remote_pipe_name(pid, name);
  HANDLE pipe = INVALID_HANDLE_VALUE;
  /* (the owner makes the next instance of its pipe when it has taken a connection: for a moment there may be none, or none free) */
  for (int attempt = 0; attempt < 250 && pipe == INVALID_HANDLE_VALUE; attempt++) {
    pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (pipe != INVALID_HANDLE_VALUE) break;
    const DWORD error = GetLastError();
    if (error != ERROR_PIPE_BUSY && !(error == ERROR_FILE_NOT_FOUND && attempt < 25)) break;
    Sleep(20);
  }
  if (pipe == INVALID_HANDLE_VALUE) return NULL;
  c = mem_alloc(sizeof(*c));
  if (!c) { CloseHandle(pipe); return NULL; }
  c->pid = pid;
  c->pipe = pipe;
  c->busy = TRUE;
  lock();
  c->next = g_connections;
  g_connections = c;
  unlock();
  return c;
}
static void remote_connection_done(RemoteConnection *c, BOOL broken) {
  lock();
  if (broken) {
    for (RemoteConnection **link = &g_connections, *x; (x = *link) != NULL; link = &x->next) if (x == c) { *link = x->next; break; }
  } else {
    c->busy = FALSE;
  }
  unlock();
  if (broken) { CloseHandle(c->pipe); mem_free(c); }
}

/* Sends a request to the process `pid` and waits for its reply, whose payload goes into `reply` (may be NULL). The status is the owner's, or says that it
 * cannot be reached. */
static HRESULT remote_transact_as(DWORD security, DWORD pid, DWORD op, ULONGLONG oid, REFGUID iid, DWORD method, const RBuf *payload, RBuf *reply) {
  RemoteRequest request;
  RemoteReply answer;
  if (payload && payload->bad) return rbuf_error(payload, E_OUTOFMEMORY);
  RemoteConnection *c = remote_connect(pid);
  if (!c) return HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
  mem_zero(&request, sizeof(request));
  request.magic = REMOTE_MAGIC;
  request.op = op;
  request.pid = GetCurrentProcessId();
  request.size = payload ? payload->size : 0;
  request.oid = oid;
  if (iid) request.iid = *iid;
  request.method = method;
  request.security = security;
  BOOL ok = pipe_write_all(c->pipe, &request, sizeof(request)) && (request.size == 0 || pipe_write_all(c->pipe, payload->data, request.size)) &&
            pipe_read_all(c->pipe, &answer, sizeof(answer)) && answer.magic == REMOTE_MAGIC && answer.size <= REMOTE_MAX_MESSAGE;
  if (ok && answer.size) {
    BYTE *bytes = mem_alloc(answer.size);
    ok = bytes && pipe_read_all(c->pipe, bytes, answer.size);
    if (ok && reply) { reply->data = bytes; reply->size = reply->capacity = answer.size; reply->at = 0; reply->bad = FALSE; }
    else mem_free(bytes);
  }
  remote_connection_done(c, !ok);
  return ok ? answer.status : RPC_E_DISCONNECTED;
}
/* The same, with the process's default blanket (CoInitializeSecurity). */
static HRESULT remote_transact(DWORD pid, DWORD op, ULONGLONG oid, REFGUID iid, DWORD method, const RBuf *payload, RBuf *reply) {
  return remote_transact_as(g_default_authn_level << 8 | g_default_impersonation, pid, op, oid, iid, method, payload, reply);
}

/* ---- the owning side: what other processes hold --------------------------------------------------------------------------------------------------------------- */

typedef struct RemoteRef {
  struct RemoteRef *next;
  ULONGLONG oid;
  IUnknown *identity;      /* one reference of the object, for as long as this process holds any */
  DWORD pid;
  LONG count;
} RemoteRef;
static RemoteRef *g_remote_refs;

typedef struct RemoteClient { struct RemoteClient *next; DWORD pid; LONG connections; } RemoteClient;
static RemoteClient *g_remote_clients;

/* The object another process named by its OID, with a reference (NULL: nobody holds that object). */
static IUnknown *remote_object(ULONGLONG oid) {
  IUnknown *found = NULL;
  lock();
  for (RemoteRef *r = g_remote_refs; r; r = r->next) if (r->oid == oid) { found = r->identity; IUnknown_AddRef(found); break; }
  unlock();
  return found;
}
/* `count` references less (0: all) for the process `pid` on the object `oid` (0: on every object: the process is gone). */
static void remote_drop(DWORD pid, ULONGLONG oid, LONG count) {
  for (;;) {
    IUnknown *released = NULL;
    lock();
    for (RemoteRef **link = &g_remote_refs, *r; (r = *link) != NULL; link = &r->next) {
      if (r->pid != pid || (oid && r->oid != oid)) continue;
      if (count > 0 && r->count > count) { r->count -= count; break; }
      *link = r->next;
      released = r->identity;
      mem_free(r);
      break;
    }
    unlock();
    if (!released) return;
    IUnknown_Release(released);
    if (oid) return;
  }
}
/* The marshaled reference `ipid` becomes the process `pid`'s. */
static HRESULT remote_claim(REFGUID ipid, DWORD pid, ULONGLONG *oid) {
  IUnknown *identity = NULL;
  HRESULT hr = std_claim(ipid, &identity, oid);      /* (marshal.inc: the entry is used up as an unmarshal in this process would use it; the reference is ours now) */
  if (FAILED(hr)) return hr;
  RemoteRef *fresh = mem_alloc(sizeof(*fresh)), *r;
  if (!fresh) { IUnknown_Release(identity); return E_OUTOFMEMORY; }
  lock();
  for (r = g_remote_refs; r; r = r->next) if (r->oid == *oid && r->pid == pid) break;
  if (r) {
    r->count++;
  } else {
    fresh->oid = *oid;
    fresh->identity = identity;
    fresh->pid = pid;
    fresh->count = 1;
    fresh->next = g_remote_refs;
    g_remote_refs = fresh;
  }
  unlock();
  if (r) { IUnknown_Release(identity); mem_free(fresh); }
  return S_OK;
}

/* ---- the owning side: the call a thread carries out ----------------------------------------------------------------------------------------------------------
 * While a call from another process runs, the thread's call context (CoGetCallContext) is one of these: IServerSecurity (CoImpersonateClient, CoRevertToSelf,
 * CoQueryClientBlanket) and ITcosCallInfo (tcos_com_call.h: rpcrt4.dll's I_RpcOpenClientProcess and RpcServerInqCallAttributes). The caller is the process at
 * the other end of the pipe as the kernel knows it, not what the request says. Impersonation takes a copy of that process's token at the level the caller allowed
 * (RPC_C_IMP_LEVEL_IDENTIFY gives an identification token: it says who, but opens nothing). When the call ends, an impersonation the method left is undone and
 * the context answers RPC_E_CALL_COMPLETE from then on (a method may keep it). */
typedef struct RemoteCall {
  IServerSecurity security;
  ITcosCallInfo info;
  LONG refs;
  BOOL active, impersonating;
  DWORD client_pid, method, level, impersonation, thread;
  GUID iid;
  HANDLE saved;                  /* the thread's own impersonation token before ImpersonateClient (NULL: it had none) */
  WCHAR *client_name;            /* "DOMAIN\user" of the caller, made when first asked (mem_alloc) */
  char *client_name_ansi;
} RemoteCall;
static const DWORD kRemoteCallLevels[5] = {SecurityIdentification, SecurityAnonymous, SecurityIdentification, SecurityImpersonation, SecurityDelegation};

static HRESULT remote_call_query(RemoteCall *call, REFIID iid, void **out) {
  if (!out) return E_POINTER;
  if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IServerSecurity)) *out = &call->security;
  else if (IsEqualGUID(iid, &IID_ITcosCallInfo)) *out = &call->info;
  else { *out = NULL; return E_NOINTERFACE; }
  InterlockedIncrement(&call->refs);
  return S_OK;
}
static ULONG remote_call_release(RemoteCall *call) {
  const LONG refs = InterlockedDecrement(&call->refs);
  if (refs) return (ULONG)refs;
  if (call->saved) CloseHandle(call->saved);
  mem_free(call->client_name);
  mem_free(call->client_name_ansi);
  mem_free(call);
  return 0;
}
/* The caller's user as "DOMAIN\user", from its process's token (NULL if it cannot be read). Kept by the call. */
static const WCHAR *remote_call_client_name(RemoteCall *call) {
  if (call->client_name) return call->client_name;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, call->client_pid), token = NULL;
  if (!process) return NULL;
  BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
  DWORD got = 0;
  const BOOL have_user = OpenProcessToken(process, TOKEN_QUERY, &token) && GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &got);
  if (token) CloseHandle(token);
  CloseHandle(process);
  if (!have_user) return NULL;
  WCHAR name[256], domain[256];
  DWORD name_length = 256, domain_length = 256;
  SID_NAME_USE use;
  if (!LookupAccountSidW(NULL, ((TOKEN_USER *)buffer)->User.Sid, name, &name_length, domain, &domain_length, &use)) return NULL;
  WCHAR *made = mem_alloc((domain_length + 1 + name_length + 1) * sizeof(WCHAR));
  if (!made) return NULL;
  mem_copy(made, domain, domain_length * sizeof(WCHAR));
  made[domain_length] = '\\';
  mem_copy(made + domain_length + 1, name, (name_length + 1) * sizeof(WCHAR));
  WCHAR *expected = NULL;
  if (InterlockedCompareExchangePointer((void **)&call->client_name, made, expected) != NULL) mem_free(made);      /* (another thread made it first) */
  return call->client_name;
}

static HRESULT WINAPI remote_server_qi(IServerSecurity *me, REFIID iid, void **out) { return remote_call_query(CONTAINING_RECORD(me, RemoteCall, security), iid, out); }
static ULONG WINAPI remote_server_addref(IServerSecurity *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteCall, security)->refs); }
static ULONG WINAPI remote_server_release(IServerSecurity *me) { return remote_call_release(CONTAINING_RECORD(me, RemoteCall, security)); }
static HRESULT WINAPI remote_server_query_blanket(IServerSecurity *me, DWORD *authn, DWORD *authz, OLECHAR **server, DWORD *level, DWORD *impersonation, void **privs,
                                                  DWORD *capabilities) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, security);
  if (!call->active) return RPC_E_CALL_COMPLETE;
  if (authn) *authn = call->level == RPC_C_AUTHN_LEVEL_NONE ? RPC_C_AUTHN_NONE : RPC_C_AUTHN_WINNT;
  if (authz) *authz = RPC_C_AUTHZ_NONE;
  if (server) *server = NULL;      /* (NTLM has no server principal name) */
  if (level) *level = call->level;
  if (impersonation) *impersonation = call->impersonation;
  if (privs) *privs = call->level == RPC_C_AUTHN_LEVEL_NONE ? NULL : (void *)remote_call_client_name(call);      /* (owned by the call, as on Windows) */
  if (capabilities) *capabilities = EOAC_NONE;
  return S_OK;
}
static HRESULT WINAPI remote_server_impersonate(IServerSecurity *me) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, security);
  if (!call->active) return RPC_E_CALL_COMPLETE;
  if (GetCurrentThreadId() != call->thread) return RPC_E_WRONG_THREAD;
  if (call->level == RPC_C_AUTHN_LEVEL_NONE) return HRESULT_FROM_WIN32(RPC_S_BINDING_HAS_NO_AUTH);      /* (an unauthenticated caller is nobody to be) */
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, call->client_pid), primary = NULL, token = NULL, saved = NULL;
  if (!process) return HRESULT_FROM_WIN32(GetLastError());
  BOOL ok = OpenProcessToken(process, TOKEN_DUPLICATE | TOKEN_QUERY, &primary) &&
            DuplicateTokenEx(primary, TOKEN_IMPERSONATE | TOKEN_QUERY, NULL, (SECURITY_IMPERSONATION_LEVEL)kRemoteCallLevels[call->impersonation <= 4 ? call->impersonation : 2],
                             TokenImpersonation, &token);
  DWORD error = ok ? 0 : GetLastError();
  if (primary) CloseHandle(primary);
  CloseHandle(process);
  if (ok && !call->impersonating) {      /* (the token the thread had before: put back by RevertToSelf) */
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_IMPERSONATE | TOKEN_QUERY, TRUE, &saved)) {
      saved = NULL;
      if (GetLastError() != ERROR_NO_TOKEN) { ok = FALSE; error = GetLastError(); }
    }
  }
  if (ok && !SetThreadToken(NULL, token)) { ok = FALSE; error = GetLastError(); }
  if (token) CloseHandle(token);
  if (!ok) { if (saved) CloseHandle(saved); return HRESULT_FROM_WIN32(error); }
  if (!call->impersonating) { call->saved = saved; call->impersonating = TRUE; }
  return S_OK;
}
static HRESULT remote_call_revert(RemoteCall *call) {
  if (!call->impersonating) return S_OK;
  if (!SetThreadToken(NULL, call->saved)) return HRESULT_FROM_WIN32(GetLastError());
  if (call->saved) CloseHandle(call->saved);
  call->saved = NULL;
  call->impersonating = FALSE;
  return S_OK;
}
static HRESULT WINAPI remote_server_revert(IServerSecurity *me) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, security);
  if (!call->active) return RPC_E_CALL_COMPLETE;
  if (GetCurrentThreadId() != call->thread) return RPC_E_WRONG_THREAD;
  return remote_call_revert(call);
}
static BOOL WINAPI remote_server_is_impersonating(IServerSecurity *me) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, security);
  return call->active && call->impersonating;
}
static const IServerSecurityVtbl g_remote_server_vtbl = {remote_server_qi, remote_server_addref, remote_server_release, remote_server_query_blanket,
                                                         remote_server_impersonate, remote_server_revert, remote_server_is_impersonating};

static HRESULT WINAPI remote_info_qi(ITcosCallInfo *me, REFIID iid, void **out) { return remote_call_query(CONTAINING_RECORD(me, RemoteCall, info), iid, out); }
static ULONG WINAPI remote_info_addref(ITcosCallInfo *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteCall, info)->refs); }
static ULONG WINAPI remote_info_release(ITcosCallInfo *me) { return remote_call_release(CONTAINING_RECORD(me, RemoteCall, info)); }
static HRESULT WINAPI remote_info_get(ITcosCallInfo *me, DWORD *client_pid, GUID *iid, DWORD *method, DWORD *level, DWORD *impersonation) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, info);
  if (!call->active) return RPC_E_CALL_COMPLETE;
  if (client_pid) *client_pid = call->client_pid;
  if (iid) *iid = call->iid;
  if (method) *method = call->method;
  if (level) *level = call->level;
  if (impersonation) *impersonation = call->impersonation;
  return S_OK;
}
static HRESULT WINAPI remote_info_client_name(ITcosCallInfo *me, BOOL ansi, const void **name) {
  RemoteCall *call = CONTAINING_RECORD(me, RemoteCall, info);
  if (!name) return E_POINTER;
  *name = NULL;
  if (!call->active) return RPC_E_CALL_COMPLETE;
  const WCHAR *wide = remote_call_client_name(call);
  if (!wide) return HRESULT_FROM_WIN32(ERROR_NONE_MAPPED);
  if (!ansi) { *name = wide; return S_OK; }
  if (!call->client_name_ansi) {
    const int n = WideCharToMultiByte(CP_ACP, 0, wide, -1, NULL, 0, NULL, NULL);
    char *made = n > 0 ? mem_alloc((size_t)n) : NULL;
    if (!made) return E_OUTOFMEMORY;
    WideCharToMultiByte(CP_ACP, 0, wide, -1, made, n, NULL, NULL);
    if (InterlockedCompareExchangePointer((void **)&call->client_name_ansi, made, NULL) != NULL) mem_free(made);
  }
  *name = call->client_name_ansi;
  return S_OK;
}
static const ITcosCallInfoVtbl g_remote_info_vtbl = {remote_info_qi, remote_info_addref, remote_info_release, remote_info_get, remote_info_client_name};

/* Makes the call context of a request and installs it on this thread (NULL: no memory; the request is still carried out, without one). */
static RemoteCall *remote_call_begin(const RemoteRequest *request, DWORD client_pid, REFIID iid, DWORD method, IUnknown **previous) {
  RemoteCall *call = mem_alloc(sizeof(*call));
  *previous = NULL;
  if (!call) return NULL;
  mem_zero(call, sizeof(*call));
  call->security.lpVtbl = (IServerSecurityVtbl *)&g_remote_server_vtbl;
  call->info.lpVtbl = (ITcosCallInfoVtbl *)&g_remote_info_vtbl;
  call->refs = 1;
  call->active = TRUE;
  call->client_pid = client_pid;
  call->iid = *iid;
  call->method = method;
  call->level = request->security >> 8 & 0xFF;
  call->impersonation = request->security & 0xFF;
  if (call->level > RPC_C_AUTHN_LEVEL_PKT_PRIVACY) call->level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
  if (call->impersonation > RPC_C_IMP_LEVEL_DELEGATE || call->impersonation == RPC_C_IMP_LEVEL_DEFAULT) call->impersonation = RPC_C_IMP_LEVEL_IDENTIFY;
  call->thread = GetCurrentThreadId();
  if (FAILED(CoSwitchCallContext((IUnknown *)&call->security, previous))) { mem_free(call); return NULL; }
  return call;
}
static void remote_call_end(RemoteCall *call, IUnknown *previous) {
  if (!call) return;
  IUnknown *ours = NULL;
  (void)CoSwitchCallContext(previous, &ours);
  (void)remote_call_revert(call);      /* (a method that did not revert leaves this thread as itself, as COM does) */
  call->active = FALSE;
  remote_call_release(call);
}

static HRESULT remote_stub_call(IUnknown *identity, REFIID iid, DWORD slot, RBuf *in, RBuf *out);      /* (below) */
static HRESULT remote_stub_dispatch(IUnknown *identity, REFIID iid, DWORD slot, RBuf *in, RBuf *out);
/* One request, carried out. */
static HRESULT remote_dispatch(const RemoteRequest *request, DWORD client_pid, RBuf *in, RBuf *out) {
  IUnknown *object = NULL, *made = NULL, *previous = NULL;
  RemoteCall *call = NULL;
  IClassFactory *factory = NULL;
  ULONGLONG oid = 0;
  GUID wanted;
  HRESULT hr;
  BOOL found = FALSE;
  switch (request->op) {
    case kRemoteUnmarshal:
      hr = remote_claim(&request->iid, request->pid, &oid);
      if (SUCCEEDED(hr)) rbuf_put64(out, oid);
      return hr;
    case kRemoteRelease:
      remote_drop(request->pid, request->oid, request->method ? (LONG)request->method : 1);
      return S_OK;
    case kRemoteQuery:
      object = remote_object(request->oid);
      if (!object) return RPC_E_DISCONNECTED;
      call = remote_call_begin(request, client_pid, &IID_IUnknown, 0, &previous);
      hr = IUnknown_QueryInterface(object, &request->iid, (void **)&made);
      if (SUCCEEDED(hr) && made) IUnknown_Release(made);
      remote_call_end(call, previous);
      IUnknown_Release(object);
      return hr;
    case kRemoteCall:
      object = remote_object(request->oid);
      if (!object) return RPC_E_DISCONNECTED;
      call = remote_call_begin(request, client_pid, &request->iid, request->method, &previous);
      hr = remote_stub_call(object, &request->iid, request->method, in, out);
      remote_call_end(call, previous);
      IUnknown_Release(object);
      return hr;
    case kRemoteDispatch:
      object = remote_object(request->oid);
      if (!object) return RPC_E_DISCONNECTED;
      call = remote_call_begin(request, client_pid, &request->iid, request->method, &previous);
      hr = remote_stub_dispatch(object, &request->iid, request->method, in, out);
      remote_call_end(call, previous);
      IUnknown_Release(object);
      return hr;
    case kRemoteGetClass: {
      const BYTE *bytes = rbuf_take(in, sizeof(GUID));
      if (!bytes) return RPC_E_INVALID_DATAPACKET;
      mem_copy(&wanted, bytes, sizeof(GUID));
      hr = get_registered_class(&request->iid, CLSCTX_LOCAL_SERVER, &wanted, (void **)&made, &found);
      if (!found) return REGDB_E_CLASSNOTREG;
      if (FAILED(hr)) return hr;
      rbuf_put_interface(out, &wanted, made);
      IUnknown_Release(made);
      return out->bad ? E_OUTOFMEMORY : S_OK;
    }
    case kRemoteCreateInstance: {
      const BYTE *bytes = rbuf_take(in, sizeof(GUID));
      if (!bytes) return RPC_E_INVALID_DATAPACKET;
      mem_copy(&wanted, bytes, sizeof(GUID));
      object = remote_object(request->oid);
      if (!object) return RPC_E_DISCONNECTED;
      hr = IUnknown_QueryInterface(object, &IID_IClassFactory, (void **)&factory);
      IUnknown_Release(object);
      if (FAILED(hr)) return hr;
      call = remote_call_begin(request, client_pid, &IID_IClassFactory, 3, &previous);
      hr = IClassFactory_CreateInstance(factory, NULL, &wanted, (void **)&made);
      remote_call_end(call, previous);
      IClassFactory_Release(factory);
      if (FAILED(hr)) return hr;
      rbuf_put_interface(out, &wanted, made);
      if (made) IUnknown_Release(made);
      return out->bad ? E_OUTOFMEMORY : S_OK;
    }
    default: return RPC_E_INVALID_DATAPACKET;
  }
}

/* A connection: requests are read and answered until the other side closes it. When the last connection of a process closes, the process has ended (it keeps
 * its connections open while it lives), and what it held is let go. */
static DWORD WINAPI remote_connection_thread(LPVOID parameter) {
  HANDLE pipe = parameter;
  RemoteClient *client = NULL;
  const BOOL initialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
  ULONG client_pid = 0;      /* (the process at the other end, as the kernel knows it: whom a call impersonates) */
  if (!GetNamedPipeClientProcessId(pipe, &client_pid)) client_pid = 0;
  for (;;) {
    RemoteRequest request;
    RemoteReply reply;
    RBuf in, out;
    mem_zero(&in, sizeof(in));
    mem_zero(&out, sizeof(out));
    if (!pipe_read_all(pipe, &request, sizeof(request)) || request.magic != REMOTE_MAGIC || request.size > REMOTE_MAX_MESSAGE) break;
    if (request.size) {
      in.data = mem_alloc(request.size);
      if (!in.data || !pipe_read_all(pipe, in.data, request.size)) { rbuf_free(&in); break; }
      in.size = in.capacity = request.size;
    }
    if (!client) {      /* (the first request says who is at the other end) */
      lock();
      for (client = g_remote_clients; client; client = client->next) if (client->pid == request.pid) break;
      if (!client && (client = mem_alloc(sizeof(*client))) != NULL) { client->pid = request.pid; client->next = g_remote_clients; g_remote_clients = client; }
      if (client) client->connections++;
      unlock();
    }
    HRESULT status = remote_dispatch(&request, client_pid, &in, &out);
    if (SUCCEEDED(status) && out.bad) status = rbuf_error(&out, E_OUTOFMEMORY);
    reply.magic = REMOTE_MAGIC;
    reply.status = status;
    reply.size = FAILED(status) && request.op != kRemoteCall ? 0 : out.size;
    reply.reserved = 0;
    const BOOL sent = pipe_write_all(pipe, &reply, sizeof(reply)) && (reply.size == 0 || pipe_write_all(pipe, out.data, reply.size));
    rbuf_free(&in);
    rbuf_free(&out);
    if (!sent) break;
  }
  CloseHandle(pipe);
  if (client) {
    lock();
    const BOOL gone = --client->connections == 0;
    const DWORD pid = client->pid;
    unlock();
    if (gone) remote_drop(pid, 0, 0);
  }
  if (initialized) CoUninitialize();
  return 0;
}

static LONG g_endpoint_state;      /* 0: none, 1: being started, 2: listening */

static DWORD WINAPI remote_listener_thread(LPVOID parameter) {
  WCHAR name[40];
  HANDLE first = parameter;
  remote_pipe_name(GetCurrentProcessId(), name);
  for (;;) {
    HANDLE pipe = first ? first : CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, NULL);
    first = NULL;
    if (pipe == INVALID_HANDLE_VALUE) { Sleep(100); continue; }
    if (!ConnectNamedPipe(pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) { CloseHandle(pipe); continue; }
    HANDLE thread = CreateThread(NULL, 0, remote_connection_thread, pipe, 0, NULL);
    if (thread) CloseHandle(thread);
    else CloseHandle(pipe);
  }
  return 0;
}

/* Makes sure this process can be called: its pipe is there before this returns. */
static BOOL remote_endpoint_start(void) {
  WCHAR name[40];
  if (g_endpoint_state == 2) return TRUE;
  if (InterlockedCompareExchange(&g_endpoint_state, 1, 0) != 0) {
    for (int i = 0; i < 500 && g_endpoint_state == 1; i++) Sleep(10);
    return g_endpoint_state == 2;
  }
  remote_pipe_name(GetCurrentProcessId(), name);
  HANDLE first = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, NULL);
  HANDLE thread = first != INVALID_HANDLE_VALUE ? CreateThread(NULL, 0, remote_listener_thread, first, 0, NULL) : NULL;
  if (!thread) {
    if (first != INVALID_HANDLE_VALUE) CloseHandle(first);
    InterlockedExchange(&g_endpoint_state, 0);
    return FALSE;
  }
  CloseHandle(thread);
  InterlockedExchange(&g_endpoint_state, 2);
  return TRUE;
}

/* ---- type information: what the methods of an interface take ------------------------------------------------------------------------------------------------ */

/* Int: 32 bits; Long: 64; Wide, Ansi: text that ends in a zero; Float, Double: floating point (in a 64-bit program the first arguments of that kind travel in XMM
 * registers); PtrInt: as wide as a pointer (64 bits on the wire, so a 32-bit and a 64-bit end agree); Array: a SAFEARRAY *; Decimal: a DECIMAL (16 bytes). */
enum { kKindNone, kKindInt, kKindLong, kKindString, kKindInterface, kKindVariant, kKindPointer, kKindWide, kKindAnsi, kKindFloat, kKindDouble, kKindPtrInt, kKindArray,
       kKindDecimal };

typedef struct RemoteParameter {
  BYTE kind;           /* how the argument itself travels */
  BYTE pointee;        /* for kKindPointer: what it points to */
  BOOL in, out;
  GUID iid;            /* of an interface (the argument's, or the pointee's) */
} RemoteParameter;

typedef struct RemoteMethod {
  BOOL known;
  UINT count;
  RemoteParameter *parameters;
} RemoteMethod;

typedef struct RemoteInterface {
  struct RemoteInterface *next;
  GUID iid;
  UINT slots;                  /* of the virtual table */
  RemoteMethod *methods;       /* by slot (the first three, and IDispatch's four, are not `known`) */
  BOOL dispatch;               /* it derives from IDispatch: slots 3-6 are IDispatch's own methods, which travel as kRemoteDispatch */
} RemoteInterface;
static RemoteInterface *g_remote_interfaces;

#define REMOTE_SLOTS 64u
#ifdef _WIN64
#define REMOTE_WORD 8u
#else
#define REMOTE_WORD 4u
#endif

/* What a type means for sending it. An alias is followed, an enumeration is a number, a pointer to an interface is the interface. */
static BYTE remote_type_kind(ITypeInfo *info, const TYPEDESC *type, GUID *iid, BYTE *pointee, UINT depth) {
  ITypeInfo *named = NULL;
  TYPEATTR *attributes = NULL;
  BYTE kind = kKindNone;
  if (depth > 8) return kKindNone;
  switch (type->vt) {
    case VT_I1: case VT_UI1: case VT_I2: case VT_UI2: case VT_I4: case VT_UI4: case VT_INT: case VT_UINT: case VT_BOOL: case VT_ERROR: case VT_HRESULT: return kKindInt;
    case VT_I8: case VT_UI8: case VT_CY: return kKindLong;
    case VT_R4: return kKindFloat;
    case VT_R8: case VT_DATE: return kKindDouble;
    case VT_INT_PTR: case VT_UINT_PTR: return kKindPtrInt;
    case VT_SAFEARRAY: return kKindArray;
    case VT_DECIMAL: return kKindDecimal;
    case VT_BSTR: return kKindString;
    case VT_LPWSTR: return kKindWide;      /* ([in, string] const WCHAR *: not an automation type, but type libraries have it and Chromium's interfaces use it) */
    case VT_LPSTR: return kKindAnsi;
    case VT_VARIANT: return kKindVariant;
    case VT_UNKNOWN: *iid = IID_IUnknown; return kKindInterface;
    case VT_DISPATCH: *iid = IID_IDispatch; return kKindInterface;
    case VT_USERDEFINED:
      if (FAILED(ITypeInfo_GetRefTypeInfo(info, type->hreftype, &named)) || !named) return kKindNone;
      if (SUCCEEDED(ITypeInfo_GetTypeAttr(named, &attributes)) && attributes) {
        if (attributes->typekind == TKIND_ENUM) kind = kKindInt;
        else if (attributes->typekind == TKIND_ALIAS) kind = remote_type_kind(named, &attributes->tdescAlias, iid, pointee, depth + 1);
        else if (attributes->typekind == TKIND_INTERFACE || attributes->typekind == TKIND_DISPATCH) { *iid = attributes->guid; kind = 0xFF; }      /* (an interface by value: only a pointer to it is something) */
        ITypeInfo_ReleaseTypeAttr(named, attributes);
      }
      ITypeInfo_Release(named);
      return kind;
    case VT_PTR: {
      BYTE inner_pointee = kKindNone;
      if (!type->lptdesc) return kKindNone;
      const BYTE inner = remote_type_kind(info, type->lptdesc, iid, &inner_pointee, depth + 1);
      if (inner == 0xFF) return kKindInterface;                                      /* IFoo * */
      if (inner == kKindNone || inner == kKindPointer) return kKindNone;             /* (a pointer to a pointer to a value, a structure, ...) */
      *pointee = inner;                                                              /* LONG *, BSTR *, IFoo **, VARIANT * */
      return kKindPointer;
    }
    default: return kKindNone;
  }
}

/* The methods of `info` and of the interfaces it derives from (up to IUnknown or IDispatch), by slot. */
static BOOL remote_collect_methods(ITypeInfo *info, RemoteInterface *made, UINT depth) {
  TYPEATTR *attributes = NULL;
  BOOL ok = TRUE;
  if (depth > 8 || FAILED(ITypeInfo_GetTypeAttr(info, &attributes)) || !attributes) return FALSE;
  const UINT functions = attributes->cFuncs, bases = attributes->cImplTypes, slots = attributes->cbSizeVft / REMOTE_WORD;
  ITypeInfo_ReleaseTypeAttr(info, attributes);
  if (depth == 0) {
    if (slots < 3 || slots > REMOTE_SLOTS) return FALSE;
    made->slots = slots;
    made->methods = mem_alloc(slots * sizeof(RemoteMethod));
    if (!made->methods) return FALSE;
  }
  if (bases >= 1) {
    HREFTYPE reference = 0;
    ITypeInfo *base = NULL;
    TYPEATTR *base_attributes = NULL;
    if (SUCCEEDED(ITypeInfo_GetRefTypeOfImplType(info, 0, &reference)) && SUCCEEDED(ITypeInfo_GetRefTypeInfo(info, reference, &base)) && base) {
      BOOL root = TRUE;
      if (SUCCEEDED(ITypeInfo_GetTypeAttr(base, &base_attributes)) && base_attributes) {
        root = IsEqualGUID(&base_attributes->guid, &IID_IUnknown) || IsEqualGUID(&base_attributes->guid, &IID_IDispatch);
        if (IsEqualGUID(&base_attributes->guid, &IID_IDispatch)) made->dispatch = TRUE;
        ITypeInfo_ReleaseTypeAttr(base, base_attributes);
      }
      if (!root) ok = remote_collect_methods(base, made, depth + 1);
      ITypeInfo_Release(base);
    }
  }
  for (UINT i = 0; ok && i < functions; i++) {
    FUNCDESC *function = NULL;
    if (FAILED(ITypeInfo_GetFuncDesc(info, i, &function)) || !function) { ok = FALSE; break; }
    const UINT slot = (UINT)function->oVft / REMOTE_WORD;
    if (function->funckind != FUNC_DISPATCH && slot >= 3 && slot < made->slots && function->cParams >= 0 && function->cParams <= 32) {
      RemoteMethod *method = &made->methods[slot];
      method->count = (UINT)function->cParams;
      method->parameters = mem_alloc((method->count ? method->count : 1) * sizeof(RemoteParameter));
      method->known = method->parameters != NULL && (function->elemdescFunc.tdesc.vt == VT_HRESULT || function->elemdescFunc.tdesc.vt == VT_VOID || function->elemdescFunc.tdesc.vt == VT_I4);
      for (UINT p = 0; method->known && p < method->count; p++) {
        const ELEMDESC *element = &function->lprgelemdescParam[p];
        RemoteParameter *parameter = &method->parameters[p];
        const USHORT flags = element->paramdesc.wParamFlags;
        parameter->kind = remote_type_kind(info, &element->tdesc, &parameter->iid, &parameter->pointee, 0);
        if (parameter->kind == kKindNone || parameter->kind == 0xFF) method->known = FALSE;      /* (a kind of argument that is not sent: the method cannot be called) */
        parameter->out = parameter->kind == kKindPointer && (flags & (PARAMFLAG_FOUT | PARAMFLAG_FRETVAL)) != 0;
        parameter->in = parameter->kind != kKindPointer || (flags & PARAMFLAG_FIN) != 0 || !parameter->out;
      }
    }
    ITypeInfo_ReleaseFuncDesc(info, function);
  }
  return ok;
}

/* The interface `iid` as its type library describes it, or NULL (no type library names it, or oleaut32 is missing). Kept for the life of the process. */
static const RemoteInterface *remote_interface(REFIID iid) {
  WCHAR path[80], text[64], version[32];
  RemoteInterface *found;
  ITypeLib *library = NULL;
  ITypeInfo *info = NULL;
  TYPEATTR *attributes = NULL;
  GUID libid;
  lock();
  for (found = g_remote_interfaces; found; found = found->next) if (IsEqualGUID(&found->iid, iid)) break;
  unlock();
  if (found) return found->methods ? found : NULL;
  const Automation *oa = automation();
  RemoteInterface *made = mem_alloc(sizeof(*made));
  if (!made) return NULL;
  made->iid = *iid;
  /* Interface\{iid}\TypeLib: the library (and its version, "1.0" if the registry does not say). */
  WCHAR *p = path;
  for (const WCHAR *prefix = W('I', 'n', 't', 'e', 'r', 'f', 'a', 'c', 'e', '\\'); *prefix;) *p++ = *prefix++;
  guid_to_text(iid, p);
  p += wlen(p);
  for (const WCHAR *suffix = W('\\', 'T', 'y', 'p', 'e', 'L', 'i', 'b'); *suffix;) *p++ = *suffix++;
  *p = 0;
  if (oa && reg_class_string(path, NULL, text, 64) == ERROR_SUCCESS && SUCCEEDED(CLSIDFromString(text, &libid))) {
    WORD major = 1, minor = 0;
    if (reg_class_string(path, W('V', 'e', 'r', 's', 'i', 'o', 'n'), version, 32) == ERROR_SUCCESS) {
      UINT numbers[2] = {0, 0}, which = 0;
      for (const WCHAR *v = version; *v && which < 2; v++) {
        if (*v == '.') which++;
        else if (*v >= '0' && *v <= '9') numbers[which] = numbers[which] * 16 + (UINT)(*v - '0');
        else if ((*v | 32) >= 'a' && (*v | 32) <= 'f') numbers[which] = numbers[which] * 16 + (UINT)((*v | 32) - 'a' + 10);
      }
      major = (WORD)numbers[0];
      minor = (WORD)numbers[1];
    }
    if (SUCCEEDED(oa->load_reg_type_lib(&libid, major, minor, 0, &library)) && library) {
      if (SUCCEEDED(ITypeLib_GetTypeInfoOfGuid(library, iid, &info)) && info) {
        /* (a dual interface is listed as a dispatch interface: its virtual table is the interface that one is "implemented" by) */
        if (SUCCEEDED(ITypeInfo_GetTypeAttr(info, &attributes)) && attributes) {
          const BOOL dispatch = attributes->typekind == TKIND_DISPATCH;
          ITypeInfo_ReleaseTypeAttr(info, attributes);
          if (dispatch) {
            HREFTYPE reference = 0;
            ITypeInfo *table = NULL;
            if (SUCCEEDED(ITypeInfo_GetRefTypeOfImplType(info, (UINT)-1, &reference)) && SUCCEEDED(ITypeInfo_GetRefTypeInfo(info, reference, &table)) && table) {
              ITypeInfo_Release(info);
              info = table;
            } else {
              ITypeInfo_Release(info);
              info = NULL;
            }
          }
        }
        if (info && !remote_collect_methods(info, made, 0)) { mem_free(made->methods); made->methods = NULL; made->slots = 0; }
        /* (the type information stays loaded: the descriptions were copied out of it) */
        if (info) ITypeInfo_Release(info);
      }
      ITypeLib_Release(library);
    }
  }
  lock();
  for (found = g_remote_interfaces; found; found = found->next) if (IsEqualGUID(&found->iid, iid)) break;
  if (!found) { made->next = g_remote_interfaces; g_remote_interfaces = made; found = made; made = NULL; }
  unlock();
  mem_free(made);      /* (another thread was first: its copy is the one) */
  return found->methods ? found : NULL;
}

/* ---- values on the wire ---------------------------------------------------------------------------------------------------------------------------------------- */

#define REMOTE_MAX_DEPTH 8u                 /* VARIANTs in arrays of VARIANTs in VARIANTs ...: no deeper than this */
#define REMOTE_ARRAY_NULL 0xFFFFFFFFu       /* a null SAFEARRAY pointer */
#define REMOTE_ARRAY_MAX_DIMS 64u

static void rbuf_put_string(RBuf *b, BSTR s) {
  const Automation *oa = automation();
  if (!s || !oa) { rbuf_put32(b, 0xFFFFFFFFu); return; }
  const UINT chars = oa->string_len(s);
  rbuf_put32(b, chars);
  rbuf_put(b, s, chars * sizeof(WCHAR));
}
/* NULL for a null BSTR, and when the buffer is spoilt (b->bad says which). */
static BSTR rbuf_get_string(RBuf *b) {
  const Automation *oa = automation();
  const DWORD chars = rbuf_get32(b);
  if (chars == 0xFFFFFFFFu || b->bad) return NULL;
  if (!oa) { rbuf_fail(b, E_NOTIMPL); return NULL; }
  if (chars > REMOTE_MAX_MESSAGE / sizeof(WCHAR)) { rbuf_fail(b, RPC_E_INVALID_DATAPACKET); return NULL; }
  const BYTE *text = rbuf_take(b, chars * sizeof(WCHAR));
  if (!text && chars != 0) return NULL;
  BSTR made = oa->alloc_len((const OLECHAR *)text, chars);
  if (!made) rbuf_fail(b, E_OUTOFMEMORY);
  return made;
}

/* The bytes of a value of an automation type that is a plain number (0: it is not one). */
static UINT remote_scalar_bytes(VARTYPE vt) {
  switch (vt) {
    case VT_I1: case VT_UI1: return 1;
    case VT_I2: case VT_UI2: case VT_BOOL: return 2;
    case VT_I4: case VT_UI4: case VT_INT: case VT_UINT: case VT_ERROR: case VT_R4: return 4;
    case VT_I8: case VT_UI8: case VT_R8: case VT_CY: case VT_DATE: return 8;
    default: return 0;
  }
}
/* How many bytes an element of an array of `vt` takes in memory (0: not a type an array is sent with). */
static UINT remote_element_bytes(VARTYPE vt) {
  const UINT scalar = remote_scalar_bytes(vt);
  if (scalar) return scalar;
  switch (vt) {
    case VT_BSTR: case VT_UNKNOWN: case VT_DISPATCH: return sizeof(void *);
    case VT_VARIANT: return sizeof(VARIANT);
    case VT_DECIMAL: return sizeof(DECIMAL);
    default: return 0;
  }
}
/* Where a VARIANT keeps its value (all but DECIMAL, which fills the whole VARIANT). */
static void *variant_value(VARIANT *v) { return &V_UI1(v); }

static void rbuf_put_variant_at(RBuf *b, const VARIANT *v, UINT depth);
static HRESULT rbuf_get_variant_at(RBuf *b, VARIANT *v, BOOL keep_byref, UINT depth);
static void rbuf_put_array(RBuf *b, VARTYPE vt, SAFEARRAY *array, UINT depth);
static HRESULT rbuf_get_array(RBuf *b, VARTYPE expected, SAFEARRAY **out, UINT depth);

/* One value of the type `vt` (not an array, not by reference) as it lies at `at`. */
static void rbuf_put_element(RBuf *b, VARTYPE vt, const void *at, UINT depth) {
  const UINT scalar = remote_scalar_bytes(vt);
  if (scalar) {
    ULONGLONG x = 0;
    mem_copy(&x, at, scalar);
    rbuf_put64(b, x);
    return;
  }
  switch (vt) {
    case VT_BSTR: rbuf_put_string(b, *(BSTR const *)at); break;
    case VT_UNKNOWN: rbuf_put_interface(b, &IID_IUnknown, *(IUnknown *const *)at); break;
    case VT_DISPATCH: rbuf_put_interface(b, &IID_IDispatch, *(IUnknown *const *)at); break;
    case VT_VARIANT: rbuf_put_variant_at(b, at, depth + 1); break;
    case VT_DECIMAL: rbuf_put(b, at, sizeof(DECIMAL)); break;
    default: rbuf_fail(b, DISP_E_BADVARTYPE); break;      /* (VT_RECORD and the like) */
  }
}
/* Into `at`, which is zeroed and as big as remote_element_bytes(vt) says. */
static HRESULT rbuf_get_element(RBuf *b, VARTYPE vt, void *at, UINT depth) {
  const UINT scalar = remote_scalar_bytes(vt);
  if (scalar) {
    const ULONGLONG x = rbuf_get64(b);
    mem_copy(at, &x, scalar);
    return b->bad ? rbuf_error(b, RPC_E_INVALID_DATAPACKET) : S_OK;
  }
  switch (vt) {
    case VT_BSTR:
      *(BSTR *)at = rbuf_get_string(b);
      return b->bad ? rbuf_error(b, RPC_E_INVALID_DATAPACKET) : S_OK;
    case VT_UNKNOWN: return rbuf_get_interface(b, &IID_IUnknown, at);
    case VT_DISPATCH: return rbuf_get_interface(b, &IID_IDispatch, at);
    case VT_VARIANT: return rbuf_get_variant_at(b, at, FALSE, depth + 1);
    case VT_DECIMAL: {
      const BYTE *bytes = rbuf_take(b, sizeof(DECIMAL));
      if (!bytes) return RPC_E_INVALID_DATAPACKET;
      mem_copy(at, bytes, sizeof(DECIMAL));
      ((DECIMAL *)at)->wReserved = 0;
      return S_OK;
    }
    default: return DISP_E_BADVARTYPE;
  }
}

/* A SAFEARRAY: its element type (`vt`; VT_EMPTY: the array's own), its bounds and its elements in the order they lie in memory. */
static void rbuf_put_array(RBuf *b, VARTYPE vt, SAFEARRAY *array, UINT depth) {
  const Automation *oa = automation();
  void *data = NULL;
  if (!array) { rbuf_put32(b, REMOTE_ARRAY_NULL); return; }
  if (!oa) { rbuf_fail(b, E_NOTIMPL); return; }
  if (depth > REMOTE_MAX_DEPTH) { rbuf_fail(b, DISP_E_BADVARTYPE); return; }
  if (vt == VT_EMPTY) {
    VARTYPE own = VT_EMPTY;
    const HRESULT hr = oa->array_vartype(array, &own);
    if (FAILED(hr)) { rbuf_fail(b, hr); return; }
    vt = own;
  }
  const UINT dims = oa->array_dims(array), element = oa->array_element_size(array);
  if (dims == 0 || dims > REMOTE_ARRAY_MAX_DIMS || element != remote_element_bytes(vt)) { rbuf_fail(b, DISP_E_BADVARTYPE); return; }
  rbuf_put32(b, vt);
  rbuf_put32(b, dims);
  ULONGLONG total = 1;
  for (UINT d = 1; d <= dims; d++) {
    LONG lower = 0, upper = -1;
    if (FAILED(oa->array_lower(array, d, &lower)) || FAILED(oa->array_upper(array, d, &upper))) { rbuf_fail(b, DISP_E_BADINDEX); return; }
    const ULONGLONG count = upper < lower ? 0 : (ULONGLONG)((LONGLONG)upper - (LONGLONG)lower + 1);
    rbuf_put32(b, (DWORD)lower);
    rbuf_put32(b, (DWORD)count);
    total = count == 0 ? 0 : total;
    if (count != 0 && total > REMOTE_MAX_MESSAGE / count) { rbuf_fail(b, E_OUTOFMEMORY); return; }
    total *= count;
  }
  if (total == 0) return;
  const HRESULT hr = oa->array_access(array, &data);
  if (FAILED(hr)) { rbuf_fail(b, hr); return; }
  for (ULONGLONG i = 0; i < total && !b->bad; i++) rbuf_put_element(b, vt, (const BYTE *)data + i * element, depth);
  oa->array_unaccess(array);
}
/* `expected`: the element type the receiver wants (VT_EMPTY: whatever came). */
static HRESULT rbuf_get_array(RBuf *b, VARTYPE expected, SAFEARRAY **out, UINT depth) {
  const Automation *oa = automation();
  SAFEARRAYBOUND bounds[REMOTE_ARRAY_MAX_DIMS];
  void *data = NULL;
  *out = NULL;
  const DWORD vt = rbuf_get32(b);
  if (b->bad) return RPC_E_INVALID_DATAPACKET;
  if (vt == REMOTE_ARRAY_NULL) return S_OK;
  if (!oa) return E_NOTIMPL;
  const DWORD dims = rbuf_get32(b);
  const UINT element = remote_element_bytes((VARTYPE)vt);
  if (b->bad || depth > REMOTE_MAX_DEPTH || dims == 0 || dims > REMOTE_ARRAY_MAX_DIMS || vt > 0xFFFF || element == 0 || (expected != VT_EMPTY && vt != expected))
    return RPC_E_INVALID_DATAPACKET;
  ULONGLONG total = 1;
  for (DWORD d = 0; d < dims; d++) {
    bounds[d].lLbound = (LONG)rbuf_get32(b);
    bounds[d].cElements = rbuf_get32(b);
    total = bounds[d].cElements == 0 ? 0 : total;
    /* (each element takes at least a byte of the message: more than are left cannot be right) */
    if (bounds[d].cElements != 0 && total > (ULONGLONG)(b->size - b->at) / bounds[d].cElements) return RPC_E_INVALID_DATAPACKET;
    total *= bounds[d].cElements;
  }
  if (b->bad) return RPC_E_INVALID_DATAPACKET;
  SAFEARRAY *array = oa->array_create((VARTYPE)vt, dims, bounds);
  if (!array) return E_OUTOFMEMORY;
  HRESULT hr = oa->array_element_size(array) == element ? S_OK : DISP_E_BADVARTYPE;
  if (SUCCEEDED(hr) && total != 0) {
    hr = oa->array_access(array, &data);
    for (ULONGLONG i = 0; SUCCEEDED(hr) && i < total; i++) hr = rbuf_get_element(b, (VARTYPE)vt, (BYTE *)data + i * element, depth);
    if (data) oa->array_unaccess(array);
  }
  if (FAILED(hr)) { oa->array_destroy(array); return hr; }      /* (what was read so far is let go with it) */
  *out = array;
  return S_OK;
}

/* A VARIANT: its type, then its value. A by-reference one (VT_BYREF) sends the value it points at. */
static void rbuf_put_variant_at(RBuf *b, const VARIANT *v, UINT depth) {
  const VARTYPE vt = v ? V_VT(v) : VT_EMPTY, type = vt & VT_TYPEMASK;
  const BOOL byref = (vt & VT_BYREF) != 0, array = (vt & VT_ARRAY) != 0;
  if (depth > REMOTE_MAX_DEPTH || (vt & ~(VT_BYREF | VT_ARRAY | VT_TYPEMASK)) != 0) { rbuf_fail(b, DISP_E_BADVARTYPE); return; }
  const void *value = byref ? V_BYREF(v) : (type == VT_DECIMAL && !array) ? (const void *)v : (const void *)&V_UI1(v);
  if (byref && !value) { rbuf_fail(b, E_POINTER); return; }
  rbuf_put32(b, vt);
  if (array) { rbuf_put_array(b, type, *(SAFEARRAY *const *)value, depth); return; }
  switch (type) {
    case VT_EMPTY: case VT_NULL: if (byref) rbuf_fail(b, DISP_E_BADVARTYPE); break;
    case VT_VARIANT: if (byref) rbuf_put_variant_at(b, value, depth + 1); else rbuf_fail(b, DISP_E_BADVARTYPE); break;
    default: rbuf_put_element(b, type, value, depth); break;
  }
}
static void rbuf_put_variant(RBuf *b, const VARIANT *v) { rbuf_put_variant_at(b, v, 0); }

/* Into `v` (which need not be initialized). A by-reference VARIANT arrives as one when `keep_byref` (it points at a holder of the buffer, let go with it: what
 * the owner of an object is given); otherwise as the value it pointed at (what a caller gets back). */
static HRESULT rbuf_get_variant_at(RBuf *b, VARIANT *v, BOOL keep_byref, UINT depth) {
  VARIANT plain;
  HRESULT hr = S_OK;
  mem_zero(v, sizeof(*v));
  mem_zero(&plain, sizeof(plain));
  const DWORD vt = rbuf_get32(b);
  const VARTYPE type = (VARTYPE)(vt & VT_TYPEMASK);
  const BOOL byref = (vt & VT_BYREF) != 0, array = (vt & VT_ARRAY) != 0;
  if (b->bad || depth > REMOTE_MAX_DEPTH || (vt & ~(DWORD)(VT_BYREF | VT_ARRAY | VT_TYPEMASK)) != 0) return RPC_E_INVALID_DATAPACKET;
  if (array) {
    hr = rbuf_get_array(b, type, &V_ARRAY(&plain), depth);
    V_VT(&plain) = (VARTYPE)(VT_ARRAY | type);
  } else if (type == VT_EMPTY || type == VT_NULL) {
    if (byref) return RPC_E_INVALID_DATAPACKET;
    V_VT(&plain) = type;
  } else if (type == VT_VARIANT) {
    if (!byref) return RPC_E_INVALID_DATAPACKET;
    hr = rbuf_get_variant_at(b, &plain, FALSE, depth + 1);      /* (the VARIANT it pointed at) */
  } else if (type == VT_DECIMAL) {
    hr = rbuf_get_element(b, VT_DECIMAL, &plain, depth);
    V_VT(&plain) = VT_DECIMAL;
  } else if (remote_element_bytes(type) != 0) {
    hr = rbuf_get_element(b, type, variant_value(&plain), depth);
    V_VT(&plain) = type;
  } else {
    return RPC_E_INVALID_DATAPACKET;
  }
  if (FAILED(hr)) return hr;      /* (a failed element leaves nothing to let go) */
  if (!byref || !keep_byref) { *v = plain; return S_OK; }
  RemoteHolder *holder = mem_alloc(sizeof(*holder));
  if (!holder) {
    const Automation *oa = automation();
    if (oa) oa->variant_clear(&plain);
    return E_OUTOFMEMORY;
  }
  holder->value = plain;
  holder->next = b->holders;
  b->holders = holder;
  V_VT(v) = (VARTYPE)vt;
  V_BYREF(v) = type == VT_VARIANT || (type == VT_DECIMAL && !array) ? (void *)&holder->value : variant_value(&holder->value);
  return S_OK;
}
static HRESULT rbuf_get_variant(RBuf *b, VARIANT *v, BOOL keep_byref) { return rbuf_get_variant_at(b, v, keep_byref, 0); }

/* What the by-reference VARIANT `v` of a caller points at becomes `fresh` (a value of the type it points at, which is taken over); what it pointed at before is
 * let go. FALSE: `fresh` is not of that type (it is let go). */
static BOOL remote_replace_byref(VARIANT *v, VARIANT *fresh) {
  const Automation *oa = automation();
  const VARTYPE vt = V_VT(v), type = vt & VT_TYPEMASK;
  void *target = V_BYREF(v);
  if (!oa || !(vt & VT_BYREF) || !target) { if (oa) oa->variant_clear(fresh); return FALSE; }
  if (type == VT_VARIANT && !(vt & VT_ARRAY)) {
    oa->variant_clear(target);
    *(VARIANT *)target = *fresh;
    return TRUE;
  }
  if (V_VT(fresh) != (VARTYPE)(vt & ~VT_BYREF)) { oa->variant_clear(fresh); return FALSE; }
  if (vt & VT_ARRAY) {
    if (*(SAFEARRAY **)target) oa->array_destroy(*(SAFEARRAY **)target);
    *(SAFEARRAY **)target = V_ARRAY(fresh);
    return TRUE;
  }
  switch (type) {
    case VT_BSTR: if (*(BSTR *)target) oa->free_string(*(BSTR *)target); break;
    case VT_UNKNOWN: case VT_DISPATCH: if (*(IUnknown **)target) IUnknown_Release(*(IUnknown **)target); break;
    case VT_DECIMAL: mem_copy(target, fresh, sizeof(DECIMAL)); ((DECIMAL *)target)->wReserved = 0; return TRUE;
    default: break;
  }
  mem_copy(target, variant_value(fresh), remote_element_bytes(type));
  return TRUE;
}

/* Text that ends in a zero (0xFFFFFFFF: a null pointer; else its length in bytes without the zero), and back as memory of the task allocator. */
static void rbuf_put_text(RBuf *b, const void *text, BOOL wide) {
  DWORD bytes = 0;
  if (!text) { rbuf_put32(b, 0xFFFFFFFFu); return; }
  if (wide) bytes = (DWORD)(wlen(text) * sizeof(WCHAR));
  else while (((const char *)text)[bytes]) bytes++;
  rbuf_put32(b, bytes);
  rbuf_put(b, text, bytes);
}
/* NULL for a null pointer, and when the buffer is spoilt (b->bad says which). */
static void *rbuf_get_text(RBuf *b) {
  const DWORD bytes = rbuf_get32(b);
  if (bytes == 0xFFFFFFFFu || b->bad) return NULL;
  const BYTE *text = rbuf_take(b, bytes);
  if (!text && bytes != 0) return NULL;
  BYTE *copy = mem_alloc(bytes + sizeof(WCHAR));      /* (zeroed: the end is there) */
  if (!copy) { rbuf_fail(b, E_OUTOFMEMORY); return NULL; }
  if (bytes) mem_copy(copy, text, bytes);
  return copy;
}

/* A value of `kind` at `storage` (as it lies in memory: 4 or 8 bytes, a BSTR, an interface pointer, a VARIANT, ...), written and read. */
static void remote_put_value(RBuf *b, BYTE kind, REFIID iid, const void *storage) {
  switch (kind) {
    case kKindInt: case kKindFloat: rbuf_put32(b, *(const DWORD *)storage); break;
    case kKindLong: case kKindDouble: rbuf_put64(b, *(const ULONGLONG *)storage); break;
    case kKindPtrInt: rbuf_put64(b, (ULONGLONG)(LONGLONG)*(const LONG_PTR *)storage); break;
    case kKindString: rbuf_put_string(b, *(BSTR const *)storage); break;
    case kKindWide: rbuf_put_text(b, *(void *const *)storage, TRUE); break;
    case kKindAnsi: rbuf_put_text(b, *(void *const *)storage, FALSE); break;
    case kKindInterface: rbuf_put_interface(b, iid, *(IUnknown *const *)storage); break;
    case kKindVariant: rbuf_put_variant(b, storage); break;
    case kKindArray: rbuf_put_array(b, VT_EMPTY, *(SAFEARRAY *const *)storage, 0); break;
    case kKindDecimal: rbuf_put(b, storage, sizeof(DECIMAL)); break;
    default: rbuf_fail(b, E_NOTIMPL); break;
  }
}
/* `keep_byref`: see rbuf_get_variant. On failure the storage holds nothing that needs letting go. */
static HRESULT remote_get_value(RBuf *b, BYTE kind, REFIID iid, void *storage, BOOL keep_byref) {
  HRESULT hr = S_OK;
  switch (kind) {
    case kKindInt: case kKindFloat: *(DWORD *)storage = rbuf_get32(b); break;
    case kKindLong: case kKindDouble: *(ULONGLONG *)storage = rbuf_get64(b); break;
    case kKindPtrInt: *(LONG_PTR *)storage = (LONG_PTR)(LONGLONG)rbuf_get64(b); break;
    case kKindString: *(BSTR *)storage = rbuf_get_string(b); break;
    case kKindWide: case kKindAnsi: *(void **)storage = rbuf_get_text(b); break;
    case kKindInterface: hr = rbuf_get_interface(b, iid, storage); if (FAILED(hr)) *(void **)storage = NULL; break;
    case kKindVariant: hr = rbuf_get_variant(b, storage, keep_byref); break;
    case kKindArray: hr = rbuf_get_array(b, VT_EMPTY, storage, 0); break;
    case kKindDecimal: hr = rbuf_get_element(b, VT_DECIMAL, storage, 0); break;
    default: return E_NOTIMPL;
  }
  if (SUCCEEDED(hr) && b->bad) hr = rbuf_error(b, RPC_E_INVALID_DATAPACKET);
  return hr;
}
/* Lets go of what a value read by remote_get_value (or made by a method for its caller) holds. */
static void remote_clear_value(BYTE kind, void *storage) {
  const Automation *oa = automation();
  switch (kind) {
    case kKindString: if (oa && *(BSTR *)storage) oa->free_string(*(BSTR *)storage); *(BSTR *)storage = NULL; break;
    case kKindWide: case kKindAnsi: mem_free(*(void **)storage); *(void **)storage = NULL; break;
    case kKindInterface: if (*(IUnknown **)storage) IUnknown_Release(*(IUnknown **)storage); *(IUnknown **)storage = NULL; break;
    case kKindVariant: if (oa) oa->variant_clear(storage); break;      /* (a by-reference one only forgets its pointer: what it points at is a holder's, or the caller's) */
    case kKindArray: if (oa && *(SAFEARRAY **)storage) oa->array_destroy(*(SAFEARRAY **)storage); *(SAFEARRAY **)storage = NULL; break;
    default: break;
  }
}
/* What a caller's [out] place of `kind` must hold when nothing came back for it: CoTaskMemFree-able text from the task allocator is NULL like the rest. */
static UINT remote_value_bytes(BYTE kind) {
  switch (kind) {
    case kKindInt: case kKindFloat: return 4;
    case kKindLong: case kKindDouble: return 8;
    case kKindVariant: return sizeof(VARIANT);
    case kKindDecimal: return sizeof(DECIMAL);
    default: return sizeof(void *);
  }
}
/* How many words of the stack an argument takes. A VARIANT or DECIMAL by value is passed as a pointer to a copy in a 64-bit program. */
static UINT remote_argument_words(const RemoteParameter *parameter) {
#ifdef _WIN64
  (void)parameter;
  return 1;
#else
  switch (parameter->kind) {
    case kKindLong: case kKindDouble: return 2;
    case kKindVariant: return sizeof(VARIANT) / 4;
    case kKindDecimal: return sizeof(DECIMAL) / 4;
    default: return 1;
  }
#endif
}
#ifdef _WIN64
/* Whether an argument of `kind` arrives in a 64-bit program in an XMM register when it is among the first four. */
static BOOL remote_kind_floating(BYTE kind) { return kind == kKindFloat || kind == kKindDouble; }
#endif

/* ---- the calling side: proxies ---------------------------------------------------------------------------------------------------------------------------------- */

typedef struct RemoteProxy RemoteProxy;
/* The security of the calls through one interface of a proxy (IClientSecurity, CoSetProxyBlanket): set per interface, as on Windows, starting from the process's
 * defaults. The levels go with each call (RemoteRequest.security), and the owner's IServerSecurity reports them and impersonates the caller at that level.
 * Changed and read under lock(). */
typedef struct RemoteBlanket {
  DWORD authn, authz, level, impersonation, capabilities;
  OLECHAR *server;                     /* the server's principal name as set (mem_alloc), or NULL */
  RPC_AUTH_IDENTITY_HANDLE identity;   /* as set: the caller keeps it alive, as Windows asks */
} RemoteBlanket;
typedef struct RemoteFace {      /* one interface of a proxy: what a caller holds */
  const void *const *vtable;     /* g_remote_vtable */
  struct RemoteFace *next;
  RemoteProxy *owner;
  const RemoteInterface *type;
  GUID iid;
  RemoteBlanket blanket;
} RemoteFace;
struct RemoteProxy {
  IUnknown identity;
  IClassFactory factory;
  IClientSecurity security;      /* built into every proxy, as on Windows: never asked of the object */
  IMultiQI multi;
  RemoteProxy *next;
  LONG refs;
  DWORD pid;                     /* the owner of the object */
  ULONGLONG oid;
  LONG held;                     /* references this process has with the owner */
  RemoteFace *faces;
  RemoteFace *copies;            /* CoCopyProxy's copies: interfaces with a blanket of their own, freed with the proxy */
  RemoteBlanket blanket;         /* of IUnknown and IClassFactory */
};
static void remote_blanket_default(RemoteBlanket *b) {
  mem_zero(b, sizeof(*b));
  b->authn = RPC_C_AUTHN_WINNT;
  b->authz = RPC_C_AUTHZ_NONE;
  b->level = g_default_authn_level;
  b->impersonation = g_default_impersonation;
  b->capabilities = EOAC_NONE;
}
/* What a call through an interface with blanket `b` sends (RemoteRequest.security). */
static DWORD remote_blanket_word(const RemoteBlanket *b) {
  lock();
  const DWORD word = b->level << 8 | b->impersonation;
  unlock();
  return word;
}
static RemoteProxy *g_remote_proxies;
static const void *g_remote_vtable[REMOTE_SLOTS];
/* IDispatch itself: its four methods travel as kRemoteDispatch. */
static RemoteMethod g_dispatch_methods[7];
static RemoteInterface g_dispatch_interface = {NULL, {0x00020400, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}}, 7, g_dispatch_methods, TRUE};

static HRESULT remote_proxy_query(RemoteProxy *proxy, REFIID iid, void **out) {
  RemoteFace *face;
  *out = NULL;
  if (IsEqualGUID(iid, &IID_IUnknown)) { *out = &proxy->identity; InterlockedIncrement(&proxy->refs); return S_OK; }
  if (IsEqualGUID(iid, &IID_IMarshal)) return E_NOINTERFACE;      /* (marshaled again, a proxy is an object of this process that passes its calls on) */
  if (IsEqualGUID(iid, &IID_IClientSecurity)) { *out = &proxy->security; InterlockedIncrement(&proxy->refs); return S_OK; }
  if (IsEqualGUID(iid, &IID_IMultiQI)) { *out = &proxy->multi; InterlockedIncrement(&proxy->refs); return S_OK; }
  lock();
  for (face = proxy->faces; face; face = face->next) if (IsEqualGUID(&face->iid, iid)) break;
  unlock();
  if (face) { *out = face; InterlockedIncrement(&proxy->refs); return S_OK; }
  HRESULT hr = remote_transact_as(remote_blanket_word(&proxy->blanket), proxy->pid, kRemoteQuery, proxy->oid, iid, 0, NULL, NULL);
  if (FAILED(hr)) return hr == RPC_E_DISCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) ? hr : E_NOINTERFACE;
  if (IsEqualGUID(iid, &IID_IClassFactory)) { *out = &proxy->factory; InterlockedIncrement(&proxy->refs); return S_OK; }
  /* (IDispatch is built in, as Windows' own proxy for it is: no type library describes it) */
  const RemoteInterface *type = IsEqualGUID(iid, &IID_IDispatch) ? &g_dispatch_interface : remote_interface(iid);
  if (!type) return E_NOINTERFACE;      /* (the object has it, but nothing says how its calls are sent) */
  RemoteFace *made = mem_alloc(sizeof(*made));
  if (!made) return E_OUTOFMEMORY;
  made->vtable = g_remote_vtable;
  made->owner = proxy;
  made->type = type;
  made->iid = *iid;
  remote_blanket_default(&made->blanket);
  lock();
  for (face = proxy->faces; face; face = face->next) if (IsEqualGUID(&face->iid, iid)) break;
  if (!face) { made->next = proxy->faces; proxy->faces = made; face = made; made = NULL; }
  unlock();
  mem_free(made);
  *out = face;
  InterlockedIncrement(&proxy->refs);
  return S_OK;
}
static ULONG remote_proxy_release(RemoteProxy *proxy) {
  lock();
  const LONG refs = InterlockedDecrement(&proxy->refs);
  if (refs == 0) {
    for (RemoteProxy **link = &g_remote_proxies, *x; (x = *link) != NULL; link = &x->next) if (x == proxy) { *link = x->next; break; }
  }
  unlock();
  if (refs != 0) return (ULONG)refs;
  (void)remote_transact(proxy->pid, kRemoteRelease, proxy->oid, NULL, (DWORD)proxy->held, NULL, NULL);
  for (RemoteFace *face = proxy->faces, *following; face; face = following) { following = face->next; mem_free(face->blanket.server); mem_free(face); }
  for (RemoteFace *face = proxy->copies, *following; face; face = following) { following = face->next; mem_free(face->blanket.server); mem_free(face); }
  mem_free(proxy->blanket.server);
  mem_free(proxy);
  return 0;
}

static HRESULT WINAPI remote_identity_qi(IUnknown *me, REFIID iid, void **out) { return out ? remote_proxy_query(CONTAINING_RECORD(me, RemoteProxy, identity), iid, out) : E_POINTER; }
static ULONG WINAPI remote_identity_addref(IUnknown *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteProxy, identity)->refs); }
static ULONG WINAPI remote_identity_release(IUnknown *me) { return remote_proxy_release(CONTAINING_RECORD(me, RemoteProxy, identity)); }
static const IUnknownVtbl g_remote_identity_vtbl = {remote_identity_qi, remote_identity_addref, remote_identity_release};

/* IClassFactory of an object in another process. */
static HRESULT WINAPI remote_factory_qi(IClassFactory *me, REFIID iid, void **out) { return out ? remote_proxy_query(CONTAINING_RECORD(me, RemoteProxy, factory), iid, out) : E_POINTER; }
static ULONG WINAPI remote_factory_addref(IClassFactory *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteProxy, factory)->refs); }
static ULONG WINAPI remote_factory_release(IClassFactory *me) { return remote_proxy_release(CONTAINING_RECORD(me, RemoteProxy, factory)); }
static HRESULT WINAPI remote_factory_create(IClassFactory *me, IUnknown *outer, REFIID iid, void **out) {
  RemoteProxy *proxy = CONTAINING_RECORD(me, RemoteProxy, factory);
  RBuf request, reply;
  if (!out) return E_POINTER;
  *out = NULL;
  if (outer) return CLASS_E_NOAGGREGATION;
  mem_zero(&request, sizeof(request));
  mem_zero(&reply, sizeof(reply));
  rbuf_put(&request, iid, sizeof(GUID));
  HRESULT hr = remote_transact_as(remote_blanket_word(&proxy->blanket), proxy->pid, kRemoteCreateInstance, proxy->oid, NULL, 0, &request, &reply);
  if (SUCCEEDED(hr)) hr = rbuf_get_interface(&reply, iid, out);
  if (SUCCEEDED(hr) && !*out) hr = E_NOINTERFACE;
  rbuf_free(&request);
  rbuf_free(&reply);
  return hr;
}
static HRESULT WINAPI remote_factory_lock(IClassFactory *me, BOOL lock_it) { (void)me; (void)lock_it; return S_OK; }
static const IClassFactoryVtbl g_remote_factory_vtbl = {remote_factory_qi, remote_factory_addref, remote_factory_release, remote_factory_create, remote_factory_lock};

/* IClientSecurity of a proxy (CoQueryProxyBlanket, CoSetProxyBlanket, CoCopyProxy go through it): the blanket of the interface `which` of this proxy. */
static RemoteBlanket *remote_blanket_of(RemoteProxy *proxy, IUnknown *which) {
  if (which == &proxy->identity || which == (IUnknown *)&proxy->factory || which == (IUnknown *)&proxy->security || which == (IUnknown *)&proxy->multi) return &proxy->blanket;
  RemoteBlanket *found = NULL;
  lock();
  for (RemoteFace *face = proxy->faces; face && !found; face = face->next) if ((IUnknown *)face == which) found = &face->blanket;
  for (RemoteFace *face = proxy->copies; face && !found; face = face->next) if ((IUnknown *)face == which) found = &face->blanket;
  unlock();
  return found;
}
static OLECHAR *remote_wide_copy(const OLECHAR *text, BOOL task_memory) {
  size_t n = 0;
  while (text[n]) n++;
  OLECHAR *copy = task_memory ? CoTaskMemAlloc((n + 1) * sizeof(OLECHAR)) : mem_alloc((n + 1) * sizeof(OLECHAR));
  if (copy) mem_copy(copy, text, (n + 1) * sizeof(OLECHAR));
  return copy;
}
static HRESULT WINAPI remote_security_qi(IClientSecurity *me, REFIID iid, void **out) { return out ? remote_proxy_query(CONTAINING_RECORD(me, RemoteProxy, security), iid, out) : E_POINTER; }
static ULONG WINAPI remote_security_addref(IClientSecurity *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteProxy, security)->refs); }
static ULONG WINAPI remote_security_release(IClientSecurity *me) { return remote_proxy_release(CONTAINING_RECORD(me, RemoteProxy, security)); }
static HRESULT WINAPI remote_security_query(IClientSecurity *me, IUnknown *which, DWORD *authn, DWORD *authz, OLECHAR **server, DWORD *level, DWORD *impersonation,
                                            void **identity, DWORD *capabilities) {
  RemoteBlanket *b = which ? remote_blanket_of(CONTAINING_RECORD(me, RemoteProxy, security), which) : NULL;
  if (!b) return E_INVALIDARG;
  OLECHAR *name = NULL;
  lock();
  if (server && b->server && !(name = remote_wide_copy(b->server, TRUE))) { unlock(); return E_OUTOFMEMORY; }
  if (authn) *authn = b->authn;
  if (authz) *authz = b->authz;
  if (server) *server = name;      /* (task memory: the caller frees it) */
  if (level) *level = b->level;
  if (impersonation) *impersonation = b->impersonation;
  if (identity) *identity = b->identity;
  if (capabilities) *capabilities = b->capabilities;
  unlock();
  return S_OK;
}
static HRESULT WINAPI remote_security_set(IClientSecurity *me, IUnknown *which, DWORD authn, DWORD authz, OLECHAR *server, DWORD level, DWORD impersonation,
                                          void *identity, DWORD capabilities) {
  RemoteBlanket *b = which ? remote_blanket_of(CONTAINING_RECORD(me, RemoteProxy, security), which) : NULL;
  if (!b) return E_INVALIDARG;
  /* (every authentication service is the same on one machine: the caller's token is what the owner sees. The ones Windows knows for COM are taken.) */
  if (authn != RPC_C_AUTHN_DEFAULT && authn != RPC_C_AUTHN_NONE && authn != RPC_C_AUTHN_WINNT && authn != RPC_C_AUTHN_GSS_NEGOTIATE && authn != RPC_C_AUTHN_GSS_KERBEROS)
    return HRESULT_FROM_WIN32(RPC_S_UNKNOWN_AUTHN_SERVICE);
  if (level > RPC_C_AUTHN_LEVEL_PKT_PRIVACY || impersonation > RPC_C_IMP_LEVEL_DELEGATE) return E_INVALIDARG;
  if ((capabilities & (EOAC_STATIC_CLOAKING | EOAC_DYNAMIC_CLOAKING)) == (EOAC_STATIC_CLOAKING | EOAC_DYNAMIC_CLOAKING)) return E_INVALIDARG;
  OLECHAR *name = NULL;
  const BOOL keep_name = server == COLE_DEFAULT_PRINCIPAL;
  if (!keep_name && server && !(name = remote_wide_copy(server, FALSE))) return E_OUTOFMEMORY;
  lock();
  if (authn != RPC_C_AUTHN_DEFAULT) b->authn = authn;
  b->authz = authz == RPC_C_AUTHZ_DEFAULT ? RPC_C_AUTHZ_NONE : authz;
  if (!keep_name) { OLECHAR *old = b->server; b->server = name; name = old; }
  b->level = level == RPC_C_AUTHN_LEVEL_DEFAULT ? g_default_authn_level : level;
  if (b->authn == RPC_C_AUTHN_NONE) b->level = RPC_C_AUTHN_LEVEL_NONE;      /* (no authentication: nothing to check either) */
  b->impersonation = impersonation == RPC_C_IMP_LEVEL_DEFAULT ? g_default_impersonation : impersonation;
  if (identity != COLE_DEFAULT_AUTHINFO) b->identity = identity;
  if (capabilities != EOAC_DEFAULT) b->capabilities = capabilities;
  unlock();
  mem_free(name);      /* (the name it had) */
  return S_OK;
}
static HRESULT WINAPI remote_security_copy(IClientSecurity *me, IUnknown *which, IUnknown **copy) {
  RemoteProxy *proxy = CONTAINING_RECORD(me, RemoteProxy, security);
  if (!copy) return E_POINTER;
  *copy = NULL;
  RemoteFace *face = NULL;
  lock();
  for (RemoteFace *f = proxy->faces; f && !face; f = f->next) if ((IUnknown *)f == which) face = f;
  for (RemoteFace *f = proxy->copies; f && !face; f = f->next) if ((IUnknown *)f == which) face = f;
  unlock();
  if (!face) return E_INVALIDARG;      /* (IUnknown is the object's identity: it is not copied, as on Windows) */
  RemoteFace *made = mem_alloc(sizeof(*made));
  if (!made) return E_OUTOFMEMORY;
  lock();
  *made = *face;
  made->blanket.server = NULL;
  OLECHAR *name = face->blanket.server ? remote_wide_copy(face->blanket.server, FALSE) : NULL;
  const BOOL ok = !face->blanket.server || name;
  if (ok) {
    made->blanket.server = name;
    made->next = proxy->copies;
    proxy->copies = made;
    InterlockedIncrement(&proxy->refs);
  }
  unlock();
  if (!ok) { mem_free(made); return E_OUTOFMEMORY; }
  *copy = (IUnknown *)made;
  return S_OK;
}
static const IClientSecurityVtbl g_remote_security_vtbl = {remote_security_qi, remote_security_addref, remote_security_release, remote_security_query, remote_security_set,
                                                           remote_security_copy};

/* IMultiQI of a proxy: each interface asked as QueryInterface would; S_OK all, CO_S_NOTALLINTERFACES some, E_NOINTERFACE none. */
static HRESULT WINAPI remote_multi_qi(IMultiQI *me, REFIID iid, void **out) { return out ? remote_proxy_query(CONTAINING_RECORD(me, RemoteProxy, multi), iid, out) : E_POINTER; }
static ULONG WINAPI remote_multi_addref(IMultiQI *me) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(me, RemoteProxy, multi)->refs); }
static ULONG WINAPI remote_multi_release(IMultiQI *me) { return remote_proxy_release(CONTAINING_RECORD(me, RemoteProxy, multi)); }
static HRESULT WINAPI remote_multi_query(IMultiQI *me, ULONG count, MULTI_QI *results) {
  RemoteProxy *proxy = CONTAINING_RECORD(me, RemoteProxy, multi);
  if (!results || !count) return E_INVALIDARG;
  ULONG got = 0;
  for (ULONG i = 0; i < count; i++) {
    results[i].pItf = NULL;
    results[i].hr = results[i].pIID ? remote_proxy_query(proxy, results[i].pIID, (void **)&results[i].pItf) : E_POINTER;
    got += SUCCEEDED(results[i].hr);
  }
  return got == count ? S_OK : got ? CO_S_NOTALLINTERFACES : E_NOINTERFACE;
}
static const IMultiQIVtbl g_remote_multi_vtbl = {remote_multi_qi, remote_multi_addref, remote_multi_release, remote_multi_query};

/* An OBJREF of another process, unmarshaled (called by the standard marshaler): the reference becomes this process's, and a proxy for the object answers `iid`.
 * Without `out` the reference is only given back (CoReleaseMarshalData). */
static HRESULT remote_unmarshal(DWORD pid, REFGUID ipid, REFIID iid, void **out) {
  RBuf reply;
  RemoteProxy *proxy, *made;
  mem_zero(&reply, sizeof(reply));
  HRESULT hr = remote_transact(pid, kRemoteUnmarshal, 0, ipid, 0, NULL, &reply);
  const ULONGLONG oid = rbuf_get64(&reply);
  if (SUCCEEDED(hr) && reply.bad) hr = RPC_E_INVALID_DATAPACKET;
  rbuf_free(&reply);
  if (FAILED(hr)) return hr;
  if (!out) { (void)remote_transact(pid, kRemoteRelease, oid, NULL, 1, NULL, NULL); return S_OK; }
  made = mem_alloc(sizeof(*made));
  if (!made) { (void)remote_transact(pid, kRemoteRelease, oid, NULL, 1, NULL, NULL); return E_OUTOFMEMORY; }
  mem_zero(made, sizeof(*made));
  made->identity.lpVtbl = (IUnknownVtbl *)&g_remote_identity_vtbl;
  made->factory.lpVtbl = (IClassFactoryVtbl *)&g_remote_factory_vtbl;
  made->security.lpVtbl = (IClientSecurityVtbl *)&g_remote_security_vtbl;
  made->multi.lpVtbl = (IMultiQIVtbl *)&g_remote_multi_vtbl;
  remote_blanket_default(&made->blanket);
  made->refs = 1;
  made->pid = pid;
  made->oid = oid;
  made->held = 1;
  lock();
  for (proxy = g_remote_proxies; proxy; proxy = proxy->next) if (proxy->pid == pid && proxy->oid == oid) break;
  if (proxy) { InterlockedIncrement(&proxy->refs); proxy->held++; }      /* (one proxy per object: the new reference with the owner is kept by it too) */
  else { made->next = g_remote_proxies; g_remote_proxies = made; proxy = made; made = NULL; }
  unlock();
  mem_free(made);
  hr = remote_proxy_query(proxy, iid, out);
  remote_proxy_release(proxy);
  return hr;
}

#define REMOTE_NULL_REF HRESULT_FROM_WIN32(RPC_X_NULL_REF_POINTER)      /* (what Windows' proxies answer for a required pointer that is null) */
#define REMOTE_MAX_NAMES 0x10000u                                     /* names of one GetIDsOfNames, arguments of one Invoke */

/* IDispatch's own methods (slots 3-6) of a proxy's interface, carried out by the owner (remote_stub_dispatch, which writes what is read here). */
static HRESULT remote_proxy_dispatch(RemoteFace *face, DWORD slot, ULONG_PTR *a) {
  RemoteProxy *proxy = face->owner;
  const Automation *oa = automation();
  RBuf request, reply;
  HRESULT hr = S_OK, result = S_OK;
  mem_zero(&request, sizeof(request));
  mem_zero(&reply, sizeof(reply));
  switch (slot) {
    case 3: {      /* GetTypeInfoCount(UINT *count) */
      UINT *count = (UINT *)a[1];
      if (!count) return REMOTE_NULL_REF;
      *count = 0;
      hr = remote_transact_as(remote_blanket_word(&face->blanket), proxy->pid, kRemoteDispatch, proxy->oid, &face->iid, slot, &request, &reply);
      if (FAILED(hr)) break;
      result = (HRESULT)rbuf_get32(&reply);
      const UINT n = rbuf_get32(&reply);
      if (reply.bad) { hr = RPC_E_INVALID_DATAPACKET; break; }
      if (SUCCEEDED(result)) *count = n;
      hr = result;
      break;
    }
    case 4: {      /* GetTypeInfo(UINT index, LCID lcid, ITypeInfo **info): the owner names the type library and the place in it, which is loaded here */
      ITypeInfo **info = (ITypeInfo **)a[3];
      if (!info) return REMOTE_NULL_REF;
      *info = NULL;
      rbuf_put32(&request, (UINT)a[1]);
      rbuf_put32(&request, (LCID)a[2]);
      hr = remote_transact_as(remote_blanket_word(&face->blanket), proxy->pid, kRemoteDispatch, proxy->oid, &face->iid, slot, &request, &reply);
      if (FAILED(hr)) break;
      result = (HRESULT)rbuf_get32(&reply);
      if (FAILED(result)) { hr = reply.bad ? RPC_E_INVALID_DATAPACKET : result; break; }
      GUID library_id;
      const BYTE *bytes = rbuf_take(&reply, sizeof(GUID));
      if (bytes) mem_copy(&library_id, bytes, sizeof(GUID));
      const DWORD major = rbuf_get32(&reply), minor = rbuf_get32(&reply), library_lcid = rbuf_get32(&reply), index = rbuf_get32(&reply);
      if (reply.bad) { hr = RPC_E_INVALID_DATAPACKET; break; }
      if (!oa) { hr = E_NOTIMPL; break; }
      ITypeLib *library = NULL;
      hr = oa->load_reg_type_lib(&library_id, (WORD)major, (WORD)minor, library_lcid, &library);
      if (SUCCEEDED(hr) && library) {
        hr = ITypeLib_GetTypeInfo(library, index, info);
        ITypeLib_Release(library);
      }
      break;
    }
    case 5: {      /* GetIDsOfNames(REFIID iid, LPOLESTR *names, UINT count, LCID lcid, DISPID *ids) */
      const GUID *iid = (const GUID *)a[1];
      LPOLESTR *names = (LPOLESTR *)a[2];
      const UINT count = (UINT)a[3];
      DISPID *ids = (DISPID *)a[5];
      if (!iid || (count && (!names || !ids))) return REMOTE_NULL_REF;
      if (count > REMOTE_MAX_NAMES) return E_INVALIDARG;
      rbuf_put(&request, iid, sizeof(GUID));
      rbuf_put32(&request, count);
      rbuf_put32(&request, (LCID)a[4]);
      for (UINT i = 0; i < count; i++) rbuf_put_text(&request, names[i], TRUE);
      hr = remote_transact_as(remote_blanket_word(&face->blanket), proxy->pid, kRemoteDispatch, proxy->oid, &face->iid, slot, &request, &reply);
      if (FAILED(hr)) break;
      result = (HRESULT)rbuf_get32(&reply);
      for (UINT i = 0; i < count && !reply.bad; i++) ids[i] = (DISPID)rbuf_get32(&reply);      /* (DISP_E_UNKNOWNNAME too says which: DISPID_UNKNOWN) */
      hr = reply.bad ? RPC_E_INVALID_DATAPACKET : result;
      break;
    }
    case 6: {      /* Invoke(DISPID id, REFIID iid, LCID lcid, WORD flags, DISPPARAMS *params, VARIANT *result, EXCEPINFO *exception, UINT *argument_error) */
      const GUID *iid = (const GUID *)a[2];
      DISPPARAMS *params = (DISPPARAMS *)a[5];
      VARIANT *value = (VARIANT *)a[6];
      EXCEPINFO *exception = (EXCEPINFO *)a[7];
      UINT *argument_error = (UINT *)a[8];
      if (!iid || !params) return REMOTE_NULL_REF;
      if ((params->cArgs && !params->rgvarg) || (params->cNamedArgs && !params->rgdispidNamedArgs)) return REMOTE_NULL_REF;
      if (params->cArgs > REMOTE_MAX_NAMES || params->cNamedArgs > params->cArgs) return E_INVALIDARG;
      if (value) mem_zero(value, sizeof(*value));      /* ([out]: VT_EMPTY unless something comes back) */
      if (exception) mem_zero(exception, sizeof(*exception));
      const DWORD wanted = (value ? 1u : 0u) | (exception ? 2u : 0u) | (argument_error ? 4u : 0u);
      (void)remote_endpoint_start();      /* (an interface among the arguments is called back here) */
      rbuf_put32(&request, (DWORD)(DISPID)a[1]);
      rbuf_put(&request, iid, sizeof(GUID));
      rbuf_put32(&request, (LCID)a[3]);
      rbuf_put32(&request, (WORD)a[4]);
      rbuf_put32(&request, params->cArgs);
      rbuf_put32(&request, params->cNamedArgs);
      for (UINT i = 0; i < params->cNamedArgs; i++) rbuf_put32(&request, (DWORD)params->rgdispidNamedArgs[i]);
      for (UINT i = 0; i < params->cArgs; i++) rbuf_put_variant(&request, &params->rgvarg[i]);
      rbuf_put32(&request, wanted);
      hr = remote_transact_as(remote_blanket_word(&face->blanket), proxy->pid, kRemoteDispatch, proxy->oid, &face->iid, slot, &request, &reply);
      if (FAILED(hr)) break;
      result = (HRESULT)rbuf_get32(&reply);
      HRESULT got = reply.bad ? RPC_E_INVALID_DATAPACKET : S_OK;
      if (SUCCEEDED(got) && value) got = rbuf_get_variant(&reply, value, FALSE);
      if (SUCCEEDED(got) && exception) {
        exception->wCode = (WORD)rbuf_get32(&reply);
        exception->scode = (SCODE)rbuf_get32(&reply);
        exception->dwHelpContext = rbuf_get32(&reply);
        exception->bstrSource = rbuf_get_string(&reply);
        exception->bstrDescription = rbuf_get_string(&reply);
        exception->bstrHelpFile = rbuf_get_string(&reply);
        if (reply.bad) got = rbuf_error(&reply, RPC_E_INVALID_DATAPACKET);
      }
      if (SUCCEEDED(got) && argument_error) {
        const UINT n = rbuf_get32(&reply);
        if (reply.bad) got = RPC_E_INVALID_DATAPACKET;
        else *argument_error = n;
      }
      /* What the by-reference arguments point at now: the caller's places get the owner's values. */
      for (UINT i = 0; SUCCEEDED(got) && i < params->cArgs; i++) {
        VARIANT fresh;
        if (!(V_VT(&params->rgvarg[i]) & VT_BYREF)) continue;
        got = rbuf_get_variant(&reply, &fresh, FALSE);
        if (SUCCEEDED(got) && !remote_replace_byref(&params->rgvarg[i], &fresh)) got = RPC_E_INVALID_DATAPACKET;
      }
      if (FAILED(got)) {      /* (the reply cannot be read: what came of it is let go, and the call failed) */
        if (value && oa) oa->variant_clear(value);
        if (exception && oa) {
          oa->free_string(exception->bstrSource);
          oa->free_string(exception->bstrDescription);
          oa->free_string(exception->bstrHelpFile);
          mem_zero(exception, sizeof(*exception));
        }
        hr = got;
      } else {
        hr = result;
      }
      break;
    }
    default: hr = E_NOTIMPL; break;
  }
  rbuf_free(&request);
  rbuf_free(&reply);
  return hr;
}

/* A call on a proxy: `slot` of the virtual table, `arguments` the caller's (the first is the object), `xmm` (64-bit) what XMM1-XMM3 held: the second to fourth
 * argument when it is floating point. Returns the method's result; *pop gets the bytes of the arguments (which a 32-bit method takes off the stack itself). */
static HRESULT remote_proxy_invoke(DWORD slot, ULONG_PTR *arguments, const ULONGLONG *xmm, DWORD *pop) {
  RemoteFace *face = (RemoteFace *)arguments[0];
  RemoteProxy *proxy = face->owner;
  RBuf request, reply;
  *pop = REMOTE_WORD;
  if (slot == 0) { *pop = 3 * REMOTE_WORD; return arguments[2] ? remote_proxy_query(proxy, (REFIID)arguments[1], (void **)arguments[2]) : E_POINTER; }
  if (slot == 1) return (HRESULT)InterlockedIncrement(&proxy->refs);
  if (slot == 2) return (HRESULT)remote_proxy_release(proxy);
  const RemoteMethod *method = slot < face->type->slots ? &face->type->methods[slot] : NULL;
  if (slot >= 3 && slot <= 6 && (face->type->dispatch || !method || !method->parameters)) {
    static const BYTE kDispatchWords[4] = {2, 4, 6, 9};      /* (the sizes of IDispatch's own methods' arguments, the object included) */
    *pop = kDispatchWords[slot - 3] * REMOTE_WORD;
    if (face->type->dispatch) return remote_proxy_dispatch(face, slot, arguments);
  }
  if (!method || !method->parameters) return E_NOTIMPL;      /* (a slot the type library does not have) */
  UINT words = 1;
  for (UINT i = 0; i < method->count; i++) words += remote_argument_words(&method->parameters[i]);
  *pop = words * REMOTE_WORD;
  if (!method->known) return E_NOTIMPL;      /* (an argument of a kind that is not sent) */
  mem_zero(&request, sizeof(request));
  mem_zero(&reply, sizeof(reply));
  (void)remote_endpoint_start();      /* (an interface among the arguments is called back here) */
  UINT at = 1;
  for (UINT i = 0; i < method->count; i++) {
    const RemoteParameter *parameter = &method->parameters[i];
    const void *where = &arguments[at];
#ifdef _WIN64
    if (parameter->kind == kKindVariant || parameter->kind == kKindDecimal) where = (const void *)arguments[at];
    else if (remote_kind_floating(parameter->kind) && at <= 3) where = &xmm[at - 1];
#else
    (void)xmm;
#endif
    at += remote_argument_words(parameter);
    if (parameter->kind == kKindPointer) {
      void *target = *(void *const *)where;
      rbuf_put32(&request, target ? 1 : 0);      /* (the caller may pass no place for a result) */
      if (target && parameter->in) remote_put_value(&request, parameter->pointee, &parameter->iid, target);
    } else {
      remote_put_value(&request, parameter->kind, &parameter->iid, where);
    }
  }
  HRESULT hr = remote_transact_as(remote_blanket_word(&face->blanket), proxy->pid, kRemoteCall, proxy->oid, &face->iid, slot, &request, &reply);
  HRESULT result = hr;
  BOOL results = FALSE;
  if (SUCCEEDED(hr)) {
    result = (HRESULT)rbuf_get32(&reply);
    results = rbuf_get32(&reply) != 0 && !reply.bad;
    if (reply.bad) result = RPC_E_INVALID_DATAPACKET;
  }
  /* The results into the caller's places. If one cannot be read (an object that cannot be unmarshaled, say), the call fails and every result is let go: a
   * caller must never see success with a result missing. */
  HRESULT unread = S_OK;
  UINT read_up_to = method->count;
  at = 1;
  for (UINT i = 0; i < method->count; i++) {
    const RemoteParameter *parameter = &method->parameters[i];
    void *target = parameter->kind == kKindPointer ? (void *)arguments[at] : NULL;
    at += remote_argument_words(parameter);
    if (!target || !parameter->out) continue;
    if (results && SUCCEEDED(unread)) {
      if (parameter->in) remote_clear_value(parameter->pointee, target);      /* (what the caller passed in is replaced) */
      unread = remote_get_value(&reply, parameter->pointee, &parameter->iid, target, FALSE);
      if (FAILED(unread)) { mem_zero(target, remote_value_bytes(parameter->pointee)); read_up_to = i; }
    } else if (!parameter->in) {
      mem_zero(target, remote_value_bytes(parameter->pointee));
    }
  }
  if (FAILED(unread)) {
    at = 1;
    for (UINT i = 0; i < read_up_to; i++) {
      const RemoteParameter *parameter = &method->parameters[i];
      void *target = parameter->kind == kKindPointer ? (void *)arguments[at] : NULL;
      at += remote_argument_words(parameter);
      if (!target || !parameter->out) continue;
      remote_clear_value(parameter->pointee, target);
      mem_zero(target, remote_value_bytes(parameter->pointee));
    }
    result = SUCCEEDED(result) ? unread : result;
  }
  rbuf_free(&request);
  rbuf_free(&reply);
  return result;
}

/* The pieces of code the virtual table of every proxy points at: number k passes k and the address of its caller's arguments to remote_proxy_call. They are all the
 * same size, so the table is filled by address. A 32-bit method takes its arguments off the stack; how many bytes comes back with the result. */
#ifdef _WIN64
#define REMOTE_THUNK_BYTES 128
HRESULT remote_proxy_call(DWORD slot, ULONG_PTR *arguments, const ULONGLONG *xmm) __asm__("remote_proxy_call");
__attribute__((used)) HRESULT remote_proxy_call(DWORD slot, ULONG_PTR *arguments, const ULONGLONG *xmm) {
  DWORD pop = 0;
  return remote_proxy_invoke(slot, arguments, xmm, &pop);
}
/* (the four register arguments go to their home slots above the return address, so all of them lie in a row; XMM1-XMM3, which hold the second to fourth
 * argument when it is floating point, are kept in this frame) */
#define REMOTE_THUNK_BODY \
  "  movq %rcx, 8(%rsp)\n  movq %rdx, 16(%rsp)\n  movq %r8, 24(%rsp)\n  movq %r9, 32(%rsp)\n" \
  "  leaq 8(%rsp), %rdx\n" \
  "  subq $0x48, %rsp\n" \
  "  movq %xmm1, 0x28(%rsp)\n  movq %xmm2, 0x30(%rsp)\n  movq %xmm3, 0x38(%rsp)\n" \
  "  leaq 0x28(%rsp), %r8\n" \
  "  movl $\\k, %ecx\n" \
  "  call remote_proxy_call\n" \
  "  addq $0x48, %rsp\n" \
  "  ret\n"
#else
#define REMOTE_THUNK_BYTES 32
unsigned long long __cdecl remote_proxy_call(DWORD slot, ULONG_PTR *arguments) __asm__("remote_proxy_call");
__attribute__((used)) unsigned long long __cdecl remote_proxy_call(DWORD slot, ULONG_PTR *arguments) {
  DWORD pop = 0;
  const HRESULT hr = remote_proxy_invoke(slot, arguments, NULL, &pop);
  return ((unsigned long long)pop << 32) | (DWORD)hr;      /* (EAX: the result; EDX: the bytes of the arguments) */
}
#define REMOTE_THUNK_BODY \
  "  leal 4(%esp), %eax\n" \
  "  pushl %eax\n" \
  "  pushl $\\k\n" \
  "  call remote_proxy_call\n" \
  "  addl $8, %esp\n" \
  "  popl %ecx\n" \
  "  addl %edx, %esp\n" \
  "  jmp *%ecx\n"
#endif
#define REMOTE_STRINGIFY2(x) #x
#define REMOTE_STRINGIFY(x) REMOTE_STRINGIFY2(x)
__asm__(
  ".text\n"
  ".balign " REMOTE_STRINGIFY(REMOTE_THUNK_BYTES) "\n"
  ".globl remote_thunks\n"
  "remote_thunks:\n"
  ".irp k,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,"
  "32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63\n"
  ".balign " REMOTE_STRINGIFY(REMOTE_THUNK_BYTES) "\n"
  REMOTE_THUNK_BODY
  ".endr\n"
  ".balign " REMOTE_STRINGIFY(REMOTE_THUNK_BYTES) "\n"
);
extern const BYTE remote_thunks[] __asm__("remote_thunks");

static void remote_init(void) {
  for (UINT k = 0; k < REMOTE_SLOTS; k++) g_remote_vtable[k] = remote_thunks + k * REMOTE_THUNK_BYTES;
}

/* ---- the owning side: making the call --------------------------------------------------------------------------------------------------------------------------- */

/* remote_invoke(function, words, count): calls `function` with `count` words as its arguments (the first is the object), the way a method is called. */
ULONG_PTR remote_invoke(const void *function, const ULONG_PTR *words, ULONG_PTR count) __asm__("remote_invoke");
#ifdef _WIN64
__asm__(
  ".text\n"
  ".globl remote_invoke\n"
  ".def remote_invoke; .scl 2; .type 32; .endef\n"
  ".seh_proc remote_invoke\n"
  "remote_invoke:\n"
  "  pushq %rbp\n  .seh_pushreg %rbp\n"
  "  pushq %rsi\n  .seh_pushreg %rsi\n"
  "  pushq %rdi\n  .seh_pushreg %rdi\n"
  "  movq %rsp, %rbp\n  .seh_setframe %rbp, 0\n"
  "  .seh_endprologue\n"
  "  movq %rcx, %r10\n"
  "  movq %rdx, %rsi\n"
  "  movq %r8, %r11\n"
  "  movq %r11, %rax\n"
  "  cmpq $4, %rax\n"
  "  jae 1f\n"
  "  movl $4, %eax\n"
  "1:\n"
  "  leaq 15(,%rax,8), %rax\n"
  "  andq $-16, %rax\n"
  "  subq %rax, %rsp\n"
  "  andq $-16, %rsp\n"
  "  xorl %eax, %eax\n"
  "  movq %rax, (%rsp)\n  movq %rax, 8(%rsp)\n  movq %rax, 16(%rsp)\n  movq %rax, 24(%rsp)\n"
  "  movq %rsp, %rdi\n"
  "  movq %r11, %rcx\n"
  "  cld\n"
  "  rep movsq\n"
  "  movq (%rsp), %rcx\n  movq 8(%rsp), %rdx\n  movq 16(%rsp), %r8\n  movq 24(%rsp), %r9\n"
  "  movq %rcx, %xmm0\n  movq %rdx, %xmm1\n  movq %r8, %xmm2\n  movq %r9, %xmm3\n"      /* (a floating point argument among the first four is read from its XMM register) */
  "  call *%r10\n"
  "  movq %rbp, %rsp\n"
  "  popq %rdi\n  popq %rsi\n  popq %rbp\n"
  "  ret\n"
  ".seh_endproc\n"
);
#else
__asm__(
  ".text\n"
  ".globl remote_invoke\n"
  "remote_invoke:\n"
  "  pushl %ebp\n"
  "  movl %esp, %ebp\n"
  "  pushl %esi\n"
  "  pushl %edi\n"
  "  movl 16(%ebp), %ecx\n"
  "  movl 12(%ebp), %esi\n"
  "  leal (,%ecx,4), %eax\n"
  "  subl %eax, %esp\n"
  "  andl $-16, %esp\n"
  "  movl %esp, %edi\n"
  "  cld\n"
  "  rep movsl\n"
  "  call *8(%ebp)\n"                  /* (the method takes its arguments off the stack; the frame pointer puts it right whatever it did) */
  "  leal -8(%ebp), %esp\n"
  "  popl %edi\n"
  "  popl %esi\n"
  "  popl %ebp\n"
  "  ret\n"
);
#endif

/* A call that arrived for `identity`: the method at `slot` of its interface `iid`, with the arguments of `in`. Into `out`: the method's result, whether what it gave
 * back follows (it does if the method succeeded), and that. An argument that cannot be read (an object that cannot be unmarshaled) fails the call unmade. */
static HRESULT remote_stub_call(IUnknown *identity, REFIID iid, DWORD slot, RBuf *in, RBuf *out) {
  enum { kMostWords = 1 + 32 * 4 };
  typedef union { ULONGLONG number; void *pointer; VARIANT variant; DECIMAL decimal; } Storage;
  ULONG_PTR words[kMostWords];
  Storage storage[32];
  BOOL passed[32];
  void *face = NULL;
  const RemoteInterface *type = remote_interface(iid);
  if (!type || slot < 3 || slot >= type->slots || !type->methods[slot].known) return RPC_E_INVALIDMETHOD;
  const RemoteMethod *method = &type->methods[slot];
  HRESULT hr = IUnknown_QueryInterface(identity, iid, &face);
  if (FAILED(hr) || !face) return FAILED(hr) ? hr : E_NOINTERFACE;
  (void)remote_endpoint_start();      /* (an interface among the results is called back here) */
  UINT used = 0;
  HRESULT unread = S_OK;
  words[used++] = (ULONG_PTR)face;
  mem_zero(storage, sizeof(storage));
  for (UINT i = 0; i < method->count; i++) {
    const RemoteParameter *parameter = &method->parameters[i];
    passed[i] = TRUE;
    if (parameter->kind == kKindPointer) {
      passed[i] = rbuf_get32(in) != 0;
      /* (a VARIANT that is [in, out] may be replaced by the method: it is read as a value of its own, not one pointing into this buffer) */
      if (passed[i] && parameter->in && SUCCEEDED(unread)) unread = remote_get_value(in, parameter->pointee, &parameter->iid, &storage[i], !parameter->out);
      words[used++] = passed[i] ? (ULONG_PTR)&storage[i] : 0;
      continue;
    }
    if (SUCCEEDED(unread)) unread = remote_get_value(in, parameter->kind, &parameter->iid, &storage[i], TRUE);
#ifdef _WIN64
    words[used++] = parameter->kind == kKindVariant || parameter->kind == kKindDecimal ? (ULONG_PTR)&storage[i]
                    : parameter->kind == kKindInt || parameter->kind == kKindFloat ? (ULONG_PTR)(DWORD)storage[i].number
                    : (ULONG_PTR)storage[i].number;
#else
    mem_copy(&words[used], &storage[i], remote_argument_words(parameter) * 4);
    used += remote_argument_words(parameter);
#endif
  }
  HRESULT result = FAILED(unread) ? unread : RPC_E_INVALID_DATAPACKET;
  /* (every byte of the arguments read, and no more: the two sides read the method the same way. A caller whose type library says otherwise, a 64-bit one where
   * widl wrote ULONG_PTR as VT_UI8 and this 32-bit one has VT_UI4 say, gets RPC_E_INVALID_DATAPACKET and the method is not called with arguments misread.) */
  const BOOL made = SUCCEEDED(unread) && !in->bad && in->at == in->size;
  if (made) {
    const void *const *vtable = *(const void *const *const *)face;
    result = (HRESULT)remote_invoke(vtable[slot], words, used);
  }
  rbuf_put32(out, (DWORD)result);
  rbuf_put32(out, SUCCEEDED(result) && made ? 1 : 0);
  for (UINT i = 0; i < method->count; i++) {
    const RemoteParameter *parameter = &method->parameters[i];
    const BYTE kind = parameter->kind == kKindPointer ? parameter->pointee : parameter->kind;
    if (parameter->kind == kKindPointer && parameter->out && passed[i] && SUCCEEDED(result) && made) remote_put_value(out, kind, &parameter->iid, &storage[i]);
    if (passed[i]) remote_clear_value(kind, &storage[i]);      /* (storage that was never read is zero: nothing to let go) */
  }
  IUnknown_Release((IUnknown *)face);
  return in->bad && SUCCEEDED(unread) ? RPC_E_INVALID_DATAPACKET : S_OK;
}

/* One of IDispatch's own methods (`slot` 3-6) of the object's interface `iid`, called with what remote_proxy_dispatch sent; its results into `out`. */
static HRESULT remote_stub_dispatch(IUnknown *identity, REFIID iid, DWORD slot, RBuf *in, RBuf *out) {
  const Automation *oa = automation();
  IDispatch *dispatch = NULL;
  if (slot < 3 || slot > 6) return RPC_E_INVALIDMETHOD;
  if (!oa) return E_NOTIMPL;
  HRESULT hr = IUnknown_QueryInterface(identity, iid, (void **)&dispatch);
  if (FAILED(hr) || !dispatch) return FAILED(hr) ? hr : E_NOINTERFACE;
  (void)remote_endpoint_start();      /* (an interface among the arguments or results is called back here) */
  hr = S_OK;
  switch (slot) {
    case 3: {
      UINT count = 0;
      const HRESULT result = IDispatch_GetTypeInfoCount(dispatch, &count);
      rbuf_put32(out, (DWORD)result);
      rbuf_put32(out, SUCCEEDED(result) ? count : 0);
      break;
    }
    case 4: {      /* the type information goes as its type library's identity and its place in it (the caller loads the library itself) */
      const UINT index = rbuf_get32(in);
      const LCID lcid = rbuf_get32(in);
      if (in->bad) { hr = RPC_E_INVALID_DATAPACKET; break; }
      ITypeInfo *info = NULL;
      ITypeLib *library = NULL;
      TLIBATTR *attributes = NULL;
      UINT place = 0;
      HRESULT result = IDispatch_GetTypeInfo(dispatch, index, lcid, &info);
      if (SUCCEEDED(result) && !info) result = E_UNEXPECTED;
      if (SUCCEEDED(result)) result = ITypeInfo_GetContainingTypeLib(info, &library, &place);
      if (SUCCEEDED(result)) result = ITypeLib_GetLibAttr(library, &attributes);
      rbuf_put32(out, (DWORD)result);
      if (SUCCEEDED(result)) {
        rbuf_put(out, &attributes->guid, sizeof(GUID));
        rbuf_put32(out, attributes->wMajorVerNum);
        rbuf_put32(out, attributes->wMinorVerNum);
        rbuf_put32(out, attributes->lcid);
        rbuf_put32(out, place);
        ITypeLib_ReleaseTLibAttr(library, attributes);
      }
      if (library) ITypeLib_Release(library);
      if (info) ITypeInfo_Release(info);
      break;
    }
    case 5: {
      GUID asked;
      const BYTE *bytes = rbuf_take(in, sizeof(GUID));
      if (bytes) mem_copy(&asked, bytes, sizeof(GUID));
      const UINT count = rbuf_get32(in);
      const LCID lcid = rbuf_get32(in);
      if (in->bad || count > REMOTE_MAX_NAMES || count > (in->size - in->at) / 4) { hr = RPC_E_INVALID_DATAPACKET; break; }
      LPOLESTR *names = mem_alloc((count ? count : 1) * sizeof(LPOLESTR));
      DISPID *ids = mem_alloc((count ? count : 1) * sizeof(DISPID));
      if (!names || !ids) { mem_free(names); mem_free(ids); hr = E_OUTOFMEMORY; break; }
      for (UINT i = 0; i < count; i++) { names[i] = rbuf_get_text(in); ids[i] = DISPID_UNKNOWN; }
      if (in->bad) {
        hr = rbuf_error(in, RPC_E_INVALID_DATAPACKET);
      } else {
        const HRESULT result = IDispatch_GetIDsOfNames(dispatch, &asked, names, count, lcid, ids);
        rbuf_put32(out, (DWORD)result);
        for (UINT i = 0; i < count; i++) rbuf_put32(out, (DWORD)ids[i]);
      }
      for (UINT i = 0; i < count; i++) mem_free(names[i]);
      mem_free(names);
      mem_free(ids);
      break;
    }
    case 6: {
      GUID asked;
      const DISPID id = (DISPID)rbuf_get32(in);
      const BYTE *bytes = rbuf_take(in, sizeof(GUID));
      if (bytes) mem_copy(&asked, bytes, sizeof(GUID));
      const LCID lcid = rbuf_get32(in);
      const WORD flags = (WORD)rbuf_get32(in);
      const UINT count = rbuf_get32(in), named = rbuf_get32(in);
      if (in->bad || count > REMOTE_MAX_NAMES || named > count || count > (in->size - in->at) / 4) { hr = RPC_E_INVALID_DATAPACKET; break; }
      VARIANTARG *arguments = mem_alloc((count ? count : 1) * sizeof(VARIANTARG));      /* (zeroed: VT_EMPTY) */
      DISPID *names = mem_alloc((named ? named : 1) * sizeof(DISPID));
      if (!arguments || !names) { mem_free(arguments); mem_free(names); hr = E_OUTOFMEMORY; break; }
      for (UINT i = 0; i < named; i++) names[i] = (DISPID)rbuf_get32(in);
      UINT read = 0;
      for (; read < count && SUCCEEDED(hr); read++) hr = rbuf_get_variant(in, &arguments[read], TRUE);      /* (by-reference ones point at holders of `in`) */
      const DWORD wanted = rbuf_get32(in);
      if (SUCCEEDED(hr) && in->bad) hr = RPC_E_INVALID_DATAPACKET;
      if (SUCCEEDED(hr)) {
        DISPPARAMS params;
        VARIANT value;
        EXCEPINFO exception;
        UINT argument_error = 0;
        params.rgvarg = count ? arguments : NULL;
        params.rgdispidNamedArgs = named ? names : NULL;
        params.cArgs = count;
        params.cNamedArgs = named;
        mem_zero(&value, sizeof(value));
        mem_zero(&exception, sizeof(exception));
        const HRESULT result = IDispatch_Invoke(dispatch, id, &asked, lcid, flags, &params, (wanted & 1) ? &value : NULL, (wanted & 2) ? &exception : NULL,
                                                (wanted & 4) ? &argument_error : NULL);
        if ((wanted & 2) && exception.pfnDeferredFillIn) { (void)exception.pfnDeferredFillIn(&exception); exception.pfnDeferredFillIn = NULL; }
        rbuf_put32(out, (DWORD)result);
        if (wanted & 1) rbuf_put_variant(out, &value);
        if (wanted & 2) {
          rbuf_put32(out, exception.wCode);
          rbuf_put32(out, (DWORD)exception.scode);
          rbuf_put32(out, exception.dwHelpContext);
          rbuf_put_string(out, exception.bstrSource);
          rbuf_put_string(out, exception.bstrDescription);
          rbuf_put_string(out, exception.bstrHelpFile);
        }
        if (wanted & 4) rbuf_put32(out, argument_error);
        for (UINT i = 0; i < count; i++) if (V_VT(&arguments[i]) & VT_BYREF) rbuf_put_variant(out, &arguments[i]);      /* (what they point at now) */
        oa->variant_clear(&value);
        oa->free_string(exception.bstrSource);
        oa->free_string(exception.bstrDescription);
        oa->free_string(exception.bstrHelpFile);
      }
      for (UINT i = 0; i < read; i++) oa->variant_clear(&arguments[i]);      /* (a by-reference one only forgets its pointer: the holder goes with `in`) */
      mem_free(arguments);
      mem_free(names);
      break;
    }
  }
  IDispatch_Release(dispatch);
  return hr;
}

/* ---- activation ------------------------------------------------------------------------------------------------------------------------------------------------- */

#define REMOTE_RUNNING_KEY L"SOFTWARE\\TheoryCraftOS\\COM\\Running"      /* (in the 64-bit view, which 32-bit and 64-bit processes share for it) */
#define REMOTE_START_WAIT_MS 30000

/* The registry's note of who serves a class: written (pid), read (0: nobody), or taken away (pid 0). */
static void remote_announce(REFCLSID clsid, DWORD pid) {
  WCHAR name[40];
  HKEY key;
  guid_to_text(clsid, name);
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, REMOTE_RUNNING_KEY, 0, NULL, REG_OPTION_VOLATILE, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, NULL, &key, NULL) != ERROR_SUCCESS) return;
  if (pid) RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&pid, sizeof(pid));
  else RegDeleteValueW(key, name);
  RegCloseKey(key);
}
static DWORD remote_running(REFCLSID clsid) {
  WCHAR name[40];
  HKEY key;
  DWORD pid = 0, type = 0, size = sizeof(pid);
  guid_to_text(clsid, name);
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, REMOTE_RUNNING_KEY, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return 0;
  if (RegQueryValueExW(key, name, NULL, &type, (BYTE *)&pid, &size) != ERROR_SUCCESS || type != REG_DWORD) pid = 0;
  RegCloseKey(key);
  return pid;
}
/* Every class this process serves to other processes (and does not hold back) is announced; `gone`: the class with that cookie is not served any more. */
static void remote_announce_all(void) {
  CLSID classes[32];
  UINT count = 0;
  lock();
  for (ClassEntry *e = g_classes; e && count < 32; e = e->next) if ((e->context & CLSCTX_LOCAL_SERVER) && !e->suspended) classes[count++] = e->clsid;
  unlock();
  if (count && remote_endpoint_start())
    for (UINT i = 0; i < count; i++) remote_announce(&classes[i], GetCurrentProcessId());
}

/* Starts what serves the class: the service its AppID names, else its LocalServer32 program. S_FALSE: the registry names neither. As the service control
 * manager of 64-bit Windows does, the class is looked for in this process's registry view first and then in the other one, so a 64-bit client finds a
 * server that only a 32-bit installer registered (below Classes\Wow6432Node\CLSID) and the other way round. */
static HRESULT remote_start_server_in_view(REFCLSID clsid, REGSAM view);
static HRESULT remote_start_server(REFCLSID clsid) {
#ifdef _WIN64
  static const REGSAM views[2] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
#else
  static const REGSAM views[2] = { KEY_WOW64_32KEY, KEY_WOW64_64KEY };
#endif
  HRESULT hr = S_FALSE;
  for (int i = 0; i < 2 && hr == S_FALSE; i++) hr = remote_start_server_in_view(clsid, views[i]);
  return hr;
}
static HRESULT remote_start_server_in_view(REFCLSID clsid, REGSAM view) {
  WCHAR path[100], appid[64], service[260], parameters[512], command[MAX_PATH * 2];
  clsid_key_path(clsid, NULL, path);
  if (reg_class_string_view(path, W('A', 'p', 'p', 'I', 'D'), appid, 64, view) == ERROR_SUCCESS && appid[0]) {
    WCHAR *p = path;
    for (const WCHAR *prefix = W('A', 'p', 'p', 'I', 'D', '\\'); *prefix;) *p++ = *prefix++;
    wcopy_n(p, appid, 64);
    if (reg_class_string(path, W('L', 'o', 'c', 'a', 'l', 'S', 'e', 'r', 'v', 'i', 'c', 'e'), service, 260) == ERROR_SUCCESS && service[0]) {
      const WCHAR *arguments[16];
      DWORD count = 0;
      parameters[0] = 0;
      (void)reg_class_string(path, W('S', 'e', 'r', 'v', 'i', 'c', 'e', 'P', 'a', 'r', 'a', 'm', 'e', 't', 'e', 'r', 's'), parameters, 512);
      for (WCHAR *word = parameters; *word && count < 16;) {      /* (the parameters are words: the service's arguments) */
        while (*word == ' ') word++;
        if (!*word) break;
        arguments[count++] = word;
        while (*word && *word != ' ') word++;
        if (*word) *word++ = 0;
      }
      HRESULT hr = CO_E_SERVER_EXEC_FAILURE;
      SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
      SC_HANDLE handle = manager ? OpenServiceW(manager, service, SERVICE_START | SERVICE_QUERY_STATUS) : NULL;
      if (handle) {
        if (StartServiceW(handle, count, count ? arguments : NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) hr = S_OK;
        else hr = HRESULT_FROM_WIN32(GetLastError());
        CloseServiceHandle(handle);
      } else {
        hr = HRESULT_FROM_WIN32(GetLastError());
      }
      if (manager) CloseServiceHandle(manager);
      return hr;
    }
  }
  clsid_key_path(clsid, W('L', 'o', 'c', 'a', 'l', 'S', 'e', 'r', 'v', 'e', 'r', '3', '2'), path);
  if (reg_class_string_view(path, NULL, command, MAX_PATH * 2, view) == ERROR_SUCCESS && command[0]) {
    STARTUPINFOW startup;
    PROCESS_INFORMATION made;
    mem_zero(&startup, sizeof(startup));
    startup.cb = sizeof(startup);
    if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &made)) return CO_E_SERVER_EXEC_FAILURE;
    CloseHandle(made.hThread);
    CloseHandle(made.hProcess);
    return S_OK;
  }
  return S_FALSE;
}

/* The class object of a class another process serves (CoGetClassObject with CLSCTX_LOCAL_SERVER). */
static HRESULT remote_get_class(REFCLSID clsid, REFIID iid, void **out) {
  BOOL started = FALSE;
  const DWORD begun = GetTickCount();
  for (;;) {
    const DWORD pid = remote_running(clsid);
    if (pid && pid != GetCurrentProcessId()) {
      RBuf request, reply;
      mem_zero(&request, sizeof(request));
      mem_zero(&reply, sizeof(reply));
      rbuf_put(&request, iid, sizeof(GUID));
      HRESULT hr = remote_transact(pid, kRemoteGetClass, 0, clsid, 0, &request, &reply);
      if (SUCCEEDED(hr)) hr = rbuf_get_interface(&reply, iid, out);
      if (SUCCEEDED(hr) && !*out) hr = E_NOINTERFACE;
      rbuf_free(&request);
      rbuf_free(&reply);
      if (hr != HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) && hr != RPC_E_DISCONNECTED && hr != REGDB_E_CLASSNOTREG) return hr;
      remote_announce(clsid, 0);      /* (it is gone, or serves the class no more: the note was stale) */
    }
    if (!started) {
      const HRESULT hr = remote_start_server(clsid);
      if (hr == S_FALSE) return REGDB_E_CLASSNOTREG;
      if (FAILED(hr)) return hr;
      started = TRUE;
    }
    if (GetTickCount() - begun > REMOTE_START_WAIT_MS) return CO_E_SERVER_EXEC_FAILURE;
    Sleep(50);
  }
}
