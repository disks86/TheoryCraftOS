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

/* The COM call from another process that a thread is carrying out, as ole32.dll describes it to this system's other DLLs: CoGetCallContext(IID_ITcosCallInfo)
 * on that thread gives it (RPC_E_CALL_COMPLETE when there is none). rpcrt4.dll answers I_RpcOpenClientProcess, I_RpcBindingInqLocalClientPID and
 * RpcServerInqCallAttributes from it; the same call context also has IServerSecurity (impersonation, the client's blanket). Not a Windows interface. */
#ifndef TCOS_COM_CALL_H
#define TCOS_COM_CALL_H

typedef struct ITcosCallInfo ITcosCallInfo;
typedef struct ITcosCallInfoVtbl {
  HRESULT (WINAPI *QueryInterface)(ITcosCallInfo *me, REFIID iid, void **out);
  ULONG (WINAPI *AddRef)(ITcosCallInfo *me);
  ULONG (WINAPI *Release)(ITcosCallInfo *me);
  /* The calling process, the interface and virtual-table slot called, and the client's authentication and impersonation levels (RPC_C_AUTHN_LEVEL_*,
   * RPC_C_IMP_LEVEL_*). Any pointer may be NULL. */
  HRESULT (WINAPI *GetCall)(ITcosCallInfo *me, DWORD *client_pid, GUID *iid, DWORD *method, DWORD *authn_level, DWORD *impersonation_level);
  /* The caller's user as "DOMAIN\user", wide or ANSI: kept by the call until it is released. */
  HRESULT (WINAPI *GetClientName)(ITcosCallInfo *me, BOOL ansi, const void **name);
} ITcosCallInfoVtbl;
struct ITcosCallInfo { const ITcosCallInfoVtbl *lpVtbl; };

static const GUID IID_ITcosCallInfo = {0x7C051B00, 0x5C0D, 0x4E57, {0x9A, 0x52, 0x54, 0x43, 0x53, 0x43, 0x4F, 0x10}};

#endif
