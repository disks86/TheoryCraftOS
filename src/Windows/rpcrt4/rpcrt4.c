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

/* rpcrt4.dll for TheoryCraftOS: UUIDs. UuidCreate makes random (version 4) UUIDs from the system's random source (NtQuerySystemInformation class 0x1000, the one
 * BCryptGenRandom reads), as Windows does since 2000; UuidCreateSequential gives the same kind, since there is no network card address to build a version 1 UUID from
 * (Windows answers RPC_S_UUID_LOCAL_ONLY then: here too). The nil / compare helpers are here as well, and what a server thread asks of the COM call it carries
 * out (I_RpcOpenClientProcess, RpcImpersonateClient, RpcServerInqCallAttributes: see below). The rest of RPC is still stubs (src/Windows/stubs/rpcrt4.inc).
 * Built freestanding over kernel32.dll and ntdll.dll. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

#define RPC_S_OK_ 0
#define RPC_S_UUID_LOCAL_ONLY_ 1824
#define RPC_S_UUID_NO_ADDRESS_ 1739
#define RPC_S_INVALID_ARG_ 87

typedef GUID Uuid;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

static LONG random_uuid(Uuid *uuid) {
  if (!uuid) return RPC_S_INVALID_ARG_;
  if (NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)0x1000, uuid, sizeof *uuid, NULL) < 0) {
    BYTE *p = (BYTE *)uuid;
    for (SIZE_T i = 0; i < sizeof *uuid; ++i) p[i] = 0;
    return RPC_S_UUID_NO_ADDRESS_;
  }
  uuid->Data3 = (WORD)((uuid->Data3 & 0x0FFF) | 0x4000);      /* version 4 */
  uuid->Data4[0] = (BYTE)((uuid->Data4[0] & 0x3F) | 0x80);      /* the RFC 4122 variant */
  return RPC_S_OK_;
}

EXPORT LONG WINAPI UuidCreate(Uuid *uuid) { return random_uuid(uuid); }
EXPORT LONG WINAPI UuidCreateSequential(Uuid *uuid) {
  const LONG r = random_uuid(uuid);
  return r == RPC_S_OK_ ? RPC_S_UUID_LOCAL_ONLY_ : r;
}

EXPORT LONG WINAPI UuidCreateNil(Uuid *uuid) {
  if (!uuid) return RPC_S_INVALID_ARG_;
  BYTE *p = (BYTE *)uuid;
  for (SIZE_T i = 0; i < sizeof *uuid; ++i) p[i] = 0;
  return RPC_S_OK_;
}

/* UuidCompare: -1, 0, 1 by the fields in order (a NULL UUID is the nil UUID). */
EXPORT int WINAPI UuidCompare(const Uuid *a, const Uuid *b, LONG *status) {
  static const Uuid nil;
  if (status) *status = RPC_S_OK_;
  if (!a) a = &nil;
  if (!b) b = &nil;
  if (a->Data1 != b->Data1) return a->Data1 < b->Data1 ? -1 : 1;
  if (a->Data2 != b->Data2) return a->Data2 < b->Data2 ? -1 : 1;
  if (a->Data3 != b->Data3) return a->Data3 < b->Data3 ? -1 : 1;
  for (int i = 0; i < 8; ++i)
    if (a->Data4[i] != b->Data4[i]) return a->Data4[i] < b->Data4[i] ? -1 : 1;
  return 0;
}
EXPORT int WINAPI UuidEqual(const Uuid *a, const Uuid *b, LONG *status) { return UuidCompare(a, b, status) == 0; }
EXPORT int WINAPI UuidIsNil(const Uuid *uuid, LONG *status) { return UuidCompare(uuid, NULL, status) == 0; }

/* ---- the call a server thread carries out ----------------------------------------------------------------------------------------------------------------------
 * Calls between processes on this system are COM's (ole32.dll, docs/WindowsCom.md): there is no RPC server runtime of interfaces and endpoints here, so the only
 * server call a thread can be in is a COM call, and only the NULL binding handle ("the call this thread is carrying out") names one. ole32 describes that call
 * through the thread's call context (tcos_com_call.h); a handle of RpcBindingFromStringBinding and the like is one this rpcrt4.dll never gave out, so it is
 * RPC_S_INVALID_BINDING, the status Windows gives for a handle that is not a binding. */
#include "../tcos_com_call.h"

