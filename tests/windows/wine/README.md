# Wine's conformance tests

The user-mode conformance tests of the [Wine](https://www.winehq.org/) project (`dlls/<dll>/tests`), for the DLLs this OS has files for (`src/Windows`). They check the
behaviour that real Windows has, which is what Wine (and this OS) must match. Almost none of them pass yet: most DLLs are stubs (see `docs/WindowsUserMode.md`), so the
list of failing tests is the to-do list for the implementation.

- **Source:** Wine commit `f343ca6085bfac807c33e9c1a8a43105071f1416` (2026-10-26), unmodified. The files keep their copyright notices; Wine is licensed under the
  GNU LGPL 2.1 or later (`COPYING.LIB`), which allows its use in this program under the AGPL. `include/` is Wine's header directory (`wine/test.h`, `winternl.h`, the
  IDL files of the COM interfaces, ...); the tests are written against it, not against mingw-w64's headers.
- **Layout:** `<dll>/*.c` are the tests (and the helper headers/IDL files next to them), `<dll>/imports.txt` the import libraries Wine links them with, `shim.c` the
  debug-channel functions that Wine's `ntdll.dll` provides and this OS's does not.
- **Build:** `tests/windows/wine.py build <output directory> [dll ...]` makes one program per test, `<dll>_<test>.exe` (the test is the name in `START_TEST(...)`),
  with the OS's mingw compiler, plus `manifest.json` with what did not build. It needs `widl` (part of mingw-w64) to make the COM headers. Each program runs its test
  and prints Wine's usual output (`file.c:line: Test failed: ...`, `Test marked todo: ...`, `skipping ...`) to its standard output.
- **Run:** like any other Windows program of the OS (the programs import `ntdll`, `kernel32`, `user32`, `advapi32`, ... by name, and the stub DLLs provide every name).
  A test that needs an export that is only a stub fails its checks; it does not stop the program.
- **Update:** `tests/windows/wine.py import <Wine checkout>` copies the tests again, keeping the files that compile.

## State

