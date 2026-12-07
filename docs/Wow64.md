# 32-bit Windows programs (WoW64)

A 32-bit Windows program (a PE32 image for i386) runs beside the 64-bit ones. This document says how, what works today, and what is still to do.
It is work in progress: see "Status".

## How it works

**The CPU.** An x86-64 CPU runs 32-bit code as it is, in *compatibility mode*: the same long mode, with a code segment whose descriptor says "32-bit".
No emulator is involved on an x86-64 machine. (On ARM and RISC-V machines the x86 emulator would need a 32-bit mode; that is not done.)

- The per-core GDT puts the user segments where 64-bit Windows (and Linux) put theirs, because programs look at them (they compare CS to tell
  32-bit from 64-bit code, far-jump between the two, and read the selectors back from CONTEXTs): 0x23 32-bit code (`kSelectorUserCode32`,
  src/Kernel/UserEntry.hpp), 0x2B data and stack, 0x33 64-bit code, 0x53 the 32-bit TEB. A thread of a 32-bit program enters ring 3 through 0x23.
- Compatibility mode checks the data segments, which long mode ignores: DS, ES and GS hold the flat user data segment 0x2B (loaded once per core).
- FS is per thread: 0x53 in a Windows thread (32-bit or 64-bit, as on Windows), null in a Linux one, switched with the thread. A 32-bit thread's base
  is its 32-bit TEB (from the FS base register, switched with the thread, as GS is for a 64-bit program), and the core's 0x53 descriptor is given
  the same base at every switch, so code that loads FS again still finds its TEB. Exception CONTEXTs and NtGetContextThread report these selectors.

**The address space.** `AddressSpace::set_top` gives a 32-bit program a ceiling just below 2 GiB (`kUserTop32`), as Windows does. Nothing is mapped
above it, and a place asked for above it (the kernel's placement hints are made for 64-bit programs) is found low instead. `is_32bit()` is what the
loaders ask.

**System calls.** There is one set of NT services (src/Process/Windows*.cpp), written for 64-bit programs. A 32-bit program reaches them through
`INT 2E`:

- EAX is the service number; EDX points at the arguments, **each a 64-bit value**, and structures are laid out as the 64-bit services read them
  (`decode_x86_32_windows`, src/Process/Syscall.hpp).
- The 32-bit `ntdll.dll` is what makes that so: its `Nt*` functions take what a 32-bit program passes, widen it, and convert the few structures whose
  layout depends on the pointer size. This is the role of `wow64.dll` on Windows, done here inside the 32-bit ntdll.
- So the kernel's services need no second variant. (Planned exception: the three structures nearly every service takes - `UNICODE_STRING`,
  `OBJECT_ATTRIBUTES`, `IO_STATUS_BLOCK` - are read through a few helpers in the kernel, which can take the 32-bit layout from a 32-bit program; an
  I/O status block is written when an operation completes, possibly long after the call, so it cannot be a temporary of a thunk.)

