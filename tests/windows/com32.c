/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* COM between processes (docs/WindowsCom.md), for tests/wow64_qemu.sh (as com32, a 32-bit program) and built for x86-64 as well (com64). One program in three
 * roles:
 *
 *   com32.exe              the client. It registers the classes, the interfaces and the type library (which is a resource of this file) in the registry, and a
 *                          service; creates an object of each class with CLSCTX_LOCAL_SERVER - which starts the other two - and calls it.
 *   com32.exe -Embedding   the local server of the first class: it registers its class object and waits until a client tells it to quit.
 *   com32.exe service      the service that serves the second class, started by the service control manager because the class's AppID names it.
 *   com32.exe -Embedding cross
 *                          (com64 only) the 32-bit com32.exe beside it as the local server of a third class: a 64-bit client and a 32-bit server, which Windows
 *                          supports (tests/wow64_qemu.sh puts com32.exe on com64's disk).
 *
 * The interfaces are com32.idl's. Ends with exit code 42 if every check passed.
 *   widl -m32 -I /usr/include/wine/windows -t -T com32.tlb -h -H com32_h.h -u -U com32_i.c tests/windows/com32.idl
 *   echo '1 TYPELIB "com32.tlb"' | i686-w64-mingw32-windres -o com32res.o
 *   i686-w64-mingw32-gcc -O1 -I . -o com32.exe tests/windows/com32.c com32_i.c com32res.o -lole32 -loleaut32 -ladvapi32 -luuid */
#define COBJMACROS
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <winsvc.h>
#include <rpc.h>
#include <rpcasync.h>
#include "com32_h.h"
#ifndef RPC_QUERY_CLIENT_PID
#define RPC_QUERY_CLIENT_PID 0x10      /* (rpcdce.h of the Windows SDK; mingw-w64's lacks it) */
#endif

#ifdef _WIN64
#define NAME "com64"
#else
#define NAME "com32"
#endif
#define SERVICE_NAME L"TcosComTestService"
/* The class com64 has the 32-bit com32.exe serve (not in the type library: only its class object is asked for). */
static const GUID CLSID_TcosCrossTest = {0x7C051A12, 0x5C0D, 0x4E57, {0x9A, 0x52, 0x54, 0x43, 0x53, 0x43, 0x4F, 0x02}};

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? NAME ": ok: %s\n" : NAME ": FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}

/* ---- the object the servers hand out ---------------------------------------------------------------------------------------------------------------------- */

static HANDLE g_quit;
static LONG g_calls, g_objects;
static WCHAR g_arguments[256];      /* what the service was started with */

typedef struct Test { ITcosTest2 iface; LONG refs; } Test;
static HRESULT make_test(REFIID iid, void **out);

static HRESULT WINAPI test_qi(ITcosTest2 *me, REFIID iid, void **out) {
  *out = NULL;
  if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_ITcosTest) && !IsEqualGUID(iid, &IID_ITcosTest2)) return E_NOINTERFACE;
  *out = me;
  ITcosTest2_AddRef(me);
  return S_OK;
}
static ULONG WINAPI test_addref(ITcosTest2 *me) { return (ULONG)InterlockedIncrement(&((Test *)me)->refs); }
static ULONG WINAPI test_release(ITcosTest2 *me) {
  const LONG refs = InterlockedDecrement(&((Test *)me)->refs);
  if (refs == 0) { InterlockedDecrement(&g_objects); HeapFree(GetProcessHeap(), 0, me); }
  return (ULONG)refs;
}
static HRESULT WINAPI test_add(ITcosTest2 *me, LONG a, LONG b, LONG *sum) { (void)me; InterlockedIncrement(&g_calls); *sum = a + b; return S_OK; }
static HRESULT WINAPI test_echo(ITcosTest2 *me, BSTR text, BSTR *back) {
  (void)me;
  InterlockedIncrement(&g_calls);
  const UINT length = SysStringLen(text);
  *back = SysAllocStringLen(NULL, length * 2);
  if (!*back) return E_OUTOFMEMORY;
  for (UINT i = 0; i < length; i++) (*back)[i] = (*back)[length + i] = text[i];      /* (the text, twice) */
  return S_OK;
}
static HRESULT WINAPI test_big(ITcosTest2 *me, LONGLONG value, LONG shift, LONGLONG *shifted) { (void)me; InterlockedIncrement(&g_calls); *shifted = value << shift; return S_OK; }
static HRESULT WINAPI test_call_back(ITcosTest2 *me, ITcosCallback *callback, LONG times) {
  (void)me;
  InterlockedIncrement(&g_calls);
  if (!callback) return E_POINTER;
  for (LONG i = 0; i < times; i++) {
    BSTR text = SysAllocString(L"from the server");
    const HRESULT hr = ITcosCallback_Notify(callback, i + 1, text);
    SysFreeString(text);
    if (FAILED(hr)) return hr;
  }
  return S_OK;
}
static HRESULT WINAPI test_make(ITcosTest2 *me, ITcosTest **another) { (void)me; InterlockedIncrement(&g_calls); return make_test(&IID_ITcosTest, (void **)another); }
static HRESULT WINAPI test_turn(ITcosTest2 *me, VARIANT value, VARIANT *back) {
  (void)me;
  InterlockedIncrement(&g_calls);
  VariantInit(back);
  if (V_VT(&value) == VT_I4) { V_VT(back) = VT_BSTR; V_BSTR(back) = SysAllocString(V_I4(&value) == 7 ? L"seven" : L"a number"); return S_OK; }
  if (V_VT(&value) == VT_BSTR) { V_VT(back) = VT_I4; V_I4(back) = (LONG)SysStringLen(V_BSTR(&value)); return S_OK; }
  if (V_VT(&value) == VT_EMPTY) { V_VT(back) = VT_BOOL; V_BOOL(back) = VARIANT_TRUE; return S_OK; }
  if (V_VT(&value) == (VT_BYREF | VT_I4) && V_I4REF(&value)) { V_VT(back) = VT_I4; V_I4(back) = *V_I4REF(&value) * 2; return S_OK; }
  if (V_VT(&value) == (VT_ARRAY | VT_I4)) {      /* (the sum of a two-dimensional array of numbers) */
    LONG *numbers = NULL, total = 0;
    if (SafeArrayGetDim(V_ARRAY(&value)) != 2 || FAILED(SafeArrayAccessData(V_ARRAY(&value), (void **)&numbers))) return E_INVALIDARG;
    for (ULONG i = 0; i < V_ARRAY(&value)->rgsabound[0].cElements * V_ARRAY(&value)->rgsabound[1].cElements; i++) total += numbers[i];
    SafeArrayUnaccessData(V_ARRAY(&value));
    V_VT(back) = VT_I4;
    V_I4(back) = total;
    return S_OK;
  }
  if (V_VT(&value) == VT_DECIMAL) { V_VT(back) = VT_I4; return VarI4FromDec(&V_DECIMAL(&value), &V_I4(back)); }
  return DISP_E_TYPEMISMATCH;
}
static HRESULT WINAPI test_where(ITcosTest2 *me, LONG *process, BSTR *arguments) {
  (void)me;
  InterlockedIncrement(&g_calls);
  if (process) *process = (LONG)GetCurrentProcessId();
  if (arguments) *arguments = SysAllocString(g_arguments);
  return S_OK;
}
static HRESULT WINAPI test_fail(ITcosTest2 *me, LONG code) { (void)me; InterlockedIncrement(&g_calls); return (HRESULT)code; }
static HRESULT WINAPI test_quit(ITcosTest2 *me) { (void)me; SetEvent(g_quit); return S_OK; }
static HRESULT WINAPI test_count(ITcosTest2 *me, LONG *calls) { (void)me; *calls = InterlockedIncrement(&g_calls); return S_OK; }
static HRESULT WINAPI test_length(ITcosTest2 *me, LPWSTR text, LPWSTR none, LONG *length, LPWSTR *upper) {
  (void)me;
  if (!text || none) return E_INVALIDARG;
  *length = (LONG)wcslen(text);
  *upper = CoTaskMemAlloc((wcslen(text) + 1) * sizeof(WCHAR));
  if (!*upper) return E_OUTOFMEMORY;
  for (size_t i = 0; i <= wcslen(text); i++) (*upper)[i] = text[i] >= 'a' && text[i] <= 'z' ? (WCHAR)(text[i] - 32) : text[i];
  return S_OK;
}
/* ---- the object handed out as IDispatch: ITcosAuto, a dual interface ---------------------------------------------------------------------------------------- */

