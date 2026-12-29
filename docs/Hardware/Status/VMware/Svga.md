# VMware SVGA II / SVGA3: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/VMware/Svga` (manifest `Driver.unit`, prefix `VmwSvga`, namespace `hardware::vmw_svga`) is written
from [docs/Hardware/VMware/Svga.md](../../VMware/Svga.md) and its companion tables. It is **complete against the device model** (wave 2c, implementation pass 1):
the definitions, the register paths, identification, device enable and shutdown, the FIFO, the command-stream walker, command buffers,
interrupts and fences, GMRs, MOBs and OTables, surfaces, the three display back ends with the `FramebufferGpu` / `IMonitorSource` upper
interface, the hardware cursor, the video overlay, the backdoor message channel, suspend and resume, and the registration are written and
tested against the unit's device model, and so are 3D contexts, COTables, shaders and queries (L1-L4, started by `VmwSvgaDevice` when 7.3
allows 3D), the DX pipeline state (views, state objects, binding, constant buffers, draws and clears on DX contexts, L6), and the
`graphics::IGraphicsDevice` backend on guest-backed and legacy contexts (L5, x86-64; DX contexts and AArch64 are open gaps). The unit is registered as `vmware-svga`
(`register: hardware::vmw_svga::register_vmw_svga`, `arch: x86_64 aarch64`) for PCI 15AD:0405 and 15AD:0406 and offers `display()` and
`probe()`; GpuPool reaches 15AD:0406 through `DriverHost::bind_pci`, 15AD:0405 only after request R1. **It has never run on a VMware host,
under QEMU or on hardware.**

## Checklist

Derived from the document's section 18 and every other section, in bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` an open
gap with its cause (see Open gaps).

### A. Definitions (companion tables)
- [x] A1 `generate_definitions.py` writes `VmwSvgaRegisters.hpp` (index and FIFO registers, every capability, CAP2, FIFO-cap, IRQ and
  value constant, the 262 devcap indices, limits), `VmwSvgaCommands.hpp` (every 2D and 3D id with its body size, the 2D body table, the
  layout of all 344 structures) and `VmwSvgaEnums.hpp` (every enumeration and the 154-row surface format block table).

### B. Identification and registers (1, 4, 5, 6, 7.1 steps 1-13, 7.3, 7.4)
- [x] B1 register paths: SVGA II index/value ports under one lock, IRQ status port BAR0+8 (lock-free); SVGA3 one MMIO word per register,
  IRQ status register 82; the `Locked` guard for select-then-access sequences, used by DEV_CAP (DISPLAY_ID and CURSOR4 use it in J and K)
  (6.1, 6.3); `VmwSvgaPortSpace`, the I/O-port `IRegisterSpace` over `hardware::IoPort` (x86 only; all-ones elsewhere).
- [x] B2 version negotiation: SVGA_ID_3 on 0406, SVGA_ID_2 on 0405; accept only ID 2/3 (only 3 on 0406) (7.1 step 2).
- [x] B3 CAPABILITIES, CAP2 only with bit 31; VRAM_SIZE, MEM_SIZE, MAX_WIDTH/HEIGHT; the initial-mode rule (step 4).
- [x] B4 GMR2 limits and GMR memory (step 5); guest-backed limits, KiB budget in 64-bit, texture devcaps (step 6); all 262 devcaps (step 10).
- [x] B5 pitch lock (step 8; FIFO word 4 read before configuration), recorded as `pitch_lock`; a device without it is kept (the QEMU path
  of 16, decision below) rather than refused as Linux does; the TRACES policy (step 14.3).
- [x] B6 FIFO 3D caps record chain (7.4): bounds-checked parser, highest DEVCAPS-type record wins, absent versus zero; truncation and
  bit-flip tests.
- [x] B7 usable GMRs / MOBs (step 11), shader model SM 4.0 / 4.1 / 5.0 / GL 4.3 (step 12), display back end (step 13), 3D availability
  for guest-backed and legacy devices (7.3, legacy unit has no 3D).

### C. Device enable and shutdown (7.1 steps 14, 19, 20; 7.2)
- [x] C1 save ENABLE / CONFIG_DONE / TRACES, ENABLE = ENABLE|HIDE, TRACES, FIFO set-up (MIN from MEM_REGS or 16, raised to 4096; MAX;
  NEXT_CMD, STOP, BUSY; barriers; CONFIG_DONE) with the read-back check, SVGA3 CONFIG_DONE only; fence counter start.
- [x] C2 driver identification with CAP2_DX2 (step 19), ENABLE = 1 (step 20).
- [x] C3 shutdown: `hide_device` (7.2 step 1), then `disable_device` (steps 4-6): SYNC/BUSY wait (bounded here, see gaps), final fence
  read, restore CONFIG_DONE, ENABLE, TRACES in that order, IRQMASK = 0 and status acknowledged. Steps 2-3 (command buffers, MOBs, OTables)
  belong to G and H5.

### D. FIFO (10.2, 5.4)
- [x] D1 reservation: refuse >= max-min; the fit rules for next >= stop and next < stop, the two-piece (wrapping) case and the full-ring
  space check; in place only with FIFO_CAP_RESERVE (RESERVED = bytes) or for one dword. The command arrives whole in a caller buffer, so the
  bounce buffer of Linux is that buffer: without RESERVE it is published dword by dword (D2), also across the wrap.
- [x] D2 commit: with RESERVE (copy split at max, NEXT_CMD, RESERVED = 0), without it dword by dword with NEXT_CMD published after each;
  ping with SYNC_GENERIC.
- [x] D3 doorbell: compare-and-exchange FIFO BUSY 0 -> 1, SYNC only when it was 0; BUSY register existence (MIN > 4 * 290).
- [x] D4 waiting for space: SYNC_FIFOFULL ping, polling through ITimeSource (or FIFO_PROGRESS with interrupts, see E1), 3 s lock-up timeout.
- [x] D5 FIFO register existence (MIN > 4 i), 3D hardware version (REVISED with FIFO cap 0x100), GUEST_3D_HWVERSION before CONFIG_DONE.
- [x] D6 sync-and-idle (SYNC = 1, poll BUSY) bounded by a timeout (`wait_device_idle`, both personalities).

### E. Interrupts and fences (4 Interrupts, 10.4, 14)
- [x] E1 handler (status, ack, software mask, FIFO_PROGRESS, fences, command buffers), flag enable (ack first) and disable with reference
  counts, MSI/MSI-X through `IInterruptLines::allocate_message_line`, polling when `attach()` fails.