343 programs build (kernel32 33, comctl32 29, ntdll 28, user32 23, shell32 19, crypt32 15, gdi32 14, advapi32 12, gdiplus 12, ole32 11, shlwapi 11, winmm 10, ... 60 DLLs).
26 tests are imported but do not link here, because they need something mingw-w64 lacks: the import libraries of `kernelbase`, `win32u` and `winspool.drv`,
the private entry points `__STRINGTOLD` and `GetDiskInfoA`, or GUIDs and helpers that Wine's build makes from IDL files of its own tree (msi, dsound,
oleaut32 `tmarshal`, rpcrt4 `cstub`, ole32 `CLSID_ManualResetEvent`, ...). Wine tests of DLLs this OS has no file for (windowscodecs, jscript, vbscript, ...) are not imported.
A DLL mingw-w64 has no import library of (`d3d10_1`) gets one made from this OS's own `src/Windows/<dll>/<dll>.def` (dlltool), and a DLL's `defines.txt` holds the
EXTRADEFS of its Makefile.in (`d3d10`, `d3d10_1`: d3dcompiler_43's `reflection.c` built with `-DD3D_COMPILER_VERSION=0`, which tests `D3D10ReflectShader`). The Direct3D 10
tests (`d3d10core`, `d3d10_1`, `d3d10`) were added later, from the same commit.

## Running them, and where the implementations stand

`scripts/winetest.sh <dll> [test ...]` builds the tests of a DLL, boots the OS headless under KVM with `tests/windows/winerun.exe` as the program, runs each test as a process
of its own and prints the failed checks per test (a test that stops the machine is recorded as HUNG and the rest go on). The debug console is slow, so each test stops
printing after 30 failures: the number is a lower bound. `WINETEST_ENV=WINETEST_DEBUG=2` or `scripts/winetest.sh ntdll "rtl@VAR=value"` set environment variables for a test.
`scripts/gen-test-stubs.py` adds the names the tests look up with GetProcAddress to the stub lists; `scripts/unstub.py` removes the stubs a source file now defines.

Checks that failed (Wine commit f343ca6), before the implementation of the library started and now:

| DLL / test | before | now |
|---|---|---|
| ntdll rtlbitmap | 2 | 0 |
| ntdll large_int | 432 | 5 (the NUL after a number that fills MaximumLength exactly) |
| ntdll rtlstr | 8+, hung | 4 + RtlIsTextUnicode (not done) |
| ntdll error (RtlNtStatusToDosError) | 633 | 155 |
| ntdll string (C library in ntdll) | crash | 14 |
| shlwapi string | 16751 | 0 (wnsprintf, StrFromTimeInterval, StrFormatByteSizeEx, StrRetToBSTR, ordinals 345/346/399/400 through shlwapi.def) |
| shlwapi path | not run | 0 (was 25386 and a crash): PathIsValidChar (455/456), PathCreateFromUrl*, PathCommonPrefix, PathUndecorate, PathUnExpandEnvStrings, PathMatchSpec space rule, PathCanonicalize only splits at backslashes |
| shlwapi url | crash | 12 (was 2248): UrlCanonicalize in src/Windows/shlwapi/urlcanon.inc, written to Wine's table and tested on the host (tests/UrlCanonTest.cpp); left: UrlHash/HashData (need Wine's 256-byte table) and a byte 0x80 that Windows reads as cp1252 and this OS as invalid UTF-8 |
| shlwapi istream | 3008 + crash | 0 (file streams follow Windows: write-only streams are readable, CREATE/CREATE_NEW dispositions, lock and revert are E_NOTIMPL, Stat returns the name; SHCreateMemStream in misc.inc) |
| shlwapi shreg | 15 | 1 (the test's `Software` key is not in the OS's registry): SHRegGetValue, SHCopyKey, the HUSKEY family (reg.inc), SHQueryValueEx sizes and truncation |
| shlwapi assoc | 10 | 1 (needs a `.html` association in the registry): AssocCreate / IQueryAssociations, default verb |
| shlwapi ordinal | 18 + crash | 21 left: window-system functions (SHSetWindowBits, SHSetParentHwnd, SHCreateWorkerWindowA: user mode has no windows), GetAcceptLanguagesA, SHGetObjectCompatFlags, SHPropertyBag_ReadLONG, and one ini check (SHSetIniStringW adding a section after a read test; a standalone repro of the same calls is correct). The SK* and HRESULT results were wrong because `HRESULT_FROM_WIN32_` evaluated its argument twice (SKDeleteValueW deleted twice); it is a function now |
| lz32 lzexpand | 117 | 0 |
| kernel32 format_msg | 591 | 270 |
| kernel32 time | 786 | 1 |
| kernel32 locale | 150 (stopped early) | about 4600, runs to the end (en-US and the invariant locale only; no normalization, locale enumeration, geo info or code pages) |
| ntdll reg (NT registry services) | 133 | about 90 (needs an in-kernel registry: done; registry links, RtlQueryRegistryValues not) |
| advapi32 registry | not run | 166, runs to the end |
| user32 win | not run (no windows) | 29 of the suite (runs to the end): GetAncestor/IsChild/GetParent follow Windows, focus/activation checks after SetForegroundWindow, a few FindWindow cases |
| user32 class | not run | 243 (stops at an access violation near the end): ANSI procedure handles (Wine's WINPROC handles; user32 uses thunks), icons/cursors (no cursor or icon functions in user32 yet), class atoms stay in the atom table after UnregisterClass, dialog classes |
| user32 win | (see above) | runs to the end and exits (about 25,700 checks, about 950 failing; the 29 of the older row were only the part before test_capture_4). Done: DefWindowProc paints the class background (WM_ERASEBKGND with the class brush, WM_PAINT = BeginPaint/EndPaint), dialog owners (a WS_POPUP window with WS_CHILD is an owner), MDI creation parameter in the character set of the class and DefMDIChildProc limits for a maximized child, creation styles, CREATESTRUCT as given, WM_GETMINMAXINFO limits, AdjustWindowRectEx legacy and ForDpi, non-DPI-aware frame, maximized rectangles, parent/owner queries and GWLP_HWNDPARENT (owner of a window on the desktop as given; a child of the desktop has the desktop as parent; a popup with WS_CHILD is owned), monitors, SystemParametersInfo, dialog extended styles, message-only windows, MDI child styles, TileWindows/CascadeWindows (eligible windows, column layout, cascade steps and wrap, lists). Left: default size of maximized MDI children (2358), message/rectangle details (13323, 13358, 6507) |
| user32 menu | not run | 146 of the suite (runs to the end): the classic calls, MENUITEMINFO, resources, radio items, tracking with ENTERIDLE input, ownerdraw columns, MN_GETHMENU; left: the exact MIIM_TYPE/MIIM_STRING/MIIM_BITMAP combination rules (60 in test_menu_iteminfo), GetMenuBarInfo/GetMenuItemRect pixel metrics, MDI system buttons, system-menu item rules (SC_TASKLIST), MNS_CHECKORBMP, WM_ENTERIDLE counts in cancel-mode |
| user32 msg | not run | no longer hangs in test_messages (SW_SHOW on a visible window sent messages across threads and deadlocked: fixed in win32k); runs until a later wait (button tests run), 1800+ failures: minimized window position (-32000), radio button/control behaviour (the Button, Static ... classes have no control code), mouse input (SendInput is a stub) |
| user32 static | 80 (no control code) | 81: painting is done (WM_CTLCOLORSTATIC, text, frames); left are bitmap/icon/metafile images (LoadImage, CreateIcon ... are stubs) and the window-extra-bytes protection of Windows' internal data |
| user32 edit | 61412 + hang (no control code) | about 100 (stops at an exception in a later test): text model with selection, EM_* messages, notifications, character and key input. Left: caret functions (CreateCaret/SetCaretPos are stubs), text that does not fit a single-line control without ES_AUTOHSCROLL, scrolling, undo, clipboard, EM_CHARFROMPOS / POSFROMCHAR |
| user32 listbox | not run | 250 (stops at a crash in the test): items, data, sorting, selection modes, notifications, keyboard/mouse selection; left: scroll bars on the control, multi-column, tab stops, owner draw drawing, LB_DIR |
| user32 combo | not run | 167 (the test divides by zero in its own code after CB_GETCOMBOBOXINFO fails): simple / drop-down / list-only boxes made of Edit + ComboLBox; left: CB_GETCOMBOBOXINFO, exact heights, owner draw, extended UI |
| user32 dialog | not run | 140 (2026-12-07, with kernel user callbacks: test_create_controls no longer crashes; the test runs on through test_DialogBoxParam and stops at an assert in test_DisabledDialogTest, DM_GETDEFID inside WM_INITDIALOG - the 48 of the part it reached before are unchanged): templates (DLGTEMPLATE and EX), DialogBox / CreateDialog, DefDlgProc, IsDialogMessage, item functions; left: exact tab/group order corner cases, DlgDirList, menus in templates, font based dialog units |
| user32 clipboard | not run (stubs) | many failures: Wine's test drives several processes and window stations (wait failures, access violation in its child process); the clipboard itself is tested by tests/windows/user32test.c and Win32kMiscTest (the bridge to the desktop's clipboard) |
| kernel32 atom | 9422 (hung) | 0 (needed user32 wsprintf, now in src/Windows/user32) |
| kernel32 virtual | 10983 | 0 (passes; the child-process phase hung or lost the child once in four runs) |
| kernel32 heap | 3463 (hung) | about 285 before test_heap_sizes (Global/Local memory done; HeapWalk regions, HeapQueryInformation, heap flags/debug heap and Windows' internal sub-heap sizes are not) |
| kernel32 file | 2754 | the first 2,400 lines of the test (create/delete/read-only/copy/overlapped/share modes) pass apart from mapped-file cases; FindFirstFile wildcards now match all 88 rows of Wine's table (src/Process/DosWildcard.cpp); LockFile/LockFileEx pass; case-insensitive names, DOS device names, the drive root and GetFileType now pass; still failing: handle access of the reopen tests, mapped-file rules (ERROR_USER_MAPPED_FILE). Counts vary from run to run: the run stops printing (the console is slow) and often hits the 120 s limit |
| kernel32 loader | 16957 | 2 (was 31): exclusive data-file loads hold the file (share modes), a library is known by its file across MoveFile and CreateHardLink, a failed image mapping gives its pages back, LdrLoadDll's search path stops at bad headers / failed DllMain and falls through for images this process cannot run, 32-bit data-only libraries map, ImageContainsCode follows Windows' rule, non-dynamic-base image views are not relocated. Still failing: loader.c:3010 (a mapped-only library stays loaded after its FreeLibrary in the export-forwarder chain test) and loader.c:3293 (RtlDllShutdownInProgress in phase 7: Wine marks it todo). The occasional child-process crash at start was a stale CR2 in the page-fault handler (fixed: read once at entry; 12 of 12 clean runs of virtual) |
| kernel32 module | ~3500 | 0 (was 50 with a crash): LOAD_LIBRARY_SEARCH_* flags, AddDllDirectory / SetDefaultDllDirectories / SetDllDirectory (ntdll keeps the folders), LdrLoadDll with coded search flags and relative names, LdrGetDllPath, LdrGetDllHandle(Ex), LdrGetDllFullName, API set presence (small built-in table), GetModuleHandleEx rules, authz and rasapi32 stub libraries. The test programs now run from C:\\Windows\\Tests (winerun.c, UserModeDemo.cpp), cwd C:\\Windows\\Tests, so System32 is not the application folder |
| shell32 own (tests/windows/shell32test.c) | not written | 0 of 168 |
| shell32 string | 0 (no tests run) | 0 |
| shell32 assoc, shellpath, shlfileop, shlexec, shelllink, shellole, shfldr_special, shlfolder | not run | run to the end or stop at a missing window system (icons, image lists, DDE, property stores): shellpath 80, shlexec ~440 (DDE), shelllink ~230 (icons) |
| userenv userenv | ~120 | 0: GetUserProfileDirectory, Get(Profiles|DefaultUser|AllUsers)ProfileDirectory, CreateEnvironmentBlock / DestroyEnvironmentBlock (src/Windows/userenv/userenv.c); ProfileList in the registry; USERPROFILE, ProgramData ... in the default environment |
| kernel32 mailslot | 48 + hang | 0: CreateFile on \\\\.\\mailslot\\, timeout encoding (all ones is forever), NO_MESSAGE size, failed reads leave the status block alone, and an asynchronous reader (no FILE_SYNCHRONOUS_IO) gets STATUS_PENDING and finishes when its handle is waited on (the read is completed at wait time, not by the writer) |
| kernel32 pipe | stopped at an alarm after 21 | about 100, all but a few in test_impersonation (tokens, advapi32) and test_overlapped_transport (Windows' exact accounting of pending writes): listening / disconnected states, uniform instance access, message-type pipes (read mode, MORE_DATA, empty messages), reads return all that is there, file access / signalled-handle / local-information classes, overlapped connect / read / write in threads (CancelIo through a private FSCTL), ReadFileEx / WriteFileEx completion, completion ports tied to files |
| kernel32 environ | ~350 | 0: ExpandEnvironmentStrings partial results and the ANSI size rules, empty variables, SetEnvironmentStringsW, computer name errors |
| kernel32 environ / module / file | crashed or hung | run to the end |
| kernel32 sync, thread, debugger | hung or crashed the machine | 0 each. The whole kernel32 suite (33 tests) now fails only in console (5: console font / largest window size, `VerifyConsoleIoHandle` error codes) and virtual (69: `GetWriteWatch`, no write watching yet) |
| winmm timer, joystick | 33, 1 | 0: the multimedia timer (`timeSetEvent` over kernel32's timer queues, time-critical callbacks), `timeGetDevCaps`, 16 empty joystick slots (src/Windows/winmm) |
| user32 sysparams | 1595 | about 550: DPI awareness contexts with Windows' rules, thread contexts that follow the process, `GetDpiForWindow`/`GetDpiForSystem`, the point conversions; left: per-window DPI scaling of messages and rectangles (3627-3858), `SetParent` across awareness |
| user32 input | 1967 | about 1700, varying with timing (the raw-input loop hung once): keyboard layouts and key translation (`MapVirtualKey`, `ToUnicode`, `VkKeyScan`, `GetKeyNameText`) now come from win32k; left: raw input (no WM_INPUT records are made), `SendInput` details |
| user32 monitor | 59, then a division by zero | about 170, runs to the end: display configuration (`QueryDisplayConfig` counts, `DisplayConfigGetDeviceInfo` error order, preferred mode); left: `ChangeDisplaySettingsA` / `EnumDisplaySettingsA` (DEVMODEA), `ClipCursor`, `GetDpiForMonitorInternal`, MonitorFromRect of an empty rectangle |
| ws2_32 protocol | did not start (the runner split `ws2_32_protocol` at the wrong underscore), then 80 and a hang | 1287, ends in a crash at a table the test reads without checking: `inet_pton`/`inet_ntop`, `getaddrinfo`/`GetAddrInfoW` without DNS, `getnameinfo`, `WSALookupService*` finding nothing (the stub "succeeded" forever); left: `WSAEnumProtocols`, `WSAStringToAddress`/`WSAAddressToString`, legacy `inet_addr` forms, `getservbyname` |
| iphlpapi iphlpapi | 6, then a crash | 4, then a crash in `GetIpForwardTable` (the test reads the table without checking the error): `GetAdaptersAddresses`, `GetIfTable`, `GetIpAddrTable`, `GetIfEntry(2)` done; routing/neighbour/connection tables answer `ERROR_NOT_SUPPORTED` |
| own: user32 tcos_input, winmm tcos_gameinput, ws2_32 tcos_resolve | not written | 0 of each (keyboard/DPI/display configuration; winmm, xinput, dinput8, avrt, iphlpapi; addresses and name resolution) |
| d3d9 device | 5, then an access violation in test_fvf_decl_conversion (the 3rd test of 100) | 345, runs to test_multi_adapter (14557, where it crashes: user32 reports no display device, so the test's adapter count is 0): test_clip_planes_limits 116 (the device has MaxUserClipPlanes 0 - planes do not clip draws yet), test_getdc 66 (biSizeImage of the DIB, from gdi32), test_wndproc / window_style / multi_device / lost_device about 75 (focus and foreground across threads: win32k), test_resource_access 38, test_check_device_format 20, test_vertex_shader_constant 6 (software vertex processing keeps 256 constants); test_surface_blocks, test_volume_blocks and test_miptree_layout pass |
| d3d9 d3d9ex | 3 (27 tests skipped: Direct3DCreate9Ex answers D3DERR_NOTAVAILABLE) | 132 of 2462, runs to the end (41 skipped): test_wndproc and test_window_style (the focus window, as for device), test_unsupported_shaders, test_lost_device (foreground), the swap chain and format checks of test_resource_access |
| d3d9 stateblock | 540, runs to the end (11818 checks) | 0 of 14738 |
| d3d9 visual | 193, then an access violation in clear_test (the 7th test) | about 50 in the first part (clears, lighting of singular and non-affine world matrices, fog, the test of 4470), running past clear_test; not run to the end on the emulator (too slow on a loaded machine) |
| d3d8 device, stateblock, visual (imported 2026-11-26) | not run (there was no d3d8.dll) | on d3d9.dll of the d3d9 gap pass (49c44e20): device 445, runs to the end; stateblock 0; visual 1048, then the machine stops answering (a hang under Direct3D 9). One program per test function (a split build of device.c and visual.c, not checked in, docs/Direct3D8.md): 85 of 145 pass, 1594 failed checks - device 445 (218 lock rules of scratch surfaces in `test_lockrect_invalid`, 128 YUY2/DXT rules in `test_surface_blocks`, 38 pools and usages in `test_resource_access`, the rest window-system behaviour of full-screen devices, the second adapter, `CheckDeviceFormat` of the adapter format `D3DFMT_UNKNOWN`), stateblock 0, visual 1149 (Direct3D 9's drawing: fog, lighting, depth, viewport and filling rules). Before the d3d9 gap pass: device 4 and a crash at `test_swapchain`, stateblock 556, visual 797 and a crash (split: 69 of 145, 6930). d3d8's own checks pass (`test_refcount`, `test_shader`, `test_reset`, `test_swapchain`, `test_swapchain_parameters`, `test_validate_vs` / `test_validate_ps`, `test_private_data`, `test_get_info`, `test_unsupported_shaders`, `test_texture_stage_states`, `test_surface_get_container`, `test_reset_resources` ...) |
| ddraw ddraw1, ddraw2, ddraw4, ddraw7, ddrawmodes, dsurface, refcount, d3d, visual (imported 2026-11-26, Wine f343ca60) | not run (there was no ddraw.dll) | 64-bit on the CPU renderer, DirectDraw and Direct3D 1, 2, 3 and 7. Whole programs stop at the first hang, so they are run one test function per process (a split build, not checked in, docs/DirectDraw.md; `test_map_synchronisation` is left out: it sizes its draws by how fast the first one was, and on the CPU renderer that is minutes of silence the runner takes for a hang). 2026-11-26, both gap passes and the merge fixes: 413 functions run, 395 pass - failed checks ddraw1 9 (85 of 89 clean), ddraw2 8 (91 of 93), ddraw4 10 (106 of 109), ddraw7 36 (108 of 119); ddrawmodes, d3d, dsurface, refcount and visual 0 (first pass: 316 pass; ddraw1 47, ddraw2 55, ddraw4 163, ddraw7 428, d3d 24, dsurface 82, refcount 12, visual 10). Left: `test_coop_level_mode_set` (5-8 each: WM_KILLFOCUS comes after ddraw's minimizing, and SW_RESTORE does not take the foreground back - no foreground-permission rules in the window manager); 64-bit IDirectDraw7 textures (`test_texturemanage`, `test_lockrect_invalid`, `test_create_surface_pitch`, `test_set_surface_desc`, `test_resource_priority`, `test_palette_alpha`, `test_flip`; 22 checks): Windows refuses them, Wine and this keep Direct3D 7; no user clip planes (`test_compute_sphere_visibility` of ddraw7, 5; ddraw4's 2 are cases Wine gets wrong too); `test_surface_attachment` and `test_flip` of ddraw1 (Windows' extra reference on DeleteAttachedSurface, 4); `test_draw_primitive` of ddraw7 (Windows' E_FAIL for the first draw of an unlocked vertex buffer, todo in Wine); `test_colorkey_precision` runs past the 40 s limit on the CPU renderer (correct as far as it gets). 32-bit: the tests build for i686 (`CC=i686-w64-mingw32-gcc tests/windows/wine.py build`), but winerun.exe is 64-bit only and a 32-bit program started from a 64-bit one stops at once (invalid opcode at 0x1000xxxx, exit 0x86, any 32-bit program), so they do not run yet |
| d3d10 device (state block masks, state blocks) | not run (no d3d10.dll) | 0 of 218 |
| d3d10 reflection, d3d10_1 reflection (D3D10ReflectShader) | not run | 0 of 624 each |
| d3d10 effect | not run | stops at effect.c:140: D3D10CompileEffectFromMemory is E_NOTIMPL (no HLSL compiler) and the test uses the NULL blob. With the run-time compiles replaced by blobs of Microsoft's d3dcompiler_47: 51 of 5041, all from that compiler leaving out the empty `$Globals` buffer d3d10's own emits |
| d3d10_1 d3d10_1 | did not link | 1 (d3d10_1.c:1069, the same missing compiler), then the test crashes on the NULL blob |
| d3d10core d3d10core | not run | 2, then a crash in test_create_rendertarget_view (a buffer's render target view is refused: docs/Direct3D10.md). Without that test it runs to test_cube_maps within the emulator's 1800 s: 448, nearly all drawing of the kernel's gaps - 410 in test_texture (formats), 23 layered rendering (SV_RenderTargetArrayIndex), 12 test_texture1d, cube maps, 1 blend |
| d3d11 d3d11 (after the Direct3D 10 work) | 41, then the crash at the depth view arrays | 7 (a child process, three texture formats), then a crash at a buffer's render target view (d3d11.c:4398) |

The whole ntdll suite (28 tests, 2026-12-07, after the exception pass): every test runs to the end with 0 failed checks.
exception was 23 before the exception pass, 8 before the kernel delivered user APCs, and 6 before it called window procedures through
KiUserCallbackDispatcher:
  - 6154, 6232-6236 fixed by kernel user callbacks: win32k enters ntdll's KiUserCallbackDispatcher for each window procedure, hook and
    other user32 callback, with zeroed registers, and the callback ends with NtCallbackReturn (docs/win32k/User.md). 5498 checks the frame.
  - Fixed in the pass: 3907 (9: mingw's startup filter continued EXCEPTION_INVALID_HANDLE - the tests now link a filter that passes every exception on, as
    Wine's winecrt0 has; and kernel32's top-level filter is no longer ntdll's), 9710 (8: OutputDebugStringA falls back to a DBWIN monitor or DbgPrint,
    which raises the second DBG_PRINTEXCEPTION_C in a debugged process), 6006 (ProcessInstrumentationCallback, with threads starting in LdrInitializeThunk),
    6108 and 6109 (the kernel delivers user APCs through KiUserApcDispatcher, as Windows does: the callback sees one entry into it).

file, rtl and om are at 0 since 2026-12-07 (they were 4, 2 and 2). That pass added:
- Extendable file sections: a file's SEC_RESERVE section mapped with MEM_RESERVE gives a view that may be longer than the file. Committing pages in it
  (VirtualAlloc) extends the section and the file to the end of those pages.
- kernelbase.dll as a library of its own. It implements SetConsoleCtrlHandler and CtrlRoutine, which kernel32.dll forwards to it, and forwards every other
  kernel32 export back to kernel32.dll (docs/WindowsUserMode.md).
- wintrust.dll imports crypt32.dll, for WTHelperCertIsSelfSigned (and crypt32 gained CertFindExtension and CertCompareIntegerBlob).
- RegOpenKeyEx and RegCreateKeyEx pass the access mask through: asking for no rights (KEY_WOW64_64KEY alone) is ERROR_ACCESS_DENIED.

The gap pass fixed:
- Reparse points and object IDs. These are stored on the RAM filesystem only; FAT refuses them, as Windows does, and NTFS and Ext do not store them yet.
- Object names up to the UNICODE_STRING limit.
- The access check on a further pipe instance.
- The system-call stub order. Services ntdll implements in C now go through a flagged stub, which costs one extra kernel entry per call.
- Windows-style process and thread ids: multiples of 4, the main thread with an id of its own, and the low two bits ignored on open.
- KiUserApcDispatcher frames and special user APCs.
- Alignment-check faults.
- DLL load and unload debug events that wait for the debugger.
- WoW64 breakpoint statuses.

kernel32 (2026-12-07): 0 except:
- debugger 3: the 64-bit ntdll and wow64 DLLs in WoW64 processes (1257, 1258, 1265), which WoW64 processes here do not have.
- toolhelp 16: the same WoW64 module set (the 64-bit module list of a WoW64 process).

Fixed since the line before (actctx 1, debugger 3, toolhelp 16):
- actctx 1 -> 0 (actctx.c:3955): C:\Windows\WinSxS holds Microsoft.VC80.CRT and Microsoft.VC90.CRT for amd64 and x86
  (`src/Windows/winsxs/manifests`), with the real msvcr80/90 and msvcp80/90 of src/Windows/msvcr90 and src/Windows/msvcp90 in each assembly's folder.
  The kernel's loader binds the imports of a program whose manifest names a shared assembly to the store's newest matching version (as ntdll's
  activation contexts do), so the program, its libraries and kernel32's GetModuleHandle/LoadLibrary see one msvcr90.dll, the store's.

Fixed in the line before that (actctx 2, debugger 4, toolhelp 16):
- actctx 2 -> 1: ntdll finds shared assemblies in C:\Windows\WinSxS as Windows does (the manifests in `WinSxS\manifests`), instead of VC80/VC90
  manifests compiled into it that named files that did not exist; kernel32 redirects a store assembly's library to `WinSxS\<assembly>\` (and
  reads the assembly information right in 32-bit processes).
- debugger.c:1134: every 32-bit program started under a debugger died at its first breakpoint (32-bit ntdll gave the debugger a CONTEXT copy
  without its XSTATE but with CONTEXT_XSTATE set, and NtContinue failed on it).

msvcp90, msvcr90, msvcr80 (2026-12-07): 0 failed checks, 64-bit in the OS and 64- and 32-bit under host Wine. msvcp90: ios 1253, misc 373,
string 176, and an own test of the facets (`tcos_facets.c`, 81); msvcr90: msvcr90 1114, and an own test of the exports Wine has only as stubs
(`tcos_exports.c`, 528); msvcr80: msvcr80 140. The libraries are Wine's (`src/Windows/msvcp90`, `src/Windows/msvcr90`, with their README and
licences), loaded under their own names (not folded into msvcrt.dll) from System32/SysWOW64 and from the WinSxS assemblies. The tests are built
for the C runtime they target (`defines.txt` `-D_MSVCR_VER=<n>`, linked against an import library made from Wine's spec).

psapi now forwards to kernel32's K32 functions: 84.

Everything else was measured once and has not been worked on: shlwapi UrlHash/HashData (need Wine's 256-byte table); mpr 211, userenv 68,
secur32 53.