typedef struct Auto { ITcosAuto iface; LONG refs, value; } Auto;
static HRESULT WINAPI auto_qi(ITcosAuto *me, REFIID iid, void **out) {
  *out = NULL;
  if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IDispatch) && !IsEqualGUID(iid, &IID_ITcosAuto)) return E_NOINTERFACE;
  *out = me;
  ITcosAuto_AddRef(me);
  return S_OK;
}
static ULONG WINAPI auto_addref(ITcosAuto *me) { return (ULONG)InterlockedIncrement(&((Auto *)me)->refs); }
static ULONG WINAPI auto_release(ITcosAuto *me) {
  const LONG refs = InterlockedDecrement(&((Auto *)me)->refs);
  if (refs == 0) HeapFree(GetProcessHeap(), 0, me);
  return (ULONG)refs;
}
static HRESULT WINAPI auto_type_info_count(ITcosAuto *me, UINT *count) { (void)me; *count = 1; return S_OK; }
static HRESULT WINAPI auto_type_info(ITcosAuto *me, UINT index, LCID lcid, ITypeInfo **info) {
  ITypeLib *library = NULL;
  (void)me; (void)lcid;
  *info = NULL;
  if (index != 0) return DISP_E_BADINDEX;
  HRESULT hr = LoadRegTypeLib(&LIBID_TcosComTest, 1, 0, 0, &library);
  if (FAILED(hr)) return hr;
  hr = ITypeLib_GetTypeInfoOfGuid(library, &IID_ITcosAuto, info);
  ITypeLib_Release(library);
  return hr;
}
static HRESULT WINAPI auto_ids(ITcosAuto *me, REFIID iid, LPOLESTR *names, UINT count, LCID lcid, DISPID *ids) {
  static const WCHAR *const kNames[] = {L"Value", L"Join", L"Raise"};
  HRESULT hr = S_OK;
  (void)me; (void)lcid;
  if (!IsEqualGUID(iid, &IID_NULL)) return DISP_E_UNKNOWNINTERFACE;
  for (UINT i = 0; i < count; i++) {
    ids[i] = DISPID_UNKNOWN;
    for (int n = 0; n < 3; n++) if (names[i] && _wcsicmp(names[i], kNames[n]) == 0) ids[i] = n + 1;
    if (ids[i] == DISPID_UNKNOWN) hr = DISP_E_UNKNOWNNAME;
  }
  return hr;
}
static HRESULT WINAPI auto_get_value(ITcosAuto *me, LONG *value) { *value = ((Auto *)me)->value; return S_OK; }
static HRESULT WINAPI auto_put_value(ITcosAuto *me, LONG value) { ((Auto *)me)->value = value; return S_OK; }
static HRESULT WINAPI auto_join(ITcosAuto *me, BSTR first, BSTR *second, VARIANT *third, BSTR *joined) {
  WCHAR text[200];
  (void)me;
  if (!second || !third || !joined) return E_POINTER;
  swprintf(text, 200, L"%ls+%ls", first ? first : L"", *second ? *second : L"");
  *joined = SysAllocString(text);
  SysFreeString(*second);
  *second = SysAllocString(L"changed");
  VariantClear(third);
  V_VT(third) = VT_I4;
  V_I4(third) = 42;
  return *joined && *second ? S_OK : E_OUTOFMEMORY;
}
static HRESULT WINAPI auto_raise(ITcosAuto *me, LONG code) { (void)me; return (HRESULT)code; }
static HRESULT WINAPI auto_invoke(ITcosAuto *me, DISPID id, REFIID iid, LCID lcid, WORD flags, DISPPARAMS *params, VARIANT *result, EXCEPINFO *exception, UINT *argument_error) {
  (void)lcid;
  if (!IsEqualGUID(iid, &IID_NULL)) return DISP_E_UNKNOWNINTERFACE;
  if (id == 1 && (flags & DISPATCH_PROPERTYGET) && params->cArgs == 0) {
    if (!result) return E_INVALIDARG;
    V_VT(result) = VT_I4;
    return auto_get_value(me, &V_I4(result));
  }
  if (id == 1 && (flags & DISPATCH_PROPERTYPUT)) {
    if (params->cArgs != 1 || params->cNamedArgs != 1 || params->rgdispidNamedArgs[0] != DISPID_PROPERTYPUT) return DISP_E_BADPARAMCOUNT;
    if (V_VT(&params->rgvarg[0]) != VT_I4) { if (argument_error) *argument_error = 0; return DISP_E_TYPEMISMATCH; }
    return auto_put_value(me, V_I4(&params->rgvarg[0]));
  }
  if (id == 2 && (flags & DISPATCH_METHOD)) {      /* (arguments come last first) */
    if (params->cArgs != 3) return DISP_E_BADPARAMCOUNT;
    if (V_VT(&params->rgvarg[2]) != VT_BSTR) { if (argument_error) *argument_error = 2; return DISP_E_TYPEMISMATCH; }
    if (V_VT(&params->rgvarg[1]) != (VT_BYREF | VT_BSTR)) { if (argument_error) *argument_error = 1; return DISP_E_TYPEMISMATCH; }
    if (V_VT(&params->rgvarg[0]) != (VT_BYREF | VT_VARIANT)) { if (argument_error) *argument_error = 0; return DISP_E_TYPEMISMATCH; }
    BSTR joined = NULL;
    const HRESULT hr = auto_join(me, V_BSTR(&params->rgvarg[2]), V_BSTRREF(&params->rgvarg[1]), V_VARIANTREF(&params->rgvarg[0]), &joined);
    if (SUCCEEDED(hr) && result) { V_VT(result) = VT_BSTR; V_BSTR(result) = joined; }
    else SysFreeString(joined);
    return hr;
  }
  if (id == 3 && (flags & DISPATCH_METHOD)) {
    if (params->cArgs != 1 || V_VT(&params->rgvarg[0]) != VT_I4) return DISP_E_BADPARAMCOUNT;
    if (exception) {
      memset(exception, 0, sizeof(*exception));
      exception->scode = V_I4(&params->rgvarg[0]);
      exception->bstrSource = SysAllocString(L"TcosAuto");
      exception->bstrDescription = SysAllocString(L"raised");
    }
    return DISP_E_EXCEPTION;
  }
  return DISP_E_MEMBERNOTFOUND;
}
static const ITcosAutoVtbl g_auto_vtbl = {auto_qi, auto_addref, auto_release, auto_type_info_count, auto_type_info, auto_ids, auto_invoke, auto_get_value, auto_put_value,
                                          auto_join, auto_raise};