- [x] E2 fences: SVGA_CMD_FENCE with a non-zero wrapping sequence, the 2^24 passed rule, `FenceTimeline` per queue; no-fence fallback (sync
  then write FIFO_FENCE).
- [x] E3 fence goal: SVGA II FIFO_FENCE_GOAL sequence of the SDK; SVGA3 REG_FENCE_GOAL (with CAP2_EXTRA_REGS).
- [x] E4 the SDK interrupt self-check after enable (ANY_FENCE seen).

### F. Command stream (10.1)
- [x] F1 command-size walker: every defined 2D command with its variable part (DEFINE_CURSOR masks, DEFINE_ALPHA_CURSOR pixels, ESCAPE,
  REMAP_GMR2 page lists by flag), 3D header + size, the 256 KiB and 32 KiB limits; validator over a whole stream with truncation and
  bit-flip tests.
- [x] F2 stream writer for 2D and 3D commands (bounds-checked, fails without writing past the buffer).

### G. Command buffers (10.3)
- [x] G1 header writing, the 1 MiB pool, small inline buffers (960 bytes), MOB command buffers when the pool cannot be allocated: with
  SVGA_CAP_DX and MOBs, 16 chunks of 64 KiB under one MOB, `SVGA_CB_FLAG_MOB` headers with {mobid, mobOffset}, buffers within one chunk,
  the error recovery moving mobOffset, `release_pool()` (destroy, fence, then the chunks) before the MOB take-down (pass 3).
- [x] G2 device-context commands: START_STOP_CONTEXT, PREEMPT, START_QUEUE, ASYNC_STOP_QUEUE, EMPTY_CONTEXT_QUEUE (synchronous status).
- [x] G3 submission (COMMAND_HIGH then COMMAND_LOW | context), QUEUE_FULL handling, at most 31 in flight per context, completion scan in
  order, every status value.
- [x] G4 error recovery: skip exactly the failing command, PREEMPT, resubmission order, restart, fence-lost handling.
- [x] G5 512 KiB split without CAP2_CB_MAX_SIZE_4MB (pass 2); the dummy query buffer of 7.1 step 18 as a one-page MOB or, without MOBs,
  a one-page GMR, with WAIT_FOR_GB_QUERY / WAIT_FOR_QUERY against it (`VmwSvgaDummyQuery`, pass 3).

### H. Guest memory (5.2, 9)
- [x] H1 GMR2: DEFINE_GMR2, REMAP_GMR2 with PPN64 / PPN32 / SINGLE_PPN chunks below 32 KiB, destroy with its fence; id and page
  budgets (`VmwSvgaGmrs`, pass 3).
- [x] H2 GMR version 1 descriptor chains (runs, links, end marker, MAX_DESCRIPTOR_LENGTH), GMR_ID / GMR_DESCRIPTOR under the register
  lock, deletion after a fence (pass 3).
- [x] H3 MOB page tables: PT64 depth 0/1/2 and 32-bit PT depths, the page-table page count of 9.3 step 4, the 1 GiB depth-2 limit,
  MOB_MAX_SIZE; DEFINE_GB_MOB64 / DESTROY_GB_MOB encodings.
- [x] H4 OTable layout: the six tables, sizes, back-to-back placement, depth per table (PT64_0 / PT64_1, PT64_2 only with
  CAP2_OTABLE_PTDEPTH_2), SET_OTABLE_BASE64 and take-down SET_OTABLE_BASE encodings, GROW_OTABLE.
- [x] H5 MOB and OTable life cycle on the device: OTable set-up (failures undone), MOBs from owned or caller pages (tables cleaned
  before the define), destroy then free only after the fence (`reclaim()`), take-down in the order MOBs then tables, GROW_OTABLE
  (`VmwSvgaMobs`, pass 3).

### I. Surfaces (9.5, 11.1)
- [x] I1 backing layout: mip sizes, blocks, pitch, planar YUV, layers (array, cube), multisample, mip and layer offsets, the
  stream-output tail; overflow-checked.
- [x] I2 GB surface define variant choice and its refusals; BIND / UPDATE(_IMAGE) / READBACK(_IMAGE, _PARTIAL) / INVALIDATE / unbind /
  rebind / DESTROY sequences (`VmwSvgaGbSurfaces`, pass 3).
- [x] I3 host-backed surfaces: SURFACE_DEFINE(_V2) with the size list, SURFACE_DMA both ways with copy boxes and the suffix, SURFACE_DESTROY
  (`VmwSvgaHostSurfaces`, pass 3).

### J. Display (12)
- [x] J1 connectors from NUM_DISPLAYS, made-up timings, MAX_PRIMARY_MEM and bounding-box limits, the root limit, the mode list
  (`VmwSvgaModes`, pass 4).
- [x] J2 legacy display unit: PITCHLOCK (register or FIFO), WIDTH/HEIGHT/BPP, DEPTH check, topology registers, FB_OFFSET/BYTES_PER_LINE,
  UPDATE; the QEMU path (no pitch lock, FIFO only) (`VmwSvgaLegacyDisplay`, pass 4).
- [x] J3 screen objects: DEFINE_SCREEN, DEFINE_GMRFB, BLIT_GMRFB_TO_SCREEN, BLIT_SCREEN_TO_GMRFB, DESTROY_SCREEN with the 3 s sync,
  BLIT_SURFACE_TO_SCREEN with clips (`VmwSvgaScreenObjects`, pass 4).
- [x] J4 screen targets: SCREENTARGET surface, DEFINE/BIND/UPDATE/DESTROY_GB_SCREENTARGET, CPU upload with UPDATE_GB_IMAGE, blanking,
  creation failures undone (`VmwSvgaScreenTargets`, pass 4).
- [x] J5 `FramebufferGpu` / `IMonitorSource` upper interface over the chosen back end: modes, connectors `Virtual-N`, layouts, present,
  device reset and `restore_layout()` (`VmwSvgaDisplay`, pass 4).

### K. Cursor (12.5)
- [x] K1 cursor MOB (SVGAGBCursorHeader, a cache of three MOBs), DEFINE_ALPHA_CURSOR with its limits, DEFINE_CURSOR AND/XOR masks
  (`VmwSvgaCursor`, pass 4).