#define RPC_S_INVALID_BINDING_ 1702
#define RPC_S_NO_CALL_ACTIVE_ 1725
#define RPC_S_BINDING_HAS_NO_AUTH_ 1746
#define RPC_S_INTERNAL_ERROR_ 1766
#define RPC_E_CALL_COMPLETE_ ((HRESULT)0x8001010EL)
#define RPC_C_AUTHN_NONE_ 0
#define RPC_C_AUTHN_WINNT_ 10
#define RPC_C_AUTHN_LEVEL_NONE_ 1
#define RPC_C_AUTHZ_NONE_ 0

/* IServerSecurity, as far as it is called here (objidl.h's would bring rpcdce.h's declarations of the functions above). */
typedef struct ServerSecurity ServerSecurity;
typedef struct ServerSecurityVtbl {
  HRESULT (WINAPI *QueryInterface)(ServerSecurity *me, REFIID iid, void **out);
  ULONG (WINAPI *AddRef)(ServerSecurity *me);
  ULONG (WINAPI *Release)(ServerSecurity *me);
  HRESULT (WINAPI *QueryBlanket)(ServerSecurity *me, DWORD *authn, DWORD *authz, WCHAR **server, DWORD *level, DWORD *impersonation, void **privs, DWORD *caps);
  HRESULT (WINAPI *ImpersonateClient)(ServerSecurity *me);
  HRESULT (WINAPI *RevertToSelf)(ServerSecurity *me);
  BOOL (WINAPI *IsImpersonating)(ServerSecurity *me);
} ServerSecurityVtbl;
struct ServerSecurity { const ServerSecurityVtbl *lpVtbl; };
static const GUID kIidServerSecurity = {0x0000013E, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

/* The call context of this thread's COM call (CoGetCallContext of ole32.dll, which is loaded if a call is under way). */
static HRESULT call_context(const GUID *iid, void **out) {
  static const WCHAR kOle32[] = {'o', 'l', 'e', '3', '2', '.', 'd', 'l', 'l', 0};
  *out = NULL;
  HMODULE ole32 = GetModuleHandleW(kOle32);
  HRESULT (WINAPI *get)(const GUID *, void **) = ole32 ? (HRESULT (WINAPI *)(const GUID *, void **))(void (*)(void))GetProcAddress(ole32, "CoGetCallContext") : NULL;
  if (!get) return RPC_E_CALL_COMPLETE_;
  return get(iid, out);
}
static LONG rpc_status_of(HRESULT hr) {
  if (hr >= 0) return RPC_S_OK_;
  if (hr == RPC_E_CALL_COMPLETE_) return RPC_S_NO_CALL_ACTIVE_;
  if (((ULONG)hr >> 16 & 0x1FFF) == 7) return (LONG)(hr & 0xFFFF);      /* (FACILITY_WIN32: the error it carries) */
  return RPC_S_INTERNAL_ERROR_;
}
/* The call `binding` names: its information, or the RPC status that says why there is none. */
static LONG current_call(void *binding, ITcosCallInfo **out) {
  *out = NULL;
  if (binding) return RPC_S_INVALID_BINDING_;
  const HRESULT hr = call_context(&IID_ITcosCallInfo, (void **)out);
  return hr >= 0 && *out ? RPC_S_OK_ : RPC_S_NO_CALL_ACTIVE_;
}

/* A handle of the calling process (NULL binding: the caller of this thread's call), opened with `access`. */
EXPORT LONG WINAPI I_RpcOpenClientProcess(void *binding, ULONG access, void **process) {
  ITcosCallInfo *call;
  DWORD pid = 0;
  if (!process) return RPC_S_INVALID_ARG_;
  *process = NULL;
  LONG status = current_call(binding, &call);
  if (status != RPC_S_OK_) return status;
  const HRESULT hr = call->lpVtbl->GetCall(call, &pid, NULL, NULL, NULL, NULL);
  call->lpVtbl->Release(call);
  if (hr < 0) return rpc_status_of(hr);
  HANDLE opened = OpenProcess(access, FALSE, pid);
  if (!opened) return (LONG)GetLastError();
  *process = opened;
  return RPC_S_OK_;
}
EXPORT LONG WINAPI I_RpcBindingInqLocalClientPID(void *binding, ULONG *pid) {
  ITcosCallInfo *call;
  DWORD found = 0;
  if (!pid) return RPC_S_INVALID_ARG_;
  LONG status = current_call(binding, &call);
  if (status != RPC_S_OK_) return status;
  const HRESULT hr = call->lpVtbl->GetCall(call, &found, NULL, NULL, NULL, NULL);
  call->lpVtbl->Release(call);
  if (hr < 0) return rpc_status_of(hr);
  *pid = found;
  return RPC_S_OK_;
}

/* Impersonation of the caller (IServerSecurity of the call: the caller's token at the level it allowed). */
static LONG server_security(void *binding, int what) {
  ServerSecurity *security;
  if (binding) return RPC_S_INVALID_BINDING_;
  HRESULT hr = call_context(&kIidServerSecurity, (void **)&security);
  if (hr < 0 || !security) return RPC_S_NO_CALL_ACTIVE_;
  hr = what ? security->lpVtbl->ImpersonateClient(security) : security->lpVtbl->RevertToSelf(security);
  security->lpVtbl->Release(security);
  return rpc_status_of(hr);
}
EXPORT LONG WINAPI RpcImpersonateClient(void *binding) { return server_security(binding, 1); }
EXPORT LONG WINAPI RpcRevertToSelfEx(void *binding) { return server_security(binding, 0); }
EXPORT LONG WINAPI RpcRevertToSelf(void) { return server_security(NULL, 0); }

/* The caller's authentication: its name ("DOMAIN\user", kept by the call), level and service. There is no server principal name (NTLM has none): NULL. */
static LONG inquire_auth_client(void *binding, BOOL ansi, void **privs, void **server, ULONG *level, ULONG *service, ULONG *authz) {
  ITcosCallInfo *call;
  DWORD found_level = 0;
  LONG status = current_call(binding, &call);
  if (status != RPC_S_OK_) return status;
  HRESULT hr = call->lpVtbl->GetCall(call, NULL, NULL, NULL, &found_level, NULL);
  const void *name = NULL;
  if (hr >= 0 && found_level == RPC_C_AUTHN_LEVEL_NONE_) status = RPC_S_BINDING_HAS_NO_AUTH_;
  else if (hr >= 0 && privs) hr = call->lpVtbl->GetClientName(call, ansi, &name);
  call->lpVtbl->Release(call);
  if (status != RPC_S_OK_) return status;
  if (hr < 0) return rpc_status_of(hr);
  if (privs) *privs = (void *)name;
  if (server) *server = NULL;
  if (level) *level = found_level;
  if (service) *service = RPC_C_AUTHN_WINNT_;
  if (authz) *authz = RPC_C_AUTHZ_NONE_;
  return RPC_S_OK_;
}
EXPORT LONG WINAPI RpcBindingInqAuthClientW(void *binding, void **privs, WCHAR **server, ULONG *level, ULONG *service, ULONG *authz) {
  return inquire_auth_client(binding, FALSE, privs, (void **)server, level, service, authz);
}
EXPORT LONG WINAPI RpcBindingInqAuthClientA(void *binding, void **privs, unsigned char **server, ULONG *level, ULONG *service, ULONG *authz) {
  return inquire_auth_client(binding, TRUE, privs, (void **)server, level, service, authz);
}
EXPORT LONG WINAPI RpcBindingInqAuthClientExW(void *binding, void **privs, WCHAR **server, ULONG *level, ULONG *service, ULONG *authz, ULONG flags) {
  (void)flags;      /* (RPC_QUERY_SERVER_PRINCIPAL_NAME / _CLIENT_PRINCIPAL_NAME: both are given whenever asked for) */
  return inquire_auth_client(binding, FALSE, privs, (void **)server, level, service, authz);
}
EXPORT LONG WINAPI RpcBindingInqAuthClientExA(void *binding, void **privs, unsigned char **server, ULONG *level, ULONG *service, ULONG *authz, ULONG flags) {
  (void)flags;
  return inquire_auth_client(binding, TRUE, privs, (void **)server, level, service, authz);
}

/* RPC_CALL_ATTRIBUTES_V1/V2/V3 (W and A differ only in the character type of the two names). */
typedef struct CallAttributes {
  unsigned int Version;
  ULONG Flags;
  ULONG ServerPrincipalNameBufferLength;
  void *ServerPrincipalName;
  ULONG ClientPrincipalNameBufferLength;
  void *ClientPrincipalName;
  ULONG AuthenticationLevel;
  ULONG AuthenticationService;
  BOOL NullSession;
  /* version 2 */
  BOOL KernelModeCaller;
  ULONG ProtocolSequence;
  ULONG IsClientLocal;            /* RpcCallClientLocality */
  HANDLE ClientPID;
  ULONG CallStatus;
  ULONG CallType;                 /* RpcCallType */
  void *CallLocalAddress;
  unsigned short OpNum;
  GUID InterfaceUuid;
  /* version 3 */
  ULONG ClientIdentifierBufferLength;
  unsigned char *ClientIdentifier;
} CallAttributes;
#define RPC_QUERY_SERVER_PRINCIPAL_NAME_ 0x02
#define RPC_QUERY_CLIENT_PRINCIPAL_NAME_ 0x04
#define RPC_QUERY_CLIENT_PID_ 0x10
#define RPC_QUERY_IS_CLIENT_LOCAL_ 0x20
#define RPC_QUERY_NO_AUTH_REQUIRED_ 0x40
#define RPC_PROTSEQ_LRPC_ 3
#define RCCL_LOCAL_ 1
#define RCT_NORMAL_ 1
#define ERROR_MORE_DATA_ 234

static LONG inquire_call_attributes(void *binding, CallAttributes *a, BOOL ansi) {
  ITcosCallInfo *call;
  DWORD pid = 0, method = 0, level = 0;
  GUID iid;
  if (!a || a->Version < 1 || a->Version > 3) return RPC_S_INVALID_ARG_;
  LONG status = current_call(binding, &call);
  if (status != RPC_S_OK_) return status;
  HRESULT hr = call->lpVtbl->GetCall(call, &pid, &iid, &method, &level, NULL);
  const BOOL unauthenticated = hr >= 0 && level == RPC_C_AUTHN_LEVEL_NONE_;
  const void *name = NULL;
  if (hr >= 0 && (a->Flags & RPC_QUERY_CLIENT_PRINCIPAL_NAME_) && !unauthenticated) hr = call->lpVtbl->GetClientName(call, ansi, &name);
  call->lpVtbl->Release(call);
  if (hr < 0) return rpc_status_of(hr);
  if (unauthenticated && !(a->Flags & RPC_QUERY_NO_AUTH_REQUIRED_)) return RPC_S_BINDING_HAS_NO_AUTH_;
  status = RPC_S_OK_;
  if (a->Flags & RPC_QUERY_SERVER_PRINCIPAL_NAME_) a->ServerPrincipalNameBufferLength = 0;      /* (none: see above) */
  if (a->Flags & RPC_QUERY_CLIENT_PRINCIPAL_NAME_) {
    if (!name) {
      a->ClientPrincipalNameBufferLength = 0;
    } else {
      const ULONG unit = ansi ? 1 : sizeof(WCHAR);
      ULONG length = 0;
      if (ansi) while (((const char *)name)[length]) length++;
      else while (((const WCHAR *)name)[length]) length++;
      const ULONG bytes = (length + 1) * unit;
      if (a->ClientPrincipalNameBufferLength < bytes || !a->ClientPrincipalName) {
        status = ERROR_MORE_DATA_;
      } else {
        BYTE *to = a->ClientPrincipalName;
        const BYTE *from = name;
        for (ULONG i = 0; i < bytes; i++) to[i] = from[i];
      }
      a->ClientPrincipalNameBufferLength = bytes;
    }
  }
  a->AuthenticationLevel = level;
  a->AuthenticationService = unauthenticated ? RPC_C_AUTHN_NONE_ : RPC_C_AUTHN_WINNT_;
  a->NullSession = FALSE;
  if (a->Version >= 2) {
    a->KernelModeCaller = FALSE;
    a->ProtocolSequence = RPC_PROTSEQ_LRPC_;
    if (a->Flags & RPC_QUERY_IS_CLIENT_LOCAL_) a->IsClientLocal = RCCL_LOCAL_;
    if (a->Flags & RPC_QUERY_CLIENT_PID_) a->ClientPID = (HANDLE)(ULONG_PTR)pid;
    a->CallStatus = 0;
    a->CallType = RCT_NORMAL_;
    a->OpNum = (unsigned short)method;
    a->InterfaceUuid = iid;
  }
  if (a->Version >= 3) a->ClientIdentifierBufferLength = 0;      /* (a local call has no network client identifier) */
  return status;
}
EXPORT LONG WINAPI RpcServerInqCallAttributesW(void *binding, void *attributes) { return inquire_call_attributes(binding, attributes, FALSE); }
EXPORT LONG WINAPI RpcServerInqCallAttributesA(void *binding, void *attributes) { return inquire_call_attributes(binding, attributes, TRUE); }