static HRESULT WINAPI test_automation(ITcosTest2 *me, IDispatch **object) {
  (void)me;
  InterlockedIncrement(&g_calls);
  Auto *a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a));
  *object = NULL;
  if (!a) return E_OUTOFMEMORY;
  a->iface.lpVtbl = (ITcosAutoVtbl *)&g_auto_vtbl;
  a->refs = 1;
  *object = (IDispatch *)&a->iface;
  return S_OK;
}
static HRESULT WINAPI test_floats(ITcosTest2 *me, double a, float b, double c, float d, double e, double *sum, float *half) {
  (void)me;
  *sum = a + b + c + d + e;
  *half = (float)(*sum / 2);
  return S_OK;
}
static HRESULT WINAPI test_pointer(ITcosTest2 *me, ULONG_PTR value, ULONG_PTR *back) { (void)me; *back = value + 1; return S_OK; }
static HRESULT WINAPI test_lengths(ITcosTest2 *me, SAFEARRAY *words, SAFEARRAY **lengths) {
  LONG lower = 0, upper = -1;
  BSTR *text = NULL;
  LONG *out = NULL;
  VARTYPE vt = VT_EMPTY;
  (void)me;
  *lengths = NULL;
  if (!words || SafeArrayGetDim(words) != 1 || FAILED(SafeArrayGetVartype(words, &vt)) || vt != VT_BSTR) return E_INVALIDARG;
  SafeArrayGetLBound(words, 1, &lower);
  SafeArrayGetUBound(words, 1, &upper);
  SAFEARRAYBOUND bound = {(ULONG)(upper - lower + 1), lower};
  *lengths = SafeArrayCreate(VT_I4, 1, &bound);
  if (!*lengths) return E_OUTOFMEMORY;
  SafeArrayAccessData(words, (void **)&text);
  SafeArrayAccessData(*lengths, (void **)&out);
  for (ULONG i = 0; i < bound.cElements; i++) out[i] = (LONG)SysStringLen(text[i]);
  SafeArrayUnaccessData(*lengths);
  SafeArrayUnaccessData(words);
  return S_OK;
}
static HRESULT WINAPI test_money(ITcosTest2 *me, DECIMAL value, DECIMAL *sum) {
  DECIMAL added;
  (void)me;
  const HRESULT hr = VarDecAdd(&value, sum, &added);
  if (SUCCEEDED(hr)) *sum = added;
  return hr;
}
/* rpcrt4's view of the call, found at run time (the program links no rpcrt4.lib). */
typedef LONG(WINAPI *OpenClientProcess)(void *binding, ULONG access, void **process);
typedef LONG(WINAPI *InqCallAttributes)(void *binding, void *attributes);
static FARPROC rpcrt4_function(const char *name) { return GetProcAddress(LoadLibraryA("rpcrt4.dll"), name); }
static HRESULT WINAPI test_caller(ITcosTest2 *me, LONG *pid, LONG *level, LONG *impersonation, LONG *seen, BSTR *user) {
  static const SECURITY_IMPERSONATION_LEVEL kLevels[5] = {SecurityIdentification, SecurityAnonymous, SecurityIdentification, SecurityImpersonation, SecurityDelegation};
  IServerSecurity *security = NULL;
  DWORD authn = 0, authz = 0, got_level = 0, got_impersonation = 0, caps = 0;
  OLECHAR *server = NULL;
  void *privs = NULL;
  (void)me;
  *pid = *level = *impersonation = *seen = 0;
  *user = NULL;
  HRESULT hr = CoGetCallContext(&IID_IServerSecurity, (void **)&security);
  if (FAILED(hr)) return hr;
  hr = IServerSecurity_QueryBlanket(security, &authn, &authz, &server, &got_level, &got_impersonation, &privs, &caps);
  if (FAILED(hr)) { IServerSecurity_Release(security); return hr; }
  *level = (LONG)got_level;
  *impersonation = (LONG)got_impersonation;
  if (authn == RPC_C_AUTHN_WINNT && authz == RPC_C_AUTHZ_NONE) *seen |= 1;
  if (privs) *user = SysAllocString((const OLECHAR *)privs);
  CoTaskMemFree(server);
  /* Impersonation: the thread has the caller's token, at the level the caller allowed, and is itself again afterwards. */
  /* (when a step fails, bits 8-12 say which and the high half the error) */
  const BOOL before = IServerSecurity_IsImpersonating(security);
  const HRESULT impersonated = before ? E_UNEXPECTED : CoImpersonateClient();
  if (impersonated != S_OK) *seen |= 0x100 | (LONG)((impersonated & 0xFFFF) << 16);
  else if (!IServerSecurity_IsImpersonating(security)) *seen |= 0x200;
  else {
    HANDLE token = NULL;
    SECURITY_IMPERSONATION_LEVEL token_level = SecurityAnonymous;
    DWORD n = 0;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token)) {
      *seen |= 0x400 | (LONG)((GetLastError() & 0xFFFF) << 16);
    } else {
      if (!GetTokenInformation(token, TokenImpersonationLevel, &token_level, sizeof(token_level), &n)) *seen |= 0x800 | (LONG)((GetLastError() & 0xFFFF) << 16);
      else if (got_impersonation <= 4 && token_level == kLevels[got_impersonation]) *seen |= 2;
      else *seen |= 0x1000 | (LONG)(token_level << 16);
      CloseHandle(token);
    }
    token = NULL;
    if (CoRevertToSelf() == S_OK && !IServerSecurity_IsImpersonating(security) && !OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) &&
        GetLastError() == ERROR_NO_TOKEN)
      *seen |= 4;
    if (token) CloseHandle(token);
  }
  /* rpcrt4: the calling process, and the call's attributes (ITcosTest2::Caller is slot 19). */
  OpenClientProcess open_client = (OpenClientProcess)rpcrt4_function("I_RpcOpenClientProcess");
  InqCallAttributes inquire = (InqCallAttributes)rpcrt4_function("RpcServerInqCallAttributesW");
  HANDLE process = NULL;
  if (open_client && open_client(NULL, PROCESS_QUERY_LIMITED_INFORMATION, (void **)&process) == RPC_S_OK && process) {
    *pid = (LONG)GetProcessId(process);
    CloseHandle(process);
  }
  RPC_CALL_ATTRIBUTES_V2_W attributes;
  WCHAR client[256];
  memset(&attributes, 0, sizeof(attributes));
  attributes.Version = 2;
  attributes.Flags = RPC_QUERY_CLIENT_PID | RPC_QUERY_CLIENT_PRINCIPAL_NAME;
  attributes.ClientPrincipalName = client;
  attributes.ClientPrincipalNameBufferLength = 1;      /* (too small: the length it needs comes back) */
  if (inquire && inquire(NULL, &attributes) == ERROR_MORE_DATA && attributes.ClientPrincipalNameBufferLength > 2 && attributes.ClientPrincipalNameBufferLength <= sizeof(client)) {
    if (inquire(NULL, &attributes) == RPC_S_OK && (DWORD)(ULONG_PTR)attributes.ClientPID == (DWORD)*pid && attributes.AuthenticationLevel == got_level &&
        attributes.AuthenticationService == RPC_C_AUTHN_WINNT && IsEqualGUID(&attributes.InterfaceUuid, &IID_ITcosTest2) && attributes.OpNum == 19 &&
        privs && wcscmp(client, (const WCHAR *)privs) == 0)
      *seen |= 8;
  }
  IServerSecurity_Release(security);
  return S_OK;
}
static const ITcosTest2Vtbl g_test_vtbl = {test_qi, test_addref, test_release, test_add, test_echo, test_big, test_call_back, test_make, test_turn, test_where, test_fail, test_quit, test_count, test_length,
                                           test_automation, test_floats, test_pointer, test_lengths, test_money, test_caller};