- [x] K2 position through CURSOR4 + SUBMIT, FIFO bypass 3 + CURSOR_COUNT, or the legacy registers; hotspot rule (pass 4). No upper
  interface carries a cursor yet (request R2).

### L. 3D (11, 10.5)
- [x] L1 contexts: legacy, guest-backed (16 KiB backing), DX (8 KiB backing) with bind / readback / unbind, rebind with validContents,
  destroy; one id space below 256 (`VmwSvgaContexts`, pass 6).
- [x] L2 COTables: initial sizes (one page, or PAGE/entry + 1 entries), DX_SET_COTABLE at create, growth by readback + copy + DX_GROW_COTABLE
  (CAP2_GROW_OTABLE) or DX_SET_COTABLE, the 10.5 unbind order with readbacks, the UAVIEW table only on SM 5 (pass 6).
- [x] L3 shaders: SM 2/3 token-stream check (versions, comment and instruction lengths, END last), host-backed SHADER_DEFINE, guest-backed
  DEFINE/BIND_GB_SHADER, SET_SHADER, SET_SHADER_CONST / SET_GB_SHADERCONSTS_INLINE; VGPU10 check by shader model, the signature blob,
  DX_DEFINE/BIND/SET/DESTROY_SHADER (`VmwSvgaShaders`, pass 6).
- [x] L4 queries: pre-DX occlusion (host-backed and guest-backed, BEGIN/END/WAIT), DX queries of every type (DEFINE, BIND, SET_OFFSET,
  BEGIN, END, READBACK, DESTROY), the 12-byte SVGA3dQueryResult and the DX result sizes (`VmwSvgaQueries`, pass 6).
- [x] L5 `graphics::IGraphicsDevice` backend (`VmwSvgaGraphicsDevice`, `VmwSvgaRender`): a guest-backed context (guest-backed surfaces and
  shaders) or a legacy context (host surfaces through a staging GMR, host-backed shaders); images as A8R8G8B8 / Z_D24S8 surfaces, buffers as
  SVGA3D_BUFFER surfaces, SM 2/3 token shaders (`ShaderModuleDesc::d3d9_tokens`); a `CommandRecorder` replayed as SETRENDERTARGET,
  SETVIEWPORT / SETZRANGE, SETSCISSORRECT, SETRENDERSTATE, SETTEXTURESTATE, SET_SHADER, SET_SHADER_CONST / SET_GB_SHADERCONSTS_INLINE, CLEAR
  and DRAW_PRIMITIVES with vertex declarations; present by BLIT_SURFACE_TO_SCREEN (screen objects) or a read-back into the screen target;
  DeviceInfo sets only lines, blend state, address modes, up to eight colour targets and colour-target gaps; suspend evicts every surface,
  shader and the context into guest memory and resume defines them again (`VmwSvgaGraphicsTest`, `VmwSvgaRegistrationTest`; the instance
  offers `graphics_device()`). DX contexts are an open gap (no TGSI-to-VGPU10 translator), and so is AArch64 (R3).
- [x] L6 DX pipeline state (11.3, `VmwSvgaDxState`): DX_DEFINE / DESTROY of render-target, depth-stencil and shader-resource views, element
  layouts, blend, depth-stencil and rasterizer states and samplers, each a COTable entry (the table grown for it, the id given back on any
  failure); DX_SET_RENDERTARGETS, VIEWPORTS, SCISSORRECTS, VERTEX_BUFFERS, INDEX_BUFFER, TOPOLOGY, INPUT_LAYOUT, BLEND_STATE,
  DEPTHSTENCIL_STATE, RASTERIZER_STATE, SHADER_RESOURCES, SAMPLERS and SINGLE_CONSTANT_BUFFER (the constant path of DX contexts), with
  every id checked against its table; DX_DRAW, DRAW_INDEXED, DRAW_INSTANCED, DRAW_INDEXED_INSTANCED, DRAW_AUTO; DX_CLEAR_RENDERTARGET_VIEW and
  DX_CLEAR_DEPTHSTENCIL_VIEW. The 11.3 limits: vertex- and constant-buffer slots from the devcaps clamped to 32 / 16, provoking vertex last
  only with its devcap, independent blending with SM 4.1, logic ops with LOGIC_BLENDOPS, 16 or 32 vertex inputs, HS / DS / CS and patch
  lists with SM 5, 64 KiB constant-buffer bindings. Offered as `VmwSvgaDevice::dx_state()` (`VmwSvgaDxStateTest` with the model's DX state
  checks, COTable growth, submission and memory failures and four threads; `VmwSvgaDeviceTest`).

### M. Other engines (13)
- [x] M1 video overlay escapes (SET_REGS, FLUSH), plane layout, stop sequence: 32 streams, 21 registers on screen objects and 19 on the
  legacy unit, the host's YV12 / YUY2 / UYVY layout computed by the unit, streams stopped before the device is disabled (`VmwSvgaOverlay`,
  `VmwSvgaDevice::overlay()`, pass 5).
- [x] M2 backdoor message channel (x86 port / vmcall / vmmcall, arm64 encoding) for host logging: OPEN / SENDSIZE / SENDPAYLOAD or HB /
  RECVSIZE / RECVPAYLOAD or HB / RECVSTATUS / CLOSE with cookies and 3 CPT retries, `vmw_host_log`, `vmw_host_info_get`; CPUID detection
  (hypervisor bit, "VMwareVMware", leaf 0x40000010) on x86-64; a failing start or resume is logged to the host (`VmwSvgaBackdoor`,
  `VmwSvgaBackdoorHost.cpp`, pass 5). The Intel TDX form is an open gap.

### N. Power, hang, life cycle (15)
- [x] N1 suspend (treat S3 like S4: evict, take down OTables, ENABLE|HIDE, 7.2 steps 3-5) and resume (renegotiate, steps 14-18): every
  part stays built and is restarted; the display keeps its layout and picture and presents it whole on resume; a device that changed is
  refused (`VmwSvgaDevice`, pass 5).
- [x] N2 timeouts: 3 s FIFO space and display sync (screen and screen-target destroy, readback), 5 s fence wait, 10 s command-buffer
  drain (pass 4).

