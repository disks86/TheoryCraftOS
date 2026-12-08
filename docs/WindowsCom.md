# COM between processes

A Windows program can use an object that lives in another process: it asks for a class with `CLSCTX_LOCAL_SERVER`, Windows starts the program
(or the service) that serves the class, and the caller gets a *proxy* whose methods run in the server. Installers and updaters are built this way
(Google's updater, which installs Chrome, does all its work in a service that it talks to through COM), and so are Office automation and many
shell extensions.

`ole32.dll` here does this with a design of its own (`src/Windows/ole32/remote.inc`). It is not DCOM's wire protocol and cannot talk to another
machine or to Windows' own COM; both ends are always this library. For programs that only use the COM API that makes no difference.

## How it works

- **Endpoint.** A process that hands objects out listens on a named pipe, `\\.\pipe\tcos-com-<process id>`. Each connection has a thread that
  reads a request, carries it out and writes the reply. A caller keeps its connections to a server open and uses a free one (or opens one more) for
  each call, so calls from several threads, and calls made inside a call, do not wait for each other.
- **Objects.** The standard marshaler writes the same `OBJREF` as before; the OXID in it now ends in the owner's process id. Unmarshaling in
  another process asks the owner to hand the marshaled reference over and makes a proxy for the object (one proxy per object, so its `IUnknown`
  is always the same pointer). The owner keeps count of what each client process holds, and lets go when the client releases its proxy or when
  the client's last connection closes because it ended.
- **Interfaces.** A proxy answers `QueryInterface` by asking the owner. `IClassFactory` and `IDispatch` are built in. Every other interface needs a
  **type library**: the registry's `Interface\{iid}\TypeLib`, which every `oleautomation` or dual interface has (Windows' own "universal marshaler",
  `PSOAInterface`, works from the same information). The type library says what each method takes, and the arguments are sent accordingly.
  A proxy's virtual table is 64 small pieces of code that pass their slot number and the caller's arguments on; the owner's side rebuilds the
  arguments and makes the call.