static HRESULT make_test(REFIID iid, void **out) {
  Test *t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
  *out = NULL;
  if (!t) return E_OUTOFMEMORY;
  t->iface.lpVtbl = (ITcosTest2Vtbl *)&g_test_vtbl;
  t->refs = 1;
  InterlockedIncrement(&g_objects);
  const HRESULT hr = ITcosTest2_QueryInterface(&t->iface, iid, out);
  ITcosTest2_Release(&t->iface);
  return hr;
}

static HRESULT WINAPI factory_qi(IClassFactory *me, REFIID iid, void **out) {
  *out = NULL;
  if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IClassFactory)) return E_NOINTERFACE;
  *out = me;
  return S_OK;
}
static ULONG WINAPI factory_addref(IClassFactory *me) { (void)me; return 2; }
static ULONG WINAPI factory_release(IClassFactory *me) { (void)me; return 1; }
static HRESULT WINAPI factory_create(IClassFactory *me, IUnknown *outer, REFIID iid, void **out) { (void)me; return outer ? CLASS_E_NOAGGREGATION : make_test(iid, out); }
static HRESULT WINAPI factory_lock(IClassFactory *me, BOOL lock) { (void)me; (void)lock; return S_OK; }
static const IClassFactoryVtbl g_factory_vtbl = {factory_qi, factory_addref, factory_release, factory_create, factory_lock};
static IClassFactory g_factory = {(IClassFactoryVtbl *)&g_factory_vtbl};

/* Serves `clsid` until a client says to quit. */
static int serve(REFCLSID clsid) {
  DWORD cookie = 0;
  g_quit = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return 3;
  /* (held back and then resumed, as a server with several classes does) */
  if (FAILED(CoRegisterClassObject(clsid, (IUnknown *)&g_factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE | REGCLS_SUSPENDED, &cookie)) || FAILED(CoResumeClassObjects())) return 4;
  WaitForSingleObject(g_quit, 60000);
  Sleep(200);      /* (the call that said so gets its answer) */
  CoRevokeClassObject(cookie);
  CoUninitialize();
  return 0;
}

/* ---- the service ---------------------------------------------------------------------------------------------------------------------------------------------- */

static SERVICE_STATUS_HANDLE g_status_handle;
static void report(DWORD state) {
  SERVICE_STATUS status;
  memset(&status, 0, sizeof(status));
  status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  status.dwCurrentState = state;
  status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP : 0;
  SetServiceStatus(g_status_handle, &status);
}
static DWORD WINAPI service_control(DWORD control, DWORD type, LPVOID data, LPVOID context) {
  (void)type; (void)data; (void)context;
  if (control == SERVICE_CONTROL_STOP && g_quit) SetEvent(g_quit);
  return NO_ERROR;
}
static void WINAPI service_main(DWORD argc, LPWSTR *argv) {
  g_status_handle = RegisterServiceCtrlHandlerExW(L"", service_control, NULL);      /* (a service with a process of its own need not say its name: Chromium's do not) */
  for (DWORD i = 1; i < argc; i++) {      /* (the class's ServiceParameters arrive as the service's arguments) */
    if (i > 1) wcscat(g_arguments, L" ");
    wcsncat(g_arguments, argv[i], 60);
  }
  report(SERVICE_RUNNING);
  serve(&CLSID_TcosServiceTest);
  report(SERVICE_STOPPED);
}

/* ---- the client ----------------------------------------------------------------------------------------------------------------------------------------------- */

static LONG g_notified, g_notify_sum, g_notify_thread_other;
static DWORD g_main_thread;
static HRESULT WINAPI callback_qi(ITcosCallback *me, REFIID iid, void **out) {
  *out = NULL;
  if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_ITcosCallback)) return E_NOINTERFACE;
  *out = me;
  return S_OK;
}
static ULONG WINAPI callback_addref(ITcosCallback *me) { (void)me; return 2; }
static ULONG WINAPI callback_release(ITcosCallback *me) { (void)me; return 1; }
static HRESULT WINAPI callback_notify(ITcosCallback *me, LONG value, BSTR text) {
  (void)me;
  InterlockedIncrement(&g_notified);
  InterlockedExchangeAdd(&g_notify_sum, value);
  if (GetCurrentThreadId() != g_main_thread) InterlockedIncrement(&g_notify_thread_other);
  return text && wcscmp(text, L"from the server") == 0 ? S_OK : E_INVALIDARG;
}
static const ITcosCallbackVtbl g_callback_vtbl = {callback_qi, callback_addref, callback_release, callback_notify};
static ITcosCallback g_callback = {(ITcosCallbackVtbl *)&g_callback_vtbl};

/* `view`: 0 (this program's view of the registry), or KEY_WOW64_32KEY / KEY_WOW64_64KEY. */
static BOOL set_key_in(HKEY root, const WCHAR *path, const WCHAR *name, const WCHAR *value, REGSAM view) {
  HKEY key;
  if (RegCreateKeyExW(root, path, 0, NULL, 0, KEY_WRITE | view, NULL, &key, NULL) != ERROR_SUCCESS) return FALSE;
  const LONG r = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(WCHAR)));
  RegCloseKey(key);
  return r == ERROR_SUCCESS;
}
static BOOL set_key(HKEY root, const WCHAR *path, const WCHAR *name, const WCHAR *value) { return set_key_in(root, path, name, value, 0); }

/* What an installer of these classes would write: where the servers are, and how the interfaces travel. */
static BOOL register_everything(const WCHAR *self, const WCHAR *cross) {
  WCHAR path[200], value[MAX_PATH + 40], clsid[40], service_clsid[40], library[40], appid[] = L"{7C051A12-5C0D-4E57-9A52-544353434F01}";
  static const GUID *const kInterfaces[] = {&IID_ITcosCallback, &IID_ITcosTest, &IID_ITcosTest2, &IID_ITcosAuto};
  BOOL ok = TRUE;
  StringFromGUID2(&CLSID_TcosTest, clsid, 40);
  StringFromGUID2(&CLSID_TcosServiceTest, service_clsid, 40);
  StringFromGUID2(&LIBID_TcosComTest, library, 40);
  swprintf(path, 200, L"Software\\Classes\\CLSID\\%ls\\LocalServer32", clsid);
  swprintf(value, MAX_PATH + 40, L"\"%ls\" -Embedding", self);
  ok &= set_key(HKEY_LOCAL_MACHINE, path, NULL, value);
  swprintf(path, 200, L"Software\\Classes\\CLSID\\%ls", service_clsid);
  ok &= set_key(HKEY_LOCAL_MACHINE, path, L"AppID", appid);
  swprintf(path, 200, L"Software\\Classes\\AppID\\%ls", appid);
  ok &= set_key(HKEY_LOCAL_MACHINE, path, L"LocalService", SERVICE_NAME) && set_key(HKEY_LOCAL_MACHINE, path, L"ServiceParameters", L"--from-com second");
  /* (Interface is redirected on 64-bit Windows: with a 32-bit server, an installer writes the interfaces into the 32-bit view too, which is where that server's
   * universal marshaler looks) */
  static const REGSAM kViews[] = {0, KEY_WOW64_32KEY};
  for (int v = 0; v < (sizeof(void *) == 8 ? 2 : 1); v++) {
    for (int i = 0; i < 4; i++) {
      WCHAR iid[40];
      StringFromGUID2(kInterfaces[i], iid, 40);
      swprintf(path, 200, L"Software\\Classes\\Interface\\%ls\\ProxyStubClsid32", iid);
      ok &= set_key_in(HKEY_LOCAL_MACHINE, path, NULL, L"{00020424-0000-0000-C000-000000000046}", kViews[v]);
      swprintf(path, 200, L"Software\\Classes\\Interface\\%ls\\TypeLib", iid);
      ok &= set_key_in(HKEY_LOCAL_MACHINE, path, NULL, library, kViews[v]) && set_key_in(HKEY_LOCAL_MACHINE, path, L"Version", L"1.0", kViews[v]);
    }
  }
  swprintf(path, 200, L"Software\\Classes\\TypeLib\\%ls\\1.0\\0\\win%d", library, (int)sizeof(void *) * 8);
  ok &= set_key(HKEY_LOCAL_MACHINE, path, NULL, self);
#ifdef _WIN64
  /* The class the 32-bit com32.exe beside this program serves, and that program's type library (win32: the one a 32-bit process reads). */
  if (cross && *cross) {
    StringFromGUID2(&CLSID_TcosCrossTest, clsid, 40);
    swprintf(path, 200, L"Software\\Classes\\CLSID\\%ls\\LocalServer32", clsid);
    swprintf(value, MAX_PATH + 40, L"\"%ls\" -Embedding cross", cross);
    ok &= set_key(HKEY_LOCAL_MACHINE, path, NULL, value);
    swprintf(path, 200, L"Software\\Classes\\TypeLib\\%ls\\1.0\\0\\win32", library);
    ok &= set_key(HKEY_LOCAL_MACHINE, path, NULL, cross);
  }
#endif
  /* The service. */
  SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
  swprintf(value, MAX_PATH + 40, L"\"%ls\" service", self);
  SC_HANDLE service = manager ? CreateServiceW(manager, SERVICE_NAME, SERVICE_NAME, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, value, NULL, NULL,
                                               NULL, NULL, NULL) : NULL;
  if (!service && manager && GetLastError() == ERROR_SERVICE_EXISTS) {
    /* (one made by an earlier run, perhaps of the other kind of this program, which the image kept: it is made this program's) */
    service = OpenServiceW(manager, SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (service && !ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, value, NULL, NULL, NULL, NULL, NULL, NULL)) {
      CloseServiceHandle(service);
      service = NULL;
    }
  }
  ok &= service != NULL;
  if (service) CloseServiceHandle(service);
  if (manager) CloseServiceHandle(manager);
  return ok;
}