### P. Registration and upper interfaces
- [x] P1 `VmwSvgaRegistration.cpp`: PCI 15AD:0405 and 15AD:0406, BAR mapping through the services, bus mastering, `IDriverInstance`
  with status texts; start() failing at each step with everything undone (the command register restored, the device's registers as
  found, nothing attached, no allocation left; every allocation index of a start walked), pass 5. `VmwSvgaDevice` is the bring-up of
  7.1 over the parts; `VmwSvgaPci` decodes the BARs, enables decoding and bus mastering, maps the FIFO (write-back) and VRAM
  (write-combined) and programs MSI-X entry 0 or MSI.
- [x] P2 `IGpuProbe` (VRAM size, connected outputs, refresh) and `display()` (pass 5).

### Q. Device model and reuse
- [x] Q1 `tests/FakeVmwSvgaDevice.hpp`: both personalities, ID negotiation, capabilities, devcaps, FIFO memory and its consumer (UPDATE,
  FENCE, ESCAPE and the 3D header, executed on SYNC), BUSY, IRQ status and mask, the interrupt line, fence goals (both personalities),
  command buffers in guest memory (header checks, queues, contexts, every status, device-context commands); assumptions listed at its top.
- [x] Q2 gap list against the existing `VMware/VmwareSvgaGpu` and `Graphics/Graphics3D/Svga/SvgaDevice` (below).

## Gap list against the existing driver