**Two TEBs.** As under WoW64, a thread of a 32-bit program has the TEB the kernel's services use (64-bit layout, the GS base) and, 0x2000 bytes after
it, the 32-bit TEB the program sees (the FS base). The kernel fills in what code may read before ntdll has run: the stack bounds, the ids, the self
pointer, the exception chain's end, the thread-local storage pointer and the 32-bit PEB's address; the 64-bit TEB's `NT_TIB.ExceptionList` points at
the 32-bit TEB and the 32-bit TEB's `GdiBatchCount` at the 64-bit one, as under WoW64. The kernel also writes, as Windows does, the **32-bit PEB** in the
page after the PEB (`ProcessWow64Information` gives its address, so `IsWow64Process` answers for another process too), the **WOW64INFO** right after it
(at `sizeof(PEB32)`, 0x480: the page size, `WOW64_CPUFLAGS_MSFT64`, the native and emulated machines; no cross-process work list, there being no
emulator; `RtlWow64GetSharedInfoProcess` reads it) and **32-bit process parameters** with their own copies of the strings: a 64-bit program
looking at a 32-bit one before it has run (Wine's wow64 test does) finds them all. The 32-bit ntdll makes the loader lists at its start and takes
the parameters' handles and numbers again from the 64-bit ones.

The 32-bit stack is the 32-bit TEB's (`StackBase`, `StackLimit`, `DeallocationStack`; a guard page that the stack grows into moves the 32-bit TEB's
`StackLimit`), and the libraries read it there (`TEB_STACK_BASE` and its siblings in tcos_win.h). A thread's stack (32-bit or 64-bit) is committed
near its top only and grows a page at a time through that guard page, so every system DLL and program of src/Windows has the real stack probe
(`___chkstk_ms`, src/Windows/tcos_chkstk.h) that touches each page of a frame of a page or more in turn; a probe that did nothing let kernel32's
library search (a frame of five pages) jump past the guard page, and the thread died (Unigine Heaven's did). When the kernel itself reads or writes
the calling thread's stack below `StackLimit` (an exception or callback frame, a buffer of a system call), the stack grows down to it first
(`windowsabi::grow_own_stack`, used by `Process::read_user`/`write_user`). The 64-bit TEB's stack fields describe what
Windows keeps at the top of a WoW64 thread's 64-bit stack, the **CPU area**: a page after the 32-bit TEB (src/Process/WindowsStartup.cpp) whose
`WOW64_CPURESERVED` (`Machine` = `IMAGE_FILE_MACHINE_I386`) and `WOW64_CONTEXT` are where `TEB64.TlsSlots[WOW64_TLS_CPURESERVED]` and
`StackBase` point. `TEB64.WowTebOffset` is 0x2000 and `TEB32.WowTebOffset` -0x2000, as on Windows.

**A debugger's view of a 32-bit thread.** A 64-bit program (a debugger, a crash reporter) reads and writes the registers of a 32-bit thread
two ways, as on Windows:

- As a `WOW64_CONTEXT` (the i386 `CONTEXT`): `RtlWow64GetThreadContext`/`RtlWow64SetThreadContext` and kernel32's `Wow64GetThreadContext`/
  `Wow64SetThreadContext` are `ThreadWow64Context` (29) of `NtQueryInformationThread`/`NtSetInformationThread` (src/Process/WindowsThreads.cpp,
  `wow64_context_information`): the buffer is exactly 0x2CC bytes (else `STATUS_INFO_LENGTH_MISMATCH`), the handle needs `THREAD_GET_CONTEXT` or
  `THREAD_SET_CONTEXT`, and a thread that runs 64-bit code is `STATUS_INVALID_PARAMETER`.
- As an x64 `CONTEXT` (`NtGetContextThread`): the same registers zero-extended, with the 32-bit code segment (0x23) and the same data, FS and GS selectors as the `WOW64_CONTEXT`. A 32-bit thread never runs
  64-bit code in user mode here (its system calls go straight to the kernel), so every sample shows the 32-bit `CS`; Wine's test takes that as
  "no 64-bit half to look at" and skips the checks of the 64-bit half (r12-r14 pointing at the TEB, the CPU area and the 64-bit stack).
- `CONTEXT_EXCEPTION_REQUEST` is answered with `CONTEXT_EXCEPTION_REPORTING`, and `CONTEXT_SERVICE_ACTIVE` for a thread that waits in a system
  call. `CONTEXT_EXCEPTION_ACTIVE` is never reported (the kernel keeps no "delivering an exception" state).
- The kernel writes the registers into the thread's CPU area (`WOW64_CONTEXT_ALL`) whenever it reads or changes them for a caller, so
  `RtlWow64GetCpuAreaInfo` on the area read with `ReadProcessMemory` finds what the last `GetThreadContext` saw. On Windows the area holds the
  registers as of the thread's last switch to 64-bit code instead; here there is no such switch, and before anyone has asked, the area holds only
  its header.
- `RtlWow64GetThreadSelectorEntry`/`Wow64GetThreadSelectorEntry` describe the selectors of the thread's `WOW64_CONTEXT`: the 32-bit code segment
  and the flat data segment (DS, ES, SS and FS), 0 to 4 GiB. Windows gives FS a selector of its own whose base is the 32-bit TEB; here FS holds
  the flat data selector and the TEB is the FS base register, so no selector leads to the TEB (find it with `ThreadBasicInformation`).
- A new 32-bit thread starts with the start routine in EAX and its parameter in EBX (and on its stack), ECX and EDX zero, EFLAGS 0x202, as on Windows.
- The x87 state in a 32-bit `CONTEXT`'s `FloatSave` is what 64-bit Windows gives a WoW64 thread: the control, status and tag words with their upper
  halves zero, and the last instruction's opcode (FOP) in the upper half of `ErrorSelector`.
- `C:\Windows\SysWOW64\cmd.exe` is the 32-bit build of cmd.exe (Wine's test starts it as its 32-bit thread to look at). The RAM file system of a
  `TCOS_WINE_TEST_PROGRAM` boot (scripts/winetest.sh) has all of SysWOW64 too, so Wine's tests can start 32-bit programs.

**What a 32-bit program is told about itself.** As under WOW64: `IsWow64Process` says yes (`ProcessWow64Information` is nonzero for the calling
process), `GetSystemInfo` describes a 32-bit processor and `GetNativeSystemInfo` the real one, and turning file-system redirection off and on
succeeds (nothing is redirected here: System32 is System32 for a 32-bit program too, and its libraries are found in SysWOW64 by the loader).

**What a 64-bit program sees of a 32-bit one's modules.** A toolhelp snapshot (`CreateToolhelp32Snapshot`) taken by a 64-bit program lists, as on
Windows, the 64-bit modules of a 32-bit process for `TH32CS_SNAPMODULE` and adds its 32-bit ones for `TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32`
(`TH32CS_SNAPMODULE32` alone lists none); a 32-bit program's snapshot of a 64-bit process fails with `ERROR_PARTIAL_COPY`. The 64-bit modules of a
32-bit process are its program alone: Windows has a 64-bit `ntdll.dll`, `wow64.dll`, `wow64win.dll` and `wow64cpu.dll` there too, but here their
work is the 32-bit ntdll's and the kernel's, so nothing 64-bit is mapped in the process and they are not listed. That is an open difference: Wine's
kernel32 toolhelp test (16 checks) and debugger test (a second ntdll and the wow64 DLLs among the load events of a debugged 32-bit program) expect them.

**Where a 32-bit program's system libraries are.** In `C:\Windows\SysWOW64`. A library asked for by the path of `C:\Windows\System32`
(`GetSystemDirectory` answers that for every program) is the one of that name in SysWOW64, and is "not found" when there is none there - the file
in System32 is a 64-bit library. That rule is in the kernel's load service and in kernel32's search (`wow_system_file`); other files are not
redirected. The built-in assemblies a manifest may depend on (Common Controls 6, the old C runtimes) are x86 ones for a 32-bit program, so its
manifest activates - and with it the Windows version it declares support for (`GetVersionEx` answers 6.2 to a program whose manifest does not
activate).

**Loading.** `bind_executable` gives a PE32/i386 program the architecture `UserArch::X86_32`. The image loader and the module loader map PE32 images
in a 32-bit address space: 32-bit import slots, image base, security cookie, TLS directory. A 32-bit program's libraries are the 32-bit ones, from
`C:\Windows\SysWOW64` (`ILibraryProvider::find_32bit`); a library it loads by its path while it runs (a setup program's plug-in in a folder of
temporary files) is that file.

**The libraries.** The sources of the libraries (src/Windows) are built a second time, for i386, into `C:\Windows\SysWOW64`
(scripts/build-wow64-dlls.sh, run by the build when `i686-w64-mingw32-gcc` is there): all of them but vulkan-1, whose source does not compile for
i386 yet (a 32-bit program's Vulkan handles are 64-bit numbers, not pointers). What has been run of them:

- ntdll, kernel32, msvcrt, advapi32, win32u, gdi32, user32, comctl32, version, oleaut32, ole32, shlwapi, shcore and shell32: the test programs
  hello32, crt32, seh32, gui32 and old32, and the setup programs.
- ws2_32, comdlg32, winmm, imm32, dbghelp and bcrypt: the test program lib32 (below).
- dxgi and d3d12, and gdi32's D3DKMT functions: the test program dx32 (Direct3D, below). d3d11 and d3d9: the test programs d3d11test and
  d3d9test ([Direct3D11.md](Direct3D11.md), [Direct3D9.md](Direct3D9.md)). ddraw: the test program ddrawtest ([DirectDraw.md](DirectDraw.md)).
- The rest (wtsapi32, userenv, crypt32, uxtheme, shfolder, dsound, mmdevapi, xaudio2, dwrite, opengl32, ...) are there so that a program
  importing them loads; nothing of them has been run. The ones that are stubs or work through kernel32 and advapi32 can be expected to do what
  their 64-bit forms do. dwrite's and opengl32's requests to the kernel have one layout for both widths.

What each of the second group needed says what to look for in the others:

- **A calling convention.** Winsock's functions are stdcall in a 32-bit program (`WSAAPI`), and so is a `CALLBACK`; `LPARAM` is as wide as a pointer.
  The shared header (src/Windows/tcos_win.h) had the 64-bit answers for the last two.
- **A structure the program fills in.** `WSADATA` orders its fields differently in a 32-bit program; the common dialogs check `lStructSize`
  against the size of their own structures (88 bytes for `OPENFILENAME` there, not 152) and read `PRINTDLGEX` by its 32-bit offsets.
- **A request the kernel reads.** comdlg32's `NtTcosCommonDialog` request holds its addresses as 64-bit numbers in both widths. The audio
  libraries' `NtTcosAudio` is an array of 64-bit numbers; all it lacked was its function in the 32-bit ntdll. imm32's `IMEINFOEX` begins with a
  keyboard layout's handle and is converted by win32u. opengl32 widens the arrays of pointers a few commands take (`glShaderSource`,
  `glMultiDrawElements`, ...) and narrows the pointers that come back (`glGetPointerv`, ...): scripts/gen-opengl.py, `POINTER_ARRAYS`.
- **A width in a context value.** winmm packed a timer's slot and id into the 64 bits of a callback's context.
- **dbghelp** walks a 32-bit stack by its frame pointers (`StackWalk64` with `IMAGE_FILE_MACHINE_I386`): there is no unwind data, so a function
  compiled without a frame pointer is passed over. `RtlCaptureContext` describes its caller's caller in a 32-bit program, as on Windows.

**Direct3D.** The kernel's Direct3D services (`NtGdiDdDDI*`, src/Process/Win32k/Dxg) read the structures of d3dkmthk.h in the 64-bit layout.

- dxgi.dll and d3d12.dll are the user-mode half of the kernel's driver: they write those structures by offset (src/Windows/dxcommon.h), which gives
  the kernel's layout in a 32-bit program too. There they call win32u.dll's services with it, not gdi32.dll's D3DKMT functions. What they hand a
  program - COM interfaces, 64-bit GPU addresses, descriptor handles as wide as a pointer - is what the toolchain's headers say for i386; all of
  tests/windows/d3d12test.c passes built for it.
- gdi32.dll's D3DKMT functions are what a program calls itself, with the structures as a 32-bit compiler lays them out. The ones a program has a
  use for are converted field by field (src/Windows/gdi32/wow64.inc, a table a structure): `OpenAdapterFromHdc`, `OpenAdapterFromDeviceName`,
  `EnumAdapters2`, `QueryAdapterInfo`, `QueryVideoMemoryInfo`, `GetDisplayModeList`, `CreateDevice`, `CreateDCFromMemory`,
  `DestroyDCFromMemory`, `SetVidPnSourceOwner`, `Escape`. The ones whose structure has no pointer or handle are the same in both widths
  (`OpenAdapterFromLuid`, `CloseAdapter`, `DestroyDevice`, `EnumAdapters`, ...).
- The rest - allocations, locks, command buffers, contexts, synchronization objects: the interface of a display driver's user-mode half - are
  passed on as they are, which is right only for a caller that writes the kernel's layout. A 32-bit program that brings a driver half of its
  own would need them converted; none has been seen.

**The old C runtime.** A program built against msvcrt.dll itself (not the universal runtime's api sets) knows the layout of a stream: it finds
stdout and stderr 32 and 64 bytes after what `__p__iob()` gives it (or the `_iob` it imports), locks a stream of its own around its own printf,
and a Visual C++ 6 program's `getc` and `putc` macros read `_cnt` and `_ptr` in the stream and call `_filbuf` and `_flsbuf`. msvcrt.dll is
Wine's msvcrt (src/Windows/msvcr90 built with `_MSVCR_VER=0`, docs/WindowsUserMode.md), whose `FILE` is Windows' (32 bytes in the 32-bit
library, 48 in the 64-bit one) with those fields and functions.

- **Exports that are not implemented** are stubs, as in the 64-bit libraries, but a stdcall stub has to take its arguments off the stack: the
  sizes come from the import libraries i686-w64-mingw32 ships (scripts/gen-wow64-stubs.py). The NT services nothing here has a prototype for are
  exported the same way and answer STATUS_NOT_IMPLEMENTED (src/Windows/ntdll/wow64_unthunked.inc).
- **A library's .def** (forwarders, ordinals) is rewritten with the decorated names of the i386 build (scripts/gen-wow64-def.py).
- **The window system** (win32k's `NtUser*` and `NtGdi*` services) is reached through one piece of code per library
  (src/Windows/tcos_wow64_win32k.h): the stubs are cdecl, and every argument is widened with its sign, which is right for pointers (below 2 GiB),
  for handles like `HWND_TOPMOST`, and for 32-bit values (the kernel takes their low half). user32.dll and gdi32.dll are the same sources for
  both widths and hand a service what the program gave them, so **the structures with handles or pointers in them are converted in the 32-bit
  win32u.dll** (src/Windows/win32u/wow64.inc): `UNICODE_STRING`, `WNDCLASSEX`, `MSG`, `PAINTSTRUCT`, `GUITHREADINFO`, the parameter blocks of
  `NtUserCallHwndParam`, the window list of `NtUserBuildHwndList`, and the structures of the messages that carry one (`CREATESTRUCT`,
  `WINDOWPOS`, `NCCALCSIZE_PARAMS`, `COPYDATASTRUCT`) when the program sends such a message or passes it to `DefWindowProc` (when the kernel calls a
  window procedure, the 32-bit user32.dll converts them around the call: src/Windows/user32/callback.inc). The kernel calls window procedures, hooks
  and timer procedures by entering the 32-bit ntdll's `KiUserCallbackDispatcher` with the stack WoW64 gives it on Windows (the return address into
  win32u.dll, ApiNumber, InputBuffer, Length, two zeros, the service's stack pointer, then the input; docs/win32k/User.md), and the call ends with
  the 32-bit `NtCallbackReturn`. And the rest of the window system: menus (`MENUITEMINFO`, `MENUINFO`), icons and cursors
  (`ICONINFO`, `CURSORINFO`, the frames of a cursor being made), the clipboard's blocks, the lists of keyboard layouts and input contexts, raw
  input (`RAWINPUTDEVICE`, `RAWINPUTDEVICELIST`, `RAWINPUTHEADER`), `INPUT` of `SendInput`, `TRACKMOUSEEVENT`, the pointer-sized actions of
  `SystemParametersInfo`, the device names of the display services, and `OBJECT_ATTRIBUTES` of window stations and desktops.
- **gdi32.dll** calls its services itself, so its three that differ are converted there (src/Windows/gdi32/wow64.inc): `GetObject` of a bitmap,
  a DIB section, a brush or an extended pen (`BITMAP`, `DIBSECTION`, `LOGBRUSH`, `EXTLOGPEN`), the bits' address `CreateDIBSection` gives, and
  the names of `CreateDC`.
- **In user32.dll** a few things follow the pointer size: a dialog's procedure and user data are at 4 and 8 of its window's extra bytes
  (`DWLP_DLGPROC`, `DWLP_USER`), and `Get/SetWindowLongPtr` of the extra bytes reads and writes 4 bytes; the first hook of a chain is asked for
  with bit 30 set where a 64-bit program sets bit 32; a moveable memory handle (`GlobalAlloc`, kernel32) keeps its shape.

- `tcos_win.h` gives the pointer-sized integers, the calling convention (`WINAPI`, `NTAPI`, `CALLBACK` are `__stdcall` on i386), the TEB accessors
  and a few structures their 32-bit form under `__i386__`. The structures are written with the natural pointer types, so the PEB, the process
  parameters and the loader lists come out in their real 32-bit layouts.
- What the libraries keep in the TEB and PEB by raw x64 offsets (their own state, and what the kernel reads) goes through `TEB_RAW` / `PEB_RAW`,
  which name the 64-bit TEB and PEB in a 32-bit program.
- **The `Nt*` functions** of the 32-bit ntdll are C functions generated from the services' prototypes by scripts/gen-wow64-thunks.py
  (src/Windows/ntdll/wow64_services.inc): a handle is sign-extended, an integer or pointer zero-extended, a pointer to a pointer-sized value
  (`PHANDLE`, `PVOID *`, `PSIZE_T`) goes through a 64-bit copy, and `OBJECT_ATTRIBUTES`, `UNICODE_STRING` and `CLIENT_ID` are passed in their
  64-bit layouts. The services whose buffers have a layout of their own are written by hand in src/Windows/ntdll/wow64.inc
  (`NtQueryVirtualMemory`, the basic information of a process and of a thread, the handle array of `NtWaitForMultipleObjects`, the token
  service, and the classes of `NtSetInformationFile` that name a file - a rename or a hard link carries a handle before the name - or a
  completion port). An I/O status
  block is the one structure the kernel writes in the caller's layout, because it may be written long after the call.
- **Start-up**: every thread enters the 32-bit ntdll's `LdrInitializeThunk(CONTEXT *, ntdll base)` first, with the `CONTEXT` of its start below
  its stack (Kernel/UserMode.cpp, `enter_thread_initializer`); it goes on with `NtContinue(context, TRUE)`, so APCs queued before the thread ran
  are delivered before its start routine. `RtlUserThreadStart` first makes the 32-bit PEB, process parameters and loader lists from the 64-bit
  ones the kernel wrote (`wow64_start_process`), then goes on as in a 64-bit program. A later thread's `TcosThreadStart` points its 32-bit TEB at
  that PEB.
- **User APCs**: the kernel delivers them as on Windows, into the 32-bit ntdll's `KiUserApcDispatcher`, with Windows' i386 frame on the stack: the
  routine, its three arguments, the TestAlert for `NtContinue`, the i386 `CONTEXT` the thread goes on from, its `CONTEXT_EX` and the
  `APC_CALLBACK_DATA` (src/Process/WindowsException.cpp, `dispatch_user_apc`). Special user APCs are refused with `STATUS_NOT_SUPPORTED`, as
  Windows refuses them to a WoW64 thread.
- The functions are exported by their plain names (`--kill-at`); a library that imports them links against an import library made from the
  decorated names (`dlltool -k`).
- **Exceptions** (src/Windows/ntdll/except32.inc) are the i386 mechanism, which is not the x64 one: a function with a handler links a record on its
  stack at `FS:[0]`, and there are no unwind tables.
  - The kernel delivers a fault of the processor with an **i386 `CONTEXT`** (716 bytes) and a 32-bit `EXCEPTION_RECORD` on the program's stack, and
    starts `KiUserExceptionDispatcher` with their two addresses on the stack (src/Process/WindowsException.cpp). `NtContinue`, `NtGetContextThread`
    and `NtSetContextThread` read and write the same layout for a 32-bit program, with the same checks as for a 64-bit one (addresses below
    2 GiB, no privileged flags, the usable bits of MXCSR). The x87 state is given both ways a 32-bit `CONTEXT` has it: the FSAVE layout
    (`FloatSave`) and the FXSAVE image (`ExtendedRegisters`).
  - `RtlDispatchException` offers the exception to the vectored handlers, then to each frame's handler from the newest. A handler runs inside a
    frame of the dispatcher's own, so an exception inside a handler is seen and marked `EXCEPTION_NESTED_CALL`. What no frame handles goes to the
    unhandled-exception filter (kernel32's `UnhandledExceptionFilter`), and then the process ends with the exception's code.
  - `RtlUnwind` calls the handlers of the frames above the target with `EXCEPTION_UNWINDING`, takes their records off the list, and returns.
  - `RtlRaiseException` captures the caller's registers, so a handler that says "continue" goes back with all of them.
  - msvcrt.dll (Wine's except_i386.c) has the handlers of the Microsoft compilers' `__try` frames: `_except_handler2/3`,
    `_except_handler4_common`, `_local_unwind2/4`, `_global_unwind2`, `_abnormal_termination`; ucrtbase.dll has its own
    (src/Windows/ucrtbase/seh32.inc). A program that links the C runtime statically brings its own and needs only `RtlUnwind`.
  - msvcrt.dll also has the Microsoft compiler's **C++ exceptions** and RTTI, on i386 as on x86-64: `_CxxThrowException`,
    `__CxxFrameHandler`/`2`/`3`, `__CxxDetectRethrow`, `__RTtypeid`, `__RTDynamicCast`, `type_info`, `exception`, `bad_cast`, `bad_typeid`,
    and the operators and data an old C++ library imports (`operator new` and `delete`, `_adjust_fdiv`). tests/windows/msvc_cxxeh.sh runs
    code built for the Microsoft C++ ABI against it on both processors. ucrtbase.dll keeps a smaller i386-only set of its own
    (src/Windows/ucrtbase/seh32.inc, names in ucrtbase32.def) for the versioned runtimes folded into it.

## The registry's two views

A 32-bit program sees the registry as it does on 64-bit Windows 8 and later (WoW64 registry redirection). The rules are the kernel's, in the walk of
`NtCreateKey`/`NtOpenKey` (`RegistryTree::open_path`, src/Process/RegistryTree.cpp), so they hold for every library and for absolute `\Registry\...` names:

- **Redirected**: below `HKLM\SOFTWARE` every key has a 32-bit twin below `SOFTWARE\WOW6432Node` (a 32-bit program's `HKLM\Software` is
  `\REGISTRY\MACHINE\SOFTWARE\WOW6432Node`); below a classes root (`HKLM\SOFTWARE\Classes`, a user's `Software\Classes` and `<sid>_Classes`) the keys
  `CLSID`, `DirectShow`, `Interface`, `Media Type` and `MediaFoundation` have theirs below the root's `Wow6432Node` (made when first needed).
- **Shared**: the classes roots themselves and everything else below them (ProgIDs, `AppID`, `TypeLib`, ...), `SYSTEM`, `HKCU\Software`, and the
  keys below `HKLM\SOFTWARE` that Microsoft lists as shared (`Clients`, `Policies`, `RegisteredApplications`, `Microsoft\OLE`, `Microsoft\RPC`,
  `Microsoft\Windows NT\CurrentVersion\ProfileList`, `...\Time Zones`, `...\Fonts`, ...: `kSharedSoftwareKeys`). A 32-bit program finds these in
  their 64-bit place, also when it names them below `WOW6432Node`.
- **The flags**: a 32-bit program's default view is the 32-bit one, `KEY_WOW64_64KEY` asks for the 64-bit one and `KEY_WOW64_32KEY` for the 32-bit
  one, in `NtCreateKey`, `NtOpenKey(Ex)` and everything above them (`RegOpenKeyEx`, `RegCreateKeyEx`, `RegDeleteKeyEx`, `RegGetValue`'s
  `RRF_SUBKEY_WOW6432KEY`/`RRF_SUBKEY_WOW6464KEY`). The NT services ignore both flags from a 64-bit program, as on Windows (Wine's ntdll test checks
  this); its advapi32 honours `KEY_WOW64_32KEY` by passing a create/open option of its own (`TCOS_REG_OPTION_WOW64_32KEY_`, 0x80000000), where
  Windows' advapi32 redirects by itself.
- **Handles**: a key opened from a handle to a redirected 64-bit key (`HKLM\Software` opened with `KEY_WOW64_64KEY`, `Classes\Interface`) stays in
  the 64-bit view unless `KEY_WOW64_32KEY` is given (Windows 7 redirected it; 8 and later do not). A component named `Wow6432Node` is taken as it
  is, and so is a symbolic link's target (`SOFTWARE\WOW6432Node\Classes` is a link to `Classes\Wow6432Node`, as on Windows).
- **Names**: `NtQueryKey(KeyNameInformation)` and `NtQueryObject` give the key's real place, e.g. `\REGISTRY\MACHINE\SOFTWARE\WOW6432Node\Wine`.
- **Reflection** (copying keys between the views) was taken out of Windows 7: `RegDisableReflectionKey` and `RegEnableReflectionKey` do nothing,
  `RegQueryReflectionKey` says reflection is not disabled; all three still need a key handle.
- Each view has its own `Microsoft\Windows\CurrentVersion` (a 32-bit program's `ProgramFilesDir` is `C:\Program Files (x86)`), `Microsoft\Windows NT\CurrentVersion`
  and common `Shell Folders`.
- COM's out-of-process activation looks for a class in the caller's view and then in the other one, as the service control manager does
  (docs/WindowsCom.md).

Not done: a 32-bit program's `HKEY_CLASSES_ROOT` is `HKLM\SOFTWARE\Classes` only, not merged with the user's classes (for 64-bit programs neither);
the kernel's own registry functions for the App Manager's Windows Installer engine (`registry_set_value`) write the 64-bit view, also for a 32-bit
package.

## Status

Done, and run in QEMU (`tests/wow64_qemu.sh`):

- **The kernel half**: a PE32 program with no imports (tests/windows/hello32.c) is loaded below 2 GiB, runs in compatibility mode, finds its 32-bit
  TEB at FS, calls NT services through INT 2E, and bad argument blocks are refused.
- **A program with a C runtime** (tests/windows/crt32.c, built with `i686-w64-mingw32-gcc` the ordinary way) runs on the 32-bit ntdll.dll,
  kernel32.dll and msvcrt.dll: the runtime's start-up, `printf`, the heap, files, the environment, `VirtualAlloc` / `VirtualQuery`, thread-local
  storage, critical sections, four threads and waiting for them, events, `Sleep`. All 33 of its checks pass.
- **The other libraries** (tests/windows/gui32.c): the registry; the process's token; `wsprintf` and the character functions;
  `InitCommonControls`; `OleInitialize`, the shell's folders, a shortcut made through `IShellLink` and saved through `IPersistFile`; then a
  window class, a window with its creation messages, its text, rectangles and window longs, `SetWindowPos`, sent and posted messages, a timer, a
  device context; a `WH_CALLWNDPROC` hook; `EnumWindows`, the monitors, the keyboard layouts, the display mode, `CreateDC`; a menu with
  `MENUITEMINFO` and `MENUINFO`; `GetObject` of a bitmap, a DIB section and a brush, and the bits of a DIB section; an icon and the cursor; the
  clipboard; `SendInput` and `TrackMouseEvent`; a dialog with its procedure and user data; `DestroyWindow` and `WM_QUIT`. All 70 of its checks
  pass.
- **Exceptions** (tests/windows/seh32.c): faults (bad reads and writes, division by zero, a breakpoint) reach the handler of a frame with the right
  record and registers, and the program goes on from a changed `CONTEXT`; the x87 and SSE registers are in the `CONTEXT` and come back; `RtlUnwind`;
  an exception that cannot be continued; an exception inside a handler; vectored handlers; the unhandled-exception filter; a `__try` frame handled
  by `_except_handler3` (the frame is made by hand, as no compiler here has `__try` for i386); a fault in a second thread; `GetThreadContext` and
  `SetThreadContext`. All 20 of its checks pass.

Not done yet, in the order planned:

1. **What is left of the window system.** Not converted, so not working in a 32-bit program: touch and pointer input (`POINTER_TOUCH_INFO`,
   `TOUCHINPUT`), `GetRawInputBuffer`, the DWM thumbnail and composition attribute services, `NtGdiPolyTextOutW` and `NtGdiPolyPatBlt` when
   called through win32u (gdi32 does not use them), and the Direct3D services of a display driver's user-mode half when a program calls them
   itself with 32-bit structures (above; dxgi and d3d12 work). A message with a
   structure sent between a 32-bit and a 64-bit program is not converted. comctl32 has no controls yet (for 64-bit programs either). The
   common dialogs' requests are right for a 32-bit program, but no dialog has been shown by one (the test checks what is refused before that).
   opengl32's 32-bit conversions are compiled and not run. vulkan-1 is not built for i386.
2. **The long tail in ntdll, kernel32 and msvcrt**: the services ntdll has no prototype for are stubs; `NtQuerySystemInformation`'s classes
   with pointers or pointer-sized numbers in them (the process list, the basic information) are passed unconverted (`NtQueryObject`'s name and
   type are converted).
3. **What exceptions still lack**: the C++ exceptions of the runtimes folded into ucrtbase.dll (vcruntime140's `__CxxFrameHandler4`, msvcr100's)
   are i386-only and without exception specifications (msvcrt.dll's are complete on both processors); the stack cookies of `_except_handler4` are not checked; `setjmp`/`longjmp` do not unwind; a 32-bit program is not
   debugged (no debug events for it); a stack overflow ends the program (no guard-page exception on the 32-bit stack).
4. **Setup programs**: Nullsoft (NSIS) and Inno Setup programs run when they install without showing themselves, and the App Manager runs
   them (docs/AppManager.md): Notepad++'s and qBittorrent's (NSIS), WinMerge's (Inno Setup 5) and TreeSize Free's (Inno Setup 6) have installed
   and been removed in QEMU. A 32-bit setup program of no known kind ("exe") is still refused. What the installed program then needs is
   another matter: TreeSize Free's setup program installs a 64-bit TreeSizeFree.exe and starts it, and that program faults (a call through a
   null pointer, after `NtOpenKey` answered "invalid handle" several times) - a gap of the 64-bit libraries, not of this layer. oleaut32 parses
   numbers exactly only up to 2^62 in a 32-bit program (i386 has no 128-bit integers).
   **Chromium's programs** (Google's 32-bit updater, which installs Chrome) start: what they needed is the loader lock named in the 32-bit
   PEB (offset 0xA0; they read through it at start-up), `CreateProcess` with a list of handles to inherit (the 32-bit `TcosCreateUserProcess`
   passed kernel32's startup block to the kernel unconverted, which only went well while the block held nothing but zeros), the status block of
   pipe and lock calls in the 32-bit layout (the kernel wrote 16 bytes: a 32-bit `ReadFile` on a pipe saw "0 bytes read" and lost 8 bytes
   behind the block), and COM's `CLSID_GlobalOptions`. `tests/windows/crt32.c` and `gui32.c` check each. The updater then needs COM between
   processes, which `ole32` has since (docs/WindowsCom.md): with it, MSXML and `cabinet.dll`, the updater installs Chrome (docs/AppManager.md).
5. **Other machines**: on ARM and RISC-V the x86 emulator (src/Emulation, src/EmulationJit) would need a 32-bit mode; nothing is done there.

## Finding out why a program gives up

These made the setup programs above tractable, and stay in the tree:

- `-DTCOS_TRACE_SERVICE_FAILURES=ON` (a kernel build option): every NT service of a Windows program that answers an error status, and every error a
  window service sets, goes to the debug console with the service's number (src/Windows/tcos_syscalls.h).
- The kernel's log of a program's faults names the function when the fault is a call of a function no library provides
  ("it called a function that is not there: WTSAPI32.DLL!..."), says which library it would not load and why, and shows the bytes of an
  instruction the processor refused.
- `WOW64_EXTRA_FLAGS=-DTCOS_HEAP_CHECK` (an environment variable of the build): the 32-bit ntdll walks a heap at every allocation and release, and
  at the first damage faults on purpose with a write to the address the previous heap call was made from - the damage was done after that call.
  (This found gdi32's font enumeration writing 452 bytes an entry into a buffer sized by a count of entries: a bug for 64-bit programs too.)

- `WOW64_EXTRA_FLAGS=-DTCOS_TRACE_MISSING_PROCS`, with the first option: the 32-bit kernel32 tells the kernel every function `GetProcAddress`
  is asked for by name and does not find, and the kernel writes it on the debug console ("debug text: pid ... GetProcAddress: no X in Y.dll") - a
  program that calls what it was given without looking faults at address 0, and this is the name. (With that option the kernel writes any
  program's `OutputDebugString`-style text the same way.)

A setup program's own log is the other half: the App Manager asks Inno Setup for one and quotes it when the setup program fails.

## Tests

- `tests/run_host_tests.sh SyscallTest LoaderTest`: binding a PE32 program, the INT 2E argument convention, the address-space ceiling.
- `tests/run_host_tests.sh WindowsExceptionTest`: the i386 `CONTEXT` and record the kernel writes and reads, with truncated and bit-flipped
  contexts.
- `tests/wow64_qemu.sh [hello32] [crt32] [seh32] [gui32] [lib32] [old32] [dx32] [d3d11test] [d3d9test] [ddrawtest]`: the ten test programs in the real kernel, each in a boot of
  its own. dx32 is Direct3D: gdi32's D3DKMT functions with a 32-bit program's structures, then all of tests/windows/d3d12test.c (323 checks) on
  the kernel's software adapter; built for x86-64 the same source is the 64-bit test of both. d3d11test is Direct3D 11 (40 checks,
  [Direct3D11.md](Direct3D11.md)). d3d9test is Direct3D 9's fixed-function pipeline (54 checks, [Direct3D9.md](Direct3D9.md)). ddrawtest is DirectDraw (101 checks, [DirectDraw.md](DirectDraw.md)).
  lib32 is the libraries beyond the window system (Winsock, the common dialogs' structures, the multimedia timer and wave output, the input
  method manager, a walk of its own stack, bcrypt, an object's name); old32 is a program built against the old C runtime (the same source built
  for x86-64 with `-mcrtdll=msvcrt-os` tests the 64-bit msvcrt.dll's streams).
- `tests/wow64_qemu.sh reg32 reg64`: the registry's two views (tests/windows/reg32.c, the same source built for each): the values Wine's
  `test_redirection` expects for a 32-bit and a 64-bit program, the names `NtQueryKey` gives, `RegDeleteKeyEx`, `RegGetValue`'s view flags, the
  reflection functions, each view's program files. `tests/run_host_tests.sh RegistryTest` checks the rules of the walk itself for both.
