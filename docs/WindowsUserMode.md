# Windows programs: libraries and system services


Windows (PE) programs run in ring 3 on `ntdll.dll`, `kernel32.dll`, `msvcrt.dll`, `ucrtbase.dll`, `advapi32.dll` and `ws2_32.dll`, freestanding DLLs built from `src/Windows/` and put on
the primary disk image in `C:\Windows\System32` (see [FileSystemLayout.md](FileSystemLayout.md)). ntdll turns the NT services into `SYSCALL`s. The service numbers are this
OS's own (real Windows renumbers its services in nearly every build, which is why programs call ntdll); `src/Windows/tcos_syscalls.h` and `src/Process/WindowsSyscalls.hpp`
hold the numbers and `tests/SyscallTest.cpp` checks that they agree. The services behind the system calls are in `src/Process/Windows*.cpp`; the kernel side is
`src/Kernel/UserMode.cpp`. advapi32.dll is the one library here with no NT services of its own: it is written entirely over kernel32.dll, the way a real one is layered over
kernel32 for the registry.

## Files and directories

| Service | Number |
| --- | --- |
| `NtReadFile` | 0 |
| `NtWriteFile` | 1 |
| `NtClose` | 2 |
| `NtCreateFile` | 10 |
| `NtOpenFile` | 11 |
| `NtQueryInformationFile` | 12 |
| `NtSetInformationFile` | 13 |
| `NtQueryDirectoryFile` | 14 |
| `NtQueryAttributesFile` | 15 |
| `NtDeleteFile` | 16 |
| `NtFlushBuffersFile` | 17 |
| `NtQueryVolumeInformationFile` | 18 |
| `NtLockFile` | 75 |
| `NtUnlockFile` | 76 |

## Pipes

| Service | Number |
| --- | --- |
| `NtCreatePipe` | 55 |
| `NtCreateNamedPipeFile` | 56 |
| `NtFsControlFile` | 57 |
| `NtCancelSynchronousIoFile` | 156 |

A write that does not fit the buffer is queued whole, in the pipe's own queue (`ObjectManager::Pipe`, larger than the reported buffer): the other end sees its bytes at
once (`PeekNamedPipe`, `ReadDataAvailable`), and the write is complete when enough was read to make room for all of it. A call that has to wait is an operation of the
pipe with a tag: reads that wait are served in the order they were made, and cancelling one operation (`CancelIoEx`, `CancelIo`, closing the handle, the end of its process)
takes back the bytes of a write that were not read. An overlapped call waits in a thread of its own in the library (`BEGIN_READ/WRITE/LISTEN/TRANSACT`, `AWAIT`, `ACK`,
`CANCEL`, the library's own FSCTLs 0x11FFF0 and up); whoever finishes an operation does not return before that thread has completed the `OVERLAPPED`, so the event is set
when the call that caused it returns. `TransactNamedPipe` writes without waiting and queues the read; `PIPE_NOWAIT` writes take what the waiting reads take and what fits.
A pipe end can be tied to an I/O completion port: when a process ends while a call of it waits on the end, the kernel keeps the packet for the port. Not done: a completion
for a call of another process that finishes normally is still posted by that process's own library (to the port tables of that process only).

## Mailslots

| Service | Number |
| --- | --- |
| `NtCreateMailslotFile` | 97 |

The one service this needs (a writer is just `CreateFile` on the name, like a named pipe's client end, needing no service of its own).
`CreateMailslot`/`GetMailslotInfo`/`SetMailslotInfo` work: one reader per name (a second `CreateMailslot` of the same name is refused, like the real one), any number
of writers (`CreateFile` on `\\.\mailslot\name`), each `WriteFile` queuing one whole message that a `ReadFile` on the reader's handle takes back whole - never split
or coalesced with another write's bytes, and a buffer too small for the next message leaves it queued (`STATUS_BUFFER_TOO_SMALL`, like the real one's
`ERROR_INSUFFICIENT_BUFFER`) rather than losing it. Closing the reader's handle destroys the mailslot at once; a writer that still has it open then sees it as
gone. Not provided: the domain-wide broadcast a real mailslot can do across machines with the same name (there is only one machine here) - only local processes on
this one machine can write to it, which is the common use anyway (a single-machine notification queue). The read timeout (`SetMailslotInfo`'s millisecond value,
`MAILSLOT_WAIT_FOREVER` included) is converted to this codebase's own relative, negative-100ns convention at the kernel32 layer, the same way `CreateFile`'s
disposition and options are converted from their Win32 constants.

## Memory and sections

| Service | Number |
| --- | --- |
| `NtAllocateVirtualMemory` | 7 |
| `NtFreeVirtualMemory` | 8 |
| `NtProtectVirtualMemory` | 9 |
| `NtQueryVirtualMemory` | 20 |
| `NtCreateSection` | 70 |
| `NtOpenSection` | 71 |
| `NtMapViewOfSection` | 72 |
| `NtUnmapViewOfSection` | 73 |
| `NtFlushVirtualMemory` | 74 |

## Processes

| Service | Number |
| --- | --- |
| `NtTerminateProcess` | 3 |
| `NtQueryInformationProcess` | 21 |
| `NtSetInformationProcess` | 48 |
| `NtCreateUserProcess` | 45 |
| `NtOpenProcess` | 69 |

## Threads

| Service | Number |
| --- | --- |
| `NtCreateThreadEx` | 24 |
| `NtTerminateThread` | 25 |
| `NtResumeThread` | 27 |
| `NtSuspendThread` | 42 |
| `NtQueryInformationThread` | 28 |
| `NtSetInformationThread` | 47 |
| `NtGetContextThread` | 43 |
| `NtSetContextThread` | 44 |
| `NtOpenThread` | 68 |
| `NtYieldExecution` | 4 |
| `NtQueueApcThread` | 58 |
| `NtGetCurrentProcessorNumber` | 49 |

## Synchronization and time

| Service | Number |
| --- | --- |
| `NtWaitForSingleObject` | 26 |
| `NtWaitForMultipleObjects` | 40 |
| `NtSignalAndWaitForSingleObject` | 60 |
| `NtDelayExecution` | 5 |
| `NtCreateEvent` | 29 |
| `NtOpenEvent` | 30 |
| `NtSetEvent` | 31 |
| `NtResetEvent` | 32 |
| `NtPulseEvent` | 33 |
| `NtCreateMutant` | 34 |
| `NtOpenMutant` | 35 |
| `NtReleaseMutant` | 36 |
| `NtCreateSemaphore` | 37 |
| `NtOpenSemaphore` | 38 |
| `NtReleaseSemaphore` | 39 |
| `NtCreateTimer` | 61 |
| `NtOpenTimer` | 62 |
| `NtSetTimer` | 63 |
| `NtCancelTimer` | 64 |
| `NtQueryTimer` | 65 |
| `NtDuplicateObject` | 41 |
| `NtQueryObject` | 53 |
| `NtSetInformationObject` | 54 |
| `NtQuerySystemTime` | 6 |
| `NtQueryPerformanceCounter` | 19 |
| `NtQueryTimerResolution` | 66 |
| `NtSetTimerResolution` | 67 |

The clocks a program reads most are read in user mode, without a system service, as on Windows: `QueryPerformanceCounter`
(`RtlQueryPerformanceCounter`, 10 MHz), the interrupt time, `GetTickCount`/`GetTickCount64`, `NtGetTickCount` and `timeGetTime`. The kernel puts the
timestamp counter's rate (ticks per microsecond) at `KUSER_SHARED_DATA + 0xF00` and the counter at the kernel's start at `+ 0xF08`, past Windows' own
fields (`process::kSharedUserDataTscRate`, `tcos_user_interrupt_time` in `src/Windows/tcos_win.h`). Every clock is `(TSC - start) / rate * 10` in
100 ns units: `NtQueryPerformanceCounter`, the `InterruptTime` and `TickCount` of the page and the hosts' `monotonic_ns()` (`hardware::uptime_us()`) all
count from the same point, so the times the kernel hands out (message times, waits) and those a program reads itself agree. Without a rate (the host tests)
ntdll asks the service. The wall clock (`NtQuerySystemTime`) still goes through the service.

This matters for speed: every system service takes the process's lock, and Chrome asks for the time several times per task on every thread. Measured in a
YouTube page with a service per read, `performance.now()` took about 19 µs and a `MessageChannel` round trip about 1 ms; read in user mode they take about
0.1 µs and 26 µs (a busy `performance.now()` loop runs 180 times as many calls, `MessageChannel` 37 times as many round trips).

QEMU shows the guest no invariant TSC unless asked (`-cpu host,+invtsc`), so Chrome's `base::TimeTicks` then falls back to `timeGetTime` (millisecond
steps) instead of `QueryPerformanceCounter`; both are user mode now.

## Libraries (LoadLibrary)

| Service | Number |
| --- | --- |
| `NtLoadModule` | 50 |
| `NtReleaseModule` | 52 |
| `NtUnloadModule` | 51 |

**The C runtimes.** `msvcrt.dll` is Windows' C runtime of that name: Wine's `dlls/msvcrt` (with its musl math library) built from the shared C
runtime sources of `src/Windows/msvcr90` with `_MSVCR_VER=0` by `scripts/build-msvcr.sh`, as Wine builds it, with every export of Windows'
msvcrt.dll (`msvcrt.spec` plus `tcos_exports_msvcrt.spec` for what Wine leaves out, implemented in `tcos_msvcrt.c` and the other `tcos_*.c`):
the threadlocinfo locales with Windows' structure layouts, the MSVC C++ exceptions (`_CxxThrowException`, `__CxxFrameHandler*`) and RTTI on
x86-64 and i386, `FILE` as old programs see it. The runtimes of Visual C++ 2005 and 2008 are libraries of their own too: `msvcr80.dll` and
`msvcr90.dll` are the same sources built with `_MSVCR_VER=80` and `90`, and `msvcp80.dll` and `msvcp90.dll` are Wine's `dlls/msvcp90`
(`src/Windows/msvcp90`, `scripts/build-msvcp.sh`), all in System32 and SysWOW64, because their programs use structures whose layout is theirs.
The same files are the assemblies Microsoft.VC80.CRT and Microsoft.VC90.CRT
(amd64 and x86) of C:\Windows\WinSxS (`src/Windows/winsxs/manifests`). A program whose manifest names a shared assembly has its imports of that
assembly's files bound to the store's newest matching version (`FileLibraryProvider::add_program`, `store_manifest_matches`; ntdll's activation
contexts use the same rule), and a library its imports or forwarders find by that file, loaded already as an activation context's copy, is that
copy (`Module::found_as`); a program without such a manifest gets System32's.
The other C runtime names (`msvcr*`, `msvcp*`, `vcruntime*`, `ucrtbase`, `crtdll`, the `api-ms-win-crt-*` sets) are this system's `ucrtbase.dll`
(`src/Windows/ucrtbase`, `canonical_library_name` and `kFoldedRuntime` in src/Process/ModuleLoader.cpp), which exports the Universal CRT's names
and the classic ones, so that a program finds a runtime without a Visual C++ redistributable. A program that **brings its own versioned runtime** (a
file such as `msvcr100.dll` or `msvcp100.dll` in its own folder, as Unigine Heaven does) gets that file instead, under its own name, as on Windows,
where the program's folder is searched first and these are not known DLLs. Their imports are only kernel32 functions, which are implemented. The
choice is made per process and per name the first time an import of it is seen (`ModuleSet::library_name`, `own_runtimes_`). A name folded once
stays folded, so nothing bound to `ucrtbase.dll` changes later.
`NtLoadModule` asks the same (`IModuleHost::owns_runtime`). Not covered: an app-local Universal CRT (`ucrtbase.dll` with its `api-ms-win-crt-*`
forwarders), and a runtime the program first loads by `LoadLibrary` without having imported it (that one is folded). Tests: `ModuleLoaderTest`
(`test_own_runtimes`), Wine's msvcrt tests (`scripts/winetest.sh msvcrt`) and `tests/windows/msvc_cxxeh.sh` (C++ exceptions and RTTI of code
built for the Microsoft C++ ABI, both processors).

### Libraries of the same name

A library is known by the **file** it was loaded from (`Module::file`, the OS path, compared without case), as on Windows, not by its name alone:

- **A bare name** (an import, `LoadLibrary("d3d9.dll")`, `GetModuleHandle("d3d9.dll")`, `LdrLoadDll` with a search path) is the first loaded library of
  that base name if there is one - before any folder is looked in -, else the search: the program's folders (and its manifest's private assemblies), then
  System32 (SysWOW64 for a 32-bit program). `ModuleSet::find`, ntdll's `ldr_find_name`, kernel32's `module_by_name`; `LoadLibraryExW` matches loaded
  libraries itself before `find_file`.
- **A path** (`LoadLibrary("C:\\Windows\\System32\\d3d9.dll")`) is the library loaded from that file if there is one (`ModuleSet::find_file`,
  `reference_library_file`), else that file is loaded as **a library of its own, even when another of that name is loaded**. So a ReShade- or ENB-style
  proxy `d3d9.dll` / `dxgi.dll` in a program's folder that loads the System32 copy by `GetSystemDirectory` + its name gets the real one, not itself.
  `GetModuleHandle(path)` is only the library of that file (no fall-back to the name); `GetModuleFileName` is the file's real path - for the libraries a
  run-time load brings along too (the kernel's record says each one's folder: `LoadRecord.directory`, 592-byte records since 2026-11-26). A 32-bit
  program's system libraries are listed as `C:\Windows\SysWOW64\...` (at start-up too), as Windows lists them; `GetModuleHandle` of their System32 path
  finds them as well.
- Uses are counted by library, not by name: `LdrAddRefDll`, `GetModuleHandleEx` and `LdrGetDllHandleEx` add a use of the library at an address
  (`NtLoadModule` flag 8), and a library's imports keep the uses of the libraries they were bound to (`Module::import_deps`), so a later library of the
  same name cannot take them.
- A **forwarder** ("d3d11.OpenAdapter10") is resolved by base name through the same rules as an import of the forwarding library (kernel:
  `resolve_export`; ntdll: `ldr_export`).

**Internal layers.** Several of this OS's Direct3D libraries are built on each other where Windows' are not (Windows' are each a runtime of their own over
the driver). A program that brings its own copy of a lower one - DXVK's `d3d9.dll`/`d3d11.dll`, vkd3d-proton's `d3d12.dll` - must not change what the
upper ones of System32 run on: on Windows a `d3d9.dll` beside the program never affects `ddraw.dll` or `d3d8.dll`, and our libraries use private exports
(`TcosD3D12*`, `TcosD3D10CoreCreateDevice`, `TcosD3D10_1CreateEffect*`) and private interfaces that a foreign library does not have (an import it lacks
would be a trap stub). The pairs are in `src/Windows/tcos_dll_layering.h`, shared by the kernel's loader and ntdll:

| importer | imported | why it is ours, not Windows' |
| --- | --- | --- |
| d3d8.dll | d3d9.dll | Direct3D 8 is wrappers over d3d9.dll's interfaces |
| ddraw.dll | d3d9.dll | Direct3D 1-7 draw through a Direct3D 9 device (loaded at run time by its System32 path: docs/DirectDraw.md) |
| glide2x.dll | d3d9.dll | Glide 2.x (3dfx Voodoo) runs on a Direct3D 9 device (loaded at run time by its System32 path: docs/Glide.md) |
| d3d9.dll | d3d12.dll | Direct3D 9 is a layer on d3d12.dll |
| d3d11.dll | d3d12.dll | Direct3D 11 is a layer on d3d12.dll |
| d3d10core.dll | d3d11.dll | D3D10CoreCreateDevice and OpenAdapter10(_2) are d3d11.dll's |
| d3d10_1.dll | d3d10.dll | the shared functions are `.def` forwarders to d3d10.dll, two of them private |
| d3d10_1.dll | d3d10core.dll | Windows' d3d10_1.dll uses d3d10_1core.dll |

When the importer is the System32 (or SysWOW64) copy, an import or forwarder of such a pair is the System32 file of the imported library: the one loaded
from there if there is one, else a new instance of that file (`LibrarySearch::SystemOnly`), never a library of that name from the program's folder or one
the program loaded from elsewhere. A library loaded only so is a **private layer** (`Module::private_layer`, `TCOS_LDRP_PRIVATE_LAYER` 0x08000000 in its
loader entry's Flags): it is in the module lists but is not found by its base name (Windows has no such library in the process), so the program's
`LoadLibrary("d3d9.dll")` still searches its own folder. Loading its file by path makes it an ordinary library. Everything else keeps Windows' rules:
`d3d11.dll`'s and `d3d10.dll`'s `dxgi.dll`, `d3d10.dll`'s `d3d10core.dll` (DXVK's `d3d10core.dll` beside a program is meant to be used by the system's
`d3d10.dll`), `d3dcompiler_47.dll`, `d3d10ref.dll`. A `d3d8.dll` the program brought (d3d8to9) is not the System32 copy, so its `d3d9.dll` import follows
the normal rules too.