`VMware/VmwareSvgaGpu` (SystemGpu's and GpuNativeDrivers' driver for 15AD:0405) and `Graphics/Graphics3D/Svga/SvgaDevice` (its SVGA3D
legacy-context 3D device) stay as they are. Against the document they lack: SVGA3 (0406) entirely; the ID negotiation rule (it accepts
only ID 2 and probes a second port offset the document does not have); CAP2, devcaps, the FIFO caps records; the pitch-lock requirement
and PITCHLOCK itself; FIFO MIN from `SVGA_REG_MEM_REGS` (it uses a fixed 293 words) and the 4096 floor; the barriers and CONFIG_DONE order
of 7.1 step 14.4 (it writes CONFIG_DONE after ENABLE and redoes the FIFO set-up on every mode change); FIFO reservation (no RESERVE,
no bounce buffer, no dword-by-dword publication, a full ring is "handled" by one SYNC), the doorbell, interrupts, fences, command
buffers, GMRs, MOBs, OTables, screen objects, screen targets, the cursor, the overlay, ENABLE|HIDE and the restore at shutdown, and every
wait goes through `delay_us` with a fixed count instead of an `ITimeSource`. Because its I/O ports and BARs are touched directly it
cannot be driven by a register model, so the unit does not include it: it brings its own core written against `IRegisterSpace`, and the
existing files are left to the integrator (request R1).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables | `generate_definitions.py` -> `VmwSvgaRegisters.hpp`, `VmwSvgaCommands.hpp`, `VmwSvgaEnums.hpp` | VmwSvgaDefinitionsTest | complete |
| 6.1, 6.3 register paths | `VmwSvgaRegisterFile.hpp/.cpp`, `VmwSvgaPortSpace.hpp/.cpp` | VmwSvgaIdentifyTest | complete against the device model (the port space runs only on x86 hardware) |
| 1, 4, 5.3, 7.1 steps 2-13, 7.3, 7.4 | `VmwSvgaIdentify.hpp/.cpp` | VmwSvgaIdentifyTest | complete against the device model |
| 7.1 steps 14, 19, 20; 7.2 | `VmwSvgaEnable.hpp/.cpp` | VmwSvgaEnableTest | complete against the device model |
| 5.4, 10.2 | `VmwSvgaFifo.hpp/.cpp`, `VmwSvgaFifoMemory.hpp` | VmwSvgaFifoTest | complete against the device model |
| 10.1 | `VmwSvgaCommandStream.hpp/.cpp` | VmwSvgaCommandStreamTest | complete |
| 9.3, 9.4 | `VmwSvgaMob.hpp/.cpp` | VmwSvgaMobTest | complete (page tables from page lists, contiguous tables and page ranges) |
| 9.1, 9.2 (GMR2, GMR v1) | `VmwSvgaGmr.hpp/.cpp`, `VmwSvgaIdPool.hpp` | VmwSvgaGmrTest | complete against the device model |
| 9.3, 9.4 life cycle (OTables, MOBs, GROW_OTABLE) | `VmwSvgaMobs.hpp/.cpp` | VmwSvgaMobLifeTest | complete against the device model |
| 7.1 step 18 | `VmwSvgaDummyQuery.hpp/.cpp` | VmwSvgaMobLifeTest | complete against the device model |
| 11.1 surfaces (guest- and host-backed) | `VmwSvgaSurfaces.hpp/.cpp` | VmwSvgaSurfaceTest | complete against the device model |
| 9.5 | `VmwSvgaSurfaceLayout.hpp/.cpp` | VmwSvgaSurfaceLayoutTest | complete |
| 4, 14 (interrupts, self-check, FIFO_PROGRESS waiter) | `VmwSvgaIrq.hpp/.cpp` | VmwSvgaIrqFenceTest | complete against the device model |
| 10.4 (fences, fence goal, no-fence fallback) | `VmwSvgaFences.hpp/.cpp` | VmwSvgaIrqFenceTest, VmwSvgaCommandBufferTest | complete against the device model |
| 10.3, 7.1 steps 15 and 17, 7.2 step 3 | `VmwSvgaCommandBuffers.hpp/.cpp` | VmwSvgaCommandBufferTest, VmwSvgaMobLifeTest | complete against the device model (MOB pool included) |
| 12.1 units, modes, limits; 12.2 legacy display unit | `VmwSvgaModes.hpp/.cpp`, `VmwSvgaLegacyDisplay.hpp/.cpp` | VmwSvgaLegacyDisplayTest | complete against the device model |
| 12.3 screen objects, 12.4 screen targets | `VmwSvgaScreenObjects.hpp/.cpp`, `VmwSvgaScreenTargets.hpp/.cpp` | VmwSvgaScreensTest | complete against the device model |
| 12 upper interface (`FramebufferGpu`, `IMonitorSource`) | `VmwSvgaDisplay.hpp/.cpp` | VmwSvgaDisplayTest | complete against the device model; offered as `display()` (P1) |
| 12.5 cursor | `VmwSvgaCursor.hpp/.cpp` | VmwSvgaCursorTest | complete against the device model; no upper interface (R2) |
| 7.1, 7.2, 15 (bring-up over the parts, take-down, suspend and resume) | `VmwSvgaDevice.hpp/.cpp` | VmwSvgaDeviceTest, VmwSvgaDevicePumpTest (no threads) | complete against the device model |
| 3 (PCI functions, BARs, command register, MSI / MSI-X) | `VmwSvgaPci.hpp/.cpp` | VmwSvgaRegistrationTest | complete against the fake PCI function (MSI and MSI-X tested directly: see gaps) |
| registration, `IDriverInstance`, `IGpuProbe` | `VmwSvgaRegistration.hpp/.cpp` | VmwSvgaRegistrationTest | complete through `DriverRegistry` and `DriverHost` |
| 13.1 video overlay | `VmwSvgaOverlay.hpp/.cpp` | VmwSvgaOverlayTest, VmwSvgaDeviceTest | complete against the device model |
| 13.2 backdoor and RPC | `VmwSvgaBackdoor.hpp/.cpp`, `VmwSvgaBackdoorHost.cpp` | VmwSvgaBackdoorTest, VmwSvgaDeviceTest | the channel complete against the host model; the CPU transport compiled for both architectures, never executed |
| 10.5, 11.2 contexts and COTables | `VmwSvgaContexts.hpp/.cpp` | VmwSvga3dTest, VmwSvgaDeviceTest | complete against the device model |
| 11.3 shaders | `VmwSvgaShaders.hpp/.cpp` | VmwSvga3dTest, VmwSvgaDeviceTest | complete against the device model (SM 2/3 and VGPU10 checks with truncation and bit-flip cases) |
| 11.4 queries | `VmwSvgaQueries.hpp/.cpp` | VmwSvga3dTest, VmwSvgaDeviceTest | complete against the device model |
| 11.2, 11.5 `IGraphicsDevice` backend (pre-DX) | `VmwSvgaGraphicsDevice.hpp/.cpp`, `VmwSvgaRender.hpp/.cpp` | VmwSvgaGraphicsTest, VmwSvgaRegistrationTest | complete against the device model on guest-backed and legacy contexts (x86-64); DX contexts and AArch64 open (see gaps) |
| 11.3 DX pipeline state | `VmwSvgaDxState.hpp/.cpp` | VmwSvgaDxStateTest, VmwSvgaDeviceTest | complete against the device model (views, state objects, binding, constant buffers, draws, clears) |
| the device model | `tests/FakeVmwSvgaDevice.hpp` (registers, FIFO, CBs, GMRs, MOBs, OTables, surfaces, display units, screens, screen targets, cursor, contexts, COTables, shaders, queries), `tests/FakeVmwSvgaRig.hpp` (bring-up rigs), `tests/FakeVmwSvgaPci.hpp` (a PCI function with MSI and MSI-X, the BAR memory), `tests/FakeVmwSvgaBackdoor.hpp` (the host's message channel) | all of the above | - |

## Never run on hardware

Nothing here has run on a VMware host or under QEMU (`-vga vmware`, SVGA II 2D only). Neither the
x86-64 nor the AArch64 kernel has started it yet (it is registered from pass 5; see R1 for 15AD:0405). The backdoor's trigger
instructions have never executed. The device model is a reading of the same document, written alongside the driver in this pass
(not independently): what the tests prove is that the sequences, values and layouts agree with the document as the model reads it.

## Open gaps

| Gap | Cause |
|---|---|
| The `IGraphicsDevice` backend on DX contexts | The graphics device renders on guest-backed and legacy contexts with SM 2/3 token shaders. A DX context needs VGPU10 shader code, and the tree's shader forms (`ShaderModuleDesc` carries SM 2/3 tokens and TGSI) have no compiler to VGPU10 (an `IShaderBackend` outside this unit). The DX state, the DX shader and query managers and DX contexts themselves are written and tested (L1-L4, L6), so a translator is the only missing layer; the DX shader-model feature bits stay clear. |
| DX_CLEAR_DEPTHSTENCIL_VIEW flag values | 11.3 and Svga.Commands.md give the 16-bit `flags` field but no values; the unit uses SVGA3dClearFlag DEPTH (2) and STENCIL (4), as for the pre-DX CLEAR. Needs a check on a VMware host. |
| DX state limits the document leaves open | The unit refuses only what 11.3 and the enumerations rule out (ranges, slot counts, devcap-gated features). It does not check view formats against the DXFMT devcaps, the alignment of constant-buffer offsets, or that a bound object's surface still exists (the device reports such errors per command buffer, 10.3). |
| AArch64 graphics device | The `graphics::IGraphicsDevice` header uses floating-point registers that the AArch64 kernel is built without (`-mgeneral-regs-only`), so `VmwSvgaGraphicsDevice` is compiled only for x86-64 and the instance offers no `graphics_device()` on AArch64 (request R3). |
| Pre-DX query types | 11.4 and Linux use only occlusion queries before DX; the unit refuses the other types on legacy and guest-backed contexts (`BadType`). |
| Per-stream DX query types (SOSTATS_STREAMn, SO_OVERFLOWPREDICATE_STREAMn, types 8-15) | Taken as SM 5 types (streams come with D3D11); the document does not say which shader model they need. |
| DX_GROW_COTABLE contents | 11.2 does not say whether the device copies from its own copy or from the old MOB; the unit reads the table back (and waits) before copying it into the new MOB, so either reading gets current contents. |
| Host-backed shader ids | No limit is given beyond `SVGA3D_MAX_SHADERIDS`; the unit keeps one id space per shader type for all legacy contexts, below 5000. |
| Suspend with 3D objects outside the graphics device | The graphics device's surfaces, shaders and context are evicted and restored (L5). Contexts, shaders, queries and surfaces that a caller made directly through the managers have no owner that holds their contents, so suspend is refused (`Refused`) while any lives, as Linux refuses objects it cannot evict (15 step 1). |
| Intel TDX guests | 13.2 gives the TDG.VP.VMCALL register use but not the RCX mask of registers exposed to the host that `tdcall` needs; `detect()` recognises a TDX guest (CPUID leaf 0x21 "IntelTDX") and offers no backdoor, so nothing is logged to the host there. |
| HB transfers with vmcall / vmmcall | 13.2 lists flag bits for HB in EDX's low half under vmcall but also calls HB "I/O port only"; the unit always uses the port (0x5659) for HB, whatever the LB method. |
| Memory encryption (SEV, TDX) and HB | Linux never uses HB with encrypted memory; this kernel does not run as an encrypted guest, so the unit does not check for it. |
| arm64 backdoor detection | No CPUID: an SVGA device on the bus is taken as the sign of a VMware host. Under another hypervisor `mrs xzr, mdccsr_el0` reads a debug register and changes nothing, so OPEN reads as failed and nothing is sent. |
| MSI through the registry in host tests | The host-test kernel reports no APIC id for core 0 (`core_hardware_id` returns ~0), so through `DriverHost` the unit polls; `VmwSvgaPciMessages` is tested directly with destination 0 (MSI: address and data words; MSI-X: entry 0 and the masks). Non-x86 targets have no message target yet: the unit polls there. |
| Overlay colour key and the first flush | 13.1: the host may skip a stream's first flush on legacy back ends and may apply the colour key without the flag on a hardware overlay. The unit sends one FLUSH, as Linux does, and does not work around either. |
| Overlay streams across suspend | The streams are stopped before the device is disabled and not restored on resume (the caller shows them again); no upper interface carries an overlay yet. |
| Bit order of the DEFINE_CURSOR masks | Svga.md 12.5 gives the mask sizes (scanlines padded to 32 bits) but not the bit order inside a byte; the unit writes the leftmost pixel in the most significant bit, as for the VGA/X11 cursor masks, and treats alpha >= 128 as opaque. |
| Premultiplied pixels in the cursor MOB | 12.5 says premultiplied BGRA for DEFINE_ALPHA_CURSOR; for the cursor MOB the unit assumes the same. |
| Re-using and dropping a cursor MOB | When the host has finished reading a cursor MOB, and how to tell the device that no MOB is the cursor, are not stated: the unit keeps three MOBs and re-uses one only after another was written to `CURSOR_MOBID`, and at stop() hides the cursor and destroys the MOBs without writing `CURSOR_MOBID`. |
| `SVGA_REG_CURSOR_MAX_BYTE_SIZE` | Honoured when non-zero (Linux reads it but bounds by dimension only). |
| Unit 0 when NUM_DISPLAYS reads 0 | Not stated; the unit reports unit 0 connected so that a device always has a display. |
| A screen-target destroy whose sync fails | The surface is left defined (the device may still scan it out) until a device reset, so its memory is not freed early; the display reports the mode change as failed. |
| Panic takeover (`take_over_for_panic`) | Not implemented for this device: the default of `FramebufferGpu` is used; writing into a screen target or screen object without the command path is not described. |
| Mode list | 12.1 gives no list; the unit offers its own table of common sizes (640x480 to 5120x2880) within the limits, the preferred size first. |
| Context 1 after a COMMAND_ERROR | Svga.md 19: whether PREEMPT {context 0} also returns context-1 buffers is not stated; the unit sends PREEMPT for context 0 only and leaves context-1 buffers queued on the device (the model keeps them too). |
| Header ids and ignoreIDZero | The unit numbers headers from 1, so `PREEMPT` with ignoreIDZero never keeps one of its buffers; whether the host has a use for id 0 is not stated. |
| The model was written with the driver, by the same agent | Section 7.2 of the contract asks for an independent model for a large unit; there is no second agent in this pass. |
| 7.2 step 4 waits for `BUSY` without a timeout in Linux | The unit bounds the wait (10 s, the command-buffer drain time of 15) and reports a timeout instead of hanging the shutdown. |
| Pages above 4 KiB (16 KiB guests, `SVGA_CAP2_MOBFMT_16K_PT64`) | No header defines a format for them (Svga.md 19); the page-table builder takes 4 KiB page numbers, and the MOB life cycle (H5) must give it each 4 KiB part of a larger page. |
| arm64 cache coherence of the FIFO and command buffers | Not stated by any source (Svga.md 19); the plan for G is command buffers from `allocate_device`, cleaned before submission as for a non-coherent device. |
| "Between 0 and SVGA3D_DEVCAP_MAX" for FIFO caps record types (7.4) | Read as 0 <= type < DEVCAP_MAX (262), which includes the DEVCAPS type 0x100. |
| MOB working-set budget | `SVGA_REG_SUGGESTED_GBOBJECT_MEM_SIZE_KB` is reported (`over_budget()`), not enforced: 9.3 gives no eviction rule, so an over-budget define is still sent and the caller decides. |
| Host-backed surface id limit | No source gives one (11.1 calls the ids small integers); the unit hands out ids below 4096. |
| SURFACE_DMA of block-compressed formats, depth > 1 | The unit sends them as asked; the device model checks copies only for one-pixel-block formats at depth 1, so those cases are encoded but their data path is untested. |
| Registers 53/54, 58, 60, 68, 83 and the CAP2 bits with names only | No public source describes them (Svga.md 19); the unit does not use them. |
| `SVGA_REG_FENCE_GOAL` (84) comparison | Svga.md 10.4: no source describes it and Linux never writes it. The unit writes the target sequence there (by analogy with FIFO FENCE_GOAL, equality) and rewrites it every 10 ms wait slice, so an equality or a greater-or-equal device both wake it; the model implements equality. |

## Decisions

- **No pitch lock is not a refusal.** Linux refuses a device with neither pitch lock nor topology (7.1 step 8). QEMU's `-vga vmware` is
  such a device (16), so the unit keeps it, records `pitch_lock = false`, and the legacy display (J2) takes the pitch from
  `SVGA_REG_BYTES_PER_LINE` there.
- **Guest driver id UNKNOWN.** The id lets the host work around bugs of known drivers (5.2); this driver is neither Linux's nor WDDM's, so
  it writes `SVGA_REG_GUEST_DRIVER_ID_UNKNOWN` with its own version words (`kDriverVersion`).
- **FIFO memory interface.** `IRegisterSpace` has no compare-and-exchange, which the FIFO doorbell needs, so the FIFO is reached through
  the unit's `IVmwSvgaFifoMemory` (`VmwSvgaMappedFifo` over the mapped BAR in the kernel, the model's memory in tests).