- **IDispatch.** An object handed out as `IDispatch *` (Google's updater gives its `IAppBundleWeb`, `IAppWeb` and `ICurrentState` that way) gets a
  proxy for `IDispatch` itself, which the caller then asks for the interface it wants. `GetTypeInfoCount`, `GetTypeInfo`, `GetIDsOfNames` and `Invoke`
  of `IDispatch` and of every dual interface are carried across: `Invoke` with its named arguments, arguments by reference (written back into the
  caller's places), its result, `EXCEPINFO` (deferred fill-in done by the owner) and argument error. `GetTypeInfo` sends the type library's identity
  and the place of the type in it, and the caller loads that library from the registry; type information that belongs to no registered library
  fails with the error `LoadRegTypeLib` gives.
- **Security of calls.** Every proxy has `IClientSecurity` and `IMultiQI` of its own (never asked of the object, as on Windows), so
  `CoSetProxyBlanket`, `CoQueryProxyBlanket` and `CoCopyProxy` work on any proxy. Each interface of a proxy keeps its own blanket, starting from
  the process's defaults (connect-level authentication and identify-level impersonation, or what `CoInitializeSecurity` set); a copy made by
  `CoCopyProxy` has one of its own. The authentication and impersonation levels go with every call. While the owner carries a call out, the
  thread's call context (`CoGetCallContext`) is the call's `IServerSecurity`: `QueryBlanket` gives the caller's levels and its user as
  `DOMAIN\user`, and `ImpersonateClient` (`CoImpersonateClient`) puts a copy of the calling process's token on the thread at the level the caller
  allowed (an identify-level token says who the caller is but opens nothing). The caller is the process at the other end of the pipe, as the
  kernel knows it (`GetNamedPipeClientProcessId`), not what the request claims. An impersonation the method does not undo is undone when the
  call ends, and the context answers `RPC_E_CALL_COMPLETE` from then on. `rpcrt4.dll` reads the same call: `I_RpcOpenClientProcess`,
  `I_RpcBindingInqLocalClientPID`, `RpcImpersonateClient`, `RpcRevertToSelf(Ex)`, `RpcBindingInqAuthClient(Ex)` and
  `RpcServerInqCallAttributes` with the NULL binding (Chrome's elevation service checks its caller this way).
- **Activation.** A server announces each class it registers with `CoRegisterClassObject(..., CLSCTX_LOCAL_SERVER, ...)` under
  `HKLM\SOFTWARE\TheoryCraftOS\COM\Running` (the registry is in memory and shared by all programs). `CoGetClassObject` looks there. If nobody
  serves the class it starts what the registry names: the service of the class's AppID (`AppID\{...}\LocalService`, with its
  `ServiceParameters` as the service's arguments), else the class's `LocalServer32` command line; then it waits up to 30 seconds for the
  announcement.

## What is sent

Integers of every size, pointer-sized integers (`ULONG_PTR`: 64 bits on the wire, so a 32-bit and a 64-bit end agree), floating point (`float`,
`double`, `DATE`; a 64-bit proxy reads the first ones from XMM registers and the owner's side loads them there), `BSTR`, text that ends in a zero
(`[in, string] const WCHAR *`, which Chromium's interfaces use), interface pointers (which become proxies on the other side: a callback is a call the
other way), `SAFEARRAY` (of numbers, strings, interfaces, `DECIMAL` or `VARIANT`, any number of dimensions, bounds kept), `DECIMAL`, `VARIANT` holding
any of those (and `VT_BYREF` ones: the value they point at travels), and pointers to those for results (`[out]`, `[out, retval]`, `[in, out]`). A
method's `HRESULT` comes back as it is.

If a result cannot be read on the caller's side (an object that cannot be unmarshaled, a `VARIANT` of a type that is not sent), the call fails with
that error and every result of it is let go: a caller never gets success with a result left empty.

Not sent, so a method that has one fails with `E_NOTIMPL` (and a `VARIANT` holding one with `DISP_E_BADVARTYPE`): structures (`VT_RECORD`,
user-defined types), C arrays, and interfaces with more than 64 methods.

## What is different from Windows

- **No access checks.** Any process may call any object another one handed out: the security descriptors of `CoInitializeSecurity` and of the
  AppID are not checked, and the levels are not enforced on the wire (it is a local pipe; packet integrity and privacy have nothing to add).
  Authentication is always the calling process's token (`RPC_C_AUTHN_WINNT`); there is no server principal name, as with NTLM.
- **No RPC runtime.** `rpcrt4.dll` has no interfaces, endpoints or bindings of its own: a binding handle given to the call functions above is
  `RPC_S_INVALID_BINDING`.
- **Incoming calls arrive on the endpoint's threads**, whatever apartment made the object, as for a free-threaded object. A single-threaded
  apartment's objects are therefore called from another thread; there is no message pumping while a call waits.
- **No proxy/stub DLLs.** An interface whose marshaling is in a DLL generated by MIDL (not a type library) cannot be called across processes:
  `QueryInterface` on the proxy fails with `E_NOINTERFACE`. (`rpcrt4.dll` has no NDR engine.)
- A proxy passed on to a third process is an object of the middle process that forwards its calls.
- **The registry's views** are those of 64-bit Windows 8 and later (docs/Wow64.md): a 32-bit program's `CLSID` and `Interface` keys are the
  ones below `Classes\Wow6432Node`, so a 32-bit and a 64-bit installer of the same class each have their own `LocalServer32`; `TypeLib`, `AppID`
  and the ProgIDs are shared, as is the service control manager's database. An out-of-process class is looked for in the client's view first and
  then in the other one, so a 64-bit client starts a server only a 32-bit installer registered, and the other way round. A server that marshals
  through its type library reads `Interface\{iid}\TypeLib` in its own view: an installer of a 32-bit server writes it into the 32-bit view
  (`KEY_WOW64_32KEY`), as on Windows. The note of which process serves a class (`HKLM\SOFTWARE\TheoryCraftOS\COM\Running`) is kept in the
  64-bit view by both kinds of process.

## 32-bit and 64-bit programs

A 64-bit client may call a 32-bit local server and the other way round. Both ends describe each interface by its type library, each in its own
process's terms: `LoadRegTypeLib` reads `TypeLib\{libid}\<version>\<lcid>\win32` (then `win64`) in a 32-bit program and `win64` (then `win32`) in a
64-bit one, as Windows' oleaut32 does, and a library made for the other kind of system shows its virtual table offsets (`FUNCDESC::oVft`, `TYPEATTR::cbSizeVft`)
in this process's pointers. What travels is a method's slot number and its arguments in a form of fixed size, so the two ends agree whatever their
pointer size.
- The services `RpcSs`, `RpcEptMapper` and `DcomLaunch`, which services that serve COM objects depend on, count as running: what they do on
  Windows is in this library.

## Tests

`tests/windows/com32.c` with the interfaces of `com32.idl` (their type library is made by `widl` and is a resource of the program) is one program
in three roles: the client, a local server and a service. The client registers everything, creates an object of each class - which starts the
other two - and checks calls with numbers, strings, 64-bit values, VARIANTs, objects returned by methods, a derived interface, callbacks, errors,
four threads calling at once, and the security of calls (blankets set, copied and seen by the server, impersonation, `I_RpcOpenClientProcess`,
`RpcServerInqCallAttributesW`). `tests/wow64_qemu.sh com32` runs it as a 32-bit program in the real kernel. Built for x86-64 (`com64`), it also
registers a third class whose `LocalServer32` is the 32-bit `com32.exe` beside it, and checks a 64-bit client against a 32-bit server.