/* An object handed out as IDispatch, its dual interface and IDispatch's own methods; floating point, pointer-sized numbers, arrays and decimals. */
static void test_dispatch(IDispatch *dispatch) {
  char what[200];
  ITcosAuto *autom = NULL;
  ITypeInfo *info = NULL;
  TYPEATTR *attributes = NULL;
  LONG value = 0;
  UINT count = 0, argument_error = 77;
  HRESULT hr = IDispatch_QueryInterface(dispatch, &IID_ITcosAuto, (void **)&autom);
  sprintf(what, "the IDispatch asked for its dual interface (0x%08lx)", (unsigned long)hr);
  check(hr == S_OK && autom != NULL, what);
  if (autom) {
    check(ITcosAuto_put_Value(autom, 7) == S_OK && ITcosAuto_get_Value(autom, &value) == S_OK && value == 7, "a property set and read through the virtual table");
    BSTR first = SysAllocString(L"a"), second = SysAllocString(L"b"), joined = NULL;
    VARIANT third;
    VariantInit(&third);
    V_VT(&third) = VT_I2;
    V_I2(&third) = 5;
    hr = ITcosAuto_Join(autom, first, &second, &third, &joined);
    check(hr == S_OK && joined && wcscmp(joined, L"a+b") == 0 && second && wcscmp(second, L"changed") == 0 && V_VT(&third) == VT_I4 && V_I4(&third) == 42,
          "[in, out] BSTR and VARIANT come back changed");
    SysFreeString(first);
    SysFreeString(second);
    SysFreeString(joined);
    ITcosAuto_Release(autom);
  }
  check(IDispatch_GetTypeInfoCount(dispatch, &count) == S_OK && count == 1, "IDispatch::GetTypeInfoCount across processes");
  hr = IDispatch_GetTypeInfo(dispatch, 0, 0, &info);
  check(hr == S_OK && info && SUCCEEDED(ITypeInfo_GetTypeAttr(info, &attributes)) && IsEqualGUID(&attributes->guid, &IID_ITcosAuto), "IDispatch::GetTypeInfo gives the interface's type information");
  if (attributes) ITypeInfo_ReleaseTypeAttr(info, attributes);
  if (info) ITypeInfo_Release(info);
  check(IDispatch_GetTypeInfo(dispatch, 1, 0, &info) == DISP_E_BADINDEX && info == NULL, "and the object's own error for a bad index");
  LPOLESTR names[2] = {(LPOLESTR)L"join", (LPOLESTR)L"Nope"};
  DISPID ids[2] = {0, 0};
  hr = IDispatch_GetIDsOfNames(dispatch, &IID_NULL, names, 2, 0, ids);
  check(hr == DISP_E_UNKNOWNNAME && ids[0] == 2 && ids[1] == DISPID_UNKNOWN, "IDispatch::GetIDsOfNames, a known name and an unknown one");

  /* Invoke: a property put with its named argument, and read back. */
  VARIANT argument, result;
  DISPID put = DISPID_PROPERTYPUT;
  DISPPARAMS params = {&argument, &put, 1, 1};
  VariantInit(&argument);
  V_VT(&argument) = VT_I4;
  V_I4(&argument) = 9;
  check(IDispatch_Invoke(dispatch, 1, &IID_NULL, 0, DISPATCH_PROPERTYPUT, &params, NULL, NULL, NULL) == S_OK, "IDispatch::Invoke puts a property");
  DISPPARAMS none = {NULL, NULL, 0, 0};
  VariantInit(&result);
  hr = IDispatch_Invoke(dispatch, 1, &IID_NULL, 0, DISPATCH_PROPERTYGET, &none, &result, NULL, NULL);
  check(hr == S_OK && V_VT(&result) == VT_I4 && V_I4(&result) == 9, "and gets it");
  V_VT(&argument) = VT_BSTR;
  V_BSTR(&argument) = SysAllocString(L"nine");
  hr = IDispatch_Invoke(dispatch, 1, &IID_NULL, 0, DISPATCH_PROPERTYPUT, &params, NULL, NULL, &argument_error);
  check(hr == DISP_E_TYPEMISMATCH && argument_error == 0, "a wrong argument: DISP_E_TYPEMISMATCH and which one");
  VariantClear(&argument);

  /* Invoke with arguments by reference, which come back changed. */
  VARIANT arguments[3], inner;
  BSTR by_reference = SysAllocString(L"y");
  VariantInit(&inner);
  V_VT(&arguments[2]) = VT_BSTR;
  V_BSTR(&arguments[2]) = SysAllocString(L"x");
  V_VT(&arguments[1]) = VT_BYREF | VT_BSTR;
  V_BSTRREF(&arguments[1]) = &by_reference;
  V_VT(&arguments[0]) = VT_BYREF | VT_VARIANT;
  V_VARIANTREF(&arguments[0]) = &inner;
  DISPPARAMS three = {arguments, NULL, 3, 0};
  VariantInit(&result);
  hr = IDispatch_Invoke(dispatch, 2, &IID_NULL, 0, DISPATCH_METHOD, &three, &result, NULL, NULL);
  sprintf(what, "IDispatch::Invoke with a BSTR and a VARIANT by reference (0x%08lx)", (unsigned long)hr);
  check(hr == S_OK && V_VT(&result) == VT_BSTR && wcscmp(V_BSTR(&result), L"x+y") == 0 && by_reference && wcscmp(by_reference, L"changed") == 0 &&
        V_VT(&inner) == VT_I4 && V_I4(&inner) == 42, what);
  VariantClear(&result);
  VariantClear(&arguments[2]);
  SysFreeString(by_reference);

  /* An exception. */
  EXCEPINFO exception;
  V_VT(&argument) = VT_I4;
  V_I4(&argument) = (LONG)0x80041234;
  DISPPARAMS one = {&argument, NULL, 1, 0};
  memset(&exception, 0xCC, sizeof(exception));
  hr = IDispatch_Invoke(dispatch, 3, &IID_NULL, 0, DISPATCH_METHOD, &one, NULL, &exception, NULL);
  check(hr == DISP_E_EXCEPTION && exception.scode == (SCODE)0x80041234 && exception.bstrDescription && wcscmp(exception.bstrDescription, L"raised") == 0 &&
        exception.bstrSource && wcscmp(exception.bstrSource, L"TcosAuto") == 0 && exception.pfnDeferredFillIn == NULL, "DISP_E_EXCEPTION with its EXCEPINFO");
  SysFreeString(exception.bstrSource);
  SysFreeString(exception.bstrDescription);
  SysFreeString(exception.bstrHelpFile);
  check(IDispatch_Invoke(dispatch, 99, &IID_NULL, 0, DISPATCH_METHOD, &none, NULL, NULL, NULL) == DISP_E_MEMBERNOTFOUND, "a member the object does not have");
}