- **Host tests link `src/Hardware/IoPort.cpp` and `src/Hardware/x86_64/port.S`** because `VmwSvgaPortSpace` is a unit source; no test
  executes a port instruction (the model is lent as the register space).

- **One message line.** The device raises one interrupt; the unit asks `allocate_message_line` for one line and programs MSI through the
  `IVmwSvgaMessageTarget` the registration supplies. Any failure (no line, MSI refused, `attach` refused) falls back to polling, as does a
  failed self-check (E4: ANY_FENCE not seen within 1 s): a device whose interrupt does not arrive still works, polled every 200 us.
- **The fence goal is rewritten every wait slice** (10 ms), always to the oldest unpassed sequence, so a goal written by one waiter and
  passed while another waiter slept cannot leave the second one without an interrupt (the VirtualBox equality quirk is modelled).
- **Commands lost after a command-buffer drop.** A dropped buffer (header error, a failing command at the end of its buffer, stop with
  buffers stuck) calls the drop hook outside the engine lock; the device layer marks the fences, and the next fence wait emits a new
  fence, whose passing also passes every older sequence (10.3 step 6). It is not emitted from the hook, which can run inside an emit.
- **Resubmission order.** After an error, a PARTIAL_COMPLETE or PREEMPT, the trimmed and preempted buffers go back in their order ahead
  of every buffer not yet sent; the pending list keeps a count of these resubmissions so that later ones stay behind earlier ones.