Not done: a library loaded at run time by an internal layer through `LoadLibrary` by path (ddraw's `d3d9.dll`) is an ordinary library, so a program that
loads a `d3d9.dll` of its own folder *after* ddraw drew gets the System32 one by base name (Windows would load the program's); a program that loads its own
first, or imports it, is not affected. Tests: `ModuleLoaderTest` (`test_same_name_libraries`), `tests/bundled_dlls_qemu.sh` (both widths: foreign
libraries beside the program, and proxies of d3d9.dll and dxgi.dll).

## The registry and advapi32.dll

The registry is the kernel's (`src/Process/RegistryTree.cpp`, `WindowsRegistry.cpp`): one tree in memory shared by every program, reached by the NT services `NtCreateKey`,
`NtOpenKey`, `NtQueryKey`, `NtEnumerateKey`, `NtSetValueKey` ... and, new, `NtRenameKey`, `NtQueryMultipleValueKey`, `NtNotifyChangeKey`, `NtSaveKey(Ex)`, `NtRestoreKey`,
`NtReplaceKey`, `NtLoadKey*`, `NtUnloadKey*`, `NtQueryOpenSubKeys`, `NtSetInformationKey`. A hive file (`RegSaveKey`) is this OS's own format ("TCRH", see `RegistryTree::save`),
not Windows' regf; saving needs SeBackupPrivilege, restoring/loading SeRestorePrivilege. A loaded hive is written back by `RegFlushKey` and `RegUnLoadKey`. A change to a key signals
the watches of `NtNotifyChangeKey` (an event given with an asynchronous call is signalled by the kernel once). Transacted calls only check for a transaction handle.
The tree outlasts a restart: at boot the kernel reads `C:\Windows\System32\config\Registry.tcos` (`filesystem::layout::kWindowsRegistryFile`, a "TCRH" image of
`\REGISTRY`) and merges it with the keys it makes itself (the values the system defines, such as its version, are set again after the merge); from then on a thread writes it again about two seconds after a change, `RegFlushKey` on any key writes it at once,
and shutdown writes it last (`src/Process/RegistryStore.cpp`). Volatile keys (`REG_OPTION_VOLATILE`, and `HKLM\HARDWARE` and `HKCU\Volatile Environment`) and hives loaded
from their own files are left out. The file is written as `Registry.tcos.new` first and then renamed over the old one; at boot a damaged file is passed over for the `.new` one,
and if neither reads the registry starts from the built-in keys (the bad file is kept as `Registry.tcos.bad`).
`NtShutdownSystem` (SeShutdownPrivilege) asks the desktop loop to shut down or restart; `NtImpersonateAnonymousToken`, the `Nt*AuditAlarm` services and a system random source
(`NtQuerySystemInformation` class 0x1000) are in ntdll.dll / the kernel too.

`advapi32.dll` is a set of files in `src/Windows/advapi32`: `registry.inc`/`registry2.inc` (registry), `security.c`/`kbsec.c`/`secext.c` (security, trustees, audit alarms, logon,
shutdown), `lsa.c`/`policy.c`/`lsa_ns.c` (the LSA: account rights, secrets, private data, audit policy kept in `HKLM\SECURITY\Policy`; trust and forest functions answer
STATUS_NOT_SUPPORTED), `scm.c` (services), `eventlog.c`, `etw.c`, `crypt.c`, `cred.c`, `perf.c`, `misc.c`.

* **Services**: the database is `HKLM\SYSTEM\CurrentControlSet\Services\<name>`; what runs is in `...\Control\TcosServiceState\<name>`. `StartService` starts the services it depends
  on, puts the name in the environment (`TCOS_SERVICE_NAME`) of the new process and creates it from `ImagePath`; its `StartServiceCtrlDispatcher` claims the state and runs
  `ServiceMain`. `ControlService` signals the named event `TcosSvcCtl_<name>`. Drivers cannot be loaded. There is no boot-time SCM: nothing is started automatically.
* **Event log**: files `C:\Windows\System32\winevt\Logs\<Log>.evt` of real `EVENTLOGRECORD`s; `Elf*` are the native forms.
* **ETW**: sessions are registry keys plus a log file; providers hear of sessions through a watched generation counter; `ProcessTrace` replays the file.
* **CryptoAPI**: MD4/MD5/SHA-1/SHA-2/HMAC, RC4, AES-128/192/256 (ECB/CBC, PKCS #5), key derivation, plain-text key blobs. No RSA (CryptSignHash answers NTE_BAD_ALGID).
* **Credentials**: `Cred*` over `HKCU\Software\Microsoft\TcosCredentials`.
* Not provided (they answer an error, never success): EFS, WMI blocks, the RPC stubs (`BaseReg*`, `I_Sc*`), Safer, software installation by policy, the DES password hash helpers
  (`SystemFunction001`..`035`), performance counter queries (providers work), wait chains.

Test: `tests/windows/advapitest.c` (also acts as its own service).

## Job objects

| Service | Number |
| --- | --- |
| `NtCreateJobObject` | 77 |
| `NtOpenJobObject` | 78 |
| `NtAssignProcessToJobObject` | 79 |
| `NtTerminateJobObject` | 80 |
| `NtQueryInformationJobObject` | 81 |
| `NtSetInformationJobObject` | 82 |
| `NtIsProcessInJob` | 83 |
| `NtReadVirtualMemory` | 84 |
| `NtWriteVirtualMemory` | 85 |
| `NtCreateSymbolicLink` | 86 |
| `NtCreateSocket` | 87 |
| `NtBindSocket` | 88 |
| `NtConnectSocket` | 89 |
| `NtListenSocket` | 90 |
| `NtAcceptSocket` | 91 |
| `NtSendSocket` | 92 |
| `NtReceiveSocket` | 93 |
| `NtSocketControl` | 94 |
| `NtSelectSockets` | 95 |
| `NtCreateChangeNotification` | 96 |
| `NtNotifyChangeDirectoryFile` | 98 |

## Sockets

`ws2_32.dll` (`src/Windows/ws2_32/ws2_32.c`) is Winsock over `src/Process/Sockets.{hpp,cpp}` and the NT services above - this OS's own, unlike real Windows, where Winsock
talks to a device driver (`afd.sys`) through its own ioctl protocol rather than NT services. `AF_INET` and `AF_INET6`, `SOCK_STREAM`/`SOCK_DGRAM`, over whatever network
interfaces `src/Network/NetworkStackSet` has (set as the system's sockets at boot once at least one interface exists, right after its service thread starts). A `SOCKET`
is the same kernel `HANDLE` a program's other descriptors are (`DescriptorKind::Socket`), closed and duplicated/inherited exactly like a pipe handle. `WSAStartup`/
`WSACleanup`, `socket`, `bind`, `connect` (blocking retries the handshake itself; non-blocking returns `WSAEWOULDBLOCK` until `select()`'s except/write sets or
`getpeername` show how it resolved), `listen`, `accept`, `send`/`recv`, `sendto`/`recvfrom`, `shutdown`, `ioctlsocket` (`FIONBIO`, `FIONREAD`), `select` (up to 64 sockets
per set), `getsockname`/`getpeername`, `closesocket`, `WSASocketA`/`WSASocketW`, `setsockopt`/`getsockopt`, `WSAGetLastError`/`WSASetLastError`, `htons`/`htonl`/`ntohs`/`ntohl`,
`inet_addr`/`inet_ntoa` (a buffer per thread) all work. A failing NT
status is mapped to its own WSA error (`WSAECONNREFUSED`, `WSAEWOULDBLOCK` and so on), not a plain Win32 one - `WSAGetLastError` still reads the same per-thread slot as
`GetLastError`, matching the real one.

Addresses: every service that takes or gives an address uses the program's own `SOCKADDR_IN` (16 bytes) or `SOCKADDR_IN6` (28 bytes) as it is in memory, with its
length (`NtBindSocket(handle, address, length)`, `NtAcceptSocket(handle, &result, peer, &peer_length)` and so on; see `src/Process/WindowsSockets.hpp`), so ws2_32 passes
them through and the kernel reads them with a bounds-checked codec (`src/Process/SocketAddress.hpp`). A buffer the kernel fills holds its capacity going in and the size
written coming out; one too small is `STATUS_BUFFER_TOO_SMALL` (`WSAEFAULT`), found before a connection or datagram is taken. (Until November 2026 the services took an IPv4
address as one integer, which ws2_32 byte-swapped at the boundary; before that it passed the integer through and only addresses made by its own `inet_addr` worked.)

IPv6: an `AF_INET6` socket is IPv6-only by default (`IPV6_V6ONLY` on, as on Windows); `setsockopt(IPPROTO_IPV6, IPV6_V6ONLY, 0)` before it is bound or used makes it
dual-stack, so it also reaches IPv4 hosts through IPv4-mapped addresses (`::ffff:a.b.c.d`) and sees IPv4 peers as such. The network stack keeps listeners and UDP ports per
IP version (`network::IpFamilies`): an `AF_INET` and an `AF_INET6` socket can listen on the same port, a dual-stack one takes the port for both. Global addresses (from SLAAC),
link-local ones and `::1` all work; a link-local destination uses the first interface with a link-local address (the scope id is not used to pick one). The largest UDP
datagram is 1452 bytes over IPv6 (1472 over IPv4). `setsockopt` applies `IPV6_V6ONLY`; `SO_REUSEADDR`, `SO_KEEPALIVE`, `SO_BROADCAST`, `SO_LINGER`, `SO_SNDBUF`/`SO_RCVBUF`,
`SO_SNDTIMEO`/`SO_RCVTIMEO`, `SO_EXCLUSIVEADDRUSE`, `TCP_NODELAY`, `IP_TOS`/`IP_TTL` and `IPV6_UNICAST_HOPS` are accepted and change nothing (the stack has one fixed
behaviour for each); `getsockopt` answers `SO_TYPE`, `SO_ERROR`, `IPV6_V6ONLY` and those; anything else is `WSAENOPROTOOPT`.

Names and text: `inet_pton`/`inet_ntop`/`InetPtonW`/`InetNtopW` (IPv4 with Windows' strict rules, IPv6 with `::` and a dotted tail), `WSAStringToAddressA`/`W` and
`WSAAddressToStringA`/`W` (`a.b.c.d:port`, `[v6%scope]:port`, the port left out when it is 0), `gethostname`, and `getaddrinfo`/`GetAddrInfoW`/`freeaddrinfo`/`FreeAddrInfoW`:
numeric addresses (`AI_V4MAPPED` maps an IPv4 one for `AF_INET6`), a NULL node (the wildcard with `AI_PASSIVE`, else the loopback, of the family asked for), `localhost`
(`::1` then `127.0.0.1`, as on Windows) and the machine's own name (its global IPv6 address, if it has one, and its IPv4 address) are answered in ws2_32; any other name goes to
the kernel's DNS resolver (`NtSocketControl` `ResolveName`, which waits for the answer): AAAA and A records for `AF_UNSPEC` (AAAA only when some interface has a global IPv6
address and a router, like Windows' default address-configuration check), IPv6 first. `getnameinfo`/`GetNameInfoW` give numeric text (`localhost` for 127/8); there is no
reverse lookup. The name-space lookups (`WSALookupService*`) find nothing. `iphlpapi`'s `GetAdaptersAddresses` lists each interface's IPv6 link-local and global addresses,
its router as a gateway and its RDNSS server, and `::1` on the loopback. Tests: `WindowsSocketTest` (the services over IPv4 and IPv6, dual stack, per-version listeners,
DNS lookups, the address codec with truncations and bit flips), `tests/windows_ipv6_qemu.sh` (`tests/windows/sock6test.c` in the real kernel under QEMU: TCP and UDP over
`::1`, dual stack, the text functions, the adapter list, and an echo to the host over the network at `[fec0::2]`), and `scripts/winetest.sh ws2_32 tcos_resolve protocol`
(`tests/windows/wine/ws2_32/tcos_resolve.c`; Wine's protocol test had 1287 failures before this work, most in `WSAEnumProtocols`, `WSAStringToAddress`/`WSAAddressToString`, the legacy
`inet_addr` forms and `getservbyname`).

AF_UNIX: `socket(AF_UNIX, SOCK_STREAM, 0)` with `<afunix.h>`'s `SOCKADDR_UN` reaches the system's unix sockets, the same ones Linux programs use (a
`C:\...` path is the file a Linux program calls `/mnt/c/...`; abstract names are shared too). The handle is a `DescriptorKind::UnixSocket`; the same services take it
(`src/Process/WindowsUnixSockets.hpp`), `SO_RCVTIMEO`/`SO_SNDTIMEO` and `SO_ERROR` are real for it, and `WSAIoctl(SIO_AF_UNIX_GETPEERPID)` gives the peer's process id.
See [UnixSockets.md](UnixSockets.md).

Not done: `WSAAsyncSelect`/`WSAEventSelect`, overlapped socket I/O, applying `SO_RCVTIMEO`/`SO_SNDTIMEO` and the other accepted options, multicast (IPv4 and IPv6), raw
sockets, reverse DNS, `gethostbyname`/`gethostbyaddr` (still stubs), the legacy `inet_addr` forms (hex, octal, fewer than four parts), binding to one particular local address
(every socket uses the addresses of the interface it is on), and the scope id of a link-local address.

The loopback: a packet to 127.0.0.0/8 or to the interface's own address never reaches the wire. `NetworkStack::send_ip_from` puts it in a queue of the same stack and
`poll()` delivers it (with what it sends in answer, up to a bound per poll); a packet to 127/8 goes out from the address it is sent to (`IIpLayer::source_for`, which the
TCP and UDP checksums use), so answers come back from where they were sent, and a frame from the wire addressed to 127/8 is dropped. It works before DHCP has given the
interface an address (`SocketManager::stack_for` takes any stack for 127/8 then), but not on a machine with no network interface at all: the system's sockets exist only
once one is found. A socket connected over the loopback reports 127.0.0.1 as its own address. This is what Godot's game uses to reach its editor's debugger.
Tests: `NetworkTest` (TCP echo over 127.0.0.1, 127.1.2.3 and the own address with no frame on the wire, ICMP, UDP, a refused port, an unconfigured stack, a martian frame),
`WindowsSocketTest` (the services: accept and receive over 127.0.0.1), and `tcos_resolve` in QEMU (connect/accept/send/recv and UDP in one Windows process).

## Game input, timers and the adapter list (user32, winmm, xinput, dinput8, avrt, iphlpapi)

What a game engine (Godot, SDL) touches at start-up. Before November 2026 these were stubs answering 0, which for most of them means success with nothing written: Godot's
joypad code called through the NULL `IDirectInput8` that `DirectInput8Create` "succeeded" with, every program saw four XInput gamepads, `timeGetDevCaps` left the caps unset,
`GetAdaptersAddresses` left the list unset (the Godot editor walks it at start-up), `MapVirtualKey` gave 0 for every key (Godot's key codes come from it), and
`WSALookupServiceNext` "succeeded" forever.

- **user32 keyboard** (`src/Windows/user32/keyboard.inc`): `GetKeyboardLayout(List|Name)`, `Load`/`Unload`/`ActivateKeyboardLayout`, `MapVirtualKey(Ex)A/W`, `VkKeyScan(Ex)A/W`,
  `OemKeyScan`, `ToUnicode(Ex)`, `ToAscii(Ex)`, `GetKeyNameTextA/W`, `GetKeyboardType`, over win32k's US layout (`Win32kUserMiscKeyboard.cpp`); also `Get`/`SetDoubleClickTime`,
  `SwapMouseButton`, `MessageBeep`.
- **user32 DPI and display configuration** (`display.inc`): the awareness contexts with Windows' rules (`IsValid`, `GetAwarenessFrom`, `GetDpiFrom`, `AreDpiAwarenessContextsEqual`,
  `Set`/`GetThreadDpiAwarenessContext` with the "process's" mark that makes a thread follow the process again, `SetProcessDpiAwarenessContext`, `SetProcessDPIAware`,
  `IsProcessDPIAware`, `Get`/`SetProcessDpiAwarenessInternal`), `GetDpiForWindow`/`GetDpiForSystem`/`GetSystemDpiForProcess`, `GetSystemMetricsForDpi`, the
  logical/physical point functions (one monitor: the same point, refused outside the window), `GetDisplayConfigBufferSizes`, `QueryDisplayConfig`,
  `DisplayConfigGetDeviceInfo` (source, target, preferred mode, adapter name, advanced colour: none), `ChangeDisplaySettings(Ex)W`.
- **winmm** (`src/Windows/winmm/winmm.c`): `timeGetTime`, `timeGetSystemTime`, `timeGetDevCaps` (1 .. 65535 ms), `timeBegin`/`EndPeriod`, `timeSetEvent`/`timeKillEvent` over kernel32's
  timer queues (16 events, ids not reused at once, one-shot events gone once fired, one callback of an event at a time, time-critical priority, `TIME_KILL_SYNCHRONOUS`); 16 empty joystick slots
  (`JOYERR_PARMS`/`JOYERR_UNPLUGGED`); no wave, MIDI or mixer device (the open functions clear the handle and answer `MMSYSERR_BADDEVICEID`/`MMSYSERR_NODRIVER`).
- **xinput1_4** (`src/Windows/xinput1_4`): the kernel's game controllers through `NtTcosGamepad` (512, `src/Process/WindowsGamepad.hpp`; see
  [GameControllers.md](GameControllers.md)): XInput users 0-3 are the service's player slots 0-3, with state, rumble, capabilities, battery and key presses.
  An empty slot is `ERROR_DEVICE_NOT_CONNECTED`, a slot past 3 `ERROR_BAD_ARGUMENTS`. The ordinal-only exports @100-104 and @108 are there; every other
  name of the library (`xinput1_3`, `xinput9_1_0`, `xinputuap`) loads this one (`canonical_library_name`).
- **dinput8** (`src/Windows/dinput8`): `DirectInput8Create` hands out a real `IDirectInput8A/W`. `EnumDevices` lists the game controllers (one gamepad per
  occupied slot of the kernel's game controller service) and `CreateDevice` makes an `IDirectInputDevice8A/W` of one (`joystick.inc`; see
  [GameControllers.md](GameControllers.md)). `CoCreateInstance(CLSID_DirectInput8)` reaches its class factory (ole32 knows the class). Not done: the system
  keyboard and mouse devices, force feedback, action mapping.
- **avrt** (`src/Windows/avrt`): MMCSS registration for the standard task names (a time-critical thread priority until reverted; handles checked against a table).
- **iphlpapi** (`src/Windows/iphlpapi`): the loopback adapter (index 1) and one Ethernet adapter per kernel interface, whose IPv4 configuration comes from `NtSocketControl`
  operation 5 (new): `GetAdaptersAddresses` (Windows' layout; the size does not depend on the flags), `GetAdaptersInfo`, `GetIfTable`, `GetIfEntry(2)`, `GetIpAddrTable`,
  `GetAdapterIndex`, `GetBestInterface`, `GetNumberOfInterfaces` and the LUID/GUID/index conversions; the routing, neighbour and connection tables answer
  `ERROR_NOT_SUPPORTED`. No MAC address (the kernel does not report it), no IPv6.
- **Raw input** (`keyboard.inc` over `Win32kUserMiscInput.cpp`): `RegisterRawInputDevices`, `GetRegisteredRawInputDevices`, `GetRawInputData`, `GetRawInputBuffer`,
  `GetRawInputDeviceList`, `GetRawInputDeviceInfoA/W`, `DefRawInputProc`. The window manager reports every mouse and keyboard event, of the machine (`user::inject_*`, and the
  new `inject_mouse_motion` for a relative mouse: the raw motion is whole even where the cursor stops at a ClipCursor edge) and of `SendInput` (one record per INPUT, no device
  handle, absolute moves as `MOUSE_MOVE_ABSOLUTE`), as RAWMOUSE / RAWKEYBOARD; the input module makes a record for each registered process and posts WM_INPUT: `RIM_INPUT` to the
  foreground process at its registered window (else its focus window), `RIM_INPUTSINK` to another process registered with `RIDEV_INPUTSINK`, or with `RIDEV_EXINPUTSINK` when the
  foreground process does not take that input raw. `RIDEV_PAGEONLY`, `RIDEV_EXCLUDE` and `RIDEV_NOLEGACY` (no WM_MOUSEMOVE / button / wheel, or WM_KEYDOWN / WM_CHAR, for that
  process) are followed. Not done: `RIDEV_NOHOTKEYS`, `RIDEV_CAPTUREMOUSE`, `RIDEV_DEVNOTIFY` (WM_INPUT_DEVICE_CHANGE), HID devices other than the mouse and the keyboard, the
  records' extra information. Wine's raw-input tests pass except the cross-desktop cases (no `CreateDesktop`); the multi-process part still hangs now and then in its own waits.
- **One window system** (`src/Process/Win32k/Win32kUserRedirect.cpp`, `src/Process/Win32k/Win32kDesktopBridge.cpp`, `src/Desktop/Win32Windows.cpp`): every visible
  top-level window of a Windows program is a window of the desktop, stacked, activated, moved, sized, minimized, maximized and closed like the native ones, with its own
  taskbar button and Alt+Tab place. There is one coordinate space: win32k's screen is the desktop's window manager area (the bridge sets the screen size and the monitor
  work area at the desktop's first pump), so a window's rectangle is its desktop frame's bounds.
  - *Drawing, with no extra copy*: win32k redirects each top-level (`user::set_redirection`). A top-level and its children draw on a window surface of their own
    (`gdi::create_window_surface`; the screen DCs of the tree are aimed at it, origins and clips in surface coordinates), top-levels do not clip or repaint one another, and
    a pure move repaints nothing. The desktop's view of the window draws the surface straight from the kernel's memory (`draw_window`: `draw_image` with
    `BlendMode::Replace`, a row copy, under the system lock), the same one copy a native window costs. GDI's surface sink and the window manager's observer only note what
    changed (a fixed table in the bridge, guarded by the system lock).
  - *Frames*: the desktop draws the title bar, frame and buttons of a window with a caption; win32k's non-client sizes are the desktop frame's (`nc_margins`, so
    `AdjustWindowRectEx` agrees), and a maximized window fills the work area exactly. The title bar has the same buttons as a native program's window: the dock and
    tile buttons left of minimize, maximize and close, on every top-level window in the taskbar, fixed-size ones too (they keep their size and are placed in the middle
    of the half or grid cell; X and Wayland windows go through the same code). An owned window (a program's dialog) has only minimize, maximize and close, as a native
    dialog does. A window without a caption is an undecorated frame; a menu, tooltip or drop-down
    (`WS_EX_NOACTIVATE`, a tool window, or an owned topmost popup, all without a caption) is never activated by the desktop and has no taskbar button.
  - *Both ways*: what a program does to a window (show, hide, move, size, title, style, activation, destroy) reaches the desktop's frame at its next pump; what the user does
    to the frame goes to the program as Windows would send it: a drag or resize is a private `WM_SYSCOMMAND` (`0xF1F0`, the rectangle packed in lParam) that DefWindowProc
    turns into SetWindowPos in the program's own thread (so it gets WM_WINDOWPOSCHANGING/CHANGED, WM_MOVE, WM_SIZE), the buttons are SC_MINIMIZE / SC_MAXIMIZE /
    SC_RESTORE / SC_CLOSE (the program decides whether to close), and activation follows the desktop's active window (a native window taking it leaves no Windows window
    active). A change the user made is not undone by an older report of the program's while it catches up.
  - *GPU presents*: a Vulkan swapchain made for a window flips through `D3DKMTPresent` with the window's handle; the kernel copies the back buffer into the window's surface
    at the client area (`present_to_window` in `Dxg/DxgWork.cpp`, one row copy, taking the system lock, the process's dxg lock and the kernel's in the order the process exit
    hook does) and the desktop composites it like any window; a flip without a window, or of a window that is not redirected, still goes to the display. DXGI already
    presents through GDI (`SetDIBitsToDevice` into the window's DC), so it lands in the surface too.
  - *Input*: `gui::InputPump` taps see every device event before it becomes window events: key presses and releases (USB HID usages, turned into virtual keys, set-1 scan
    codes, E0 and the character a press types: `windows_key_of_usage`), and a relative mouse's motion as it came (`user::inject_mouse_motion`, whole for raw input). Keys go
    to the programs while one of their windows is the desktop's active window (a release always follows its press); the mouse while the pointer is over the picture of one
    of their windows (and no desktop window is on top there), a button pressed there is held, a program has captured the mouse, or a program confines the cursor while one
    of its windows is active. The desktop pointer then follows the Windows cursor, so ClipCursor and SetCursorPos keep it where the program wants; Ctrl+Alt lets a confined
    pointer go until the next click on a Windows window.
  - Checked in QEMU with `tests/windows/bridgetest.c` (a frame of the desktop with the program's title and a taskbar button; G, a click and raw mouse motion recolour it;
    dragging the title bar moves it without a repaint; maximize fills the work area and the program repaints at the new size; close ends the program) and
    `tests/windows/vkwindowtest.c` (a swapchain presenting into its window every frame, behind and in front of other windows). Host tests: `Win32kUserTest`
    (`test_redirection`), `Win32kGdiTest` (`test_window_surfaces`), `GuiTest` (`test_windows_screen`, with a fake session).
  - *Stacking*: the program's stacking order (SetWindowPos, activation) reaches the frames: the program's top window goes directly above its frame that is highest on the
    desktop, the others directly below it in the program's order, so the desktop's own windows keep their places. win32k keeps a window's owned windows directly above
    it (`apply_zorder`), so raising a main window, from the program or by a click, brings its dialogs along.
  - *Custom title bars and borders*: DefWindowProc turns `WM_NCLBUTTONDOWN` with HTCAPTION or a border code (HTLEFT .. HTBOTTOMRIGHT) into `SC_MOVE` / `SC_SIZE`, and those
    ask the desktop (`drag_requested` / `take_drag`) to drag the frame with the pointer until the left button is let go, the program hearing of it as for any move. A
    program that sends `WM_NCLBUTTONDOWN` itself (the usual custom title bar) or `SC_MOVE` works so.
  - *Cursor*: the desktop draws the cursor the program shows over its windows: the class cursor of the window under the pointer, or what the program's thread set with
    SetCursor since the pointer came into that window, hidden by `SetCursor(NULL)` or a negative `ShowCursor` count; the sizing arrows over a border of a window that
    draws its own. System cursors map to the desktop's shapes (arrow, I-beam, hand, wait, cross, the four sizing arrows, move, no); a program's own cursor is drawn from
    its frame 0 (colour bitmap with alpha or mask, or a monochrome AND/XOR mask) with its hot spot.
  - *Icons and titles*: `WM_SETICON` / `WM_GETICON` are kept per window; the frame and its taskbar button show the window's small icon (else its big one, else the
    class's), scaled to 16 x 16. Titles reach the desktop in UTF-8; the desktop's 8x16 font now reads UTF-8 and has the letters of Latin-1 Supplement and Latin Extended-A
    (a base letter with its accent) and look-alikes for common punctuation (dashes, quotes, the euro sign); other characters still show as `?`.
  - *Monitors*: the desktop gives win32k its monitors (rectangles and work areas, primary first; again when they change): `MonitorFromRect` / `FromPoint` / `FromWindow`
    pick by overlap or nearness, `GetMonitorInfo` answers each (`\\.\DISPLAY<n>`, the primary flagged), `EnumDisplayMonitors` calls back for each, and a window
    maximizes to the work area of the monitor it is mostly on.
  - *Vulkan sizes*: a swapchain image of another size than the client area is stretched over it (nearest pixel), as DWM does.
  - *Touch*: a finger the desktop's touchscreen puts on a Windows program's window (or one a program injects with `InitializeTouchInjection` /
    `InjectTouchInput`) is taken by the window under it for as long as it is down (`src/Process/Win32k/Win32kUserTouch.cpp`). It gets the Windows 8
    pointer messages: `WM_POINTERENTER`, `WM_POINTERDOWN`, `WM_POINTERUPDATE`, `WM_POINTERUP` (with `POINTER_FLAG_CANCELED` when the desktop
    cancels it) and `WM_POINTERLEAVE`, wParam the pointer id (from 2) and flags, lParam the screen point. `GetPointerType`, `GetPointerInfo`,
    `GetPointerTouchInfo` and the frame and history forms (one entry) read the rest. A window that called `RegisterTouchWindow` (it or an ancestor)
    gets `WM_TOUCH` instead, one `TOUCHINPUT` per message (`GetTouchInputInfo`, `CloseTouchInputHandle`). The first finger (none other down) that a
    program leaves to DefWindowProc becomes the mouse, moving the cursor and pressing the left button, so programs that know nothing of touch are
    clicked as before. `SM_DIGITIZER` reports an integrated multi-touch screen (and `SM_MAXIMUMTOUCHES` 10) once a finger has come. The kernel half
    is `NtUserCallTwoParam` codes `0x7C01` to `0x7C04` (TheoryCraftOS's own) and `NtUserInjectTouchInput`. Not done: pens as pointers, gestures
    (`WM_GESTURE`), pointer devices (`GetPointerDevices` lists none), `EnableMouseInPointer` (the mouse is never a pointer), coalescing, contact
    shapes (an 8-pixel finger, fixed pressure). Host test: `Win32kUserTest` (`test_redirection`); in QEMU: `user32test.c` (`test_touch`).
  - *DPI scaling*: on a desktop at a whole scale (200 %, 300 %) win32k works in device pixels. DPI-aware programs see them (and 96 x scale DPI) and
    are drawn sharp; unaware ones are virtualized to 96-dpi units and enlarged, as on Windows. See [Display.md](Display.md).
  - *Files dropped from the desktop*: a file dragged from the File Explorer (or a Wayland program's file let go) over a window that accepts files
    (`DragAcceptFiles`, `WS_EX_ACCEPTFILES`, it or the nearest ancestor under the pointer) is taken: let go, the window gets `WM_DROPFILES` with an
    HDROP that `DragQueryFile` / `DragQueryPoint` read and `DragFinish` frees. The file's name is the one Windows programs see
    (`layout::windows_view_of`: `C:\...`, the user's files under `C:\Users\Public\Desktop`). win32k queues the message with a ticket
    (`user::drop_files`, wParam the ticket, lParam `kDropTicketMark`); user32's `GetMessage` / `PeekMessage(PM_REMOVE)` turn it into the
    `DROPFILES` block in `GlobalAlloc` memory (`NtUserCallTwoParam` code `0x7C00`, TheoryCraftOS's own: the size, then the block), so the HDROP
    lives in the program's heap as on Windows. Text is not dropped (no OLE `IDropTarget` yet), nor files Windows programs cannot see (`/Linux`,
    `/AppStore`). Host tests: `Win32kUserTest` (`test_redirection`), `GuiTest` (`test_windows_drag_bridge`), `ProcessFilesTest`.
  - Checked in QEMU with `tests/windows/windowstest.c` (accented title and icon in the title bar and taskbar, I-beam and hand cursors, the owned window coming along when
    its owner is raised over the Terminal, a captionless window dragged by its own bar) and `vkwindowtest.c` maximized (the stretched picture fills the window).
    Host tests: `Win32kUserTest` (`test_redirection`: stacking, owner, drag requests, icon, UTF-8 title, cursors, custom cursor picture, stretched present, two
    monitors), `GuiTest` (`test_windows_more`, `test_font_unicode`).
  - Not done: `WM_SETCURSOR` and `WM_NCHITTEST` are not sent (a program that sets its cursor only in WM_SETCURSOR shows its class cursor; win32k's own hit test decides
    the non-client parts), animated cursors show frame 0, topmost windows are topmost only among the programs' windows, non-Latin scripts in titles, per-monitor DPI,
    the display configuration queries (`QueryDisplayConfig`, `EnumDisplayDevices`) still describe one display, and the desktop repaints its whole window when a program's
    picture changes (as for native windows).
- **Not done**: `TrackMouseEvent` from user32 (win32k tracks WM_MOUSELEAVE, but the service is not registered), WASAPI (`CoCreateInstance` of the device enumerator fails:
  Godot falls back to its dummy audio driver), DirectSound.
- **Tests**: `scripts/winetest.sh user32 tcos_input` (`tests/windows/wine/user32/tcos_input.c`: also raw input from SendInput, NOLEGACY, removal), `Win32kMiscTest`
  (`test_raw_input_dispatch`: foreground, sinks, page-only / exclude, injected records) and `scripts/winetest.sh winmm tcos_gameinput`
  (`tests/windows/wine/winmm/tcos_gameinput.c`: winmm, xinput by all three names, dinput8, avrt, iphlpapi), both 0 failures; Wine's winmm `timer` and `joystick` 0 failures
  (were 33 and 1), user32 `sysparams` about 550 (was 1595), `input` about 1700 (was 1967; the count varies with timing, and the raw-input part has hung once), `monitor`
  about 170 (it ran into a division by zero at 59 before and now reaches the display-configuration tests); host tests `WindowsSocketTest` (operation 5), `ModuleLoaderTest`
  (XInput names), `Win32kMiscTest` (display configuration and thread DPI contexts).

## Directory change notifications

`FindFirstChangeNotification`/`FindNextChangeNotification`/`FindCloseChangeNotification` and `ReadDirectoryChangesW` are backed by two services, `NtCreateChangeNotification`
and `NtNotifyChangeDirectoryFile`, this OS's own (real Windows has neither: both families go through the single `NtNotifyChangeDirectoryFile`, an IRP-based service that
completes asynchronously - not a fit for a kernel with no real asynchronous I/O, so both are synchronous here instead, and split into two services because the two
families bind to different kinds of handle - a dedicated notification handle for the first, an already-open directory handle for the second). A change notification
handle is an ordinary `ObjectManager` object (kind `ChangeNotification`) that behaves exactly like a manual-reset event: `WaitForSingleObject`/`WaitForMultipleObjects`
work on it unmodified, and `FindNextChangeNotification` is literally `NtResetEvent` on the same handle (it is not a separate service). It becomes signalled - and, for
`ReadDirectoryChangesW`, queues a `FILE_NOTIFY_INFORMATION`-style action-and-name record - when a file or subdirectory is created, deleted, renamed, hard-linked or
symbolically linked directly under the watched directory, or anywhere under it with `bWatchSubtree`/`WatchTree` true; the directory itself must exist when the handle
or watch is made. The `dwNotifyFilter`/`CompletionFilter` bits are accepted and kept but not matched against - any of those changes signals every watch of its
directory and queues it a record, regardless of which `FILE_NOTIFY_CHANGE_*` bits were asked for (the same kind of permissive simplification as the registry's access
checks). `ReadDirectoryChangesW` works both synchronously and overlapped (its own watch is made and kept on the directory handle's first call, from then on just
drained); an overlapped call's event is set and its completion routine, if any, queued as an ordinary APC, exactly like `ReadFileEx`/`WriteFileEx` already do - there
is no real asynchronous I/O underneath either, the call is always done at once. Only the RAM file system fires any of this (the one backing `C:\` in the demo and the
primary image); a change made through FAT/Ext/NTFS/BeFS is invisible to a watcher, since those are not reachable from a Windows program's `C:\` anyway. Not done: a
file deleted via `FILE_DISPOSITION_INFORMATION`/delete-on-close firing at the point the handle actually closes (only `NtDeleteFile` and an overwriting `CreateFile`
do), watching anything outside the RAM file system, and a `ReadDirectoryChangesW` buffer too small to hold every change already queued when it is called losing the
rest instead of returning them on a later call (each watch keeps only its most recent 32 pending changes anyway, so this is a narrow edge case).

## Common dialogs (comdlg32.dll)

`src/Windows/comdlg32/comdlg32.c`. Windows draws the common dialogs as windows of the program; user32/gdi32 are not implemented here, so the dialogs that need a person
are shown by the desktop and the program's thread waits. **`NtTcosCommonDialog`** (service 505, this OS's own; layout in `src/Process/WindowsDialogs.hpp`) takes one 72-byte
request (kind: open file / save file / colour, title, start path as a DOS path, filter list, initial colour, result buffer) and answers *chosen* or *cancelled*:
`WindowsDialogs.cpp` maps the DOS paths to the OS file system through the process's drive C: (`/Windows`) and back, and hands a `process::CommonDialogRequest` to
`IProcessHost::common_dialogs()` (`ICommonDialogs::run`, blocking). `desktop::Terminal` is the implementation for programs started from it: it opens the desktop's shared
`FileDialog` or `ColorDialog` and waits (a `kernel::ConditionVariable`) for the dialog's close handler. Answers: `STATUS_NOT_SUPPORTED` when the program has no screen (a
headless run, or a second dialog while one is open), `STATUS_BUFFER_TOO_SMALL` (with the length) for a short result buffer, `STATUS_OBJECT_PATH_NOT_FOUND` when the user
picked a file outside C:. Host test: `WindowsDialogTest` (fake screen, truncations and bit flips of the request).

In the DLL: `GetOpenFileName`/`GetSaveFileName` (A and W; both structure sizes; filter lists reduced to extensions for the dialog; `lpstrInitialDir`/initial name; the answer
in `lpstrFile` with `nFileOffset`/`nFileExtension`, `lpstrFileTitle`, `nFilterIndex`; default extension rules as Windows (plain extension of the filter wins, wildcard filters
use `lpstrDefExt`, `*.` adds nothing); `OFN_EXTENSIONDIFFERENT`; `OFN_NOCHANGEDIR`; a short `lpstrFile` gets `FNERR_BUFFERTOOSMALL` and the needed size in its first WORD),
`ChooseColor`, `GetFileTitle`, `CommDlgExtendedError` (per thread, reset by every call), and the structure checks of `ChooseFont`, `FindText`/`ReplaceText`, `PrintDlg`,
`PrintDlgEx`, `PageSetupDlg` with Windows' error codes (`CDERR_*`, `FRERR_BUFFERLENGTHZERO`, `E_INVALIDARG`/`E_HANDLE`). Without windows these cannot do more: the font
chooser ends with `CFERR_NOFONTS`, Find/Replace (modeless windows) with `CDERR_DIALOGFAILURE`, the print and page setup dialogs with `PDERR_NODEFAULTPRN` (a Windows
program has no spooler or printers). Not done: hook procedures and templates (accepted, never called), `OFN_ALLOWMULTISELECT` with several files (the file dialog picks one),
creating a new name in an Open dialog (`FileDialog` takes only existing files), the 8-filter limit of `FileDialog`, the COM `IFileDialog` (itemdlg), the data exports
`dwLBSubclass`/`dwOKSubclass`. Own checks in the Wine test harness: `scripts/winetest.sh comdlg32 tcos` (`tests/windows/wine/comdlg32/tcos.c`); Wine's own comdlg32 tests
need real windows.

## Exceptions and the machine

| Service | Number |
| --- | --- |
| `NtContinue` | 22 |
| `NtRaiseException` | 23 |
| `NtQuerySystemInformation` | 46 |

## How things behave

- **Threads** of one program run on all the cores, each on the page tables of the program; changes to the address space reach the other cores before the memory is given back
  (`Task::sync_tables`). Affinity masks (`SetThreadAffinityMask`, `SetProcessAffinityMask`) are honoured by the scheduler.
- **Scheduling**: the kernel's ready queue keeps 32 priority levels apart (`kernel::kPriorityLevels`); a core always runs the highest level that has something ready for
  it, round-robin (time-sliced) among threads at the same level, and a thread of a strictly higher level preempts one already running without waiting for its slice.
  `SetThreadPriority`/`SetPriorityClass` compute this absolute level from the Win32 priority class and the thread's relative priority (`windowsabi::absolute_thread_priority`,
  in `src/Process/WindowsProcess.cpp`) the same way real Windows does, and changing a process's class re-levels its existing threads (`repriority_threads`). Not done:
  priority boosting (a starved low-priority thread is never bumped up), and a process's own initial priority class from `CreateProcess`'s creation flags (it always starts
  at `NORMAL_PRIORITY_CLASS`; call `SetPriorityClass` afterwards).
- **Processes**: `CreateProcess` starts another program with its own address space; handles can be inherited (`bInheritHandles`), the standard handles redirected
  (`STARTF_USESTDHANDLES`), the child waited for and terminated. A child ends when the program that started it ends. `OpenProcess` gives access to the exit status and the wait.
- **Libraries**: `LoadLibrary`/`FreeLibrary` map and unmap DLLs after start-up, with their imports, reference counted; `DllMain` and TLS callbacks run. A DLL's own
  `__declspec(thread)` data works (up to 16 modules with thread-local data at once).
- **Files**: a read-only attribute and the times can be set (RAM and FAT file systems); other attributes are accepted and not stored. Byte-range locks are advisory and
  shared by all programs. File mappings of files are read into memory when made and written back when flushed, when the last view is closed and when the mapping is. They are
  kept coherent with the file the way Windows keeps views and `ReadFile`/`WriteFile` coherent: `NtWriteFile` copies what it writes into every data mapping of the
  file, `NtReadFile` reads what a writable mapping holds, and writing a mapping back updates the file's other mappings (`ObjectManager::file_written`/`file_read`).
  Two mappings of one file are still separate copies between those points: a write through one view reaches the other only when it is written back.
- **Hard and symbolic links** (`CreateHardLink`, `CreateSymbolicLink`; service `NtCreateSymbolicLink`, and `NtSetInformationFile`'s `FileLinkInformation` class for hard
  links, the same way `MoveFileEx` goes through `FileRenameInformation`) work on file systems that have a notion of a file apart from its one name — today the RAM file
  system (which is what the demo and the primary image's `C:\` both use), not FAT. A hard link shares its data, size, read-only flag and times with the name it was made
  from; writing or changing attributes through either name is seen through the other, and the data outlives either single name. A symbolic link's target is resolved
  transparently by `CreateFile`/`stat`-style access (reading, writing, traversing into a directory link) and, for a relative target, against the *link's own directory*
  (not the process's current directory), the one place a path here may use ".."; a directory listing (`FindFirstFile`) shows the link itself, with
  `FILE_ATTRIBUTE_REPARSE_POINT` set, rather than following it. There is no way yet to read a link's raw, unresolved target from a Windows program (no
  `DeviceIoControl(FSCTL_GET_REPARSE_POINT)` or `GetFinalPathNameByHandle`), and a target that crosses file systems is not supported, since this OS mounts only one drive
  for Windows programs anyway.
- **Overlapped I/O** is done at the call and the OVERLAPPED filled in; completion routines (`ReadFileEx`, `WriteFileEx`, timers, `QueueUserAPC`) run when the thread waits
  alertably.
- **User APCs** are delivered by the kernel, as on Windows: as a service returns (an alertable wait that ended with `STATUS_USER_APC`, `NtTestAlert`,
  `NtContinue`/`NtContinueEx` with TestAlert, and every thread's start through `LdrInitializeThunk`), the kernel writes Windows' `APC_STACK_LAYOUT` on the
  thread's stack and the thread enters ntdll's `KiUserApcDispatcher`, which calls the routine and goes on with `NtContinueEx` (one APC per entry; the next comes
  from that call). A special user APC (`QueueUserAPC2` with `QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC`) is delivered at any return to user mode, and a thread
  running in user mode is interrupted for it at the next clock tick (`windowsabi::deliver_user_apc`, Kernel/UserMode.cpp).
- **Locale and strings**: there is one locale, English (United States). `GetLocaleInfo`, `GetNumberFormat`, `GetCurrencyFormat`, `GetDateFormat`, `GetTimeFormat`,
  `LCMapString`, `GetStringType`, `CompareStringOrdinal`, `FindStringOrdinal`, `FoldString` and the enumerations work for it (Latin, Greek and Cyrillic letters have case).
- **Atoms** (local and global) share one table of 256 names in the program. **Completion ports** are queues programs post to (`PostQueuedCompletionStatus`, `GetQueuedCompletionStatus[Ex]`):
  no file I/O is asynchronous, so files associated with a port never post packets. **Process lists**: `CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS)`, `Process32First/Next` and
  `K32EnumProcesses` read `NtQuerySystemInformation` class 5 (one entry per running program, followed by its `SYSTEM_THREAD_INFORMATION` entries). `ReadProcessMemory`/`WriteProcessMemory` work on the
  program itself only; thread descriptions are kept per thread.
- **The console**: the terminal gives a program lines of text and takes text; on top of that kernel32 keeps what a Windows console has (`console.inc`): screen buffers
  of character/colour cells (`CreateConsoleScreenBuffer`, `SetConsoleActiveScreenBuffer`, the `Read/Write/Fill/ScrollConsoleOutput*` family), cursor, window, text
  attributes, input and output modes, the title, and ANSI sequences when the output mode has `ENABLE_VIRTUAL_TERMINAL_PROCESSING` (colours, cursor movement, erasing, cursor
  visibility, title). Text written with `WriteFile`/`WriteConsole` to the console goes into the model and, without the sequences, to the terminal; cell and cursor
  changes made with the other functions stay in the model, because the terminal cannot show them. Key events (`ReadConsoleInput`, `PeekConsoleInput`,
  `GetNumberOfConsoleInputEvents`, `WriteConsoleInput`, waiting on the input handle) are made from the typed text, a key down and a key up per character; no mouse, focus or resize events.
  `NtQueryInformationFile` class 24 on the console input says how many bytes could be read without waiting. `GenerateConsoleCtrlEvent` runs the program's own control handlers;
  Ctrl+C typed at the terminal still ends the program without running them.
- **Job objects** (`CreateJobObject`, `OpenJobObject`, `AssignProcessToJobObject`, `TerminateJobObject`, `IsProcessInJob`, `QueryInformationJobObject`,
  `SetInformationJobObject`; services 77–83): a process is in one job; the processes it starts join it (not with `CREATE_BREAKAWAY_FROM_JOB`, which needs
  `JOB_OBJECT_LIMIT_BREAKAWAY_OK`; `SILENT_BREAKAWAY_OK` lets children start outside). Enforced: the active process limit (`ERROR_NOT_ENOUGH_QUOTA`, also for a child), kill on
  close and `TerminateJobObject` (members see a flag at their next system call or timer tick, so a member blocked reading the console ends when the read returns).
  Kept and read back but not enforced: CPU time, working set, memory, affinity, priority and UI limits. Accounting has the process counts only (CPU times are 0). Completion
  port notifications (class 7) are refused with `ERROR_NOT_SUPPORTED`; there are no nested jobs.
- **Toolhelp and psapi**: `CreateToolhelp32Snapshot` takes processes, threads (`Thread32First/Next`), modules (`Module32First/Next`, for any running process, from this OS's
  `NtQuerySystemInformation` class 0x80: the process id in the first 8 bytes of the buffer) and, for this process only, heaps (`Heap32ListFirst/Next`, `Heap32First/Next`;
  `HeapWalk` walks the blocks of a heap). psapi: `EnumProcessModules`, `GetModuleBaseName`, `GetModuleFileNameEx`, `GetModuleInformation`, `GetProcessMemoryInfo`,
  `GetProcessImageFileName` (the `K32` names and the plain ones). Module paths of other processes are guessed: DLLs are `C:\Windows\System32\name`, and only the program's name
  is known. Memory counters are the mapped size of the address space; thread priorities and start addresses are as the thread was created.
- **Other processes' memory and threads**: a process handle (from `CreateProcess` or `OpenProcess`) works with `ReadProcessMemory`, `WriteProcessMemory`, `VirtualAllocEx`,
  `VirtualFreeEx`, `VirtualProtectEx`, `VirtualQueryEx` and `CreateRemoteThread[Ex]` (services `NtReadVirtualMemory` 84, `NtWriteVirtualMemory` 85; the other memory services take
  the handle). The work is done on the other program under its lock (`IProcessRuntime::remote_operation`, `windowsabi::run_remote`), and its page tables are rebuilt and given to its
  threads on every core. Reads and writes stop at the first page that is not committed (`ERROR_PARTIAL_COPY`, with the count); writes ignore page protection, as debuggers need.
  A remote thread's handle can be waited for, `GetExitCodeThread`, `GetThreadId`, `ResumeThread` (if created suspended) and `TerminateThread` work on it; other thread calls
  (contexts, priorities, APCs) do not. Code can be injected: write it into memory allocated with `VirtualAllocEx` and start a thread on it. There is no access check beyond having a handle.
- **Not provided**: debugging APIs, and most of the many exports of a real kernel32.dll that no program here has needed yet (`FindFirstChangeNotification`/
  `ReadDirectoryChangesW` - see "Directory change notifications" - and mailslots - see "Mailslots" - are both done). An ongoing audit (diffing this DLL's export
  table against a real kernel32.dll's) is filling these in a batch at a time - `lstrcat`/`lstrcmp`/`lstrcmpi`/`lstrcpy`/`lstrcpyn`/`lstrlen` (the bare,
  always-ANSI names, distinct from the `A`/`W` ones already there), `RtlCopyMemory`/`RtlMoveMemory`/`RtlFillMemory`/`RtlZeroMemory`/`RtlCompareMemory`,
  `GetEnvironmentStrings` (likewise bare/ANSI), `Beep`, `CancelIo`/`CancelIoEx`/`CancelSynchronousIo`, `GetCompressedFileSizeA`/`W`, `WinExec`, `OpenFile`, and
  `FatalAppExitA`/`W` are the first batch; debugging APIs, transacted file operations, serial port (`COMM`) functions, volume enumeration, and the rest are not
  done yet.
  A call to an import that nothing provides stops the program with a message saying which one.

## The kernel32 export audit (the last batch)

`src/Windows/kernel32/extra4.inc` carries the exports of a real kernel32.dll/kernelbase.dll that were still stubs (about 450 of them; `src/Windows/stubs/kernel32.inc` now lists only
what cannot or should not be implemented, see below). Two system services came with it, and two more were made to serve `VirtualAlloc2`:

- **`NtAlertThreadByThreadId` / `NtWaitForAlertByThreadId`** (118, 491; `WindowsObjects.cpp`): a flag on the thread's record. An alert that arrives before the wait is kept, so the
  wait ends at once. ntdll's `RtlWaitOnAddress` / `RtlWakeAddressSingle` / `RtlWakeAddressAll` (`ntdll/addr.inc`: one list of waiters under a spin lock, each waiter's node on its
  own stack) are made of them, and kernel32's `WaitOnAddress` / `WakeByAddressSingle` / `WakeByAddressAll` of those.
- **`NtAllocateVirtualMemoryEx`** (124; `WindowsMemory.cpp`): address requirements (lowest/highest address, alignment up to any power of two: more than needed is reserved, given back
  and the aligned spot taken at once, under the process lock), NUMA node, partition and attribute parameters (accepted, no effect), another process by handle. `VirtualAlloc2`,
  `VirtualAlloc2FromApp`, `VirtualAllocExNuma`, `VirtualAllocFromApp` use it. A user-physical-pages parameter answers `STATUS_NOT_SUPPORTED`.
- **`NtSetInformationVirtualMemory`** (443): prefetch, page priority and call-target lists are checked (ranges inside the user half, lengths) and accepted.
- **Continue handlers**: `RtlAddVectoredContinueHandler` / `RemoveVectoredContinueHandler` (ntdll `except.inc`) run after any handler that resumed execution.

In kernel32 (all in user mode, over the services above): resource enumeration (`EnumResource{Types,Names,Languages}{A,W,ExA,ExW}`), `GetBinaryType`, the file-API code page flag,
`SetEnvironmentStringsA`, write watch (`GetWriteWatch` reports every page of a `MEM_WRITE_WATCH` region as written: a superset, which is what a collector needs), offer/reclaim/discard,
the NUMA functions (one node), processor groups (one), working set size, shutdown parameters, affinity update mode, DEP and mitigation policies (kept, one-way), `Get/SetProcessInformation`,
`Get/SetThreadInformation` (memory priority, power throttling), ideal processor, CPU sets (ids 256 + processor index) and their masks, packages (a process is never packaged:
`APPMODEL_ERROR_NO_PACKAGE`; the name parsers and formatters work), application recovery and restart registration, the `Wer*` registrations (accepted and dropped),
`RaiseFailFastException`, power requests and `SetThreadExecutionState`, tape and firmware-variable functions (the answers of a machine without them), console aliases (`AddConsoleAlias`,
`GetConsoleAlias*`, per program), `FindFirstFileNameW` / `FindNextFileNameW` (hard links: the volume is walked when the file has more than one), `BackupRead` / `BackupWrite` / `BackupSeek`
(the data stream only), `ReadDirectoryChangesExW` (extended records made from the standard ones, synchronous calls), `GetFileInformationByName`, the transacted file functions (there is
no transaction manager: they fail with `ERROR_INVALID_HANDLE`/`ERROR_TRANSACTIONAL_CONFLICT`), thread pool I/O (`CreateThreadpoolIo` and friends: a port and a thread of their own per
object), `SetTimerQueueTimer`, `RegisterWaitForSingleObjectEx`, private namespaces and boundary descriptors (a namespace is a directory object, so "Alias\\Name" works), memory resource
notifications, psapi (`K32QueryWorkingSet(Ex)`, `K32GetPerformanceInfo`, mapped file names of program images), `GetDurationFormat(Ex)`, `GetUILanguageInfo`, `IsValidUILanguage`,
`EnumSystemGeoNames`, `VerLanguageName`, extended `CONTEXT` (`InitializeContext(2)`, `LocateXStateFeature`, `Get/SetXStateFeaturesMask`, `CopyContext`), enclaves / I/O rings / user-mode
scheduling / thread profiling (`ERROR_NOT_SUPPORTED`).

**Still stubs** (`stubs/kernel32.inc`): the undocumented internals of Windows (`Base*`, `Basep*`, `Quirk*`, `Termsrv*`, `Nls*`, `Reg*`, `Werp*`, VDM and 16-bit DOS support, the `*Worker`
activation-context entry points, calendar helpers such as `GetCalendarDateFormat`), the process snapshot API (`Pss*`), the LZ file compression functions (lz32.dll's, listed here by the
import library), the compiler intrinsics the import library lists (`_InterlockedXxx`, `__readmsr`, ...: not exports of a real kernel32.dll), `CheckTokenMembershipEx`,
`GetStringScripts` / `VerifyScripts`, `GetMappedFileName` of a data view (only program images are named), `SetVolumeLabel` (answers `ERROR_ACCESS_DENIED`: no service sets the label).

## The shell (shell32.dll) and COM (ole32.dll)

`src/Windows/shell32` is a real DLL (the rest of the shell libraries are still stubs): freestanding C over kernel32, advapi32's registry and user32, built against
mingw-w64's headers. One file per part (see the comment at the top of `shell32.c`). What works:

- **Folders.** Known folders and CSIDLs (`folders.inc`): `SHGetFolderPath*`, `SHGetKnownFolderPath`, `SHSetKnownFolderPath` (redirection in `HKCU\...\Explorer\User Shell Folders`),
  `SHGetSpecialFolderPath`, the item-list forms, and `IKnownFolderManager`/`IKnownFolder`. The profile is `%USERPROFILE%` (`C:\Users\Default`); the per-user and common
  folders are made on first use, Windows/System32/Fonts and the like are not. Virtual folders (This PC, Recycle Bin, Network, Control Panel, Printers) have GUID items and no path.
- **Item lists and folders** (`pidl.inc`, `items.inc`): the `IL*` functions, `SHParseDisplayName`, `SHBindToParent`, `SHGetNameFromIDList`, `IShellFolder`/`IShellFolder2`/`IPersistFolder3` for
  the desktop, This PC and file system folders, `IEnumIDList`, `IShellItem`, `IShellItemArray`, and a data object with `CF_HDROP` and "Shell IDList Array". The item formats are this OS's
  own (documented at the top of `pidl.inc`; programs treat them as opaque). The desktop folder is `C:\Users\Default\Desktop` (the public desktop is enumerated too).
- **File operations** (`fileop.inc`): `SHFileOperation` (copy, move, rename, delete with wildcards, several sources, `FOF_RENAMEONCOLLISION`, name mappings, the `DE_*` codes), the
  recycle bin (`C:\$Recycle.Bin\<SID>` with `$I`/`$R` files; `SHQueryRecycleBin`, `SHEmptyRecycleBin`), `SHCreateDirectoryEx`, unique names, `PathResolve`, `PathCleanupSpec`. There are no
  dialogs: where Windows would ask, the answer is yes.
- **ShellExecute** (`exec.inc`): `ShellExecute[Ex]`, `FindExecutable`, associations from `HKEY_CLASSES_ROOT` (extension -> class -> `shell\<verb>\command`, `%1 %L %* %2-%9 %~N`, the shell's own
  rules for splitting parameters), programs started with CreateProcess, URL protocols from the registry. No DDE.
- **Shortcuts** (`link.inc`): `CLSID_ShellLink` with `IShellLinkW/A`, `IPersistFile`, `IPersistStream`, `IShellLinkDataList` (flags only); files are written with a target list and Unicode strings,
  read with or without LinkInfo; hostile input is bounds-checked (test: truncations and bit flips).
- Also: `SHGetFileInfo` (names, attributes, executable type), drag and drop (`DragQueryFile`), change notifications (in-process), notification-icon bookkeeping, shared memory
  (`SHAllocShared`...), `CommandLineToArgvW`, the She* helpers, drive helpers, `SHGetMalloc`.
- **Not provided** (they answer with a failure, never crash): everything that needs a window system or icons (`SHBrowseForFolder`, `ExtractIcon*` pictures, `SHGetImageList`, context menus,
  views, property sheets, `Shell_NotifyIcon` display), `SHGetFileInfo`'s icon, DDE, the property store, `IShellItem2`, libraries, network shares.

`src/Windows/ole32` is the COM runtime of one process: `CoTaskMem*`, apartments (counted per thread), GUID/ProgID strings, `CoGetClassObject`/`CoCreateInstance` for in-process servers (the registry's
`InprocServer32`, `CoRegisterClassObject`, and shell32's own classes without registry entries), bind contexts, `CreateStreamOnHGlobal`, `ReleaseStgMedium`, `PropVariantClear`. There is no RPC,
so out-of-process servers, marshalling, monikers and the clipboard are still stubs. shlwapi gained `StrRetTo*`, `SHStrDup`, the `SH*Value` registry helpers, `SHCreateStreamOnFile`, `AssocQueryString`;
user32 the `Char*`/`IsChar*` functions. No new NT system services were needed: everything above sits on the existing file, registry, section and process services.

Tests: `tests/windows/shell32test.c` (168 checks; run it as `shell32_own.exe` through `scripts/winetest.sh shell32 own`, with `WINETEST_EXTRA=<procchild.exe>` for the ShellExecute checks) and Wine's
`tests/windows/wine/shell32` (status in the table of `tests/windows/wine/README.md`).

## The command interpreter (cmd.exe)

`C:\Windows\System32\cmd.exe` (`src/Windows/cmd`) is what `%ComSpec%` names: a real 64-bit program, freestanding C over kernel32 (`cmd.c`), around an
interpreter that has no Windows in it (`batch.inc`, which `tests/CmdBatchTest.cpp` runs on the development machine over a pretend file system). The desktop's
Start menu starts a shortcut to a batch file with it, as Windows does (`cmd.exe /c "C:\...\file.bat" <the shortcut's arguments>`, see
`run_batch_with_cmd` in src/Desktop/InstalledApps.cpp). Unigine Heaven's launcher is one: `heaven.bat` changes to `%~dp0/bin` and `start`s `browser_x86.exe`.

- **Command line.** `cmd /c <command>` (runs it, ends with its exit code), `cmd /k <command>` (runs it, then reads commands), `cmd` alone (reads commands from
  the standard input until `EXIT` or its end), `/q` (ECHO OFF), the quote rule of `/c` and `/s` as in cmd; `/d /a /u /t: /e: /f: /v:` are accepted and ignored.
- **Batch files.** `@`, labels and `::`, ECHO ON/OFF with the prompt echo, `%%`, `%0`-`%9`, `%*`, the modifiers `%~fdpnx0`, `%NAME%`, `%NAME:~a,b%`,
  `%NAME:old=new%` (and `*old=`), `%CD%`, `%ERRORLEVEL%`, `^`, `&`, `&&`, `||`, redirection (`>`, `>>`, `<`, `2>`, `2>&1`, `nul`). Built in: REM ECHO
  CD/CHDIR `X:` SET START (title, `/D`, `/WAIT`; a batch file goes to a new cmd) CALL (a file or a `:label`) GOTO EXIT [/B] IF ([NOT], `/I`, EXIST, ERRORLEVEL,
  DEFINED, `==`) SHIFT PUSHD POPD PAUSE TYPE VER, and TITLE CLS COLOR SETLOCAL ENDLOCAL VERIFY that do nothing. A program is looked for in the current
  folder, then PATH's folders, with PATHEXT's extensions, and waited for; a batch file named without CALL takes over, as in cmd. A file is read as UTF-8
  when it is that, else in the OEM code page.
- **Not done.** Blocks in parentheses (so `IF ... ( ... ) ELSE ( ... )` and FOR), pipes, `SET /A` and `SET /P`, delayed expansion (`!VAR!`), SETLOCAL's
  scope, listing the whole environment (`SET` alone), DIR/COPY/DEL/MKDIR and the other file commands, `START` of a document or a URL (only programs and
  batch files), and a 32-bit cmd.exe in SysWOW64 (a 32-bit program that starts `cmd.exe` gets the 64-bit one, which is what `%ComSpec%` says anyway). A
  line that needs what is missing says "... is not supported" and the batch file goes on. A shortcut to a batch file whose own arguments are quoted
  gets more than two quotes after `/c`, so cmd's rule takes the first and the last away, as it would on Windows for that command line.

Tests: `tests/run_host_tests.sh CmdBatchTest` (Heaven's launcher, expansion, the commands, flow, programs, redirection, truncations and single-character
changes of a batch file) and `InstalledAppsTest` (`test_batch_shortcuts`: the Start menu entry and its arguments). In QEMU: `KEEP=ON RUN=ON
tests/winget_qemu.sh Unigine.HeavenBenchmark` (see docs/AppManager.md).

## Stubs: every service and every export is in place

Nothing a program links against is missing, even where nothing is implemented yet (`scripts/gen-windows-stubs.py` produced the lists from the mingw-w64 import libraries, which name the exports of the real DLLs).

- **System services.** `src/Windows/tcos_syscalls.h` and `WindowsSyscallNumber` number all 513 `Nt*` services of ntdll.dll (the services of Windows and this OS's own, `NtTcos*` and the like) as Windows numbers them: from 0 in the order of their names, so a new service renumbers the ones after it (`scripts/gen-windows-stubs.py` rewrites both files). Each stub of ntdll.dll is in a section of its own, `.text$nt$<name>`, which the linker sorts by name, so the stubs lie in the order of their numbers and the number rises with the address: programs and Wine's `test_syscall_numbers` read the numbers from the stubs and expect that (every `Nt` export is a stub, every number below the count is one, and none is missing). A number below `kWindowsServiceCount` that has no code answers `STATUS_NOT_IMPLEMENTED`; a number above it is `STATUS_INVALID_SYSTEM_SERVICE`. ntdll.dll has the stub of every service (`ntdll/services.inc`) and the `Zw*` twin of each at the same address (`ntdll/zw.inc`). The one export left an ordinary function is `NtQuerySystemTime`, which reads KUSER_SHARED_DATA as Windows' does; it sits where its stub would be (`NT_SERVICE_PLACE`). The 1540 services of win32k (`NtUser*`, `NtGdi*`, `NtDxgk*`, ...) are a second table numbered from 0x1000 (`kWin32kServiceBase`, as Windows does), named in `scripts/win32k-services.txt` (taken from Wine's `win32u.spec`); their stubs are the exports of `win32u.dll` (`src/Windows/win32u`). gdi32.dll calls the NtGdi* ones (see *gdi32.dll* below).
- **win32k services.** The kernel side lives in `src/Process/Win32k` (framework `Win32k.hpp`: service table, `Call`, system lock, process-exit hooks; modules: GDI, window manager, user-misc, composition/other, and the Direct3D thunks in `Dxg/`, installed by `win32k::install()` / `install_dxg()`). About 720 of the 1539 services have handlers (GDI 168, window manager 146 + 3 private upcall services, user-misc ~119, composition 165, Direct3D 122); the rest still answer `STATUS_NOT_IMPLEMENTED`. The window procedure upcalls are done by `win32u.c` (wrapper exports around renamed raw stubs). Per-module design, gaps and the lists of unimplemented services: `docs/win32k/*.md`. Tests: `tests/run_host_tests.sh Win32kCoreTest Win32kGdiTest Win32kUserTest Win32kMiscTest Win32kCompositionTest Win32kDxgTest` (the misc test runs alone, with fakes for the other modules).
- **Exports.** `src/Windows/stubs/<dll>.inc` lists, per DLL, the exports that are not implemented; `stubs/stubs.c` compiles them into functions that return the failure value of the library (`STATUS_NOT_IMPLEMENTED` for ntdll.dll, `E_NOTIMPL` for the graphics libraries, `GpStatus::NotImplemented` for gdiplus.dll, and so on; `WINDOWS_STUB_RESULT_*` in `CMakeLists.txt`). A line `X(Name, result)` gives a function its own failure value (FALSE, NULL, a GpStatus error) and `X(Name, result, error)` also sets the thread's last error, as Windows does for a Win32 function whose failure the caller reads with `GetLastError`. To implement one, write it in the DLL and delete its line from the list (a duplicate is a link error). The five real DLLs link their list in; the other libraries (user32, gdi32, shell32, ole32, ... 71 in all, see `WINDOWS_STUB_LIBRARIES` in `CMakeLists.txt`) are DLLs of nothing but stubs. All of them are files of `/Windows/Windows/System32`.
- **Gaps.** Only functions are stubbed (not data exports such as `_environ`), and names that are not C identifiers (C++ decorated names) are left out. `api-ms-win-*` still fold into kernel32.dll (see `canonical_library_name()`), so their extra exports are not listed.
- **kernelbase.dll** (`src/Windows/kernelbase`) is a library of its own (its file in System32 and SysWOW64, its own module handle and export directory). It implements the console control handlers (`SetConsoleCtrlHandler`, `CtrlRoutine`, which kernel32.dll forwards to it, as on Windows); every other name kernel32.dll exports, kernelbase.dll exports as a forwarder to kernel32.dll, made at build time from the kernel32.dll just built (`scripts/gen-kernelbase-def.py`). Open: the rest of the base API still lives in kernel32.dll, so the direction of most forwarders is the reverse of Windows' (`RtlFindExportedRoutineByName(kernelbase, ...)` finds only kernelbase's own functions), and functions that only kernelbase.dll exports on Windows are kernel32 exports here too.


## dbghelp.dll

`src/Windows/dbghelp` (`dbghelp.c` and the `.inc` files it includes; `dbghelp.h` and `minidumpapiset.h` are Wine's headers, adapted to mingw's `windows.h`) implements the image helpers, the
symbol handler, the x64 stack walker and minidumps in user mode. **No new system call was needed**: it runs over `ReadProcessMemory`, `VirtualQueryEx`, the process snapshot, the
module list (`K32EnumProcessModules`), `NtQueryInformationThread` (the TEB) and the thread context calls, which cross process boundaries already.

- **Image helpers** (`image.inc`): `ImageNtHeader`, `ImageRvaToSection/Va`, `ImageDirectoryEntryToData(Ex)`, `GetTimestampForLoadedLibrary`, `ImagehlpApiVersion(Ex)`.
- **Symbol handler** (`symbols.inc`, `lookup.inc`): one list of modules per process handle (`SymInitialize`, `SymLoadModule(Ex)`, `SymUnloadModule`, `SymRefreshModuleList`, `SymCleanup`,
  options, search path, `SymGetModuleInfo(W)64`, `SymEnumerateModules`). A module is read from the memory of the process or from its file; its symbols are the PE export table and the
  **COFF symbol table** of the file (what mingw's linker leaves in an unstripped image), kept sorted by address. `SymFromAddr/Name/Index(W)`, `SymEnumSymbols(Ex)(W)`, `SymSearch(W)`,
  `SymNext/Prev`, the `IMAGEHLP_SYMBOL64` forms, `SymAddSymbol`/`SymDeleteSymbol` (virtual symbols), `SymMatchString/FileName`. A module is found for any address in a process
  (`SymGetModuleBase64` loads it when the symbol handler does not have it yet). Module loading follows Windows: loading at a base that is taken answers 0 with `ERROR_SUCCESS`, a base
  inside an older module replaces it, a base of 0 takes the file's own (`ERROR_INVALID_ADDRESS` if taken, `ERROR_NO_MORE_FILES` if there is no file), the size the caller gives wins.
- **Unwinding** (`stack.inc`): `StackWalk64`/`StackWalkEx` for AMD64: the UNWIND_INFO interpreter (pushes, allocations, frame register, saved registers, chained and indirect entries,
  machine frames) reading through the caller's memory routine, the function table from `SymFunctionTableAccess64` (a copy of each module's `.pdata`). A pc inside an epilogue is not
  recognised; the walk is right from call sites, bodies and prologs.
- **Minidumps** (`dump.inc`): `MiniDumpWriteDump` of any process the caller can read (thread list with contexts and stacks, module list, system and miscellaneous information, memory list or,
  with `MiniDumpWithFullMemory`, the 64-bit memory list; exception, memory-info, thread-info and thread-name streams; user streams) and `MiniDumpReadDumpStream`.
- **Names and files** (`undname.inc`, `paths.inc`): `UnDecorateSymbolName(W)` for the common MSVC signatures (global and member functions, static data, builtin types, pointers, references,
  classes with scopes, constructors, destructors; anything else falls back to the qualified name), `MakeSureDirectoryPathExists`, `SearchTreeForFile`, `EnumDirTree`, `FindFileInPath`,
  `FindExecutableImage`, `FindDebugInfoFile`, `EnumerateLoadedModules*`.
- **Not done.** PDB, DWARF and CodeView readers (so no lines, types, locals, source files: those calls fail with `ERROR_MOD_NOT_FOUND`/`ERROR_NOT_SUPPORTED`), symbol servers (`SymSrv*`, the
  index functions of Wine's `path.c`), the callback of `MiniDumpWriteDump`, handle data and token streams, 32-bit `StackWalk`, inline frames, the debugger-extension exports.
- **Gotcha (fixed).** mingw's ntdll import library lists some of kernel32.dll's functions (`OpenThread`, `QueueUserAPC`, `IsWow64Process`, ...), which had given ntdll.dll stubs of them that shadowed the real ones in any DLL linking `libntdll.a` first. `scripts/gen-windows-stubs.py` now leaves kernel32's names out of ntdll's list.
- **Tests.** `scripts/winetest.sh dbghelp tcos` runs `tests/windows/wine/dbghelp/tcos.c` (193 checks: image helpers, symbols of kernel32's exports and of the test program's COFF table, the stack
  walk through three frames, name decoding, directories, minidumps of the process itself in both modes, read back). Wine's own tests: `dbghelp` 89 -> 17 failed checks (the rest need files this OS does not have, a 32-bit process, and
  `STATUS_INVALID_CID` from a bogus process handle); `minidump` crashed with an access violation and now runs through (56 failed: the callback, the debug-event exception tests, `kernelbase.dll` as a
  module of its own); `path` is unchanged at 457 (all of it symbol-server and PDB indexing: `SymSrv*`).

## dxgi.dll and d3d12.dll

`src/Windows/dxgi/dxgi.c` and `src/Windows/d3d12/` (`d3d12.c` and the `.inc` files it includes) are user-mode drivers of the kernel's Direct3D (`src/Kernel/Dxgkrnl`, services in
`src/Process/Win32k/Dxg`, see `win32k/Dxg.md`). Both reach it through the D3DKMT thunks of gdi32.dll (which now exports every `D3DKMT*` that has a service: the 165 that were stubs),
with the structures written by offset in `src/Windows/dxcommon.h` (the offsets of `DxgLayouts.hpp`). The vtables of the COM objects are generated by `scripts/gen-dx-vtables.py` from the
functions named `<prefix>_<Method>` in the sources (run it after adding a method; a method nobody wrote answers `E_NOTIMPL`).

- **dxgi.dll**: `CreateDXGIFactory/1/2` and the interfaces up to `IDXGIFactory6`, `IDXGIAdapter4`, `IDXGIOutput6` and `IDXGISwapChain3`. Adapters are the kernel's (name, memory and capabilities
  from `D3DKMTQueryAdapterInfo`; the CPU renderer is reported as the software adapter), one output per adapter that has a display, its modes from the kernel's list at 60 Hz. A swap chain is made
  with the device it is given (a Direct3D 12 command queue, a Direct3D 11 or 10 device; it asks it for `ITcosPresenter`, `src/Windows/tcosdx.h`, which makes the buffers and hands over their
  pixels) and presents by `SetDIBitsToDevice` on the window. A device of any other runtime (DXVK, vkd3d-proton, a program's own) gets the **fallback swap chain**: the buffers are made with its
  public `CreateTexture2D` / `CreateCommittedResource` (format, count, the bind flags of `BufferUsage`, `GDI_COMPATIBLE`), and `Present` copies the buffer to memory with public calls only
  (Direct3D 11 and 10: `CopyResource` into a staging texture and `Map`; Direct3D 12: a command list of the queue's type on the swap chain's queue - barrier PRESENT -> COPY_SOURCE,
  `CopyTextureRegion` into a readback buffer, barrier back - and a fence wait), then shows it the same way; `ResizeBuffers`, `GetBuffer`, the full-screen state and the statistics are the same
  code for both. A Direct3D 12 swap chain takes the flip effects only and its `GetCurrentBackBufferIndex` moves on at each `Present`; a Direct3D 10/11 one always draws into and shows buffer 0
  (Windows renames its buffers), whatever its effect; a flip effect needs two buffers (Wine's `test_swapchain_backbuffer_index`). The `D3DKMT*` exports are forwarders to gdi32.dll (`dxgi.def`).
  Not done: exclusive full screen (`DXGI_ERROR_NOT_CURRENTLY_AVAILABLE`), output duplication, gamma, HDR, frame statistics, `IDXGIDevice` and the surface interfaces (no Direct3D 10/11
  runtime exists), tearing, the debug interfaces.
- **d3d12.dll**: `D3D12CreateDevice` (feature level 11_0), `D3D12SerializeRootSignature` and the versioned one, the device, command queues, allocators and lists, fences (with events), committed,
  placed and heap resources, descriptor heaps and every view, samplers, root signatures, graphics and compute pipeline states (DXBC and DXIL shaders go to the kernel as they are), buffer and
  texture copies with the footprints, clears, draws (instanced, indexed), dispatch, root constants / descriptors / tables, depth testing, blending, stencil, `Map` of upload and readback buffers,
  `CheckFeatureSupport`. A command list records the kernel's command stream (`CommandStream.hpp`) in chunks of at most 64 KiB and 1000 allocations and `ExecuteCommandLists` renders them; the CPU
  copy of an upload buffer goes to the kernel before every execution, a readback buffer is read when it is mapped; GPU addresses are made up (a 64 KiB aligned range per buffer).
  What a program can use is what the adapter's graphics device takes: `DeviceInfo::limits` (vertex inputs, interpolants, texture units, render targets, vertex buffers) reaches
  the kernel's `AdapterCaps`, the UMDRIVERPRIVATE blob and `CheckFeatureSupport`, which says feature level 11_0 only when the device has 16 inputs, 16 interpolants, 16 texture units and
  8 targets (else 9_3 or 9_1, and `D3D12CreateDevice` refuses a minimum level above it). The CPU renderer takes all of the capacity (16, 16, 16, 8 and 8 vertex buffers: up to 16 float vertex
  attributes from up to 8 input slots, per-vertex or per-instance, 16 sampled textures, 8 render targets with independent blending); the GPU backends say what their encoders were made
  for (virgl, SVGA3D, Gen9, Vega M, V3D: 4, 4, 2, 4 and 1), and a pipeline, shader or stream that needs more is refused with `DXGI_ERROR_UNSUPPORTED`. Still the kernel's model, whatever the
  device: vertex attributes of one to four 32-bit floats, four unordered access and four buffer shader resource buffers (and those only on buffers made with unordered access), no depth-only
  pass (a depth clear waits for the next pass with a colour target), no multisampling or 1D textures, mip chains and arrays only on sampled textures, no texture UAVs, sampler addresses
  that repeat or clamp, and no resource state validation (barriers are ignored but aliasing ones).
  Also (`extras.inc`): **queries** (occlusion, binary occlusion, timestamps; `ResolveQueryData` is a `CopyBuffer` from the query buffer), **`ExecuteIndirect`** (the kernel has no indirect
  draw: the list keeps a copy of its state at the call and the commands are recorded when the list is executed, after the argument buffer's producers ran; draw, indexed draw, dispatch, root
  constants and views, vertex and index buffer arguments, with a count buffer), **bundles** (the calls are logged and made again on the list that executes the bundle) and **tiled
  resources** (`CreateReservedResource` of buffers and of 4-byte colour textures in whole 128 x 128 tiles, with mip chains: the levels below a tile in either direction are the
  **mip tail**, one tile; `UpdateTileMappings` with regions, boxes and range flags, `CopyTileMappings` (from the mapping the DLL keeps), `CopyTiles` in both directions (a tile is
  64 KiB: the rows of a 128 x 128 block, or the packed levels one after the other), `GetResourceTiling` with the packed mip info; tier 1), **predication** (`SetPredication` cuts the list into chunks
  that carry the predicate; the 64-bit value is read when a chunk is run and EQUAL_ZERO skips it when the value is zero, NOT_EQUAL_ZERO when it is not; the queries of a skipped chunk
  are skipped with it) and **stream output** (`SOSetTargets`, pipeline states with a stream output declaration; the captured outputs are found by name in the output signature of the
  geometry or vertex shader; a target starts at its view's offset; a pipeline with no pixel shader gets a do-nothing one and a draw with no render target a 1 x 1 one; the bytes written
  go to `BufferFilledSizeLocation` after the list ran, counted from the view's start, so a program that relies on the hardware reading that value when it binds again starts over instead).
  Not implemented: pipeline statistics and stream output *queries*, mip-tail tiles with more than one tile, mipmapped or array render targets, tiled depth or multisampled
  resources, shared handles, `WriteToSubresource`, the debug layer, root signature deserializers.
- **New in the kernel for them** (no new system call number: the work goes through `NtGdiDdDDIEscape` and `NtGdiDdDDIRender`): the stream ops `CopyBuffer` and `CopyBufferImage` (buffer to
  buffer, rectangle of a mip level or layer of an image to and from rows of a buffer) `CopyBuffer` reads and writes reserved buffers and query results, reserved textures have mip chains (`VidMm.cpp` `tile_spot`), and the escapes `QueryStreamOutput` (how far stream output got in a buffer), `CreateRootSignature`, `CreateDescriptorHeap`, `WriteDescriptors`, `CopyDescriptors`,
  `UpdateTileMappings`, `QuerySync` (a fence's value; Direct3D 12's `GetCompletedValue`) and the destroy ones (`DxgKernel.hpp`). Host tests: `DxgkrnlTest` `test_d3d12_copies_and_escapes`.
- **Tests.** `tests/emulated_dx.sh` builds the host emulator with the kernel's Direct3D under it (win32k + `dxgk::Kernel` with the CPU renderer) and runs `tests/windows/d3d12test.c`, the real
  DLLs end to end: adapters and outputs, a triangle with a root signature and pipeline state read back, a textured quad (descriptor table, static sampler), depth testing with an index buffer and a
  root constant buffer view, a compute shader, copies, fences and events, the swap chain, the serializer and device queries (570 checks: with queries, indirect execution, a bundle, tiled buffers and mip-chain textures, predication, stream output, the address modes of a sampler, mipmaps, vertex formats, depth-only passes and multisampling). `tests/d3d12_qemu.sh` runs the same program on the real kernel in QEMU with `virtio-gpu-gl`, where the kernel's Direct3D draws through virglrenderer on the host's GPU: the same 570 checks pass there (`docs/Direct3DKernelMode.md`, "Direct3D 12 on the 3D hardware"). Not run on other GPUs or by Wine's tests.

### Objects that are not the library's own (all Direct3D DLLs)

A pointer a program hands to dxgi.dll, d3d12.dll, d3d11.dll, d3d10*.dll, d3d9.dll, d3d8.dll or ddraw.dll is not always an object of that library: a proxy (ReShade, an overlay, a frame
limiter) hands out wrappers of the runtime's objects, and a foreign runtime (DXVK, vkd3d-proton, a program's own Direct3D 12 core) has objects of its own layout. The design rule,
`src/Windows/tcos_object.h`:

- Every object of these libraries answers `QueryInterface(IID_ITcosObject)` (`{7c0e5a10-2d5e-4a5d-9a7e-54434f530102}`) with its canonical interface pointer, the object itself, AddRef'd
  (`dx_QueryInterface` in `dxcommon.h`, the d3d9 and d3d11 children, the d3d11 device and context). A proxy that forwards the IIDs it does not know - as ReShade does - hands back the object
  it wraps; a foreign object answers `E_NOINTERFACE`.
- Wherever a library needs the internals of an object it did not just make itself (its own struct, a private export of the runtime below), it checks the vtable first, then asks
  `IID_ITcosObject` and checks the vtable of what came back (`tcos_own`, `tcos_own_any`), and otherwise fails with what Windows answers for an invalid argument there (`E_INVALIDARG` for
  Direct3D 12/11 interop, `D3DERR_INVALIDCALL` for Direct3D 9, `DXGI_ERROR_INVALID_CALL` for dxgi), never reading the object's memory. So a proxy's wrapper works wherever the object
  itself would, and an object of another runtime is refused cleanly.
- The private exports (`TcosD3D12*` in `tcosdx.h`, `TcosD3D9*`) take only their library's objects and return a failure for anything else (`E_INVALIDARG` / `D3DERR_INVALIDCALL`, a count
  of 0); the callers check it. `TcosD3D12Object(object, riid, out)` hands a runtime above d3d12.dll's own object behind a program's pointer: `D3D11On12CreateDevice` takes the program's
  device and queue with it (and the queue must be the device's), `CreateWrappedResource` the resource (of the same device), so every call d3d11.dll makes afterwards is to d3d12.dll's objects.
- Inside a library the `*_of` helpers that turn an interface a program passes into the library's struct (d3d9's surfaces, textures, buffers, declarations, shaders, swap chains; d3d11's
  fences, context states, command lists, queries, video objects, class linkages; d3d12's command lists, fences and the resources `ReadBackBuffer` and `CreateSharedHandle` take) see
  through a proxy's wrapper this way; what they bind is the object itself.
- ddraw.dll uses d3d9.dll's own extensions (a lockable D24S8 depth buffer, the colour-key kill stage state) only through d3d9.dll's private exports `TcosD3D9CreateLockableDepthStencil`
  and `TcosD3D9SetStageKeyKill`, and only when the Direct3D 9 device answers `IID_ITcosObject` with itself; on any other Direct3D 9 it falls back to what Direct3D 9 itself can do
  (`docs/DirectDraw.md`). The public `CreateDepthStencilSurfaceEx` refuses d3d9.dll's usage bit and `SetTextureStageState` ignores its stage state 33, as Windows does for values it
  does not have.
- Tests: `tests/windows/d3dproxytest.c` (64-bit `tests/d3d12_qemu.sh d3dproxytest`, 32-bit `tests/wow64_qemu.sh d3dproxytest`) wraps the runtimes' objects in pass-through COM wrappers
  (runtime-made thunks that forward every method), proxies and foreign ones, and checks all of the above with pixels read back.

### The Agility SDK (d3d12.dll `agility.inc`)

`D3D12GetInterface` answers `CLSID_D3D12SDKConfiguration` (`ID3D12SDKConfiguration`, `ID3D12SDKConfiguration1`: `SetSDKVersion`, `CreateDeviceFactory`, `FreeUnusedSDKs`) and
`CLSID_D3D12DeviceFactory` (`ID3D12DeviceFactory`: `InitializeFromGlobalState`, `ApplyToGlobalState`, `SetFlags`/`GetFlags`, `GetConfigurationInterface`, `EnableExperimentalFeatures`,
`CreateDevice`), and every device answers `ID3D12DeviceConfiguration` (`GetDesc`, `GetEnabledExperimentalFeatures`, `SerializeVersionedRootSignature`,
`CreateVersionedRootSignatureDeserializer`). On Windows d3d12.dll loads its core, D3D12Core.dll, from the system or from the folder a program names (`D3D12SDKVersion` /
`D3D12SDKPath` exports, `SetSDKVersion`), and the core needs the display driver's WDDM user-mode part, which this system does not have: here this library is the one core, and a
program's D3D12Core.dll is never loaded. It implements SDK versions up to 614 (Agility SDK 1.614: `ID3D12Device14`, `ID3D12GraphicsCommandList10`, root signature 1.2; each version's
optional features are answered by `CheckFeatureSupport` as the adapter has them): a program's `D3D12SDKVersion` up to that is the version its devices report, a newer one runs on this
core and reports 614; `SetSDKVersion` / `CreateDeviceFactory` with a newer version answer `D3D12_ERROR_INVALID_REDIST` (0x887E0003), with version 0 or no path `E_INVALIDARG`, and
`SetSDKVersion` to another version once a device lives `DXGI_ERROR_INVALID_CALL`. Devices are per-adapter singletons for the factories: the first device on an adapter (of
`D3D12CreateDevice` or of a factory) is the adapter's; a factory hands it out again with `ALLOW_RETURNING_EXISTING_DEVICE` (same SDK version, a level high enough) or
`ALLOW_RETURNING_INCOMPATIBLE_EXISTING_DEVICE`, makes a device that is not a singleton with `DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON`, and otherwise answers
`DXGI_ERROR_ALREADY_EXISTS`. `D3D12CreateDevice` itself still makes a new device each time (Windows returns the adapter's existing one): an open gap. `CLSID_D3D12Debug` and
`CLSID_D3D12Tools` (the SDK layers) answer `DXGI_ERROR_SDK_COMPONENT_MISSING`, experimental features `E_NOINTERFACE` (no developer mode), `CLSID_D3D12DeviceRemovedExtendedData`
`E_NOINTERFACE` (no DRED: open gap); `ID3D12DeviceConfiguration1` is not there (open gap).

## dwmapi.dll

`src/Windows/dwmapi/dwmapi.c` implements the Desktop Window Manager API: `DwmIsCompositionEnabled` (always on), `DwmGetColorizationColor`, `DwmFlush` and `DwmGetCompositionTimingInfo`
(a fixed 60 Hz refresh counted from the performance counter), `DwmSet/GetWindowAttribute` (the attribute table of the SDK: sizes, ranges, read-only attributes, defaults),
`DwmExtendFrameIntoClientArea`, `DwmEnableBlurBehindWindow`, the thumbnail functions, the iconic-bitmap functions, `DwmDefWindowProc` (never handles) and the frame-duration calls.
The state lives in win32k and is reached with one service, **`NtTcosDwm`** (service 506; see `docs/win32k/UserMisc.md`). `SetThreadDpiAwarenessContext` is passed on to
user32.dll (its result and last error too). Still stubs: the MIL/graphics-stream, contact/gesture and `Dwmp*` exports, `DwmSetPresentParameters` and
`DwmTransitionOwnedWindow`. Nothing composites from the stored values yet. Not run under QEMU with a Windows program; the kernel half is covered by `test_dwm` in `Win32kMiscTest`.

## imm32.dll

`src/Windows/imm32/imm32.c` implements the Input Method Manager. As in Windows an input context is two objects: the handle (`HIMC`) belongs to win32k (`NtUserCreateInputContext`,
`DestroyInputContext`, `UpdateInputContext`, `QueryInputContext`, `AssociateInputContext`; the association of windows with contexts; see `docs/win32k/UserMisc.md`), and the
`INPUTCONTEXT` with its `HIMCC` components (composition string, candidate info, guide line, private data, message buffer) lives in the process, in a client structure win32k keeps a
pointer to. The default context of a thread is made the first time one of its windows is asked for its context (`ImmGetContext`); `ImmAssociateContext(hwnd, NULL)` switches the IME off
for a window; the contexts of a thread go with the thread. Done: contexts (`ImmCreateContext`/`DestroyContext`/`GetContext`/`AssociateContext(Ex)`/`EnumInputContext`/`LockIMC` ...), the
`HIMCC` functions, open and conversion status, status/composition/candidate window positions, composition font (A and W), `ImmGenerateMessage`, the composition-string, candidate-list and
guide-line getters (A forms convert strings, attributes, clauses and positions), IME information (`ImmIsIME`, `ImmGetProperty`, `ImmGetDescription`, `ImmGetIMEFileName`,
`ImmGetImeInfoEx` over win32k's `IMEINFOEX` table), hot keys, `ImmDisableIME`, `ImmIsUIMessage`, `GetKeyboardLayoutCP`, `SendInput` (the export imm32 re-exports) and the
`CtfImm*` exports that are answers without the text services framework.
No IME module is ever loaded (the one layout win32k has, US English, has none), so the functions that are the IME's answer as Windows does without one: `ImmNotifyIME`,
`ImmSetCompositionString`, `ImmEscape`, `ImmConfigureIME`, `ImmGetConversionList`, the word registration, `ImmProcessKey` and `ImmTranslateMessage` fail or return 0. The composition
getters read what is in the context (empty unless a program wrote into it through `ImmLockIMC`). `ImmGetDefaultIMEWnd` answers NULL: the default IME window ("IME" class) is not made, and
user32 has no window functions yet, so the window-based paths (`ImmGetContext`, `ImmAssociateContext`, the `WM_IME_NOTIFY` sent to the context's window) are covered only by the kernel
half. Still stubs: `CtfImmGetGlobalIMEStatus`, `CtfImmGetGuidAtom`, `CtfImmNotify`, `CtfImmSetDefaultRemoteKeyboardLayout`. The kernel half is covered by `test_keyboard` in
`Win32kMiscTest`; the user-mode half by `tests/windows/imm32test.c` (run with `scripts/winetest.sh imm32 tcos` after putting the built `imm32test.exe` in `build/winetests/imm32_tcos.exe`).

## bcrypt.dll

`src/Windows/bcrypt/bcrypt.c` implements the primitives of Cryptography API: Next Generation. The DLL keeps what CNG keeps in its callers' objects (providers, hash objects, keys, shared
secrets; handles are pointers with a magic number, the pseudo-handles such as `BCRYPT_SHA256_ALG_HANDLE` are static objects) and the arithmetic is done by the kernel with `src/Crypto`, through
one service, **`NtTcosCrypto`** (service 507, `src/Process/WindowsCrypto.cpp`). It takes a pointer to 14 numbers: the operation and its parameters (pointers into the program, lengths, codes).
Operations: 1 hash/HMAC (MD2, MD4, MD5, SHA-1/224/256/384/512, and AES-CMAC), 2 PBKDF2, 3 HKDF, 4 AES (ECB, CBC, CFB-128, CFB-8; the chaining value is written back), 5 AES-GCM (12 byte nonce, 16 byte tag),
6 elliptic curves (P-256, P-384, P-521, and from curve 4 the Brainpool curves, P-192, P-224, secp192k1, secp256k1 and the X9.62 prime curves: new scalar,
public point, ECDH, ECDSA sign and verify; curve 3 Curve25519: new scalar, public u, X25519), 7 RSA verification (PKCS #1 v1.5 with any DigestInfo or none, PSS with any salt),
8 RSA private keys (sub-operations 1 generate, 2 complete a private blob into a full one, 3 sign, 4 decrypt, 5 encrypt; keys of 512 to 16384 bits held as `BCRYPT_RSAKEY_BLOB`s;
PKCS #1 v1.5, PSS and OAEP padding and none; the private operation is CRT with a Montgomery ladder and constant-time reductions, and its result is checked
with the public key before it is given out; `src/Crypto/Rsa.cpp`), 9 the 8-byte block ciphers (word 9 picks one: 0 DES and triple DES, `crypto::TripleDes`, an 8-, 16- or 24-byte key; 1 DESX,
`crypto::Desx`, 24 bytes; 2 RC2, `crypto::Rc2`, 1 to 128 bytes with the effective key length in word 10; ECB, CBC, CFB-64, CFB-8; the chaining value is written back), 10 one piece of an AES-GCM message (SP 800-38D: one-shot, chained calls and GMAC), 11 AES-CCM (SP 800-38C),
12 DSA (`src/Crypto/Dsa.cpp`: 1 a FIPS 186-2 or 186-4 domain from a seed, 2 a key pair, 3 y from x, 4 sign, 5 verify; p of 512 to 3072 bits with a 160- or 256-bit q),
13 a modular power for Diffie-Hellman (a constant-time ladder for a secret exponent). Every length is bounded, every pointer is checked, and a tag or signature that
does not match is an NTSTATUS (`STATUS_AUTH_TAG_MISMATCH`, `STATUS_INVALID_SIGNATURE`), not output. Random bytes come from `NtQuerySystemInformation` class 0x1000.

Done: `BCryptOpenAlgorithmProvider`/`Close`, `Get`/`SetProperty` (object, hash and block lengths, algorithm name, chaining mode, key length(s), tag lengths, signature length),
`BCryptGenRandom`, hashes (`CreateHash`, `HashData`, `FinishHash`, `DuplicateHash`, `BCryptHash`; HMAC through `BCRYPT_ALG_HANDLE_HMAC_FLAG`; a hash object keeps its input until it is finished),
`GenerateSymmetricKey`, `Import`/`ExportKey` (`KeyDataBlob`, ECC and RSA public blobs), `Encrypt`/`Decrypt` (AES, DES, 3DES, 3DES_112, DESX and RC2 in ECB, CBC and CFB with PKCS #7 padding, AES-GCM with `BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO`, RC4 in the DLL;
the pseudo-handles `BCRYPT_DES_*`/`BCRYPT_3DES_*`/`BCRYPT_3DES_112_*`/`BCRYPT_DESX_*`/`BCRYPT_RC2_*_ALG_HANDLE`; DES key lengths count the parity bits, strengths do not
(DESX: 192 and 184); RC2 keys of 16 to 128 bits with `BCRYPT_EFFECTIVE_KEY_LENGTH` (1 to 1024 bits) settable on the provider, for the keys made after, and on a key;
unset, a key's effective length is its own length; a chained mode called without an IV goes on from the chaining value the key's last call left, as Windows does;
`BCRYPT_OPAQUE_KEY_BLOB` for symmetric keys),
`GenerateKeyPair`/`FinalizeKeyPair`/`ImportKeyPair` (ECDSA and ECDH; imported points are checked to be on the curve and a private blob to match its point; RSA of 512 to 16384 bits
with e = 65537, the length settable until the key is finalized; RSA public, private and full private blobs and the CAPI `LEGACY_RSA*` blobs both ways, a private blob completed
by the kernel), `SignHash`/`VerifySignature` (ECDSA; RSA PKCS #1 and PSS), RSA `Encrypt`/`Decrypt` (none, PKCS #1, OAEP with a label), `SecretAgreement`,
`DeriveKey` (HASH, HMAC with `KDF_USE_SECRET_AS_HMAC_KEY_FLAG`, TRUNCATE, TLS_PRF for SSL 3.0, TLS 1.0/1.1/1.2 and DTLS, SP800_56A_CONCAT, HKDF; the secret is
big-endian to every KDF and little-endian only from TRUNCATE, as on Windows), `DeriveKeyPBKDF2`, `DeriveKeyCapi` (CryptDeriveKey's expansion, always for AES and
triple DES keys from a hash outside SHA-2; the hash is used up), `KeyDerivation` (PBKDF2, HKDF, TLS1_1_KDF, TLS1_2_KDF, SP800_108_CTR_HMAC with a label and context
or `KDF_GENERIC_PARAMETER`, SP800_56A_CONCAT, CAPI_KDF; their pseudo-handles), MD2, AES-CMAC and AES-GMAC hashes, AES-CCM and AES-GCM with short tags and chained calls,
P-521, DSA (FIPS 186-2 keys of 512 to 1024 bits with V1 blobs, FIPS 186-3 keys of 2048 and 3072 bits with V2 blobs, the CryptoAPI DSS blobs, `BCRYPT_DSA_PARAMETERS`)
and DH (512 to 4096 bits: the RFC 2409/3526 groups where the length has one, a new domain otherwise; `BCRYPT_DH_PARAMETERS`, the CryptoAPI DH blobs), RSA public
exponents of up to 64 bits, `BCRYPT_AES_WRAP_KEY_BLOB` (RFC 3394, with an AES key), `EnumAlgorithms`, `FreeBuffer`, `GetFipsAlgorithmMode`,
Curve25519 in the generic ECDH provider (`BCRYPT_ECC_CURVE_NAME` "curve25519"; keys of 255 bits, strength 253, the generic `ECDH_PUBLIC/PRIVATE_GENERIC` blobs with u and 32 zero
bytes, RFC 7748's X25519 in the kernel as curve 3 of operation 6; ECDSA refuses the curve with `STATUS_NOT_SUPPORTED`, as Windows does),
`CreateMultiHash`/`ProcessMultiOperations` (`BCRYPT_MULTI_FLAG`, `BCRYPT_MULTI_OBJECT_LENGTH`), and the CNG configuration: `Create`/`Delete`/`Enum`/`Query`/`ConfigureContext`,
`Add`/`Remove`/`Enum`/`Query`/`ConfigureContextFunction`, `Add`/`RemoveContextFunctionProvider`, `Set`/`Query`/`EnumContextFunctionProviders`, `Set`/`Query`/`EnumContextFunctionProperty`,
`Register`/`Unregister`/`QueryProviderRegistration`/`EnumRegisteredProviders`, `EnumProviders`, `ResolveProviders` and `Register`/`UnregisterConfigChangeNotify`, kept in the registry
under `HKLM\SYSTEM\CurrentControlSet\Control\Cryptography\Configuration` and `...\Providers` as Windows keeps them; the Default and SSL contexts and the Microsoft Primitive and
SSL Protocol providers are written there on first use, and a change raises the registered events (a watcher thread on `NtNotifyChangeKey`). `CRYPT_DOMAIN` tables answer
`STATUS_NOT_SUPPORTED`, and `OpenAlgorithmProvider` with an implementation other than `MS_PRIMITIVE_PROVIDER` answers `STATUS_NOT_FOUND` (this bcrypt is the only provider).
the other named curves in the generic ECDH and ECDSA providers (`brainpoolP160r1` to `brainpoolP512t1`, `nistP192`/`secP192r1`/`x962P192v1`,
`nistP224`/`secP224r1`, `secP192k1`, `secP256k1`, `x962P192v2`/`v3`, `x962P239v1` to `v3`, and `x962P256v1` for P-256; the generic ECC blobs;
`BCRYPT_ECC_CURVE_NAME_LIST`), AES-CCM in chained calls (`BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG`: the CTR keystream as the data comes, the CBC-MAC at the last
call, when B0's length is known; the key keeps the AAD and the chain's plaintext until then), and the provider interface (`GetCipherInterface`, `GetHashInterface`
(version 2, with the multi-hash functions), `GetAsymmetricEncryptionInterface`, `GetSecretAgreementInterface`, `GetSignatureInterface`, `GetRngInterface`: the tables of
the CNG provider kit's `bcrypt_provider.h`, holding this DLL's own functions; an algorithm of another class answers `STATUS_NOT_SUPPORTED`). `BCryptEnumAlgorithms` gives
each algorithm's interface class (DSA and ECDSA signature, the KDFs key derivation).
Not done (they answer `STATUS_NOT_SUPPORTED`): the named curves whose order is longer than their field (`secP160r1`, `secP160r2`,
`secP224k1`), the WTLS, NUMS and WAPI curves and explicit curves (`BCRYPT_ECC_PARAMETERS`), and `BCryptSetAuditingInterface` (LSA's registration of its auditing
callbacks: undocumented in every SDK and the provider kit, and there is no LSA audit log here). Tests: `SyscallTest` (known answers
of every operation, bit flips and bad pointers) and `tests/windows/bcrypttest.c` (the DLL itself, run on the emulator with `tests/emulated_windows.sh tests/windows/bcrypttest.c`).

## ncrypt.dll

`src/Windows/ncrypt/ncrypt.c` is the Microsoft Software Key Storage Provider (`MS_KEY_STORAGE_PROVIDER`, the only provider; `NULL` names it too). Chrome's elevation service
needs it for app-bound encryption: it opens a machine key by name, makes an AES key when there is none (`NTE_BAD_KEYSET`), and encrypts and decrypts with no padding
information (AES-CBC with a zero IV). Handles are entries of a list under an SRW lock (providers counted by their keys, keys, secrets); the cryptography is bcrypt.dll's.
Keys: RSA (512 to 16384 bits, default 1024), ECDSA and ECDH P-256 / P-384 / P-521, the generic ECDSA and ECDH on any of bcrypt's curves (`NCRYPT_ECC_CURVE_NAME_PROPERTY`
before finalizing, or a length of 256, 384 or 521 for the NIST curve; ECDH on `curve25519` too; a generic ECC blob names its curve in `NCRYPTBUFFER_ECC_CURVE_NAME`),
DSA (512 to 1024 bits in steps of 64, 2048 and 3072, default 1024; the domain from `BCRYPT_DSA_PARAMETERS` set before finalizing, or a new one), DH (512 to 4096 bits,
default 1024; `BCRYPT_DH_PARAMETERS`, or the well-known group of the length), the key derivation keys `SP800_108_CTR_HMAC`, `SP800_56A_CONCAT`, `PBKDF2` and `CAPI_KDF`
(8 to 16384 bits, default 256; from a `CipherKeyBlob` or random; `KeyDerivation`; their secret is never exported), AES (128, 192, 256, default 256), DES (64), 3DES (192), 3DES_112 (128), DESX (192; generated DES
keys, and DESX's DES key, have odd parity) and RC2 (16 to 128 bits in steps of 8, default 128; the effective key length is the key's length). A `CipherKeyBlob` holds the algorithm's name and then a `BCRYPT_KEY_DATA_BLOB` (the bare key is taken on import too). A key with a name is kept in a file of its own, named after
the MD5 of the lower-case name, in `%APPDATA%\Microsoft\Crypto\Keys`, or `%ALLUSERSPROFILE%\Microsoft\Crypto\Keys` with `NCRYPT_MACHINE_KEY_FLAG`: "TCNK", a version, the
algorithm, length, export policy, key usage and flags, the name, a generic curve key's curve name (version 2; version 1 files are still read), and the private key protected by DPAPI (`CryptProtectData`, `CRYPTPROTECT_LOCAL_MACHINE` for machine keys),
written to a `.new` file and moved into place. Done: `OpenStorageProvider`, `Create`/`Open`/`Finalize`/`Delete`/`Import`/`ExportKey` (bcrypt's blob types, `CipherKeyBlob`, the
legacy RSA, DSA and DH blobs, the DSA and DH blobs, `NCRYPTBUFFER_PKCS_KEY_NAME`, `NCRYPT_DO_NOT_FINALIZE_FLAG` (for ephemeral keys too: the export policy is set
before finalizing), PKCS #8 (`src/Windows/ncrypt/pkcs8.inc`: RSA, EC on every named curve but curve25519, DSA; `PrivateKeyInfo` and RFC 5958's `OneAsymmetricKey`; with
`NCRYPTBUFFER_PKCS_SECRET` an `EncryptedPrivateKeyInfo`, exported in the scheme of `NCRYPTBUFFER_PKCS_ALG_OID`/`NCRYPTBUFFER_PKCS_ALG_PARAM` and imported from any of:
PKCS #12's six SHA-1 PBEs (RC4, RC2, two- and three-key triple DES), PBES1 (MD5 or SHA-1 with DES or RC2), PBES2 (PBKDF2 with HMAC-SHA-1/224/256/384/512 and
AES-CBC, DES-EDE3-CBC, DES-CBC or RC2-CBC)); the export policy enforced and only narrowed once a key is finalized), `Get`/`SetProperty`
(name, unique name, algorithm and group, length(s), block length, chaining mode, auth tag lengths, signature and public key length, export policy, key usage, key
type, UI policy, curve name, certificate, use context, window handle, last modified, version, security descriptor and its support, provider handle, implementation type,
maximum name length), `Encrypt`/`Decrypt` (RSA; AES with `NCRYPT_CIPHER_PADDING_INFO` or none), `SignHash`/`VerifySignature`,
`SecretAgreement`/`DeriveKey` (ECDH, DH), `KeyDerivation`, `EnumAlgorithms`/`EnumKeys`/`EnumStorageProviders`, `IsAlgSupported`, `IsKeyHandle`, `NotifyChangeKey`, `FreeBuffer`/`FreeObject`.
Not done (`NTE_NOT_SUPPORTED`): wrapped blobs (an import or export key), PKCS #8 of DH and curve25519 keys, explicit curves and multi-prime RSA keys in PKCS #8,
per-key security descriptors (a key's file has the folder's), the UI protection policy's dialogs (`NCRYPT_UI_PROTECT_KEY_FLAG`), `CreateClaim`/`VerifyClaim`, `TranslateHandle` (CAPI keys). Tests:
`CryptoTest` (the kernel's RSA against OpenSSL, triple DES against SP 800-67, RC2 against all of RFC 2268's vectors, DESX against OpenSSL), `SyscallTest`
(operation 9 against OpenSSL in every mode and key size, DESX and RC2 included), Wine's `ncrypt`
and `bcrypt` (both in full), and `tests/wow64_qemu.sh ncrypt32 ncrypt64` (`tests/windows/ncrypt32.c`: Chrome's
flow with the key reopened by a second process, AES against FIPS-197 and bcrypt, 3DES against SP 800-67, the DES family's, DESX's and RC2's bcrypt handles against OpenSSL and RFC 2268, RC2 and DESX keys in ncrypt, RSA, ECDSA,
ECDH, DSA and DH keys, the generic curve keys (persisted, and a generic public blob), the KDF keys against RFC 6070, PKCS #8 against OpenSSL's blobs in every scheme
(and two encrypted exports computed apart), chained AES-CCM against one call, the provider interface tables, the enumerations).

## cabinet.dll

`src/Windows/cabinet/cabinet.c` implements the File Decompression Interface: `FDICreate`, `FDIIsCabinet`, `FDICopy`, `FDIDestroy` (cdecl on x86-64 and i386), which setup programs expand
their cabinets with - Chrome's `mini_installer` loads `%WINDIR%\system32\cabinet.dll` by path and expands its `setup.ex_` with `FDICopy`. The DLL has no decompressor: `FDICopy` reads the
whole cabinet into memory through its caller's file functions and the kernel decodes it with the cabinet reader (`src/Media/Cabinet.hpp`: stored, MSZIP, LZX), through one service,
**`NtTcosCabinet`** (service 511, `src/Process/WindowsCabinet.hpp`, the work in `src/Media/CabinetService.cpp`). It takes a pointer to 8 numbers: 1 describes the cabinet (one record of
280 bytes a file: size, name, date, time, attributes, folder), 2 decodes one file into the program's buffer. Nothing is kept between calls, so each file decodes its folder from the start.
The notifications are FDI's: `fdintCABINET_INFO`, then per file `fdintCOPY_FILE` (0 passes the file over, -1 stops) and `fdintCLOSE_FILE_INFO`; every failure is in the `ERF`.
Not done: cabinets that are one of a set (`FDIERROR_CABINET_NOT_FOUND`; no `fdintNEXT_CABINET`/`fdintPARTIAL_FILE`), Quantum, `fdintENUMERATE`, `FDITruncateCabinet`, `Extract`, all of
FCI (`FCICreate` fails) and the Compression API (stubs). Tests: `CabinetTest` and `SyscallTest` (the service: every fixture, short buffers, wrong indices, cabinets cut short and with bits
flipped, bad pointers) and `tests/windows/cab32.c` (the DLL on the real kernel, as a 32-bit and a 64-bit program: `tests/wow64_qemu.sh cab32 cab64`).

## msxml3.dll and msxml6.dll

The XML DOM that `CoCreateInstance` of the `DOMDocument` classes gives (`src/Windows/msxml3`; `msxml6.dll` forwards to it, and ole32 knows
which library serves which class without registry entries). A document loads XML from text or a local file with a parser of its own - no
DOCTYPE entities, nothing fetched, limits on depth and size - and is read through the MSXML interfaces: nodes, children, attributes, text,
namespaces, element lists, and simple paths (`a/b`, `//name`, `@attr`, one `[@a='v']` test). Trees cannot be changed: the methods that would
are in the virtual tables and answer `E_NOTIMPL`. `tests/wow64_qemu.sh xml32` runs 164 checks (32-bit; the 64-bit library is built and was
exercised only by Chrome's installer run).

## Objects in other processes

See [WindowsCom.md](WindowsCom.md): `CLSCTX_LOCAL_SERVER`, services that serve COM classes, calls by type library.

## shcore.dll

`src/Windows/shcore/shcore.c` implements the shell core library: DPI (`GetDpiForMonitor`, `Get/SetProcessDpiAwareness`, `GetScaleFactorForMonitor/Device`, `GetDpiForShellUIComponent`)
over the existing win32k services `NtUserGetDpiForMonitor`, `NtUserGetSystemDpiForProcess` and `NtUserGet/SetProcessDpiAwarenessContext` (no new service was needed); the scale-change
events and window notifications are signalled by a watcher thread that polls the system DPI every 250 ms while somebody is registered (win32k has no change notification).
Also the truncating string copies (`SHAnsiToUnicode` ...), the registry helpers shlwapi lacked (`SHRegGetValue`, `SHEnumKeyEx`, `SHEnumValue`, `SHQueryInfoKey`, `SHCopyKey`,
`SHRegGetPath/SetPath`, `SHRegGetInt`, ...), memory and registry streams (`SHCreateMemStream`, `SHOpenRegStream*`, `IStream_Copy/ReadStr/WriteStr`), the `IUnknown_*` helpers, the process
reference (shell32's `SHGetInstanceExplorer` reads it), thread references and `SHCreateThread`, `IsOS` (a Windows 10 workstation), the explicit AppUserModelID (kept in the process
parameters; shell32 forwards to it), and feature-state queries (always the default state). The shlwapi/shell32 functions that already exist are forwarders (`shcore.def`).
Still stubs: the `SHTaskPool*` functions; the WinRT stream functions report `E_NOTIMPL` (no HSTRING / IRandomAccessStream). Tested with Wine's `shcore` test (240 checks, 0 failures) and `tests/windows/shcoretest.c` (65 checks; `scripts/winetest.sh shcore own`).
Side changes: `GetProcAddress` now loads the library a forwarder names (it only followed forwarders into libraries already loaded); `SHCreateStreamOnFile` shares read and write by
default and `SetSize` on a read-only stream only moves the position; the registry seeds `HKLM\\...\\CurrentVersion\\Explorer\\Shell Folders` (the Common * folders).

## dwrite.dll

`src/Windows/dwrite` implements DirectWrite (the `IDWriteFactory` interface family of dwrite.h, `DWriteCreateFactory`) over the kernel's font system. The fonts are the kernel's
(`src/Font`: the bundled Liberation/Noto faces and any font a program adds), reached with one service, **`NtTcosFont`** (service 508; request layout and operations in
`src/Process/WindowsFonts.hpp`, implemented by `font::SystemFontService` in `src/Font/SystemFontService.cpp`, installed in `src/main.cpp`): face information and names, code point to
glyph, glyph advances and boxes, kerning, outlines, anti-aliased glyph bitmaps, the bytes of the sfnt file (the DLL reads tables itself) and adding a font file.

What the DLL does itself: the COM objects (font collection, family, font, face, localized strings, font files and their loaders, text format, text layout, text analyzer, glyph run
analysis, GDI interop with the bitmap render target, rendering parameters, typography, number substitution, the ellipsis trimming sign), the CSS-style font matching, and the layout
(clusters, fallback to the wide-coverage face, kerning, line breaking at spaces/hyphens/ideographs, wrapping modes, alignment incl. justification, tab stops, trimming, line
spacing, hit testing, `Draw` through the program's `IDWriteTextRenderer`). The system collection lists the families the bundled faces stand in for (Arial, Segoe UI, Times New Roman,
Courier New, Consolas, Liberation *, TCOS *, ...). A font file a program refers to (path or its own loader) is added to the kernel's fonts once and then is an ordinary face; a
system face's file has a loader that streams the kernel's copy and answers a synthetic path (`C:\Windows\Fonts\tcos-N.ttf`).

Not done: bidirectional reordering and complex-script shaping (clusters are code points plus combining marks, kerning from the `kern` table, no GSUB/GPOS/ligatures; a right-to-left
reading direction only mirrors the alignment), font simulations, colour and variable fonts, CFF outlines, the DirectWrite 1.1+ interfaces (`IDWriteFactory1`..), ClearType sub-pixel
rendering (the 3x1 texture carries grey coverage). Tests: `test_*` in `tests/WindowsFontTest.cpp` (the service, host), `tests/windows/dwritetest.c` (228 checks through the real DLL
in QEMU: `scripts/winetest.sh dwrite own`); Wine's analyzer/font tests are mostly about bidi, scripts and Windows 10 interfaces and still fail (157 / 325 checks).

## gdi32.dll

`src/Windows/gdi32` is a real library: the GDI API of wingdi.h (A and W forms, DCs and their attributes, pens, brushes, bitmaps, DIBs, regions, clipping, palettes, paths, text and
fonts, enumeration, printing entry points, the Direct3D kernel-mode thunks, WMF and EMF recording and playback in `meta.inc`) as a thin layer over the NtGdi* services of the kernel's
GDI module (`docs/win32k/Gdi.md`), the design of Wine's gdi32. Its list of stubs (`stubs/gdi32.inc`) holds what it does not implement: mostly Windows-internal names (`Eng*`, `Script*`, ...).

- The services are called through local system-call stubs (not through win32u.dll). A service the kernel has no handler for answers STATUS_NOT_IMPLEMENTED; the stub passes that status on as it is instead of returning 0.
- Handles are the kernel's (`generation << 24 | stock << 23 | type << 16 | index`). The stock objects have fixed handles, computed by `GetStockObject` from the order in which the kernel makes
  them (`Win32kGdiTest` checks the table). Metafiles and metafile DCs are client objects of the kernel (type 0x20) that gdi32 keeps the records of.
- The kernel keeps all DC attributes: gdi32 reads and sets them with the methods of `NtGdiGetDCDword` / `NtGdiGetAndSetDCDword` / `NtGdiGetDCPoint` listed in `docs/win32k/Gdi.md`. The mapper flags
  and the pixel format number are remembered by gdi32 (the kernel has no call to read them).
- user32.dll has `GetDC` / `GetDCEx` / `GetWindowDC` / `ReleaseDC` (win32k's NtUserGetDC: a null window is the screen), `GetDesktopWindow`, `GetSysColor` and `GetSysColorBrush`.
- Tests: Wine's gdi32 tests (`scripts/winetest.sh gdi32`). They still fail in many places; most of the failures are in the kernel's GDI module (palettes, system colours, DDB details,
  fonts), some in the stubs: `AddFontResource`, `GetGlyphOutline`, printing and the like are not in the kernel module yet. `SelectPalette` / `RealizePalette` need `NtUserSelectPalette` /
  `NtUserRealizePalette`, which the kernel does not have; a DIB section on a file mapping is refused by the kernel.

## Chromium

The Windows build of Chromium (a snapshot from commondatastorage.googleapis.com/chromium-browser-snapshots/Win_x64, `--no-sandbox`) starts: its browser window opens
on the desktop and it starts its GPU, network, storage and renderer processes. Not working yet: the network and storage processes never get their IPC channel's
"connected" signal and end after 15 seconds, so pages do not load and the window's content stays empty.

What it took, in the order Chromium ran into it:

- **Memory** (src/Process/AddressSpace, PageMap, UserPageTables): Chromium reserves tens of gigabytes. Private pages get memory on first touch (the page fault gives it),
  reservations cost nothing, and the page tables are changed in place for the ranges that changed, with a TLB shootdown only when an entry a core may hold went away or
  lost a permission. Section views and reservations begin on 64 KiB (Chromium unmaps a view by the aligned address below it).
- **Images** (src/Process/ImageCache): a DLL's pages are shared by every process that maps it at the same base, relocated ones too (chrome.dll, 349 MiB, is one copy
  for all its processes); pages that are written get private copies.
- **Loader**: DLLs next to the program are found (chrome_elf.dll), images up to 1 GiB, 512 modules, PEB.LoaderLock is a real critical section, modules know their folder.
- **Ordinals**: chrome.dll imports bind, connect, recv, SysAllocString and more by number. `scripts/sync-ordinals.py <folder of Windows DLLs>` gives every export of
  our DLLs the ordinal Windows gives it (src/Windows/<dll>/<dll>.def).
- **Synchronisation**: kernel32's SRW locks, condition variables and critical sections block in the kernel instead of yielding in a loop; ntdll's wait-on-address is
  hashed. SRW locks prefer waiting writers.
- **Processes**: UpdateProcThreadAttribute takes the mitigation policy and the other documented attributes; nested jobs; inherited handles keep their rights; a
  section handle is not given rights its source lacks (Chromium's read-only shared memory check); another process's times and memory can be queried.
- **Build**: the Windows DLLs are compiled with `-fno-strict-aliasing` (GCC had turned RtlVerifyVersionInfo into a constant failure, so programs believed they ran on
  Windows XP).
- **AVX**: user programs may use AVX and AVX-512; the kernel saves those registers with each thread.

Trying it: `scripts/run-chromium.sh <chrome-win folder> --no-sandbox --disable-gpu --enable-logging '--log-file=C:/chrome.log'` boots QEMU with Chromium on a disk of
its own (build/chromium.img) and starts it (`TCOS_AUTORUN`). The debug console (build/chromium.log) shows the faults the kernel delivers (module and offset, return
addresses), every failed CreateProcess, and every 20 seconds what each thread of each program waits in. `build/tools/primary_image build/chromium.img
get:/Windows/chrome.log=chrome.log` copies Chromium's own log out. `CHROMIUM_GDB=1234` starts QEMU's gdb stub (hardware breakpoints on user addresses work).
`scripts/check-imports.py <pe files>` lists imports our DLLs lack or only stub.

### Google Chrome with its sandbox

Google Chrome as the App Manager installs it (`/Windows/Program Files/Google/Chrome/Application`, started from the Start menu, no flags) runs with Chromium's
sandbox: the browser window, its toolbar and omnibox show and the sandboxed GPU process starts, with ANGLE on `d3d11.dll` (see "Pages and YouTube" below). What the sandbox needed, in the order it
asked:

- **Private assemblies.** chrome.exe's manifest (its RT_MANIFEST resource) depends on an assembly named after the version, a folder next to it whose own manifest
  lists `chrome_elf.dll`. `FileLibraryProvider::add_program` reads both and looks for those DLLs there first (`PeFile::find_resource`, `manifest_private_assemblies`,
  `manifest_files`). Before, every import of chrome_elf.dll was a stub and chrome.exe stopped at once with 0xC000001D; the terminal now names a missing function
  a Windows program calls.
- **A window station without a name** gets one (`Service-0x0-<n>$`), and `SetSecurityInfo` on a window station or desktop is taken (they keep no descriptor).
- **`GetProcessMitigationPolicy(ProcessMitigationOptionsMask)`** answers that every creation mitigation can be asked for (they are taken and kept, not enforced).
- **The impersonation token of a new process's main thread** (`SetThreadToken` on the thread handle CreateProcess gave): the token service finds the thread.
- **A job's active process limit of 0** is allowed, as on Windows (the sandbox sets it once its child is in the job).
- **The service stubs have Windows' bytes and size.** The broker patches NtOpenProcess, NtOpenThread, NtSetInformationThread, the token-opening services and, with
  file rules, NtCreateFile and its kin in each child: it checks that each one reads `4C 8B D1 B8 <number> 0F 05 C3`, copies 32 bytes of it as the original, and
  writes a 16-byte jump over it. So every stub is that, 32 bytes apart. The services ntdll.dll implements in C (NtCreateFile, NtCreateSection, NtOpenProcessToken(Ex),
  NtOpenThreadToken(Ex), NtQueryFullAttributesFile, and some 60 more: the waits on a console's input, the atoms, the token queries) export such a stub with their own number
  and **`kWindowsWrappedServiceFlag`** (0x10000) in EAX, and the C function's address in the 8 bytes after
  the RET: the kernel goes on at that address with RCX = R10 (`nt_tcos_wrapped`, `Process::take_resume_at`), so the call and the sandbox's copy of it both reach
  the C function.

What its log complained about at startup, and what answers it now (checked by `tests/windows/chromedlltest.c`):

- **`Provider resistration failure`**: `EventSetInformation(EventProviderSetTraits)` was refused because mingw's `EVENT_INFO_CLASS` ends at class 1; advapi32 takes
  classes 0-4.
- **`WSALookupServiceBegin failed with: 10108`**: ws2_32 answers the NLA name space (`NS_NLA`) with one "Network <n>" entry per interface with an IPv4 address, which
  is how the network change notifier decides whether the machine is online. Other name spaces still have no provider.
- **`DNS registry watch failed to start`**: the registry has `HKLM\SYSTEM\CurrentControlSet\Services\Tcpip\Parameters` (and `Tcpip6`, `Dnscache`) from the start.
- **`SIO_ADDRESS_LIST_SORT failed 10045`**: every DNS answer goes through that ioctl; ws2_32 orders the list by RFC 6724's precedence table.
- **`Error (0x13D) while retrieving error`**: FormatMessage had ~20 system texts; `kernel32/errtext.inc` has ~250 Win32, Winsock and COM ones (binary search).
- **`token_service_table ... invalid SQL statement`** and **`Requested load of chrome://newtab/ for incorrect profile type`**: one cause. SQLite writes pages
  with `WriteFile` and reads them back through its `MapViewOfFile` view; a file mapping was a copy made when it was created, so the view showed old pages, SQLite
  reported `SQLITE_CORRUPT`, and Chrome razed and poisoned `Web Data` (it stayed one empty 2 KiB page; its small 32-page cache made it reread pages most). With no
  `keywords` table there was no default search engine, so the new tab page fell back to `chrome://newtab/`. Mappings are now coherent with file reads and writes
  (see "Sections" above); `Web Data` has its 39 tables and `integrity_check` is ok.
- **`PdhAddEnglishCounter failed for '\Hyper-V Hypervisor Logical Processor(_Total)\% Total Run Time'`**: pdh.dll has the processor time counters
  (`\Processor(_Total)\% Processor Time`, from `GetSystemTimes`). In a virtual machine Chrome asks for the Hyper-V one first; it is added but has no data, so
  collecting fails and Chrome falls back to the processor counter, as on Windows under another hypervisor. (The `Error (0x13D)` part is what Windows prints too: PDH
  codes are not in the system message table.)
- Expected and left alone: `GPUPersistentCache ... being used by another process` (seen while the GPU process died at start and its successor asked for the
  cache while the old one still held it; the retry got it), geolocation `Class not registered` (the WinRT capability classes are not there). `app_bound_encryption
  ... Unable to encrypt key 0x8009001E` (`NTE_PROV_DLL_NOT_FOUND`): the elevation service found no key storage provider; ncrypt.dll is that provider now (see ncrypt.dll).
  The crashpad `TransactNamedPipe: Error (0x6D)` seen once when Chrome was started from the Terminal did not come back under autorun.

#### Pages and YouTube

Chrome draws pages and plays YouTube videos (AV1 + Opus through MSE), started with no flags or with `--disable-gpu --disable-software-rasterizer`. With no flags
its GPU process runs ANGLE on our Direct3D 11 (`displayType ANGLE_D3D11_WARP`): the adapter is a software one (vendor 0x1414, device 0x8C, as Microsoft's basic
render driver), so Chrome composites and rasterizes in software and keeps WebGL off, as it does on a Windows machine with only WARP. Either way the pages go
through its software output device (a DIB section blitted to the window). What it took, besides the sandbox work above:

- **ANGLE's Direct3D 11 renderer.** It asks the device for `IDXGIDevice2` (DXGI 1.2, to present to a window of another process) and fails without it
  (`eglInitialize: No available renderers`, then the GPU process exits and is started again about 30 times before Chrome falls back to software: a minute of an
  empty window). `d3d11.dll` now answers `IDXGIDevice2`/`IDXGIDevice3` and event/timestamp queries (ANGLE's fences). Chrome links ANGLE into chrome.dll, so
  there are no libEGL/libGLESv2 DLLs to test alone; `tests/windows/angletest.c` drives an ANGLE build that has them (and says why one fails, through
  EGL_KHR_debug).

- **Handles between processes.** mojo hands a file the browser opened for a sandboxed service (`storage.mojom.Directory::OpenFile`, the LevelDB files of
  localStorage) with `DuplicateHandle(self, file, service, ..., DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)`. `NtDuplicateObject` into or out of another program
  copied only object-manager objects and pipes; a file failed with STATUS_NOT_IMPLEMENTED, mojo dropped the reply, the storage service waited for it forever and so
  did every page that touched `localStorage` (YouTube's stayed on its poster). Files, directories, devices, sockets, keys and mailslots now go across sharing their
  open object (`RemoteOp::object`, as CreateProcess inheritance does): the copies share the file position. `tests/windows/duphandletest.c`.
- **Sockets.** ws2_32 decided that a socket that polled readable with no bytes waiting was closed and stopped watching it, so downloads stalled at 16 KiB;
  `NtSocketControl` ReadState (11) now says how many bytes wait and whether the peer closed. Overlapped `WSASend` queues what does not fit and completes it from the
  poll pass instead of answering WSAEWOULDBLOCK. `tests/windows/wsadownloadtest.c` reads downloads the way `TCPSocketWin` does.
- **Waits.** `RegisterWaitForSingleObject` goes through the thread pool's `RtlRegisterWait` (not a thread per wait); a wait callback may end its own wait.
- **Windows.** A child with `WS_EX_TRANSPARENT` does not clip its parent's painting; a top-level whose client area reaches over its title bar (a custom frame) gets
  no desktop frame; a layered window (`WS_EX_LAYERED`) is invisible until it has attributes or a picture, and `UpdateLayeredWindow` puts the picture on the window's
  surface with its alpha, which the desktop blends (Chrome's bubbles and menus are such windows). `SetLayeredWindowAttributes` windows are painted as usual
  and drawn by the desktop without the pixels of their colour key and at their constant alpha; `ULW_COLORKEY` leaves the key's pixels out of the picture.
- **Limits.** 256 threads a process, 8192 handles, `ProcessHandleTable` for the sandbox's handle closer, NT names of files for `NtQueryObject`, image sections of
  files opened for execute only.

Seen and not fixed: a few percent of the frames are dropped (software AV1 decoding in QEMU, 2% in a 2-minute run); `googlevideo.com` probe hosts with made-up names do not resolve (as anywhere).

Trying it: `RUN=ON KEEP=ON RUN_ARGS='--enable-logging|--v=1|--log-file=C:/chrome.log' tests/winget_qemu.sh Google.Chrome` installs it, starts it for a minute and
leaves it on the image. Chrome's log lines (`[pid:tid:...:ERROR:...]`) go to the debug console. A sandbox failure shows as `GPU process launch failed: error_code=N`,
N being a `sandbox::ResultCode` (sandbox/win/src/sandbox_types.h).