/* The security of calls: a proxy's own IClientSecurity and IMultiQI, the blanket of each interface going with its calls, what the server sees of its caller. */
static void test_security(ITcosTest2 *test) {
  char what[200];
  DWORD authn = 0, authz = 0, level = 0, impersonation = 0, caps = 0;
  OLECHAR *server = (OLECHAR *)1;
  LONG pid = 0, got_level = 0, got_impersonation = 0, seen = 0;
  BSTR user = NULL;
  IClientSecurity *client_security = NULL;
  HRESULT hr = ITcosTest2_QueryInterface(test, &IID_IClientSecurity, (void **)&client_security);
  check(hr == S_OK && client_security, "a proxy has IClientSecurity (its own, not the object's)");
  if (client_security) IClientSecurity_Release(client_security);
  hr = CoQueryProxyBlanket((IUnknown *)test, &authn, &authz, &server, &level, &impersonation, NULL, &caps);
  sprintf(what, "the blanket a proxy starts with (0x%08lx: %lu, %lu, level %lu, impersonation %lu)", (unsigned long)hr, authn, authz, level, impersonation);
  check(hr == S_OK && authn == RPC_C_AUTHN_WINNT && authz == RPC_C_AUTHZ_NONE && !server && level == RPC_C_AUTHN_LEVEL_CONNECT && impersonation == RPC_C_IMP_LEVEL_IDENTIFY, what);

  hr = ITcosTest2_Caller(test, &pid, &got_level, &got_impersonation, &seen, &user);
  sprintf(what, "the server sees its caller: process, level, impersonation, user (0x%08lx, %ld, %ld, %ld, seen %lx)", (unsigned long)hr, pid, got_level,
          got_impersonation, seen);
  check(hr == S_OK && (DWORD)pid == GetCurrentProcessId() && got_level == RPC_C_AUTHN_LEVEL_CONNECT && got_impersonation == RPC_C_IMP_LEVEL_IDENTIFY && seen == 15 && user &&
        SysStringLen(user) > 2, what);
  SysFreeString(user);
  user = NULL;

  /* As Chrome sets it on its elevation service. */
  hr = CoSetProxyBlanket((IUnknown *)test, RPC_C_AUTHN_DEFAULT, RPC_C_AUTHZ_DEFAULT, COLE_DEFAULT_PRINCIPAL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL,
                         EOAC_DYNAMIC_CLOAKING);
  check(hr == S_OK, "CoSetProxyBlanket");
  hr = CoQueryProxyBlanket((IUnknown *)test, &authn, NULL, NULL, &level, &impersonation, NULL, &caps);
  check(hr == S_OK && authn == RPC_C_AUTHN_WINNT && level == RPC_C_AUTHN_LEVEL_PKT_PRIVACY && impersonation == RPC_C_IMP_LEVEL_IMPERSONATE && caps == EOAC_DYNAMIC_CLOAKING,
        "CoQueryProxyBlanket gives it back");
  hr = ITcosTest2_Caller(test, &pid, &got_level, &got_impersonation, &seen, &user);
  sprintf(what, "and the server sees it, and impersonates at that level (0x%08lx, %ld, %ld, seen %lx)", (unsigned long)hr, got_level, got_impersonation, seen);
  check(hr == S_OK && got_level == RPC_C_AUTHN_LEVEL_PKT_PRIVACY && got_impersonation == RPC_C_IMP_LEVEL_IMPERSONATE && seen == 15, what);
  SysFreeString(user);
  user = NULL;
  check(CoSetProxyBlanket((IUnknown *)test, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, 7, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE) == E_INVALIDARG,
        "a level that does not exist is refused");

  /* A copy has a blanket of its own. */
  IUnknown *copy = NULL;
  hr = CoCopyProxy((IUnknown *)test, &copy);
  check(hr == S_OK && copy && copy != (IUnknown *)test, "CoCopyProxy");
  if (copy) {
    hr = CoSetProxyBlanket(copy, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT, RPC_C_IMP_LEVEL_DELEGATE, NULL, EOAC_NONE);
    LONG copy_level = 0, copy_impersonation = 0;
    const HRESULT called = ITcosTest2_Caller((ITcosTest2 *)copy, &pid, &copy_level, &copy_impersonation, &seen, &user);
    SysFreeString(user);
    user = NULL;
    const HRESULT queried = CoQueryProxyBlanket((IUnknown *)test, NULL, NULL, NULL, &level, NULL, NULL, NULL);
    check(hr == S_OK && called == S_OK && copy_level == RPC_C_AUTHN_LEVEL_PKT && copy_impersonation == RPC_C_IMP_LEVEL_DELEGATE && seen == 15 && queried == S_OK &&
          level == RPC_C_AUTHN_LEVEL_PKT_PRIVACY, "the copy's calls go with its own blanket, the original keeps its");
    IUnknown_Release(copy);
  }
  check(CoCopyProxy((IUnknown *)test, NULL) == E_INVALIDARG, "CoCopyProxy without a place for the copy");

  /* IMultiQI. */
  IMultiQI *multi = NULL;
  hr = ITcosTest2_QueryInterface(test, &IID_IMultiQI, (void **)&multi);
  check(hr == S_OK && multi, "a proxy has IMultiQI");
  if (multi) {
    MULTI_QI asked[2] = {{&IID_ITcosTest, NULL, 0}, {&IID_IPersist, NULL, 0}};
    hr = IMultiQI_QueryMultipleInterfaces(multi, 2, asked);
    check(hr == CO_S_NOTALLINTERFACES && asked[0].hr == S_OK && asked[0].pItf && asked[1].hr == E_NOINTERFACE && !asked[1].pItf,
          "QueryMultipleInterfaces: one the object has, one it has not");
    if (asked[0].pItf) IUnknown_Release(asked[0].pItf);
    IMultiQI_Release(multi);
  }

  /* Outside a call there is no call context. */
  IServerSecurity *none = (IServerSecurity *)1;
  check(CoGetCallContext(&IID_IServerSecurity, (void **)&none) == RPC_E_CALL_COMPLETE && !none, "CoGetCallContext outside a call");
  check(CoImpersonateClient() == RPC_E_CALL_COMPLETE, "CoImpersonateClient outside a call");
  OpenClientProcess open_client = (OpenClientProcess)rpcrt4_function("I_RpcOpenClientProcess");
  HANDLE process = NULL;
  check(open_client && open_client(NULL, PROCESS_QUERY_LIMITED_INFORMATION, (void **)&process) == RPC_S_NO_CALL_ACTIVE && !process,
        "I_RpcOpenClientProcess outside a call");
}