- **GMR2 remap entry type.** A remap chunk uses PPN32 when every page number in it fits 32 bits (twice the pages per command, 7936),
  PPN64 otherwise (3968); SINGLE_PPN fills one page over a range. A GMR2 id may be reused right after its DEFINE_GMR2 {id, 0}: the stream
  orders the next define behind it; the pages are the caller's to free once the returned fence passed.
- **GMR v1.** The descriptor chain lives in pages below 4 GiB, sized as runs + links + the end marker against
  `SVGA_REG_GMR_MAX_DESCRIPTOR_LENGTH`; the chain is written under the register lock and freed after the write (the device copies it
  synchronously). Destroying waits for a fence first, since GMR_DESCRIPTOR 0 takes effect at once, unordered with the FIFO.
- **OTables one buffer each.** Each of the six (five without DX contexts) tables gets its own DMA buffer and page table, so GROW_OTABLE
  replaces one without moving the others. A failed set-up takes down what was set and frees memory only after a confirmed fence.
- **MOB ids are released at reclaim**, not at destroy, so no id is redefined while its old pages may still be read.
- **MOB command-buffer pool.** Without 1 MiB of contiguous memory and with SVGA_CAP_DX and MOBs, the pool is 16 chunks of 64 KiB under one
  MOB (each buffer within one chunk, so buffers are at most 64 KiB). `release_pool()` must run before the MOB take-down; it closes the pool,
  drains it, destroys the MOB and waits for its fence.
- **GB surface variants.** V1 when arraySize is 0 and no V3/V4 feature is asked for (a request that needs them with arraySize 0 is refused,
  not shortened); else V2 on SM 4.0, V3 on SM 4.1, V4 on SM 5. Destroy sends BIND INVALID, DESTROY_GB_SURFACE, then the MOB destroy, so
  the MOB never goes while a surface is bound to it. Readbacks wait for a fence and invalidate the CPU view before returning.
- **SURFACE_DMA is asynchronous.** Upload and download emit a fence; with a fence out-parameter the guest buffer stays the device's until
  it passes, without one the call waits.

- **Root limit on edges.** `SVGA_SCREEN_ROOT_LIMIT` is applied to the right and bottom edges of every screen, not only its origin.
- **Legacy pixel format.** The legacy unit accepts DEPTH 24 with BITS_PER_PIXEL 32 and x8r8g8b8 or x8b8g8r8 masks only; anything else is
  refused (`DepthRefused`, `BadFormat`), since the upper interface draws 32-bit pixels.
- **Screen-object memory.** The whole picture lives at VRAM offset 0 as the GMRFB; each screen's backing store follows it, page-aligned.
  A new layout destroys every screen (with the 3 s sync) before VRAM is reused; if a sync fails nothing in VRAM is touched and the previous
  layout is defined again.
- **Screen-target picture.** The picture is in guest memory and copied by the CPU into each target's surface at present(), so drawing never
  waits for the device; a failed layout puts the previous one back.
- **ENABLE is not toggled** during mode sets: it is 1 from 7.1 step 20 onwards.

- **Suspend to RAM is handled like suspend to disk** (15): everything the device holds is taken down (7.2) and set up again from 7.1
  step 2 at resume, with the ID negotiated again. The interrupt is uninstalled at suspend and installed again at resume.
- **Resume refuses a changed device.** Personality, capabilities, CAP2, VRAM and FIFO size, the display back end, MOB use and the
  shader model must read as before; otherwise resume fails with `Changed` and the device is left as found (stopped).
- **Suspend is refused while objects that cannot be re-created are alive**: guest-backed surfaces other than the display's screen-target
  surfaces, any host-backed surface, and any 3D context, shader or query. The graphics device (L5) evicts its own objects first and restores them at resume; for objects made directly through the managers the unit has no contents to restore them from.
- **Command-buffer start failure.** On SVGA II the FIFO carries everything (Linux's fallback); on SVGA3, which has no FIFO, start fails
  with `CommandPath`. An OTable set-up failure fails start (as Linux does). A pool that cannot be allocated leaves inline buffers only.
- **The cursor image is lost across suspend**: no upper interface keeps it (R2), so the desktop defines it again.
- **The display keeps its picture across suspend.** `suspend_display()` keeps the layout and the guest copy of the picture; drawing goes
  to the picture while asleep, nothing reaches the device, and resume presents it whole.
- **Host logging.** A failing start or resume is sent as one "log vmw_svga: start failed: <step>" message on a fresh channel, as Linux
  logs its failures; a refused suspend is the caller's matter and is not logged.
- **The overlay's layout is the unit's.** SIZE and the pitches are computed from the format and size (13.1) and the planes checked against
  VRAM or the GMR, so a caller cannot hand the host a layout that runs past its buffer. A GMR source is refused on the legacy unit.

- **One context id space.** Legacy, guest-backed and DX contexts take ids from one pool below 256 (and below the entries of the context
  and DXCONTEXT OTables), as Linux does: SET_SHADER and the pre-DX query commands name a cid without its kind.
- **COTables live with the context.** A DX context's tables (11, or 12 with SM 5) are created and set at create time with
  validSizeInBytes 0; unbinding with readback reads every table back in the 10.5 order, so the next SET_COTABLE gives the read-back size.
  A table grows by doubling until the id fits (capped at SVGA_COTABLE_MAX_IDS entries).
- **Which sink.** Commands whose body names the context go in any buffer; DX_DEFINE/SET/DESTROY_SHADER and the DX query commands, which
  do not, go through `IVmwSvgaDxSink` in a buffer with SVGA_CB_FLAG_DX_CONTEXT and the context's id (so DX needs command buffers).
- **Shader stages by model.** Hull, domain and compute shaders need SM 5 (hull and domain only as 5.0); a VGPU10 program above the
  device's model is refused before anything is sent.
- **Query results.** Every query has a one-page MOB of its own (offset 0); `begin` writes the NEW state first, so a result read before
  the device answers is never taken as SUCCEEDED from an older run. Destroying an active pre-DX query ends it first.
- **Take-down order.** `stop()` and `suspend()` destroy queries, then shaders, then contexts, all before the MOB take-down, so no MOB goes
  while an object is bound to it (the model refuses that).

## Integration requests

### R1: hand 15AD:0405 to the unit once it is registered
- File: `src/Hardware/GraphicsProcessingUnit/Multi/GpuNativeDrivers.cpp` (the `VmwareSvgaGpu` row) and `SystemGpu.cpp` (lines 54-55).
- Change: drop the `VmwareSvgaGpu` match for 15AD:0405 from the native driver table so that `GpuPool::bind_native_drivers()` offers the
  adapter to `DriverHost::bind_pci`, and keep `SystemGpu`'s boot display on `VmwareSvgaGpu` until the unit's display has run on a host.
- Why: GpuPool offers the unit only adapters its own table leaves without a driver; 15AD:0406 reaches the unit as it is, 15AD:0405 never.
- Without it: the unit drives SVGA3 only; SVGA II stays with the existing driver. The unit's own tests cover both personalities.

### R3: the graphics interface on AArch64
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` and the AArch64 kernel flags (owned by the integrator), as for the Adreno and VivGc units.
- Change: make the interface usable without floating-point registers in the AArch64 kernel (or build the graphics backends with them).
- Why: `VmwSvgaGraphicsDevice` is compiled out on AArch64 (`VMW_SVGA_GRAPHICS_DEVICE` unset), so an AArch64 VMware guest gets display and
  DX state but no `graphics_device()`. The unit builds and passes without it.

### R2: a cursor in the display upper interface
- File: `src/Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp` or a new interface next to `IMonitorSource` (owned by the integrator).
- Change: an optional hardware-cursor interface (define an ARGB image with a hotspot, move to global coordinates, show and hide) that the
  desktop's pointer code uses when the adapter offers it.
- Why: `VmwSvgaCursor` implements every cursor path of 12.5 but nothing above the driver can reach it.
- Without it: the desktop draws its software cursor; the unit's cursor is tested only through its own class.

## Last check (wave 2c, pass 1, 2026-12-28)

`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/VMware/Svga`:

```
compile x86_64: ok (33 sources, 0 warnings)
compile aarch64: ok (33 sources, 0 warnings)
test VmwSvgaDefinitionsTest: passed
test VmwSvgaIdentifyTest: passed
test VmwSvgaFifoTest: passed
test VmwSvgaEnableTest: passed
test VmwSvgaCommandStreamTest: passed
test VmwSvgaMobTest: passed
test VmwSvgaSurfaceLayoutTest: passed
test VmwSvgaIrqFenceTest: passed
test VmwSvgaCommandBufferTest: passed
test VmwSvgaGmrTest: passed
test VmwSvgaMobLifeTest: passed
test VmwSvgaSurfaceTest: passed
test VmwSvga3dTest: passed
test VmwSvgaDxStateTest: passed
test VmwSvgaLegacyDisplayTest: passed
test VmwSvgaScreensTest: passed
test VmwSvgaDisplayTest: passed
test VmwSvgaCursorTest: passed
test VmwSvgaDeviceTest: passed
test VmwSvgaDevicePumpTest: passed
test VmwSvgaRegistrationTest: passed
test VmwSvgaOverlayTest: passed
test VmwSvgaBackdoorTest: passed
test VmwSvgaGraphicsTest: passed
driver-unit-check: VmwSvga passed
```

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/VMware/Svga --clean
```

One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/VMware/Svga --test VmwSvgaFifoTest`. Regenerate the
definitions after a change to the companion tables: `python3 -I src/Hardware/GraphicsProcessingUnit/VMware/Svga/generate_definitions.py`.

Tests (all under ASan and UBSan through the check script):

| Test | Threads | Also clean under `-fsanitize=thread` (review, 2026-12-23) |
|---|---|---|
| VmwSvgaDefinitionsTest, VmwSvgaCommandStreamTest, VmwSvgaMobTest, VmwSvgaSurfaceLayoutTest, VmwSvgaDevicePumpTest | no | - |
| VmwSvgaIdentifyTest, VmwSvgaFifoTest, VmwSvgaEnableTest, VmwSvgaIrqFenceTest, VmwSvgaCommandBufferTest, VmwSvgaGmrTest, VmwSvgaMobLifeTest, VmwSvgaSurfaceTest, VmwSvga3dTest, VmwSvgaDxStateTest (new in wave 2c; TSan clean in the 2026-12-29 review), VmwSvgaGraphicsTest, VmwSvgaLegacyDisplayTest, VmwSvgaScreensTest, VmwSvgaDisplayTest, VmwSvgaCursorTest, VmwSvgaDeviceTest, VmwSvgaRegistrationTest, VmwSvgaOverlayTest, VmwSvgaBackdoorTest | yes (the interrupt thread half, and test threads where named) | yes |

The check script has no TSan mode: build a test with the flags of `tests/run_host_tests.sh`, `-fsanitize=address,undefined` replaced by
`-fsanitize=thread`, and the sources of `python3 -I scripts/driver_units.py test-command <Test> --unit src/Hardware/GraphicsProcessingUnit/VMware/Svga`.
The review's TSan run found only races in the test side (the model's guest-memory words written with plain stores while the driver
polls them with atomics, a test thread reading the model's registers without its lock, and rigs that were their own interrupt listener so
that the vtable pointer changed while the thread half called through it); they were fixed in `tests/FakeVmwSvgaDevice.hpp` and
`tests/FakeVmwSvgaRig.hpp` (`RigIrqForward`).

On a VMware host, look first for the unit's boot-log line for `vmware-svga` and its status texts (which step of 7.1 failed, the back end,
the shader model), and for `log vmw_svga: start failed: <step>` in the host's `vmware.log`.