static void test_more(ITcosTest2 *test, BOOL server32) {
  char what[200];
  IDispatch *dispatch = NULL;
  HRESULT hr = ITcosTest2_Automation(test, &dispatch);
  sprintf(what, "a method gives an object as IDispatch (0x%08lx)", (unsigned long)hr);
  check(hr == S_OK && dispatch != NULL, what);
  if (dispatch) {
    test_dispatch(dispatch);
    IDispatch_Release(dispatch);
  }

  double sum = 0;
  float half = 0;
  hr = ITcosTest2_Floats(test, 1.5, 2.25f, 3.0, 0.5f, 10.0, &sum, &half);
  sprintf(what, "floating point arguments, in registers and on the stack, and results (0x%08lx, %g, %g)", (unsigned long)hr, sum, (double)half);
  check(hr == S_OK && sum == 17.25 && half == 8.625f, what);

  ULONG_PTR back = 0;
  const ULONG_PTR big = sizeof(void *) == 8 && !server32 ? (ULONG_PTR)0x123456789ABCull : (ULONG_PTR)0x76543210u;
  hr = ITcosTest2_Pointer(test, big, &back);
  sprintf(what, "numbers as wide as a pointer, or a refusal where the two type libraries disagree (0x%08lx, 0x%llx)", (unsigned long)hr, (unsigned long long)back);
  if (sizeof(void *) == 8 && server32) {
    /* (widl writes ULONG_PTR as VT_UI8 into a 64-bit type library and as VT_UI4 into a 32-bit one, and each side reads its own, as on Windows: the 32-bit
     * server would read the arguments differently. The call is refused rather than made with them misread.) */
    check(hr == RPC_E_INVALID_DATAPACKET && back == 0, what);
  } else {
    check(hr == S_OK && back == big + 1, what);
  }

  SAFEARRAYBOUND bound = {3, 1};
  SAFEARRAY *words = SafeArrayCreate(VT_BSTR, 1, &bound), *lengths = NULL;
  LONG index = 1, length = 0, lower = 0;
  static const WCHAR *const kWords[3] = {L"a", L"bb", L"ccc"};
  for (int i = 0; i < 3; i++, index++) {
    BSTR word = SysAllocString(kWords[i]);
    SafeArrayPutElement(words, &index, word);
    SysFreeString(word);
  }
  hr = ITcosTest2_Lengths(test, words, &lengths);
  BOOL right = hr == S_OK && lengths && SafeArrayGetDim(lengths) == 1 && SafeArrayGetLBound(lengths, 1, &lower) == S_OK && lower == 1;
  for (index = 1; right && index <= 3; index++) right = SafeArrayGetElement(lengths, &index, &length) == S_OK && length == index;
  sprintf(what, "a SAFEARRAY of strings there and one of numbers back, bounds kept (0x%08lx)", (unsigned long)hr);
  check(right, what);
  SafeArrayDestroy(words);
  if (lengths) SafeArrayDestroy(lengths);

  DECIMAL value, total, expected;
  VarDecFromR8(12.5, &value);
  VarDecFromI4(1, &total);
  VarDecFromR8(13.5, &expected);
  hr = ITcosTest2_Money(test, value, &total);
  check(hr == S_OK && VarDecCmp(&total, &expected) == VARCMP_EQ, "DECIMAL by value and [in, out]");

  /* VARIANTs with an array, a value by reference, a DECIMAL. */
  VARIANT v, turned;
  SAFEARRAYBOUND bounds[2] = {{2, 0}, {3, 5}};
  LONG *numbers = NULL;
  VariantInit(&v);
  VariantInit(&turned);
  V_VT(&v) = VT_ARRAY | VT_I4;
  V_ARRAY(&v) = SafeArrayCreate(VT_I4, 2, bounds);
  SafeArrayAccessData(V_ARRAY(&v), (void **)&numbers);
  for (int i = 0; i < 6; i++) numbers[i] = i + 1;
  SafeArrayUnaccessData(V_ARRAY(&v));
  hr = ITcosTest2_Turn(test, v, &turned);
  check(hr == S_OK && V_VT(&turned) == VT_I4 && V_I4(&turned) == 21, "a VARIANT holding a two-dimensional SAFEARRAY");
  VariantClear(&v);
  LONG referred = 21;
  V_VT(&v) = VT_BYREF | VT_I4;
  V_I4REF(&v) = &referred;
  hr = ITcosTest2_Turn(test, v, &turned);
  check(hr == S_OK && V_VT(&turned) == VT_I4 && V_I4(&turned) == 42, "a VARIANT by reference");
  V_VT(&v) = VT_DECIMAL;
  VarDecFromI4(-7, &V_DECIMAL(&v));
  V_VT(&v) = VT_DECIMAL;
  hr = ITcosTest2_Turn(test, v, &turned);
  check(hr == S_OK && V_VT(&turned) == VT_I4 && V_I4(&turned) == -7, "a VARIANT holding a DECIMAL");
}

static void test_object(REFCLSID clsid, const char *which, BOOL service, BOOL server32) {
  char what[400];
  ITcosTest *test = NULL;
  ITcosTest2 *second = NULL;
  IUnknown *unknown = NULL, *again = NULL;
  LONG sum = 0, process = 0, count = 0;
  LONGLONG shifted = 0;
  BSTR text = SysAllocString(L"abé"), back = NULL, arguments = NULL;
  VARIANT value, turned;

  HRESULT hr = CoCreateInstance(clsid, NULL, CLSCTX_LOCAL_SERVER, &IID_IUnknown, (void **)&unknown);
  sprintf(what, "%s: CoCreateInstance(CLSCTX_LOCAL_SERVER) starts the server and gives an object (0x%08lx)", which, (unsigned long)hr);
  check(SUCCEEDED(hr) && unknown != NULL, what);
  if (!unknown) return;
  hr = IUnknown_QueryInterface(unknown, &IID_ITcosTest, (void **)&test);
  sprintf(what, "%s: QueryInterface for an interface of the type library (0x%08lx)", which, (unsigned long)hr);
  check(SUCCEEDED(hr) && test != NULL, what);
  check(IUnknown_QueryInterface(unknown, &IID_IPersist, (void **)&again) == E_NOINTERFACE && again == NULL, "an interface the object does not have is refused");
  if (!test) { IUnknown_Release(unknown); return; }
  check(SUCCEEDED(ITcosTest_QueryInterface(test, &IID_IUnknown, (void **)&again)) && again == unknown, "the object's IUnknown is the same pointer however it is asked for");
  if (again) IUnknown_Release(again);

  check(ITcosTest_Add(test, 40, 2, &sum) == S_OK && sum == 42, "a call with numbers and a result");
  check(ITcosTest_Echo(test, text, &back) == S_OK && back && SysStringLen(back) == 6 && wcscmp(back, L"abéabé") == 0, "a string there and a string back");
  SysFreeString(back);
  check(ITcosTest_Big(test, 0x123456789LL, 8, &shifted) == S_OK && shifted == 0x12345678900LL, "64-bit numbers");
  check(ITcosTest_Where(test, &process, &arguments) == S_OK && process != 0 && (DWORD)process != GetCurrentProcessId(), "the object lives in another process");
  if (service) check(arguments && wcscmp(arguments, L"--from-com second") == 0, "the service got the class's ServiceParameters as its arguments");
  {
    HANDLE server = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)process);
    BOOL wow64 = FALSE, self64 = FALSE;
    IsWow64Process(GetCurrentProcess(), &self64);
    WCHAR image[MAX_PATH] = L"?";
    DWORD image_chars = MAX_PATH;
    if (server) QueryFullProcessImageNameW(server, 0, image, &image_chars);
    snprintf(what, sizeof(what), "the server is the program expected, of the kind expected (%ls)", image);
    check(server && IsWow64Process(server, &wow64) && (wow64 != self64) == (server32 != FALSE), what);
    if (server) CloseHandle(server);
  }
  if (server32) {
    HANDLE server = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)process);
    BOOL wow64 = FALSE;
    check(server && IsWow64Process(server, &wow64) && wow64, "the server is a 32-bit program");
    check(arguments && wcscmp(arguments, L"cross") == 0, "the 32-bit server was started by its LocalServer32 command line");
    if (server) CloseHandle(server);
  }
  SysFreeString(arguments);
  check(ITcosTest_Where(test, NULL, NULL) == S_OK, "results nobody asked for are not sent");
  check(ITcosTest_Fail(test, (LONG)0x80070005) == (HRESULT)0x80070005 && ITcosTest_Fail(test, 1) == S_FALSE, "a method's own result comes back as it is");

  g_notified = g_notify_sum = g_notify_thread_other = 0;
  check(ITcosTest_CallBack(test, &g_callback, 5) == S_OK && g_notified == 5 && g_notify_sum == 15 && g_notify_thread_other == 5,
        "an interface passed along is called back, five times, while the call waits");
  check(ITcosTest_CallBack(test, NULL, 1) == E_POINTER, "a null interface arrives as null");

  VariantInit(&value);
  VariantInit(&turned);
  V_VT(&value) = VT_I4;
  V_I4(&value) = 7;
  check(ITcosTest_Turn(test, value, &turned) == S_OK && V_VT(&turned) == VT_BSTR && wcscmp(V_BSTR(&turned), L"seven") == 0, "a VARIANT with a number, one with a string back");
  VariantClear(&turned);
  V_VT(&value) = VT_BSTR;
  V_BSTR(&value) = text;
  check(ITcosTest_Turn(test, value, &turned) == S_OK && V_VT(&turned) == VT_I4 && V_I4(&turned) == 3, "and the other way");
  V_VT(&value) = VT_EMPTY;
  check(ITcosTest_Turn(test, value, &turned) == S_OK && V_VT(&turned) == VT_BOOL && V_BOOL(&turned) == VARIANT_TRUE, "an empty VARIANT");

  /* An object made by a call, and the interface derived from the first one. */
  ITcosTest *another = NULL;
  check(ITcosTest_Make(test, &another) == S_OK && another != NULL && another != test, "a method gives another object");
  if (another) {
    check(ITcosTest_Add(another, 1, 2, &sum) == S_OK && sum == 3, "which is called like the first");
    check(SUCCEEDED(ITcosTest_QueryInterface(another, &IID_ITcosTest2, (void **)&second)) && second != NULL, "the derived interface");
    if (second) {
      check(ITcosTest2_Add(second, 5, 6, &sum) == S_OK && sum == 11 && ITcosTest2_Count(second, &count) == S_OK && count > 10, "its own method, after the inherited ones");
      WCHAR *upper = NULL;
      LONG length = 0;
      hr = ITcosTest2_Length(second, (LPWSTR)L"plain text", NULL, &length, &upper);
      sprintf(what, "text that ends in a zero (not a BSTR), a null one, and one back in task memory (0x%08lx, %ld)", (unsigned long)hr, (long)length);
      check(hr == S_OK && length == 10 && upper && wcscmp(upper, L"PLAIN TEXT") == 0, what);
      CoTaskMemFree(upper);
      test_more(second, server32);
      test_security(second);
      ITcosTest2_Release(second);
    }
    ITcosTest_Release(another);
  }
  /* Calls from several threads at once. */
  {
    struct Job { ITcosTest *test; LONG bad; } job = {test, 0};
    HANDLE threads[4];
    DWORD WINAPI worker(LPVOID parameter);
    for (int i = 0; i < 4; i++) threads[i] = CreateThread(NULL, 0, worker, &job, 0, NULL);
    WaitForMultipleObjects(4, threads, TRUE, 30000);
    for (int i = 0; i < 4; i++) CloseHandle(threads[i]);
    check(job.bad == 0, "four threads call at once, fifty times each");
  }
  check(ITcosTest_Quit(test) == S_OK, "the server is told to end");
  ITcosTest_Release(test);
  IUnknown_Release(unknown);
  SysFreeString(text);
}
DWORD WINAPI worker(LPVOID parameter) {
  struct Job { ITcosTest *test; LONG bad; } *job = parameter;
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  for (LONG i = 0; i < 50; i++) {
    LONG sum = 0;
    if (ITcosTest_Add(job->test, i, (LONG)GetCurrentThreadId(), &sum) != S_OK || sum != i + (LONG)GetCurrentThreadId()) InterlockedIncrement(&job->bad);
  }
  CoUninitialize();
  return 0;
}

int wmain(int argc, WCHAR **argv);
int main(void) {
  int argc = 0;
  WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  return wmain(argc, argv);
}
int wmain(int argc, WCHAR **argv) {
  WCHAR self[MAX_PATH];
  GetModuleFileNameW(NULL, self, MAX_PATH);
  if (argc >= 3 && wcscmp(argv[1], L"-Embedding") == 0 && wcscmp(argv[2], L"cross") == 0) {
    wcscpy(g_arguments, L"cross");
    return serve(&CLSID_TcosCrossTest);
  }
  if (argc >= 2 && wcscmp(argv[1], L"-Embedding") == 0) return serve(&CLSID_TcosTest);
  if (argc >= 2 && wcscmp(argv[1], L"service") == 0) {
    const SERVICE_TABLE_ENTRYW table[] = {{(LPWSTR)SERVICE_NAME, service_main}, {NULL, NULL}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 5;
  }
  g_main_thread = GetCurrentThreadId();
  check(SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)), "CoInitializeEx");
  /* (com64: the 32-bit com32.exe in the same folder, if it is there) */
  WCHAR cross[MAX_PATH] = L"";
#ifdef _WIN64
  wcscpy(cross, self);
  WCHAR *slash = wcsrchr(cross, L'\\');
  if (slash && (size_t)(slash + 1 - cross) + 10 < MAX_PATH) wcscpy(slash + 1, L"com32.exe");
  if (GetFileAttributesW(cross) == INVALID_FILE_ATTRIBUTES) cross[0] = 0;
#endif
  check(register_everything(self, cross), "the classes, the interfaces, the type library and the service are registered");
  IUnknown *nothing = NULL;
  static const GUID kNobody = {0x7C051AFF, 0x5C0D, 0x4E57, {0x9A, 0x52, 0x54, 0x43, 0x53, 0x43, 0x4F, 0x01}};
  check(CoCreateInstance(&kNobody, NULL, CLSCTX_LOCAL_SERVER, &IID_IUnknown, (void **)&nothing) == REGDB_E_CLASSNOTREG, "a class nobody serves is not registered");
  test_object(&CLSID_TcosTest, "a local server", FALSE, FALSE);
  test_object(&CLSID_TcosServiceTest, "a service", TRUE, FALSE);
  if (cross[0]) test_object(&CLSID_TcosCrossTest, "a 32-bit local server of a 64-bit client", FALSE, TRUE);
#ifdef _WIN64
  else check(FALSE, "com32.exe is beside com64.exe (for a 32-bit server)");
#endif
  CoUninitialize();
  printf(g_failed == 0 ? NAME ": all %d checks passed\n" : NAME ": %d checks passed, some FAILED\n", g_passed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
