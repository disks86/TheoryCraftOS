# Intel Gen11 graphics (Ice Lake, Elkhart Lake, Jasper Lake)

Hardware reference for the Gen11 integrated GPU: the render, blitter, video and video-enhancement engines, their memory management
and submission, and the parts of the display engine that are particular to this generation. Subsystems shared with other Intel
generations are described once in their own documents and only the Gen11 specifics are given here:

- [MemoryAndSubmission.md](MemoryAndSubmission.md): GGTT/PPGTT, rings, logical ring contexts, execlists, forcewake, reset, in general.
- [GuCHuC.md](GuCHuC.md): the GuC and HuC microcontrollers, firmware container format, load and authentication.
- [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md): the display engine (planes, pipes, transcoders, DDI, watermarks, DMC).
- [ExecutionUnitIsa.md](ExecutionUnitIsa.md): the execution unit instruction set shaders are compiled to.
- [Gen9Skylake.md](Gen9Skylake.md) is the predecessor and [Gen12XeLP.md](Gen12XeLP.md) the successor.

Companion files (generated tables):

- [Gen11IceLake.Registers.md](Gen11IceLake.Registers.md): GT, engine, interrupt, PCODE and OA registers with bit fields and forcewake
  domain.
- [Gen11IceLake.RegisterAccess.md](Gen11IceLake.RegisterAccess.md): access type, size and reset value of every register and field
  in Intel's published Ice Lake register reference (PRM Vol 2c).
- [Gen11IceLake.Commands.md](Gen11IceLake.Commands.md): MI, 3D and GPGPU/media-pipeline commands, bit by bit (the blitter
  XY_* commands are in [Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md), since Mesa's database has none for Gen11).
- [Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md): blitter engine rules, BCS_SWCTRL, every XY_* opcode and the layouts drivers use.
- [Gen11IceLake.Structures.md](Gen11IceLake.Structures.md): indirect state structures (surface, sampler, blend, ...) and enumerations.
- [Gen11IceLake.VideoCommands.md](Gen11IceLake.VideoCommands.md): MFX, HCP, HuC, VDEnc, VEBOX and SFC commands.
- [Gen11IceLake.Video.md](Gen11IceLake.Video.md): video programming: per-codec command order, HuC use, status registers, scratch
  buffer sizes, row-store cache, two-VDBOX decode.
- [Gen11IceLake.Display.md](Gen11IceLake.Display.md): combo PHY and MG PHY registers, voltage swing tables, DPLL tables.

## 1. Scope and identification

All devices are PCI display controllers, vendor 0x8086, at bus 0 device 2 function 0, class 0x0300 (or 0x0380 when not the boot display).

### Ice Lake (ICL), 10 nm mobile, PCH: Ice Point (ICP)

| Device ID | Marketing name | GT level | Slices x subslices x EUs | L3 banks | Notes |
|---|---|---|---|---|---|
| 0x8A50 | HD Graphics | GT2 | 1 x 8 x 8 (64 EUs) | 8 | |
| 0x8A51 | Iris Plus Graphics | GT2 | 1 x 8 x 8 | 8 | no display port F |
| 0x8A52 | Iris Plus Graphics | GT2 | 1 x 8 x 8 | 8 | |
| 0x8A53 | Iris Plus Graphics | GT2 | 1 x 8 x 8 | 8 | |
| 0x8A54 | Iris Plus Graphics | GT1.5 | 1 x 6 x 8 (48 EUs) | 6 | |
| 0x8A56 | UHD Graphics | GT1 | 1 x 4 x 8 (32 EUs) | 6 | |
| 0x8A57 | HD Graphics | GT1.5 | 1 x 6 x 8 | 6 | |
| 0x8A58 | UHD Graphics | GT1 | 1 x 4 x 8 | 6 | |
| 0x8A59 | HD Graphics | GT1.5 | 1 x 6 x 8 | 6 | |
| 0x8A5A | Iris Plus Graphics | GT1.5 | 1 x 6 x 8 | 6 | |
| 0x8A5B | HD Graphics | GT1 | 1 x 4 x 8 | 6 | |
| 0x8A5C | Iris Plus Graphics | GT1.5 | 1 x 6 x 8 | 6 | |
| 0x8A5D | HD Graphics | GT1 | 1 x 4 x 8 | 6 | no display port F |
| 0x8A70 | HD Graphics (xf86-video-intel `src/intel_module.c`) | unknown | unknown | unknown | In the Linux and igt-gpu-tools Ice Lake ID lists (with port F) and in xf86-video-intel; absent from Mesa, mesa-amber and intel-media-driver, so no user-space driver claims it. Topology must come from the fuses (section 7.3); see Open gaps |
| 0x8A71 | HD Graphics | GT0.5 | 1 x 1 x 8 (8 EUs) | 6 | |

The EU counts in the table are the design maximum; the real topology is read from fuses (section 7.3). Every Ice Lake ID except
0x8A51 and 0x8A5D has display port F.

Intel's media driver (intel-media-driver `media_driver/linux/gen11/ddi/media_sysinfo_g11.cpp`) adds per-GT sizes that Mesa and Linux
do not state: GT2 3072 KiB of L3 in 8 banks; GT1 (it uses the same entry for the IDs Mesa calls GT1.5) 2304 KiB in 6 banks with up to
48 EUs; GT0.5 (0x8A71) 8 EUs and 6 banks; Elkhart/Jasper Lake 1280 KiB in 4 banks with up to 32 EUs (16 for 0x4555 and 0x4E55).
It counts 7 hardware threads per EU.

### Elkhart Lake (EHL) and Jasper Lake (JSL), 10 nm Atom-class, PCH: Mule Creek Canyon (EHL), Jasper Point (JSL)

| Device ID | Platform | Subslices x EUs per subslice |
|---|---|---|
| 0x4541 | Elkhart Lake | 2 x 4 |
| 0x4551 | Elkhart Lake | 4 x 4 |
| 0x4555 | Elkhart Lake | 2 x 8 |
| 0x4557 | Elkhart Lake | 4 x 5 |
| 0x4570 | Elkhart Lake | 4 x 8 (Mesa `ehl_4x8`) |
| 0x4571 | Elkhart Lake | 4 x 8 |
| 0x4E51 | Jasper Lake | 4 x 4 |
| 0x4E55 | Jasper Lake | 2 x 8 |
| 0x4E57 | Jasper Lake | 4 x 5 |
| 0x4E61 | Jasper Lake | 4 x 6 |
| 0x4E71 | Jasper Lake | 4 x 8 |

Both are one slice with at most 4 subslices of 8 EUs and 4 L3 banks. User-space treats Jasper Lake as Elkhart Lake.

### Revisions

| Platform | PCI revision ID | Stepping |
|---|---|---|
| Ice Lake | 7 | D0 (anything below 7 is pre-production silicon) |
| Elkhart Lake, Jasper Lake | 0 | A0 |
| Elkhart Lake, Jasper Lake | 1 | B0 |

### Differences between the family members

| Property | Ice Lake | Elkhart Lake / Jasper Lake |
|---|---|---|
| Engines | RCS0, BCS0, VCS0, VCS2, VECS0 | RCS0, BCS0, VCS0, VECS0 |
| PPGTT address width | 48 bits (4-level) | 36 bits usable (still 4-level tables) |
| Max subslices | 8 | 4 |
| Display ports | A, B (combo PHY), C to F (Type-C, MG PHY) | A, B, C, D (all combo PHY, D shares PHY A) |
| Display PLLs | DPLL0, DPLL1, TBT PLL, MG PLL 1-4 | DPLL0, DPLL1, DPLL4 |
| Max CD clock | 652.8 MHz (648 with 24 MHz reference) | 556.8 MHz (552 with 24 MHz reference) |
| Compressed-surface repacking | allowed | must be disabled (CACHE_MODE_0 bit 15) |
| Clock-gating workaround Wa_1607087056 | all steppings | stepping A0 only |
| GuC / HuC firmware | `icl_guc`, `icl_huc` | `ehl_guc`, `ehl_huc` |

Features common to the whole family (Linux `i915_pci.c`, Mesa `intel_device_info.c`): logical ring contexts with the execlist
submit queue (ELSQ), hierarchical "Gen11" interrupts, 39-bit DMA addressing, GTT page sizes 4 KiB, 64 KiB and 2 MiB, no coherent
GGTT, LLC shared with the CPU, HiZ and separate stencil, 7 threads per EU, (see [ExecutionUnitIsa.md](ExecutionUnitIsa.md)), no 64-bit float
or integer EU types, no PLN instruction, no sampling of HiZ, no
resource streamer use, GuC and HuC present but not used for submission by default.

## 2. Sources

Linux (commit 21eda3ea, 7.4-rc7), under `drivers/gpu/drm/i915/` unless a full path is given:

- `i915_pci.c`, `include/drm/intel/pciids.h`, `intel_step.c`: IDs, feature flags, steppings.
- `gt/intel_gt_regs.h`, `gt/intel_engine_regs.h`, `i915_reg.h`, `include/drm/intel/intel_gmd_interrupt_regs.h`,
  `include/drm/intel/intel_pcode_regs.h`, `include/drm/intel/mchbar_regs.h`, `i915_perf_oa_regs.h`: register definitions.
- `intel_uncore.c`: forcewake domains, range table, shadowed registers. `gt/intel_gt_mcr.c`: steering.
- `gt/intel_engine_cs.c`, `gt/intel_sseu.c`: engine bases, context sizes, fuses.
- `gt/intel_lrc.c`, `gt/intel_lrc_reg.h`, `gt/intel_execlists_submission.c`, `gt/gen8_engine_cs.c`, `gt/intel_gpu_commands.h`:
  context image, submission, flush and breadcrumb command sequences.
- `gt/intel_gt_irq.c`, `gt/intel_gt_pm_irq.c`, `i915_irq.c`: interrupts.
- `gt/intel_reset.c`: reset. `gt/intel_rc6.c`, `gt/intel_rps.c`, `gt/intel_gt_clock_utils.c`, `intel_pcode.c`: power and clocks.
- `gt/intel_mocs.c`, `gt/intel_gtt.c`, `gt/intel_ggtt.c`, `gt/gen8_ppgtt.c`, `gem/i915_gem_stolen.c`, `intel_wopcm.c`: memory.
- `gt/intel_workarounds.c`: workarounds.
- `gt/uc/intel_uc_fw.c`, `gt/uc/intel_guc_reg.h`, `gt/uc/intel_guc.c`, `gt/uc/intel_huc.c`: firmware.
- `i915_perf.c`: observability.
- `display/intel_display_device.c`, `display/intel_display_power.c`, `display/intel_display_power_map.c`,
  `display/intel_display_power_well.c`, `display/intel_combo_phy.c`, `display/intel_combo_phy_regs.h`,
  `display/intel_mg_phy_regs.h`, `display/intel_cdclk.c`, `display/intel_dpll_mgr.c`, `display/intel_ddi.c`,
  `display/intel_ddi_buf_trans.c`, `display/intel_display.c`, `display/intel_display_regs.h`, `display/intel_dmc.c`,
  `display/skl_watermark_regs.h`: display.
- `include/uapi/drm/i915_drm.h`: kernel-to-user interface.

Mesa (commit 3a97c266, 27.0.0-devel), under `src/`:

- `intel/genxml/gen110.xml` and the files it imports (`gen90.xml` ... `gen40.xml`): commands, structures, registers.
- `intel/dev/intel_device_info.c`, `include/pci_ids/iris_pci_ids.h`, `intel/dev/mesa_defs.json`: device tables, workaround list.
- `gallium/drivers/iris/iris_state.c`: context initialisation, state emission, PIPE_CONTROL rules.
- `intel/vulkan/genX_init_state.c`, `genX_cmd_buffer.c`, `genX_gfx_state.c`: the same for Vulkan.
- `intel/common/intel_l3_config.c`, `intel_urb_config.c`, `intel_pixel_hash.h`: L3 partitioning, URB layout, pixel hashing.
- `intel/isl/isl.c`, `isl_format.c`, `isl_surface_state.c`: surface layout rules and MOCS use.
- `intel/blorp/blorp_genX_exec_brw.h`, `intel/compiler/brw/brw_shader.cpp`: workarounds in blits and generated code.

Intel's published programmer's reference manuals (Ice Lake, revision 1.20 of January 2020; the documents are named in each place
they are used):

- "Volume 2c: Command Reference: Registers" (IHD-OS-ICLLP-Vol 2c-1.20, parts 1 and 2): access types, reset values, CTX_TIMESTAMP,
  TIMESTAMP, RPM_CONFIG0, BCS_SWCTRL, CXT_SIZE, CXT_EL_OFFSET, DSSM; the source of
  [Gen11IceLake.RegisterAccess.md](Gen11IceLake.RegisterAccess.md).
- "Volume 8: Command Stream Programming" (IHD-OS-ICLLP-Vol 8-1.20): logical ring context format, context descriptor.
- "Volume 10: Copy Engine" (IHD-OS-ICLLP-Vol 10-1.20): blitter.
- Skylake "Volume 2a: Command Reference: Instructions" (IHD-OS-SKL-Vol 2a-05.16): blitter command layouts (the Ice Lake volume 2a
  could not be read here; see [Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md) for why the Skylake layouts apply).
- Lakefield "Volume 2a: Command Reference: Instructions" (IHD-OS-LKF-Vol 2a-5.21, May 2021): the command reference of the same Gen11
  graphics IP; used for XY_FAST_COPY_BLT on Gen11 and the XY_FULL_MONO_PATTERN_BLT and XY_MONO_PAT_FIXED_BLT layouts.
- "Intel 965 Express Chipset Family PRM, Volume 1: Graphics Core" (January 2008), BR00: the encoding of the chroma-key transparency
  range mode, which no Gen9-Gen11 manual prints (Gen4 value, assumed to carry over; see the Blitter companion).

Other open-source trees, each cited where used: Intel's media driver (`intel-media-driver`, Gen11 codec and video-processing code),
igt-gpu-tools (`lib/intel_cmds_info.c`, `lib/intel_blt.c`, `tests/intel/gem_exec_balancer.c`, `gem_exec_fair.c`), mesa-amber (the
classic i965 driver, `src/mesa/drivers/dri/i965/brw_blit.c`, `i965_pci_ids.h`), xf86-video-intel (`src/intel_module.c`,
`src/sna/kgem_debug.c`).

## 3. Hardware overview

Gen11 is a unified-memory GPU on the CPU die. It has no memory of its own: all buffers are system pages mapped through GPU page
tables, plus a firmware-reserved "stolen" region of RAM. Its blocks:

- **GT (graphics technology) core**, reached through MMIO in BAR 0:
  - Render engine (RCS0, MMIO base 0x2000): 3D pipeline, GPGPU and the media pipeline, executed on the EU array. One slice of up to
    8 subslices of 8 EUs, with shared sampler and data-port hardware per subslice, an L3 cache in front of the LLC, and two pixel
    pipes (subslices 0-3 and 4-7).
  - Blitter engine (BCS0, base 0x22000): 2D copy and fill.
  - Video decode/encode boxes (VCS0 at 0x1C0000, VCS2 at 0x1D0000 on Ice Lake): MFX, HCP, VDEnc and HuC command sets.
  - Video enhancement box (VECS0 at 0x1C8000): VEBOX, and the scaler/format converter (SFC) which it shares with the VCS engines.
  - GuC (scheduling/power microcontroller) and HuC (codec firmware runner); optional.
  - Each engine has a command streamer that executes a ring of commands belonging to a context and switches contexts under control of
    execlists.
- **Power controller (PCODE/Punit)**, reached through a mailbox register: frequency limits, memory bandwidth, CD clock handshakes.
- **Display engine** (same BAR, offsets 0x40000 to 0x7FFFF, 0xC0000 PCH, 0x160000 PHYs): 3 pipes, transcoders A, B, C, eDP, DSI0,
  DSI1, DDI ports on combo PHYs and Type-C MG PHYs, DMC firmware for display C-states.

Data path of a frame: user space fills a batch buffer with commands and indirect state, the kernel maps the buffers into the
context's PPGTT, writes a MI_BATCH_BUFFER_START into the context's ring, writes the ring tail into the context image and submits
the context descriptor to the engine's execlist submit queue. The command streamer loads the context image from memory, executes
the ring, and reports context switches through the context status buffer and an interrupt. The render engine runs shader kernels
on EUs; the result is written to render targets, one of which the display engine scans out from a GGTT address.

## 4. Bus resources

| Resource | Content |
|---|---|
| BAR 0 (64-bit, 16 MiB), "GTTMMADR" | Lower 8 MiB: MMIO registers (GT 0 to 0x3FFFF, display 0x40000 on, engines up to 0x1DBFFF). Upper 8 MiB: the GGTT, an array of 64-bit page table entries |
| BAR 2 (64-bit, prefetchable), "GMADR" | Aperture: CPU window onto the first part of the GGTT address space (typically 256 MiB) |
| BAR 4 | Legacy I/O ports (VGA index/data); not needed by a native driver |
| PCI config 0x50 (16-bit) "GMCH control" | bits 7:6 GGMS: GGTT size, the PTE array occupies (1 << GGMS) MiB (GGMS 0 = none), so GGMS 3 = 8 MiB = 4 GiB of address space; bits 15:8 GMS: stolen memory size, below 0xF0: GMS x 32 MiB, from 0xF0: (GMS - 0xF0) x 4 + 4 MiB |
| PCI config 0xC0/0xC4 "BDSM" | Base of data stolen memory (64-bit on Gen11, low 20 bits are flags and must be masked). The same value is readable through MMIO register 0x1080C0 |
| Interrupt | One MSI vector (MSI-X is not offered). INTx works but MSI is what the reference driver uses |
| DMA | 39-bit physical addresses for all pages handed to the GPU |

The GGTT has 8-byte entries; entry `n` maps GGTT address `n << 12` and lives at BAR 0 + 8 MiB + 8 x n. Writes to the GGTT must be
done with plain uncached 64-bit stores: on Ice Lake and later a write-combined mapping must not be used, because the hardware drops
bursts wider than 64 bits (`gt/intel_ggtt.c`). As a consequence no flush through 0x101008 is needed after GGTT updates.

Stolen memory: the firmware removes a region from the memory map. Its base is BDSM, its size comes from GMS. The top part of it is
reserved for the hardware; register 0x1082C0 (64-bit) gives the reserved part: size from bits 8:7 (0 = 1 MiB, 1 = 2 MiB, 2 = 4 MiB,
3 = 8 MiB) and base from bits 63:20. The usable stolen range is [BDSM, reserved base). The first page is best left unused.

WOPCM (the write-once protected area used when GuC/HuC firmware is loaded) is 2 MiB at the start of the GGTT address space on
Gen11; see [GuCHuC.md](GuCHuC.md). 36 KiB at its top are reserved for hardware contexts, the GuC part starts 16 KiB in and needs 8 KiB of
stack. A driver that never loads the GuC may use the whole GGTT.

## 5. Register reference

The complete tables are in [Gen11IceLake.Registers.md](Gen11IceLake.Registers.md). This section gives the map and the registers every
driver needs; register widths are 32 bits unless stated. "Masked" registers take a write-enable mask in bits 31:16: to set bit n
write `(1 << (n + 16)) | (1 << n)`, to clear it write `1 << (n + 16)`; bits whose mask bit is 0 keep their value.

### 5.1 MMIO map

| Range | Block |
|---|---|
| 0x00D00-0x00FFF | Clock configuration (RPM_CONFIG), forcewake acknowledge registers, MCR steering selector (0xFDC) |
| 0x02000-0x02FFF | Render engine command streamer, render statistics counters, OA |
| 0x04000-0x04FFF | GAM (graphics address manager): PAT, TLB invalidation, fault registers, arbiter chicken bits |
| 0x05000-0x07FFF | Render fixed-function registers: stream-output counters, cache modes, L3 control, chicken bits |
| 0x08000-0x09FFF | Power-gate status, fuses (0x9100-0x9140), clock gating (0x9400-0x9560), reset (0x941C) |
| 0x0A000-0x0AFFF | GT power management: RPS (frequency), RC6, forcewake request registers |
| 0x0B000-0x0B4FF | L3 cache and arbiter control, L3 MOCS table (0xB020), multicast per L3 bank |
| 0x0C000-0x0CFFF | GuC (0xC000-0xC5FF) and per-engine MOCS tables (0xC800-0xCCFF) |
| 0x0E000-0x0E7FF | Per-subslice (half-slice/row) chicken registers, multicast |
| 0x10000 | MOCS table of VCS2 |
| 0x22000-0x22FFF | Blitter engine command streamer |
| 0x40000-0x7FFFF | Display engine, display interrupts (0x44000) and power wells (0x45400), CD clock (0x46000) |
| 0xC0000-0xCFFFF | PCH display (south display engine): hotplug, GMBUS, backlight |
| 0x100000-0x13FFFF | Fences, stolen memory registers (0x108000), PCODE mailbox (0x138124), RC6 residency (0x138108), GT forcewake ack (0x130044) |
| 0x140000-0x147FFF | MCHBAR mirror: frequency capabilities (0x145998), memory information |
| 0x160000-0x16BFFF | Combo PHYs, FIA, MG PHYs, DPLL configuration (0x164000) |
| 0x190000-0x1903FF | Gen11 interrupt tree, GuC host interrupt and scratch |
| 0x1C0000-0x1C3FFF | VCS0 command streamer and MFX/HCP/HuC registers |
| 0x1C8000-0x1CBFFF | VECS0 command streamer and VEBOX/SFC registers |
| 0x1D0000-0x1D3FFF | VCS2 command streamer (Ice Lake) |

### 5.2 Command streamer registers (per engine, offset from the engine base)

| Offset | Name | Fields |
|---|---|---|
| 0x030 | RING_TAIL | bits 20:3: tail offset in the ring (bytes, qword aligned). Shadowed (no forcewake needed for writes) |
| 0x034 | RING_HEAD | bits 20:2 head offset, bits 31:21 wrap count |
| 0x038 | RING_START | GGTT address of the ring buffer, page aligned |
| 0x03C | RING_CTL | bits 20:12 = (ring size in pages - 1), i.e. write `size_bytes - 4096`; bit 0 ring valid; bit 10 waiting on semaphore; bit 11 waiting (MI_WAIT_FOR_EVENT) |
| 0x050 | PSMI_CTL (masked) | bit 0 sleep message disable, bit 10 FF DOP clock gate disable, bit 12 RC semaphore idle message disable |
| 0x054 | MAX_IDLE (PWRCTX_MAXCNT) | idle count before the engine allows RC6 |
| 0x064 / 0x068 | IPEIR / IPEHR | error identity / header of the faulting instruction |
| 0x06C | INSTDONE | per-unit done bits (debug) |
| 0x074, 0x05C | ACTHD low, high | address the streamer is executing |
| 0x080 | HWS_PGA | GGTT address of the engine's hardware status page |
| 0x098 | HWSTAM | hardware status mask: write 0xFFFFFFFF |
| 0x09C | MI_MODE (masked) | bit 8 stop ring, bit 9 ring idle (read-only) |
| 0x0A8 | IMR | engine interrupt mask (not used with the Gen11 interrupt tree; leave at reset value) |
| 0x0B0 / 0x0B4 / 0x0B8 | EIR / EMR / ESR | error identity (write 1 to clear) / error mask / error status; bit 0 instruction error |
| 0x0C8 | R_PWR_CLK_STATE (render only) | slice/subslice/EU power gating request, section 15.4 |
| 0x0D0 | RESET_CTL (masked) | bit 0 request reset, bit 1 ready for reset (read-only), bit 2 catastrophic error (Linux; ICL PRM Vol 2c lists bits 0-1 only and leaves bit 2 reserved, section 15.5) |
| 0x110, 0x140, 0x168 | BBSTATE, BBADDR low, high | current batch buffer state and address |
| 0x1C0 | BB_PER_CTX_PTR | per-context batch pointer: bit 0 valid, bit 2 force |
| 0x1C4 / 0x1C8 | INDIRECT_CTX / INDIRECT_CTX_OFFSET | indirect context batch: GGTT address with size in cachelines in bits 5:0; offset register holds the restore point shifted left by 6, default 0x1A on Gen11 |
| 0x234 / 0x238 | EXECLIST_STATUS low / high | low: status bits; high: context ID of the running context |
| 0x244 | CONTEXT_CONTROL (masked) | bit 0 engine context restore inhibit, bit 1 resource streamer context enable, bit 2 save inhibit, bit 3 inhibit synchronous context switch |
| 0x270 + 8n, +4 | PDP n low, high (n = 0..3) | page directory pointers; with 4-level tables only PDP0 is used and holds the PML4 address |
| 0x29C | MODE (GFX_MODE, masked) | bit 3 disable legacy (ring) mode: must be set on Gen11; bit 9 PPGTT enable, bit 7 48-bit PPGTT and bit 15 run-list enable are the pre-Gen11 controls |
| 0x358, 0x35C | TIMESTAMP low, high | free-running engine timestamp |
| 0x370 + 8n | Context status buffer entries 0..5 (two dwords each) | section 10.5 |
| 0x3C0 + 8n | Context status buffer entries 6..11 | |
| 0x3A0 | CONTEXT_STATUS_PTR (masked) | bits 3:0 write pointer (hardware), bits 11:8 read pointer (software), bits 31:16 write mask |
| 0x3A8 | CTX_TIMESTAMP | accumulated run time of the current context; saved in the context image |
| 0x400-0x41C | MI_PREDICATE SRC0 (0x400), SRC1 (0x408), DATA (0x410), RESULT (0x418), RESULT_1 (0x41C) | 64-bit operands for MI_PREDICATE |
| 0x4D0 + 4i (i = 0..11) | FORCE_TO_NONPRIV | whitelist slots, section 10.7 |
| 0x510 + 8n, +4 | EXECLIST_SQ_CONTENTS element n low, high (n = 0..7) | submit queue |
| 0x550 | EXECLIST_CONTROL | bit 0 load the submit queue into the execution list |
| 0x600 + 8n, +4 | CS_GPR n low, high (n = 0..15) | general purpose registers for MI_MATH |

Registers outside the per-engine block that belong to an engine: VCS `base + 0x88C` SFC forced lock (bit 0), `base + 0x890` SFC lock
status (bit 0 SFC in use by this engine, bit 1 lock acknowledged); VECS `base + 0x2014` SFC usage (bit 0), `base + 0x2018` lock
acknowledge (bit 0), `base + 0x201C` forced lock (bit 0); HuC status registers `VCS base + 0x2000`, `+ 0x2014`, `+ 0x23B0`.

### 5.3 Interrupt registers

| Offset | Name | Fields |
|---|---|---|
| 0x190010 | GFX_MSTR_IRQ | bit 31 master enable, bit 30 PCU, bit 29 GU_MISC, bit 16 display, bit 1 GT DW1 pending, bit 0 GT DW0 pending |
| 0x190018, 0x19001C | GT_INTR_DW0, DW1 | one bit per interrupt source, write 1 to clear. DW0: bit 0 RCS0, bit 15 BCS0, bit 16 GTPM (frequency events), bit 19 KCR, bit 20 WD/perf, bit 25 GuC, bit 28 GUNIT, bit 31 CSME. DW1: bit n VCS n (n = 0..3), bit 31 - n VECS n |
| 0x190030 | RENDER_COPY_INTR_ENABLE | bits 31:16 RCS0 enables, bits 15:0 BCS0 enables |
| 0x190034 | VCS_VECS_INTR_ENABLE | bits 31:16 VCS enables (all instances), bits 15:0 VECS enables |
| 0x190038 | GUC_SG_INTR_ENABLE | bits 31:16 GuC |
| 0x19003C | GPM_WGBOXPERF_INTR_ENABLE | bits 31:16 GT PM (RPS) events |
| 0x190040, 0x190044 | CRYPTO_RSVD, GUNIT_CSME enables | |
| 0x190060, 0x190064 | INTR_IDENTITY bank 0, 1 | bit 31 valid (write 1 to clear), bits 25:20 engine instance, bits 18:16 engine class, bits 15:0 interrupt bits |
| 0x190070, 0x190074 | IIR_REG_SELECTOR bank 0, 1 | write a single DW bit to select which source the identity register shows |
| 0x190090 | RCS0_RSVD_INTR_MASK | bits 31:16 RCS0 mask (1 = masked) |
| 0x1900A0 | BCS_RSVD_INTR_MASK | bits 31:16 BCS0 mask |
| 0x1900A8 | VCS0_VCS1_INTR_MASK | bits 31:16 VCS0, bits 15:0 VCS1 |
| 0x1900AC | VCS2_VCS3_INTR_MASK | bits 31:16 VCS2, bits 15:0 VCS3 |
| 0x1900D0 | VECS0_VECS1_INTR_MASK | bits 31:16 VECS0, bits 15:0 VECS1 |
| 0x1900E8 | GUC_SG_INTR_MASK | bits 31:16 GuC |
| 0x1900EC | GPM_WGBOXPERF_INTR_MASK | bits 31:16 GT PM |
| 0x1900F0, 0x1900F4 | CRYPTO_RSVD, GUNIT_CSME masks | |
| 0x444F0/F4/F8/FC | GU_MISC ISR / IMR / IIR / IER | bit 27 GSE (ACPI OpRegion event) |
| 0x444E0/E4/E8/EC | PCU ISR / IMR / IIR / IER | power controller events |
| 0x44200 | DISPLAY_INT_CTL | bit 31 display interrupt enable, bit 24 audio codec, bit 23 PCH, bit 22 DE misc, bit 21 DE hotplug, bit 20 DE port, bits 18:16 pipes C, B, A |

Engine interrupt bits (the 16-bit value in the enable, mask and identity registers): bit 0 user interrupt (MI_USER_INTERRUPT),
bit 3 command streamer master error, bit 8 context switch (a new context status buffer entry), bit 11 wait on semaphore. Engine
classes in the identity register: 0 render, 1 video decode, 2 video enhancement, 3 copy (blitter), 4 "other". Instances of class
"other": 0 GuC, 1 GT PM, 4 KCR. GuC-to-host interrupt is bit 15 of the GuC value.

### 5.4 Forcewake, steering, fuses

| Offset | Name | Fields |
|---|---|---|
| 0xA188 / 0x130044 | Forcewake GT request / acknowledge | masked request register; kernel uses bit 0, fallback bit 15 |
| 0xA278 / 0x0D84 | Forcewake render request / acknowledge | same layout |
| 0xA540 + 4n / 0x0D50 + 4n | Forcewake VDBOX n request / acknowledge (n = 0..3) | same layout |
| 0xA560 + 4n / 0x0D70 + 4n | Forcewake VEBOX n request / acknowledge | same layout |
| 0x0FDC | MCR_SELECTOR | bit 31 multicast, bits 30:27 slice, bits 26:24 subslice (the L3 bank number for L3 registers) |
| 0x9118 | MIRROR_FUSE3 | bits 3:0: L3 bank pair disable (1 = disabled) |
| 0x9134 | EU_DISABLE | bits 7:0: EU disable per EU of a subslice (1 = disabled), same for all subslices |
| 0x9138 | GT_SLICE_ENABLE | bits 7:0 slice enable (reads 1 on all Gen11) |
| 0x913C | GT_SUBSLICE_DISABLE | one bit per subslice, 1 = disabled |
| 0x9140 | GT_VEBOX_VDBOX_DISABLE | bits 7:0 VDBOX disable, bits 19:16 VEBOX disable (1 = fused off) |

### 5.5 Power management registers

| Offset | Name | Fields |
|---|---|---|
| 0xA008 | RPNSWREQ | bits 31:23: requested frequency in units of 16.67 MHz (50/3 MHz). Shadowed |
| 0xA00C | RC_VIDEO_FREQ | shadowed |
| 0xA010 | RP_DOWN_TIMEOUT | |
| 0xA014 | RP_INTERRUPT_LIMITS | bits 31:23 upper limit, bits 22:14 lower limit |
| 0xA01C | RPSTAT1 | bits 31:23 current actual frequency (CAGF) |
| 0xA024 | RP_CONTROL | bits 10:9 mode (2 = hardware normal), bit 8 graphics, bit 7 enable, bits 5:3 up mode (2 = busy average), bits 2:0 down mode (2 = idle average) |
| 0xA02C / 0xA030 | RP_UP_THRESHOLD / RP_DOWN_THRESHOLD | busy time thresholds in timestamp-clock units |
| 0xA068 / 0xA06C | RP_UP_EI / RP_DOWN_EI | evaluation intervals |
| 0xA070 | RP_IDLE_HYSTERSIS | |
| 0xA090 | RC_CONTROL | bit 31 hardware RC enable, bit 27 evaluation-interval mode, bit 18 RC6 enable |
| 0xA094 | RC_STATE | bits 18:16 requested state when software controlled (4 = RC6) |
| 0xA09C | RC6_WAKE_RATE_LIMIT | |
| 0xA0A0 | MEDIA_WAKE_RATE_LIMIT | |
| 0xA0A8 / 0xA0AC / 0xA0B0 / 0xA0B8 | RC_EVALUATION_INTERVAL / RC_IDLE_HYSTERSIS / RC_SLEEP / RC6_THRESHOLD | |
| 0xA0C4 / 0xA0C8 | MEDIA_PG_IDLE_HYSTERESIS / RENDER_PG_IDLE_HYSTERESIS | |
| 0xA168 | PMINTRMSK | mask of PM events that reach the interrupt logic: bit 1 down EI expired, bit 2 up EI expired, bit 4 down threshold, bit 5 up threshold, bit 6 down timeout, bit 9 ARAT expired (must stay unmasked when the GuC does submission), bit 31 disable redirect to the GuC (must be 0 on Gen8-10 only; free on Gen11). A bit set = event masked |
| 0xA210 | PG_ENABLE | bit 0 render power gating, bit 1 media power gating, bit 2 media sampler power gating |
| 0xA26C | CTC_MODE | bit 0 timestamp source (0 = crystal, 1 = divide logic), bits 2:1 shift |
| 0x0D00 | RPM_CONFIG0 | bits 5:3 crystal frequency (0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz), bits 2:1 timestamp shift |
| 0x0D04 | RPM_CONFIG1 | bit 9 NOA (OA signal network) enable |
| 0x941C | GDRST | reset domains, section 15.5 |
| 0x138108 | GT_GFX_RC6 | RC6 residency counter |
| 0x138124 / 0x138128 / 0x13812C | PCODE mailbox / DATA0 / DATA1 | section 6.4 |
| 0x145998 | RP_STATE_CAP | bits 7:0 RP0 (maximum), bits 15:8 RP1, bits 23:16 RPn (minimum), in 50 MHz units |
| 0x145EF0 | FREQ_INFO_REC | bits 15:8 RPe/RP1 efficient frequency in 50 MHz units |

### 5.6 Memory and cache control registers

| Offset | Name | Fields |
|---|---|---|
| 0x40E0 + 4i (i = 0..7) | PAT_INDEX i | private PAT entry: bits 1:0 cache type (0 UC, 1 WC, 2 WT, 3 WB), bits 3:2 target cache (0 = eLLC only override, 1 = LLC, 2 = LLC+eLLC), bits 5:4 age |
| 0x4024 | GTT_CACHE_EN | write 0 on Gen11 |
| 0x4094 | RING_FAULT_REG | last GPU page fault (one register for all engines on Gen8+): bit 0 valid, bits 2:1 fault type, bits 10:3 source ID, bits 16:12 engine ID. Write 0 to bit 0 to re-arm |
| 0x4B10 / 0x4B14 | FAULT_TLB_DATA0 / DATA1 | faulting address: DATA0 = bits 43:12, DATA1 bits 3:0 = bits 47:44, DATA1 bit 4 = GGTT cycle |
| 0x4260 / 0x4264 / 0x4268 / 0x426C / 0x4270 | TLB invalidation: render / media 1 / media 2 / blitter / VEBOX | write 1 to bit 0 and wait for it to clear |
| 0x4274 | GTCR | bit 0: invalidate the GuC's TLB after GGTT changes |
| 0x4DD4 | L3_LRA_1_GPGPU | write 0x67F1427F |
| 0x7034 | L3CNTLREG | L3 partitioning (saved per context), section 11.2 |
| 0xB020 + 4i (i = 0..31) | LNCFCMOCS i | L3 MOCS table, two 16-bit entries per register |
| 0xB0A4 | TCCNTLREG | bit 0 URB partial write merging, bit 1 colour/Z partial write merging, bit 2 L3 data partial write merging, bit 3 TC disable |
| 0xC800 / 0xC900 / 0xCA00 / 0xCB00 / 0xCC00 / 0x10000, + 4i (i = 0..63) | MOCS tables: render / VCS0 / VCS1 / VECS0 / blitter / VCS2 | section 9.4 |
| 0x1080C0 / 0x108100 | DSMBASE / GSMBASE | stolen data base / GTT stolen base (64-bit) |
| 0x1082C0 | STOLEN_RESERVED | section 4 |
| 0x100000 + 8i | FENCE i (low, high) | legacy tiling fences for aperture access |

## 6. Access patterns

### 6.1 Forcewake

Most GT registers are only powered while their power well is awake. Before touching a register look up its offset in the range
table and hold the listed domain awake. Requests are reference counted by the driver; the hardware sequence for one domain is:

1. Wait until the acknowledge register's bit 0 reads 0 (timeout 50 ms; a stale acknowledge from a previous owner).
2. Write the request register with `0x00010001` (masked set of bit 0).
3. Wait until the acknowledge register's bit 0 reads 1 (timeout 50 ms).
4. If step 1 or 3 timed out, use the fallback (Ice Lake needs this, the acknowledge can be lost): for pass = 1 to 10: wait for
   acknowledge bit 15 to clear, write `0x80008000`, wait `10 x pass` microseconds, wait for acknowledge bit 15 to be set, check
   whether acknowledge bit 0 has now reached the wanted state, write `0x80000000` to drop the fallback request; stop when bit 0 is right.
5. To release: write `0x00010000` (masked clear). No wait is needed.

At driver load and after resume write `0xFFFF0000` to every request register to drop requests left by firmware. Domains of engines
that are fused off must not be touched.

Forcewake domain by MMIO range on Gen11 (R = render, GT = GT, VD0/VD2 = VDBOX 0/2, VE0 = VEBOX 0, - = always accessible):

| Range | Domain | Range | Domain | Range | Domain |
|---|---|---|---|---|---|
| 0x0000-0x1FFF | - | 0x8D00-0x94CF | GT | 0x24000-0x2407F | - |
| 0x2000-0x26FF | R | 0x94D0-0x955F | R | 0x24080-0x2417F | GT |
| 0x2700-0x2FFF | GT | 0x9560-0x95FF | - | 0x24180-0x242FF | R |
| 0x3000-0x3FFF | R | 0x9600-0xAFFF | GT | 0x24300-0x243FF | GT |
| 0x4000-0x51FF | GT | 0xB000-0xB47F | R | 0x24400-0x24FFF | R |
| 0x5200-0x7FFF | R | 0xB480-0xDEFF | GT | 0x25000-0x3FFFF | GT |
| 0x8000-0x813F | GT | 0xDF00-0xE8FF | R | 0x40000-0x1BFFFF | - |
| 0x8140-0x815F | R | 0xE900-0x16DFF | GT | 0x1C0000-0x1C3FFF | VD0 |
| 0x8160-0x82FF | GT | 0x16E00-0x19FFF | R | 0x1C4000-0x1C7FFF | - |
| 0x8300-0x84FF | R | 0x1A000-0x23FFF | GT | 0x1C8000-0x1CFFFF | VE0 |
| 0x8500-0x87FF | GT | | | 0x1D0000-0x1D3FFF | VD2 |
| 0x8800-0x8BFF | - | | | 0x1D4000-0x1DBFFF | - |
| 0x8C00-0x8CFF | R | | | | |

Shadowed registers: writes to these are latched while the well is asleep and applied when it wakes, so they need no forcewake for
writing (reads still do): 0x2030, 0x2550, 0xA008, 0xA00C, 0x22030, 0x22230, 0x22510-0x22550, and for each of the bases 0x1C0000,
0x1C4000, 0x1C8000, 0x1D0000, 0x1D4000, 0x1D8000: base + 0x30, base + 0x230, base + 0x510 to base + 0x550 (`intel_uncore.c`,
Gen11 shadow table). In other words RING_TAIL of every engine, ELSP (0x230) of the non-render engines, the submit queue and
execlist control (0x510-0x550) of the blitter and media engines, the render engine's execlist control 0x2550 only (its submit
queue 0x2510-0x254F is not shadowed on Gen11, unlike Gen12), and the frequency request (0xA008, 0xA00C).

### 6.2 Multicast and steered registers (MCR)

Some registers exist once per slice/subslice or once per L3 bank. A write goes to every instance (multicast); a read returns the
instance selected by MCR_SELECTOR (0xFDC), and reading an instance that is fused off returns 0. Ranges:

| Range | Instances |
|---|---|
| 0x5500-0x55FF, 0x7000-0x7FFF, 0x9400-0x97FF, 0xE000-0xE7FF | per slice/subslice |
| 0xB000-0xB3FF | per slice/subslice, and for 0xB100-0xB3FF per L3 bank |

Rules:

1. At initialisation program the default steering once: slice 0 and the lowest enabled subslice, i.e. clear bits 30:24 of 0xFDC and set
   `subslice << 24` (this is part of the GT workaround list so that it is restored after reset).
2. With the default in place plain reads of the slice/subslice ranges return a live instance.
3. For the L3 bank range the bank selector uses the same subslice field. If the default subslice number is not also an enabled L3
   bank (bit clear in `~MIRROR_FUSE3 & 0xF`), reads of 0xB100-0xB3FF need explicit steering: take a lock, hold forcewake, read 0xFDC,
   replace slice/subslice with the wanted instance, access the register, write the old selector back.
4. To write one instance only, also clear bit 31 (multicast) in the selector for the duration of the write.

### 6.3 Masked registers and context-saved registers

Registers marked "masked" use the write-enable scheme of section 5. Many render registers (0x2000-0x2FFF command streamer state,
0x7000-0x7FFF, 0xE000-0xE7FF chicken bits, L3CNTLREG) are saved and restored with the logical context: a value written by MMIO only
affects the context that is current. Such registers must be programmed inside each context with MI_LOAD_REGISTER_IMM (the context
workaround list of section 16.3), and user space may only write those on the whitelist.

### 6.4 PCODE mailbox

Register 0x138124: bit 31 run/busy, bits 7:0 command (write) or error code (read after completion), bits 15:8 and 23:16 command
parameters. Sequence (one request at a time, under a lock):

1. If bit 31 is set the mailbox is busy: fail with "try again".
2. Write DATA0 (0x138128) with the argument, DATA1 (0x13812C) with the second argument or 0.
3. Write the mailbox with `command | (1 << 31)`.
4. Poll until bit 31 clears: first busy-waiting (500 microseconds for a read, 250 microseconds for a write), then up to the slow
   timeout sleeping (20 ms for a read; 1 ms for a write unless the caller gives a longer timeout). A timeout here is reported as
   "timed out" without reading the status.
5. For a read, fetch the reply from DATA0 (and DATA1).
6. The low 8 bits of the mailbox now hold the result (Gen7 and later encoding): 0 success, 1 illegal command, 2 timed out,
   3 illegal data, 4 illegal subcommand, 6 locked, 0x10 GT ratio out of range for the minimum-frequency table, 0x11 rejected.

"Request until acknowledged" (used by the CD clock change, command 0x07): send the command with a 500-microsecond fast poll and no
slow phase, and treat it as done when the status is 0 and `DATA0 & reply_mask == reply`. Send once; if not done, repeat every
10 microseconds for up to `timeout_base` (3 ms); if still not done, repeat with preemption disabled for up to 50 ms; then fail with
"timed out" (or the last mailbox error).

Commands used on Gen11:

| Command | Meaning |
|---|---|
| 0x05 | Read RC6 voltage IDs |
| 0x07 | CD clock change control (section 12.4) |
| 0x08 / 0x09 | Write / read the minimum-frequency table (ring frequency versus GPU frequency, for LLC platforms) |
| 0x0D | Read memory subsystem information (QGV points for SAGV), subcommands in bits 15:8 |
| 0x0E | SAGV (system agent voltage/frequency) configuration |
| 0x12 | Leave Type-C cold state (data 0); retry up to 3 times with 1 ms pauses, then wait 1 ms |
| 0x1A | Read dynamic duty-cycle / efficient frequency information |

### 6.5 Ordering and timing rules collected

- Hold forcewake for all GT domains across engine initialisation, RC6 setup and reset.
- GGTT entries: plain 64-bit writes, no write combining, read back the last entry (posting read) before using the mapping.
- Combo PHY "GRP" registers are write-only aliases of the four lane registers: read lane 0, modify, write the group register.
- Interrupt identity: after writing the selector the identity register's valid bit may take up to about 100 microseconds to appear.
- All polling timeouts quoted in this document are the reference driver's upper bounds, not typical times.

## 7. Initialization

### 7.1 Order of bring-up

1. Enable PCI memory decoding and bus mastering; map BAR 0. Set the DMA mask to 39 bits.
2. Read the device ID and revision; reject pre-production Ice Lake (revision below 7) if desired.
3. Reset forcewake (write `0xFFFF0000` to all request registers that exist), then take all domains.
4. Read fuses and build the engine list and EU topology (section 7.3).
5. Sanitise: if the firmware left engines running, perform a full GT reset (section 15.5).
6. Mask and clear all interrupts (section 14.2), install the handler, enable MSI.
7. Probe memory: GGTT size from GMCH control, stolen memory, PAT (section 9.1). Clear the GGTT to scratch-page entries except
   ranges the firmware framebuffer uses.
8. Apply GT workarounds (section 16.1), program the GTT workarounds (0x4DD4, 0x4024).
9. Optionally load GuC/HuC (section 8).
10. For every engine: apply engine workarounds and the whitelist, program MOCS, then enable execlists (section 7.4).
11. Program the L3 MOCS table (0xB020...).
12. Create the kernel context and a default context image for every engine (section 10.2); submit a first request that loads the
    context workarounds.
13. Enable RC6 and RPS (sections 15.1, 15.2), unmask the interrupts.
14. Bring up the display engine (section 12).

### 7.2 Clock discovery

The command streamer timestamps and the RPS interval registers count a clock derived from the crystal:

1. Read CTC_MODE (0xA26C). If bit 0 is 0 the source is the crystal: read RPM_CONFIG0 (0xD00), take the crystal frequency from bits
   5:3 (0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz) and the shift from bits 2:1; timestamp frequency = crystal >> (3 - shift).
2. If bit 0 is 1 the source is the display's divide logic: read TIMESTAMP_OVERRIDE (0x44074); base = (bits 9:0 + 1) MHz, plus
   1 MHz / (bits 15:12 + 1) as the fractional part; the timestamp frequency is that value, with no shift applied.
3. The frequency from steps 1-2 is the one the reference driver uses for the RPS evaluation intervals and thresholds (section 15.2)
   and for converting command streamer timestamps. Only the per-context run time counter (CTX_TIMESTAMP, context image) is
   converted with a fixed period of 1 s / 13 750 000 (72 ns after integer division) on Gen11, because that counter appears to run
   from a different fixed clock. Mesa does not compute the frequency itself: it asks the kernel (`I915_PARAM_CS_TIMESTAMP_FREQUENCY`,
   Mesa `intel/dev/i915/intel_device_info.c`), which returns the value from steps 1-2. On Gen10 and later Mesa refuses to open the
   device when the kernel lacks that query; the 12 500 000 Hz in its static device table (`intel/dev/intel_device_info.c`) is used
   only where no kernel is asked (older generations, offline tools).

What the published register reference says (ICL PRM Vol 2c):

- TIMESTAMP ("Reported Timestamp Count", engine + 0x358, 0x2358 for the render engine) is 36 bits (the upper dword holds bits
  35:32) and is not reset by a graphics reset.
- RPM_CONFIG0 (0xD00, the PRM's CONFIG0): bit 31 lock (once set, the register cannot be written until reset); bit 30 engineering
  sample indicator; bits 5:3 crystal frequency (read-only); bits 2:1 crystal clock shift, reset value 10b, programmed by firmware:
  00 means bit 7 of the crystal counter is the microsecond bit and bit 3 the lowest bit the CS timestamp reports, 01 bits 6 and 2,
  10 bits 5 and 1, 11 bits 4 and 0 (the `>> (3 - shift)` of step 1); bit 0 disables synchronisation with the CPU TSC.
- DSSM (0x51004) bits 31:29 give the display's reference clock: 000 24 MHz, 001 19.2 MHz, 010 38.4 MHz.
- CTX_TIMESTAMP (engine + 0x3A8, read/write, saved and restored with the context, cleared by an engine reset, software must zero it
  in a new context) counts at the rate of bit 3 of TIMESTAMP, that is 8 times slower than TIMESTAMP, and the hardware adjusts the
  increment to the reference clock so that it runs at a constant rate. The worked examples elsewhere in the PRM use an 80 ns
  timestamp unit.

The three sources disagree about CTX_TIMESTAMP: Linux uses 13.75 MHz; igt-gpu-tools uses 12.5 MHz for it on Gen11
(`tests/intel/gem_exec_fair.c`, `tests/intel/gem_exec_balancer.c`, with a comment that the context and CS clocks differ); the PRM
gives one eighth of the TIMESTAMP rate. Mainline follows 13.75 MHz. A driver should measure it (Open gaps, hardware tests).

### 7.3 Fuses, engines and topology

1. Read GT_VEBOX_VDBOX_DISABLE (0x9140). VDBOX n exists if bit n is 0; VEBOX n exists if bit 16 + n is 0. Remove engines that are
   fused off from the list (Ice Lake: VCS0, VCS2, VECS0 are the candidates; Elkhart/Jasper Lake: VCS0, VECS0).
2. SFC: only VDBOXes whose logical index (position among the enabled ones) is even can use the scaler/format converter.
3. Read GT_SLICE_ENABLE (0x9138) bits 7:0: expect 1.
4. Read GT_SUBSLICE_DISABLE (0x913C): subslice mask = ~value, limited to 8 bits (Ice Lake) or 4 bits (Elkhart/Jasper Lake).
5. Read EU_DISABLE (0x9134): EU mask per subslice = ~value & 0xFF; EU count per subslice = population count.
6. Read MIRROR_FUSE3 (0x9118): L3 bank mask = ~value & 0xF.
7. Pixel pipes: subslices 0-3 feed pixel pipe 0 and subslices 4-7 pixel pipe 1. Count the enabled subslices in each group; user
   space needs both counts (section 11.3).
8. The hardware supports slice, subslice and EU power gating; the render context's R_PWR_CLK_STATE requests the configuration.

Context image sizes: render 14 pages, every other engine 2 pages; in both cases the first page is the per-process hardware status
page and the register state starts at page 1.

### 7.4 Engine enable (execlists), per engine

1. Program the engine's MOCS table (section 9.4).
2. HWSTAM (base + 0x98) = 0xFFFFFFFF.
3. MODE (base + 0x29C) = `0x00080008` (masked set of "disable legacy mode").
4. MI_MODE (base + 0x9C) = `0x01000000` (masked clear of "stop ring").
5. HWS_PGA (base + 0x80) = GGTT address of the engine's status page (one zeroed page).
6. Clear errors: EMR (base + 0xB4) = 0xFFFFFFFF, EIR (base + 0xB0) = 0xFFFFFFFF; read ESR (base + 0xB8), it should be 0;
   then EMR = 0xFFFFFFFE (only the instruction error unmasked).
7. Reset the context status buffer pointers (section 10.5).
8. Apply the engine workaround list and write the whitelist slots (sections 16.2, 10.7).
9. Set MAX_IDLE as part of RC6 setup.

## 8. Firmware

| Firmware | File | Platforms | Notes |
|---|---|---|---|
| GuC | `i915/icl_guc_70.1.1.bin` | Ice Lake | version 70.1.1 |
| GuC | `i915/ehl_guc_70.1.1.bin` | Elkhart Lake, Jasper Lake | |
| HuC | `i915/icl_huc_9.0.0.bin` | Ice Lake | version 9.0.0 |
| HuC | `i915/ehl_huc_9.0.0.bin` | Elkhart Lake, Jasper Lake | |
| DMC | `i915/icl_dmc_ver1_09.bin` | all (display version 11) | at most 0x6000 bytes of payload |

GuC and HuC are optional on Gen11: the reference driver's default is not to load them and to schedule with execlists. Without HuC the
hardware-accelerated low-power HEVC/VP9 encode paths that depend on HuC bitrate control are unavailable; decode and the rest of
encode work. The container format, the load through the DMA registers at 0xC300 and the authentication are in
[GuCHuC.md](GuCHuC.md). Gen11 specifics:

- Host-to-GuC messages use 4 scratch registers at 0x190240 + 4n (not the 16 at 0xC180 of Gen9), and the host notifies the GuC by
  writing 1 to 0x1901F0.
- GuC-to-host interrupts arrive through the Gen11 interrupt tree (GT DW0 bit 25, class "other" instance 0, bit 15); enable with
  `0x8000 << 16` in 0x190038 and unmask in 0x1900E8.
- HuC authentication status is bit 0 of 0xC1DC (not 0xD3B0 bit 7 as on Gen9).
- The GuC must be told to poll the command streamers for context switches (workaround Wa_22012773006, GuC control flag POLLCS).
- With the GuC loaded, the first 2 MiB of the GGTT (WOPCM) and the last page range above 0xFEE00000 must not hold objects the GuC accesses.
- GuC submission: Linux accepts it from Gen11 on (`gt/uc/intel_guc_submission.c`, `__guc_submission_supported`, which also asserts
  that its interrupt assumptions hold only from Gen11), but enables it by default only from Gen12 and even there not on Tiger Lake
  or Rocket Lake (`gt/uc/intel_uc.c`); it must be asked for with `enable_guc`. The protocol (ADS, CT buffers, context registration,
  scheduling policies) is the generation-independent one of [GuCHuC.md](GuCHuC.md), sections 7, 8 and 10; the only Gen11
  differences are the registers above and that the Gen12 semaphore-interrupt routing step (`guc_route_semaphores`) is skipped.

DMC (display microcontroller firmware for DC5/DC6) is described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md); without it
the display works but the deeper display power states must stay disabled.

## 9. Memory management

The general mechanism is in [MemoryAndSubmission.md](MemoryAndSubmission.md). Gen11 facts:

### 9.1 Address spaces and page tables

- GGTT: one global table (section 4). Entry format: bit 0 present, bits 38:12 page address (39-bit DMA); no cache bits in GGTT
  entries on Gen11 beyond present. Used for ring buffers, context images, status pages, display framebuffers, GuC objects.
- PPGTT: per-context, 4-level (PML4, PDP, PD, PT), 512 entries of 8 bytes per level, 48-bit addresses on Ice Lake; Elkhart/Jasper
  Lake implement 36 bits, so a driver must keep addresses below 64 GiB there. The PML4 address goes into PDP0 of the context image.
- Entry format at every level: bit 0 present, bit 1 writable, bits 38:12 address. Leaf cache selection uses the x86-style bits:
  bit 3 (PWT), bit 4 (PCD), bit 7 (PAT) forming an index into the private PAT: cached objects use PAT index 4 (bit 7), uncached
  index 3 (bits 3 and 4), write-through/display index 2 (bit 4). A PD entry with bit 7 set maps a 2 MiB page. 64 KiB pages are
  16 consecutive PT entries with the PD entry's bit 11 set to mark the page table as 64 KiB granular.
- Read-only PPGTT mappings do not work on Gen11 (clearing bit 1 faults incorrectly), so do not rely on them.
- Unused entries point at a scratch page (or scratch table at upper levels) so that stray accesses do not fault.

### 9.2 Private PAT

Write at initialisation (0x40E0 + 4i):

| Index | Value | Meaning |
|---|---|---|
| 0 | 0x07 | write-back, LLC |
| 1 | 0x09 | write-combining, LLC+eLLC |
| 2 | 0x03 | write-back, eLLC only (display/write-through use) |
| 3 | 0x00 | uncached |
| 4 | 0x0B | write-back, LLC+eLLC, age 0 |
| 5 | 0x1B | write-back, LLC+eLLC, age 1 |
| 6 | 0x2B | write-back, LLC+eLLC, age 2 |
| 7 | 0x3B | write-back, LLC+eLLC, age 3 |

### 9.3 TLB and cache maintenance

- After removing PPGTT mappings of a context that may still be cached, invalidate the engine TLBs: write 1 to bit 0 of the registers
  0x4260 (render), 0x4264 and 0x4268 (video), 0x426C (blitter), 0x4270 (VEBOX) and wait for the bit to clear, or have the next
  request start with a PIPE_CONTROL carrying TLB invalidate (render) or MI_FLUSH_DW with TLB invalidate (other engines).
- Buffers the CPU has written must be flushed from the CPU cache (clflush) before the GPU reads them only if they are mapped
  uncached/write-combined on the GPU side; with LLC sharing, write-back mapped buffers are coherent.
- Set GTT_CACHE_EN (0x4024) to 0 and L3_LRA_1_GPGPU (0x4DD4) to 0x67F1427F once.

### 9.4 MOCS (memory object control state)

Every surface, buffer and state base address a command names carries a 6-bit MOCS index (the 7-bit field in commands is
`index << 1`, bit 0 is the "protected content" flag) that selects an entry from two tables the kernel programs:

- A per-engine control table of 64 dwords (render 0xC800, VCS0 0xC900, VCS1 0xCA00, VECS0 0xCB00, blitter 0xCC00, VCS2 0x10000).
  Fields: bits 1:0 LLC/eLLC cacheability (0 from page table, 1 uncached, 2 write-through, 3 write-back), bits 3:2 target cache
  (0 from page table, 1 LLC, 2 LLC+eLLC), bits 5:4 LRU age (LRUM), bit 6 age-on-miss only (AOM), bit 7 reduced-size cache (RSC),
  bits 10:8 skip caching control (SCC), bits 13:11 page faulting mode, bit 14 snoop control (SCF), bits 16:15 class of service,
  bits 18:17 self-snoop enable (SSE; Linux names the field only by its abbreviation, ICL PRM Vol 2c `GFX_MOCS_*`/`BLT_MOCS_*`
  spells it out: 00 leave the decision to the unit, 01 never send self snoops, 11 always send them).
- The L3 control table: 64 entries of 16 bits packed two per register at 0xB020 + 4i (entry 2i in bits 15:0, entry 2i + 1 in bits
  31:16). Fields: bit 0 enable skip caching, bits 3:1 skip caching control, bits 5:4 L3 cacheability (1 uncached, 3 write-back),
  bit 6 global GO, bit 7 lookup.

The table for all Gen11 platforms (every index not listed is programmed with the values of index 1):

| Index | Control value | L3CC value | Fields |
|---|---|---|---|
| 0 | 0x00000005 | 0x0010 | LE_1_UC \| LE_TC_1_LLC; L3_1_UC |
| 1 | 0x00000000 | 0x0030 | LE_0_PAGETABLE \| LE_TC_0_PAGETABLE; L3_3_WB |
| 2 | 0x00000037 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3); L3_3_WB |
| 3 | 0x00000005 | 0x0010 | LE_1_UC \| LE_TC_1_LLC; L3_1_UC |
| 4 | 0x00000005 | 0x0030 | LE_1_UC \| LE_TC_1_LLC; L3_3_WB |
| 5 | 0x00000037 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3); L3_1_UC |
| 6 | 0x00000017 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(1); L3_1_UC |
| 7 | 0x00000017 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(1); L3_3_WB |
| 8 | 0x00000027 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(2); L3_1_UC |
| 9 | 0x00000027 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(2); L3_3_WB |
| 10 | 0x00000077 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_AOM(1); L3_1_UC |
| 11 | 0x00000077 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_AOM(1); L3_3_WB |
| 12 | 0x00000057 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(1) \| LE_AOM(1); L3_1_UC |
| 13 | 0x00000057 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(1) \| LE_AOM(1); L3_3_WB |
| 14 | 0x00000067 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(2) \| LE_AOM(1); L3_1_UC |
| 15 | 0x00000067 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(2) \| LE_AOM(1); L3_3_WB |
| 16 | 0x00004005 | 0x0010 | LE_1_UC \| LE_TC_1_LLC \| LE_SCF(1); L3_1_UC |
| 17 | 0x00004005 | 0x0030 | LE_1_UC \| LE_TC_1_LLC \| LE_SCF(1); L3_3_WB |
| 18 | 0x00060037 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_SSE(3); L3_3_WB |
| 19 | 0x00000737 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_SCC(7); L3_3_WB |
| 20 | 0x00000337 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_SCC(3); L3_3_WB |
| 21 | 0x00000137 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_SCC(1); L3_3_WB |
| 22 | 0x000003b7 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_RSC(1) \| LE_SCC(3); L3_3_WB |
| 23 | 0x000007b7 | 0x0030 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3) \| LE_RSC(1) \| LE_SCC(7); L3_3_WB |
| 62 | 0x00000037 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3); L3_1_UC |
| 63 | 0x00000037 | 0x0010 | LE_3_WB \| LE_TC_1_LLC \| LE_LRUM(3); L3_1_UC |

Indices 62 and 63 are reserved for hardware use: program them but never select them. User space uses: index 1 for buffers shared
with other devices or scanned out ("external": follow the page table), index 2 for everything it owns ("internal": fully cached),
index 3 for uncached access (`isl.c`). Mesa sets no blitter MOCS for Gen11 (that value is used only by the Gen12+ block-copy
command; the Gen11 XY_* blitter commands have no MOCS field). The render engine's table is also restored as part of
the context, and the L3 table is written by MMIO and, for the render context, re-emitted in the context image setup when needed.

### 9.5 Stolen memory and reserved ranges

Stolen memory (section 4) is the usual home of the firmware framebuffer and of FBC's compressed buffer. It is addressed by physical
address and mapped into the GGTT like any other page. Nothing else on Gen11 requires stolen memory.

## 10. Command submission

### 10.1 Rings and commands

Each context has one ring buffer per engine (a power-of-two size from 4 KiB to 2 MiB, mapped in the GGTT). Commands are sequences of
32-bit words; the first word carries the opcode and, for most commands, the length. The MI commands common to all engines and the
header formats are tabulated in [Gen11IceLake.Commands.md](Gen11IceLake.Commands.md). Batches run from the context's PPGTT via
MI_BATCH_BUFFER_START and end with MI_BATCH_BUFFER_END. Rings must be padded to qword alignment with MI_NOOP.

Gen11 details of MI commands:

- MI_LOAD_REGISTER_IMM, MI_LOAD_REGISTER_MEM, MI_STORE_REGISTER_MEM and MI_LOAD_REGISTER_REG have an "add CS MMIO start offset" bit
  (bit 19 for LRI/LRM/SRM; bits 19 and 18 for the two operands of LRR). When set, the register offset is relative to the executing
  engine's MMIO base, so one context image layout works for every instance of an engine class.
- MI_LOAD_REGISTER_IMM bit 12 is "force posted".
- MI_BATCH_BUFFER_START: bit 8 selects the PPGTT (1) or GGTT (0), bit 22 second-level batch, bit 15 predication.
- MI_SEMAPHORE_WAIT polls a memory location and is used for the preemption busy-wait (section 10.6).
- MI_ARB_ON_OFF enables or disables preemption points; MI_ARB_CHECK is an explicit preemption point.

### 10.2 Logical ring context image

Page 0 of the context object is the per-process hardware status page (PPHWSP); dword 0x34 of it (byte offset 0xD0) is scratch space
used as the target of dummy post-sync writes. The register state starts at page 1 and is a sequence of MI_LOAD_REGISTER_IMM
commands that the hardware executes on restore and rewrites on save. The driver must create the image with exactly the layout the
hardware expects. All register offsets below are relative to the engine base and the LRI headers have the relative-offset bit set.

Render engine (RCS), dword offsets within the register-state page:

| Dword | Content | Value |
|---|---|---|
| 0x00 | MI_NOOP |  |
| 0x01 | MI_LOAD_REGISTER_IMM header | 0x1108101d |
| 0x02-0x03 | offset 0x244, value: CONTEXT_CONTROL |  |
| 0x04-0x05 | offset 0x034, value: RING_HEAD |  |
| 0x06-0x07 | offset 0x030, value: RING_TAIL |  |
| 0x08-0x09 | offset 0x038, value: RING_START |  |
| 0x0a-0x0b | offset 0x03c, value: RING_CTL |  |
| 0x0c-0x0d | offset 0x168, value: BBADDR_UDW |  |
| 0x0e-0x0f | offset 0x140, value: BBADDR |  |
| 0x10-0x11 | offset 0x110, value: BBSTATE |  |
| 0x12-0x13 | offset 0x11c, value: SBBADDR_UDW |  |
| 0x14-0x15 | offset 0x114, value: SBBADDR |  |
| 0x16-0x17 | offset 0x118, value: SBBSTATE |  |
| 0x18-0x19 | offset 0x1c0, value: BB_PER_CTX_PTR |  |
| 0x1a-0x1b | offset 0x1c4, value: INDIRECT_CTX |  |
| 0x1c-0x1d | offset 0x1c8, value: INDIRECT_CTX_OFFSET |  |
| 0x1e-0x1f | offset 0x180, value: CCID |  |
| 0x20 | MI_NOOP |  |
| 0x21 | MI_LOAD_REGISTER_IMM header | 0x11081011 |
| 0x22-0x23 | offset 0x3a8, value: CTX_TIMESTAMP |  |
| 0x24-0x25 | offset 0x28c, value: PDP3_UDW |  |
| 0x26-0x27 | offset 0x288, value: PDP3_LDW |  |
| 0x28-0x29 | offset 0x284, value: PDP2_UDW |  |
| 0x2a-0x2b | offset 0x280, value: PDP2_LDW |  |
| 0x2c-0x2d | offset 0x27c, value: PDP1_UDW |  |
| 0x2e-0x2f | offset 0x278, value: PDP1_LDW |  |
| 0x30-0x31 | offset 0x274, value: PDP0_UDW |  |
| 0x32-0x33 | offset 0x270, value: PDP0_LDW |  |
| 0x34 | MI_LOAD_REGISTER_IMM header | 0x11081001 |
| 0x35-0x36 | offset 0x1b0, value: (base+0x1b0, unnamed) |  |
| 0x37-0x40 | MI_NOOP x10 (skipped) |  |
| 0x41 | MI_LOAD_REGISTER_IMM header | 0x11080001 |
| 0x42-0x43 | offset 0x0c8, value: R_PWR_CLK_STATE |  |
| 0x44 | MI_BATCH_BUFFER_END | 0x05000001 |

Everything after that (the engine-specific register state, up to 13 more pages) is written by the hardware on the first save and
need not be initialised if the first restore is inhibited.

Other engines (BCS, VCS, VECS) on Gen11 use this layout:

| Dword | Content | Value |
|---|---|---|
| 0x00 | MI_NOOP |  |
| 0x01 | MI_LOAD_REGISTER_IMM header | 0x1108101b |
| 0x02-0x03 | offset 0x244, value: CONTEXT_CONTROL |  |
| 0x04-0x05 | offset 0x034, value: RING_HEAD |  |
| 0x06-0x07 | offset 0x030, value: RING_TAIL |  |
| 0x08-0x09 | offset 0x038, value: RING_START |  |
| 0x0a-0x0b | offset 0x03c, value: RING_CTL |  |
| 0x0c-0x0d | offset 0x168, value: BBADDR_UDW |  |
| 0x0e-0x0f | offset 0x140, value: BBADDR |  |
| 0x10-0x11 | offset 0x110, value: BBSTATE |  |
| 0x12-0x13 | offset 0x11c, value: SBBADDR_UDW |  |
| 0x14-0x15 | offset 0x114, value: SBBADDR |  |
| 0x16-0x17 | offset 0x118, value: SBBSTATE |  |
| 0x18-0x19 | offset 0x1c0, value: BB_PER_CTX_PTR |  |
| 0x1a-0x1b | offset 0x1c4, value: INDIRECT_CTX |  |
| 0x1c-0x1d | offset 0x1c8, value: INDIRECT_CTX_OFFSET |  |
| 0x1e-0x20 | MI_NOOP x3 (skipped) |  |
| 0x21 | MI_LOAD_REGISTER_IMM header | 0x11081011 |
| 0x22-0x23 | offset 0x3a8, value: CTX_TIMESTAMP |  |
| 0x24-0x25 | offset 0x28c, value: PDP3_UDW |  |
| 0x26-0x27 | offset 0x288, value: PDP3_LDW |  |
| 0x28-0x29 | offset 0x284, value: PDP2_UDW |  |
| 0x2a-0x2b | offset 0x280, value: PDP2_LDW |  |
| 0x2c-0x2d | offset 0x27c, value: PDP1_UDW |  |
| 0x2e-0x2f | offset 0x278, value: PDP1_LDW |  |
| 0x30-0x31 | offset 0x274, value: PDP0_UDW |  |
| 0x32-0x33 | offset 0x270, value: PDP0_LDW |  |
| 0x34-0x40 | MI_NOOP x13 (skipped) |  |
| 0x41 | MI_LOAD_REGISTER_IMM header | 0x11081001 |
| 0x42-0x43 | offset 0x200, value: (base+0x200, unnamed) |  |
| 0x44-0x50 | MI_NOOP x13 (skipped) |  |
| 0x51 | MI_LOAD_REGISTER_IMM header | 0x11081057 |
| 0x52-0x53 | offset 0x028, value: EXCC |  |
| 0x54-0x55 | offset 0x09c, value: MI_MODE |  |
| 0x56-0x57 | offset 0x0c0, value: INSTPM |  |
| 0x58-0x59 | offset 0x178, value: (base+0x178, unnamed) |  |
| 0x5a-0x5b | offset 0x17c, value: (base+0x17c, unnamed) |  |
| 0x5c-0x5d | offset 0x358, value: TIMESTAMP |  |
| 0x5e-0x5f | offset 0x170, value: (base+0x170, unnamed) |  |
| 0x60-0x61 | offset 0x150, value: (base+0x150, unnamed) |  |
| 0x62-0x63 | offset 0x154, value: (base+0x154, unnamed) |  |
| 0x64-0x65 | offset 0x158, value: BB_OFFSET |  |
| 0x66-0x67 | offset 0x41c, value: PREDICATE_RESULT_1 |  |
| 0x68-0xa7 | offsets 0x600, 0x604, ... 0x67c, values: CS_GPR0 low, CS_GPR0 high, ... CS_GPR15 high (32 pairs) |  |
| 0xa8-0xa9 | offset 0x068, value: IPEHR |  |
| 0xaa | MI_BATCH_BUFFER_END | 0x05000001 |

Initial values a driver writes into a new image:

| Field | Value |
|---|---|
| CONTEXT_CONTROL | masked: set "inhibit synchronous context switch" (bit 3), clear "restore inhibit" (bit 0): `0x00090008`. For the very first run of a context whose engine state has never been saved use `0x00090009` (restore inhibited) |
| RING_HEAD, RING_TAIL | 0 (then kept up to date by the driver before each submission) |
| RING_START | GGTT address of the ring |
| RING_CTL | `(ring_size - 4096) \| 1` |
| BBSTATE | 0 (the reference driver does not initialise it; bit 5 of this register is "batch in PPGTT" and is maintained by the hardware) |
| BB_PER_CTX_PTR, INDIRECT_CTX, INDIRECT_CTX_OFFSET | 0: Gen11 needs no workaround batches. (If one is used: INDIRECT_CTX = GGTT address \| size in 64-byte units, INDIRECT_CTX_OFFSET = `0x1A << 6`, BB_PER_CTX_PTR = address \| 1) |
| CTX_TIMESTAMP | 0 |
| PDP3..PDP1 | 0 |
| PDP0 | physical (DMA) address of the PML4 page, upper dword and lower dword |
| R_PWR_CLK_STATE (render) | section 15.4, or 0 for "all on" |
| MI_MODE (non-render image, dword 0x55) | masked clear of stop ring: `0x01000000` |
| BB_OFFSET | 0 |

A robust way to obtain default values for the engine-specific part of the render image is the reference driver's: run the first
context once with restore inhibited, emitting the context workarounds and an idle batch, let the hardware save it, and copy that saved
image as the template for all later contexts of that engine.

The published PRM takes the same approach. ICL PRM Vol 8 ("Logical Ring Context Format", "Context Descriptor Format") says the
render state need not be initialised: set the render context restore inhibit bit in the first image so that the hardware does not
restore garbage, and let the first save write the engine state. Only the ring context (the table above) and the page directory must
be valid. Beyond dword 0xAA the engine part of the image has no published per-dword layout: it is opaque hardware state, written and
read only by the hardware, and a driver needs only its size. The sizes the hardware reports (ICL PRM Vol 2c):

| Register | Field | Reset value | Meaning |
|---|---|---|---|
| CXT_SIZE (`0x21A8`, render, power-context saved, software need not write it) | bits 27:16 render engine context size | `0x15E` (350 cache lines, 22 400 bytes) | Render engine state saved and restored, excluding the ring context, the state the command-streamer front end saves, and the URB |
| CXT_SIZE | bits 15:8 SOL context offset | `0x66` cache lines | Offset of the stream-output state from the start of the ring context |
| BCS_CXT_SIZE (`0x221A8`) | bits 12:8 BCS context size, bits 4:0 execlist context size | not printed | Blitter sizes; the PRM gives no default |
| CXT_EL_OFFSET (engine + `0x1AC`, software must not write it) | bits 3:0 PPHWSP offset | 0 | In 4 KiB pages from the context address |
| CXT_EL_OFFSET | bits 19:16 ring context offset | 1 | In 4 KiB pages: the ring context starts on page 1 |
| CXT_EL_OFFSET | bits 15:13 ring context size | 5 | Unit not given in the register entry (which says only that its fields are 4 KiB offsets from the context address); ICL PRM Vol 8 "Logical Ring Context" says the ring context is five cache lines, which matches the value if the unit is 64-byte lines |
| CXT_EL_OFFSET | bits 23:20 CSFE engine context size | 6 | Unit not given; by the same reading, six cache lines |

The two PRM volumes do not agree with the layout a driver actually uses: the ring-context register list of 10.2 (from the Linux
driver) runs to dword 0xAA, about eleven cache lines, not five. The sizes in CXT_EL_OFFSET are hardware-internal (software must not
write the register) and a driver does not need them; it allocates the page counts below.

Allocate the image at the sizes of section 7.3 (render 14 pages, the other engines 2 pages; the reference driver's figures). The
PRM figures above fit within them.

ICL PRM Vol 8 describes the descriptor's upper dword as the software's to use: engine ID, a submission counter, one bit used by the
hardware, and the software context ID; bit 20 (bit 52 of the descriptor) marks a proxy submission, where the context ID's low 20 bits
equal bits 31:20 of the context address. The reference driver does not use proxy submission and uses the layout below.

### 10.3 Context descriptor

Submission names a context by a 64-bit descriptor:

| Bits | Field |
|---|---|
| 0 | valid |
| 1 | force page-directory restore |
| 2 | force restore |
| 4:3 | addressing mode: 3 = legacy 64-bit (4-level PPGTT), the only mode a new driver needs |
| 5 | L3LLC coherency |
| 8 | privilege (context may access the GGTT from batches) |
| 31:12 | logical ring context address: GGTT address of the context object (page 0, the PPHWSP) |
| 47:37 | software context ID, 11 bits, unique among the contexts submitted to an engine at one time; reported back in status events |
| 53:48 | engine instance |
| 63:61 | engine class (0 render, 1 video decode, 2 video enhancement, 3 copy) |

IDs must be non-zero for real contexts so that an idle element (descriptor 0) is distinguishable.

### 10.4 Submitting (ELSQ)

Gen11 replaces the Gen8/9 ELSP double-write with a submit queue:

1. Update the context image of every context to be submitted: write the new RING_TAIL (dword 0x07 of the register-state page), and
   RING_HEAD/RING_START/RING_CTL if the ring was changed or after a reset.
2. Make sure memory writes are visible (a store fence) before the MMIO write.
3. Write the descriptors of up to two contexts ("ports") to the submit queue: element n low dword to `base + 0x510 + 8n`, high dword
   to `base + 0x514 + 8n`. Always write both elements, an unused one as 0: the queue is not cleared by the hardware.
4. Write 1 to EXECLIST_CONTROL (`base + 0x550`): the hardware loads the queue and starts or preempts.

Rules:

- Element 0 runs first; when it completes the hardware switches to element 1 by itself and raises a context-switch event.
- Submitting while contexts are running preempts at the next arbitration point. If the same context (same descriptor) is resubmitted
  with a larger tail the hardware performs a "lite restore": it just samples the new tail.
- Never resubmit a context with the same RING_TAIL it already had, and never move the tail backwards without also setting the
  force-restore bit in the descriptor: the hardware would otherwise run garbage or hang.
- Do not submit the same context in both elements.
- A new submission must not be written until the previous one has been acknowledged by a status event (section 10.5).

### 10.5 Context status buffer (CSB)

The hardware reports execution-list events in a 12-entry circular buffer of two dwords each (status, context ID high part). It is
mirrored in the engine's hardware status page: entries at dword 0x10 + 2n (n = 0..11) and the hardware write pointer at dword 0x2F
(low byte). Reading the status page copy is preferred over MMIO (`base + 0x370`, `base + 0x3C0`).

Status dword bits (Gen11 keeps the Gen8 format): bit 0 idle-to-active, bit 1 preempted, bit 2 element switch, bit 3 active-to-idle,
bit 4 context complete, bit 15 lite restore. The second dword holds bits 63:32 of the descriptor of the context the event is about.

Processing (in the interrupt bottom half, on a context-switch interrupt):

1. Read the write pointer from the status page. If it equals the software read pointer, nothing to do.
2. For each new entry (advance the read pointer modulo 12 before reading): if `status & (idle-to-active | preempted)` is non-zero the
   pending submission has taken effect: the submitted elements become the active ones and a new submission may be written.
   Otherwise the event is a completion: the head active element has finished; advance to the next active element.
3. The read pointer register need not be written; the hardware does not use it for flow control when the status page is used.

Reset of the pointers (at engine enable and after engine reset): write CONTEXT_STATUS_PTR (`base + 0x3A0`) with `0xFFFF0B0B`
(write mask all ones, read pointer 11, write pointer 11), twice with a read in between (Ice Lake sometimes ignores the first write),
set the software read pointer to 11, set the status-page write pointer to 11, and fill the status-page CSB entries with all ones so
that a stale entry cannot be mistaken for a new one.

### 10.6 Request construction on Gen11

Per request the ring contains, in order:

1. (first request of a context) the context workaround LRI block of section 16.3 between two flushes.
2. Batch start: `MI_ARB_ON_OFF | 1` (enable arbitration), `MI_BATCH_BUFFER_START` with bit 8 set for PPGTT batches, address low,
   address high, `MI_ARB_ON_OFF` (disable), `MI_NOOP`.
3. Final breadcrumb, render engine:
   - PIPE_CONTROL (6 dwords) with CS stall, TLB invalidate, tile cache flush (bit 28), render target cache flush, depth cache flush,
     DC flush;
   - PIPE_CONTROL with flush enable (bit 7), CS stall, post-sync "write immediate" to a GGTT address (bit 24) holding the request's
     sequence number in the context's status page;
   - MI_USER_INTERRUPT; `MI_ARB_ON_OFF | 1`;
   - the preemption busy-wait: MI_ARB_CHECK; MI_SEMAPHORE_WAIT in polling mode against a GGTT dword of the engine status page,
     comparing "equal" with inline data 0 (the driver sets that dword non-zero to hold the engine while it rearranges the queue);
     MI_NOOP;
   - a final MI_ARB_CHECK and MI_NOOP.
   Other engines use MI_FLUSH_DW with a post-sync GGTT write of the sequence number instead of the two PIPE_CONTROLs.

Flush commands the kernel inserts around user batches on the render engine:

- "flush" (after rendering): PIPE_CONTROL with CS stall, tile cache flush (bit 28), render target cache flush, depth cache flush,
  DC flush, flush enable, and a post-sync write of 0 to the PPHWSP scratch dword (store-data-index addressing, bit 21).
- "invalidate" (before a batch that may read changed buffers): PIPE_CONTROL with CS stall, command cache invalidate (bit 29), TLB
  invalidate, instruction, texture, VF, constant and state cache invalidates, and the same post-sync write.

### 10.7 Whitelist (FORCE_TO_NONPRIV)

User batches may only write registers named in the 12 whitelist slots of the engine (`base + 0x4D0 + 4i`). Slot format: bits 25:2
register offset, bits 29:28 access (0 read/write, 1 read only, 2 write only), bit 30 deny, bits 1:0 range (0 = 1 register,
1 = 4, 2 = 16, 3 = 64 registers starting at the offset, which must be aligned to the range). Unused slots must be written with the
offset of the engine's NOPID register (`base + 0x94`). Gen11 contents:

| Engine | Register | Access |
|---|---|---|
| Render | 0xE194 HALF_SLICE_CHICKEN7 | read/write |
| Render | 0xE18C SAMPLER_MODE | read/write |
| Render | 0x731C SLICE_COMMON_ECO_CHICKEN1 | read/write |
| Render | 0x2348 PS_INVOCATION_COUNT, range of 4 registers (0x2348-0x2357: PS invocation and PS depth counts) | read only |
| VCS | base + 0x2000 (HuC status), base + 0x2014 (HuC firmware header info), base + 0x23B0 (HuC status 2) | read only |
| BCS, VCS, VECS | base + 0x3A8 CTX_TIMESTAMP | read only |

### 10.8 Preemption, timeslicing, hang handling

- Preemption: write a new submit queue (section 10.4) and load it; the hardware switches at the next arbitration point and reports
  "preempted". Batches are preemptible only where arbitration is on; the render engine additionally preempts inside 3DPRIMITIVE
  (object level) or between commands depending on CS_CHICKEN1 (section 11.6). Per-context preemption control must be enabled
  (FF_SLICE_CS_CHICKEN1 bit 14, an engine workaround).
- If a preemption request is not acknowledged within the driver's timeout, reset the engine (section 15.5).
- Hang detection is by software heartbeat: a request that makes no progress past its timeout triggers an engine reset, and after the
  reset the guilty context's image must be repaired: restore RING_HEAD to the start of the next request (or mark the context banned),
  rewrite the register state from the default image if it may be corrupt, and resubmit with force-restore.

## 11. Rendering and compute state

The command and structure layouts are in [Gen11IceLake.Commands.md](Gen11IceLake.Commands.md) and
[Gen11IceLake.Structures.md](Gen11IceLake.Structures.md); the `From` column there shows which items changed in Gen11. The 3D pipeline
model (stages VF, VS, HS, TE, DS, GS, SOL, clip, SF, WM/PS, pixel back end; indirect state through base addresses; binding tables)
is that of Gen8/Gen9 and is described in [Gen9Skylake.md](Gen9Skylake.md). This section lists what a driver must do differently or
additionally on Gen11.

### 11.1 What changed from Gen9

Commands new or changed in Gen11 (genxml `gen110.xml`): 3DSTATE_3D_MODE (slice hashing controls), 3DSTATE_SLICE_TABLE_STATE_POINTERS
and the SLICE_HASH_TABLE structure, 3DSTATE_CPS (coarse pixel shading), 3DSTATE_VF_SGVS_2 (extra system-generated vertex values:
XP0/XP1/XP2 for draw parameters), 3DPRIMITIVE_EXTENDED (3DPRIMITIVE with three extended parameters), 3DSTATE_VS/HS/DS/GS/PS and
3DSTATE_PS_EXTRA (new fields, see the tables), 3DSTATE_CONSTANT_PS, 3DSTATE_VF, PIPE_CONTROL (command cache invalidate bit 29, PSD sync
bit 17), STATE_BASE_ADDRESS (22 dwords: adds a bindless sampler state base, size and MOCS), MEDIA_VFE_STATE and the MEDIA_OBJECT
family, the MI commands with the relative-MMIO bit, RENDER_SURFACE_STATE (clear colour by address is not yet available: the clear
colour is still inline; fields for the converted clear value were added), SAMPLER_STATE and the border colour structure, CLEAR_COLOR.

Removed with respect to Gen9: the SLM partition of the L3 cache (L3CNTLREG has no SLM enable), MI_LOAD_URB_MEM/MI_STORE_URB_MEM/
MI_URB_ATOMIC_ALLOC, STATE_PREFETCH, GPGPU_CSR_BASE_ADDRESS, PLN-based interpolation setup in the EU.

Device limits (Mesa `intel_device_info.c`):

| Limit | Value |
|---|---|
| Max threads: VS / HS / DS / GS | 364 / 224 / 364 / 224 (programmed as value - 1) |
| Max PS threads per PSD | 64 (3DSTATE_PS field takes 63) |
| Max compute threads per subslice | 56 (7 threads x 8 EUs) |
| URB entries: VS min/max | 64 / 2384 |
| URB entries: HS max, DS min/max, GS min/max | 1032; 34 / 2384; 16 / 1032 |
| Max constant (push) URB size | 32 KiB |
| Timestamp frequency reported to applications | 12 500 000 Hz |
| MEDIA_VFE_STATE maximum number of threads for GPGPU | subslices x 8 EUs x 8 (the hardware numbers thread IDs as if an EU had 8 threads although it has 7); per-thread scratch space must be sized for 64 IDs per subslice |

### 11.2 L3 cache configuration and URB size

L3CNTLREG (0x7034, context saved, written by the kernel's context workaround and again by user space with MI_LOAD_REGISTER_IMM):
bits 7:1 URB allocation, bit 9 error detection behaviour control (must be 1, Wa_1406697149), bit 10 use full ways (set it), bits 17:11
read-only client pool, bits 24:18 data-cluster (DC) pool, bits 31:25 "all clients" pool. Allocations are in ways; one way is
4 KiB x number of L3 banks (32 KiB with 8 banks, 24 KiB with 6, 16 KiB with 4).

The single validated configuration on Gen11 is URB = 32 ways, ALL = 64 ways, everything else 0, i.e. register value
`(64 << 25) | (32 << 1) | (1 << 10) | (1 << 9)` = 0x80000640. It never changes during the life of a context (there is no SLM to trade
against). The URB size that follows is 32 ways x way size: 1024 KiB on GT2, 768 KiB with 6 banks, 512 KiB with 4 banks; the 3DSTATE_URB_*
packets allocate it in 8 KiB chunks. Before changing L3CNTLREG the pipeline must be flushed (PIPE_CONTROL with CS stall, DC flush and
the cache invalidates, then one with only CS stall and the invalidates), exactly as on Gen9.

URB layout rule that changed: push constants occupy the first chunks of the URB; the first stage's starting address must be at least
4 chunks when push constants are in use (single-slice devices, which is all of Gen11) and may be 0 when none are used. Disabled stages
get the starting address of the first valid chunk and zero entries.

TCCNTLREG (0xB0A4): user space sets bits 0, 1, 2 (URB, colour/Z and L3 data partial write merging) and bit 3 (TC disable) once per
render context.

### 11.3 Pixel pipe hashing

Gen11 has two pixel pipes (subslices 0-3 and 4-7). When both have the same number of enabled subslices nothing needs programming. When
they differ (asymmetric fusing, or a context running with reduced subslices), the default even/odd distribution of pixel blocks
overloads the smaller pipe and the driver must install a 3-way hash table:

1. Build a 16 x 16 table of pipe numbers: for row i and column j let `k = (i + j) mod 3`; the entry at index `j + 16 * i` is
   `(k & 1) XOR flip`, where `flip` is 1 when pixel pipe 0 has fewer enabled subslices than pixel pipe 1. So k = 0 and k = 2 select one
   pipe and k = 1 the other: the pipe with more subslices receives two thirds of the pixel blocks.
2. Pack the 256 entries into a SLICE_HASH_TABLE structure (see the structures file), allocated from dynamic state with 64-byte
   alignment.
3. Emit 3DSTATE_SLICE_TABLE_STATE_POINTERS with the valid bit and the table's offset from dynamic state base.
4. Emit 3DSTATE_3D_MODE with "slice hashing table enable" (bit 6) and its mask bits.

### 11.4 Context initialisation performed by user space

At the start of every render context (in this order, Mesa `iris_state.c` and `genX_init_state.c`):

1. PIPELINE_SELECT to 3D (mask bits 0x3 for the selection field; on Gen9+ the command also carries media-sampler DOP clock gating and
   force-media-awake bits with their masks).
2. L3CNTLREG as in 11.2.
3. STATE_BASE_ADDRESS: all bases with their modify-enable bits; general state base 0 with size 0xFFFFF pages; dynamic state,
   instruction (shader kernels) and surface state bases at the driver's fixed virtual ranges; bindless surface and (new) bindless sampler
   bases; every MOCS field set (the hardware uses MOCS fields even when the matching modify-enable is clear). Before it: an
   end-of-pipe sync with render target, depth and DC cache flush; after it: PIPE_CONTROL with texture cache, constant cache and state
   cache invalidates.
4. SAMPLER_MODE (0xE18C): masked set of bit 5 "headerless messages for preemptable contexts".
5. HALF_SLICE_CHICKEN7 (0xE194): masked set of bit 1 "texel offset precision fix".
6. GT_MODE (0x7008): masked set of bit 10: binding table pointers are 256-byte aligned and the pointer field then holds bits 18:8 of
   the offset (so a pointer programmed in the usual field must be the offset shifted right by 3 relative to the Gen9 encoding).
   With bits 18:8 valid instead of 15:5 the reachable binding table area grows from 64 KiB to 512 KiB (factor 8), at the cost of
   256-byte alignment; a driver may instead keep the default 15:5 format.
7. CS_DEBUG_MODE2 (0x20D8): masked set of bit 4: constant buffer addresses in 3DSTATE_CONSTANT_* are absolute, not relative to
   dynamic state base.
8. TCCNTLREG as in 11.2.
9. CACHE_MODE_0 (0x7000): masked set of bit 15 (disable repacking for compression) on Elkhart/Jasper Lake.
10. CS_CHICKEN1 (0x2580): the Vulkan driver selects mid-command-buffer preemption (bit 0 = 0 with mask) and sets bit 10 "disable
    preemption and high-priority pausing due to 3DPRIMITIVE" with its mask, because object-level preemption corrupts vertex-shader push
    constants and can drop draws on Gen11. The kernel already sets bits 2:1 to thread-group preemption for GPGPU.
11. Pixel hashing (11.3), sample patterns (3DSTATE_SAMPLE_PATTERN), 3DSTATE_CPS with all fields zero (coarse pixel shading off),
    3DSTATE_VF_SGVS_2 zero, polygon stipple offsets, drawing rectangle, and the remaining "set once" packets as on Gen9.
12. Either 3DSTATE_BINDING_TABLE_POOL_ALLOC with the pool disabled (Vulkan: binding tables then live under surface state base) or,
    when a separate binder buffer is used (OpenGL driver), 3DSTATE_BINDING_TABLE_POOL_ALLOC with enable = 1, the buffer address, its
    size in pages and MOCS, preceded by a PIPE_CONTROL with CS stall. Gen11 is the first generation where the pool command replaces
    re-emitting STATE_BASE_ADDRESS when the binder is replaced.

A compute context does the same with PIPELINE_SELECT = GPGPU and without the 3D-only packets.

### 11.5 Per-draw and per-state rules specific to Gen11

| Rule | Detail |
|---|---|
| Constants before binding tables (Wa_1604061319) | Whenever any 3DSTATE_BINDING_TABLE_POINTERS_* is about to be emitted, first re-emit 3DSTATE_CONSTANT_* for all five stages |
| HS state per draw (Wa_1306463417) | When tessellation is active re-emit 3DSTATE_HS before every 3DPRIMITIVE |
| Sampler count (Wa_1606682166) | Program the "sampler count" prefetch field of 3DSTATE_VS/HS/DS/GS/PS as 0 |
| Render target binding change | After the binding table entry of a render target points at a different surface state: PIPE_CONTROL with render target cache flush and stall at pixel scoreboard |
| 3DSTATE_SO_DECL_LIST | Must be followed by a PIPE_CONTROL with CS stall |
| 3DSTATE_LINE_STIPPLE | Must be followed by a PIPE_CONTROL with CS stall |
| Stream-out with occlusion queries (Wa_18022508906) | If a depth/occlusion query is active and rasterisation is not discarded, set "force rendering = on" in 3DSTATE_STREAMOUT, otherwise the SOL stage may forward nothing |
| Scissor array | SCISSOR_RECT array must be 64-byte aligned |
| Vertex buffer high address bits | The Gen8/9 VF cache workaround (invalidate when a vertex buffer's address bits 47:32 change) is not needed |
| HDC flush | PIPE_CONTROL has no HDC pipeline flush bit yet: use DC flush (bit 5) where later generations use the HDC flush |
| Depth/stencil state change in HiZ operations (Wa_14014097488) | After 3DSTATE_WM_DEPTH_STENCIL changes in a depth clear/resolve sequence emit a PIPE_CONTROL with post-sync "write immediate" to a scratch address |
| 3D surfaces with CCS and Yf tiling (Wa_1207137018) | Limit the miptail to 2 levels (Yf) |
| R11G11B10_FLOAT | No CCS_E (lossless compression) for this format |
| Tessellation evaluation shader end (Wa_1805992985) | The final URB write with end-of-thread of a DS thread must be 4 "phases" long with all 8 channels valid: the code generator pads the write and forces all lanes live |
| PIPE_CONTROL general rules | As Gen9: a post-sync operation or depth stall needs no CS stall by itself, but TLB invalidate needs CS stall; a CS stall needs one of render target flush, depth flush, post-sync write, depth stall, stall at scoreboard or DC flush in the same packet (add stall at scoreboard if none); "global snapshot count reset" (bit 19) must never be used |

MOCS choices: `2 << 1` for driver-owned buffers, `1 << 1` for shared/scan-out buffers, `3 << 1` for uncached access.

### 11.6 Preemption granularity

CS_CHICKEN1 (0x2580, masked, context saved): bit 0 replay mode (0 = mid-command-buffer preemption, 1 = object-level, i.e. inside
3DPRIMITIVE), bits 2:1 media/GPGPU preemption (0 mid-thread, 1 thread-group, 2 command level), bit 10 disable preemption on
3DPRIMITIVE. Mid-thread GPGPU preemption must not be used; the kernel selects thread-group level in every context.

### 11.7 Compute (GPGPU) pipeline

Gen11 still uses the media/GPGPU pipeline of Gen8/9: PIPELINE_SELECT = GPGPU, MEDIA_VFE_STATE (scratch space, maximum threads,
URB/CURBE sizes), MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD pointing at INTERFACE_DESCRIPTOR_DATA in dynamic state, then
GPGPU_WALKER (direct or indirect dispatch through the GPGPU_DISPATCHDIM registers 0x2500/0x2504/0x2508) and MEDIA_STATE_FLUSH.
MEDIA_VFE_STATE's "maximum number of threads" follows the rule in the limits table.

### 11.8 Blitter

Mesa's genxml has no blitter (XY_*) commands for Gen11, so the commands file has no blitter table; the layouts below come from the
kernel's command definitions (`gt/intel_gpu_commands.h`) and its users (`gt/intel_migrate.c`, `gem/selftests/i915_gem_client_blt.c`),
checked against Intel's published PRMs (ICL Vol 10 "Copy Engine", SKL Vol 2a); the complete set is in the Blitter companion.
All are command type 2 (bits 31:29 = 2) with the opcode in bits 28:22 and DWord Length (total dwords - 2) in bits 7:0. Pitches
are in bytes for linear surfaces and in dwords for tiled ones; addresses are 48-bit graphics addresses split low/high dword.

| Command | DW0 | Dwords | Layout after DW0 |
|---|---|---|---|
| XY_SRC_COPY_BLT | `0x54C00000 \| 0x300000 \| 8` (opcode 0x53, bits 21:20 write alpha/RGB), bit 15 source tiled, bit 11 destination tiled | 10 | DW1: bits 25:24 colour depth (3 = 32 bpp, 0 = 8, 1 = 565, 2 = 1555), bits 23:16 raster operation (0xCC = source copy), bits 15:0 destination pitch; DW2: destination top-left (y << 16 \| x); DW3: destination bottom-right (exclusive, y << 16 \| x); DW4-5: destination address; DW6: source top-left; DW7: source pitch; DW8-9: source address |
| XY_COLOR_BLT | `0x54000000 \| 0x300000 \| 5` (opcode 0x50) | 7 | DW1: depth, raster operation (0xF0 = pattern/colour copy), destination pitch; DW2: top-left; DW3: bottom-right; DW4-5: destination address; DW6: fill colour |
| XY_FAST_COPY_BLT | `0x50800000 \| 8` (opcode 0x42); bits 21:20 source tiling, bits 14:13 destination tiling (0 linear, 1 X, 2 Y-major) | 10 | DW1: bits 26:24 depth (3 = 32 bpp), bits 15:0 destination pitch; DW2: destination top-left; DW3: destination bottom-right; DW4-5: destination address; DW6: source top-left; DW7: source pitch; DW8-9: source address. No raster operation |

Rules:

- Y-tiled surfaces with XY_SRC_COPY_BLT: the command's tiled bits only say "tiled"; whether that means Y rather than X comes from
  BCS_SWCTRL (0x22200, masked): bit 0 source is Y, bit 1 destination is Y. Set it with MI_LOAD_REGISTER_IMM (`0x00030000 | bits`)
  followed by MI_FLUSH_DW before the blit. XY_FAST_COPY_BLT carries the tiling in the command and needs no BCS_SWCTRL.
- Gen11 workaround Wa_1209644611: the kernel avoids XY_FAST_COPY_BLT for copies whose height (in rows) is at most 8 with
  height mod 4 = 3, and uses XY_SRC_COPY_BLT for those instead.
- BLIT_CCTL (engine base + 0x204: bits 6:0 source MOCS, bits 14:8 destination MOCS, each `index << 1`) does not exist on Gen11 as
  far as the sources show: Intel's Ice Lake register reference (ICL PRM Vol 2c) has no such register, and Linux programs it in the
  default context only from Gen12 on (`gen12_ctx_gt_mocs_init`, `gt/intel_workarounds.c`). The kernel's blit self-test writes it on
  every generation before XY_FAST_COPY_BLT, which on Gen11 has no defined effect. Do not rely on it; which MOCS entry a Gen11 fast
  copy uses is an open gap.
- BCS_SWCTRL bits 2 (do not invalidate the blitter cache on a flush) and 3 (shrink the blitter cache to 16 lines) apply only to
  XY_FAST_COPY_BLT (ICL PRM Vol 2c). Change bits 0-1 only with the engine idle (MI_FLUSH_DW first).
- Full rules (coordinates, pitch and alignment limits, cacheable memory, coherency with the render engine, the state saved in the
  context) and the layout of every XY_* command: [Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md).
- Flush and synchronise with MI_FLUSH_DW (post-sync write for completion), not PIPE_CONTROL.

## 12. Display

The Gen11 display engine is the Skylake-generation engine with changes; planes, pipes, scalers, watermarks, transcoder timing, DDI
link training, PSR, FBC, DSC, HDCP and the DMC are described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). This section
gives the Gen11 inventory and the sequences that are new: PHYs, PLLs, CD clock, power wells and interrupts. Tables of values are in
[Gen11IceLake.Display.md](Gen11IceLake.Display.md).

Where the display version 11 parts not repeated here are described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md):

| Topic | Section there |
|---|---|
| MG PHY programming order, lane-mode registers, PHY lanes versus DDI lanes | 12.6.3, with the PLL in 12.4.4 |
| FIA ownership, lane assignment, lane enables, TC-cold, connect/disconnect | 12.7 |
| Lane reversal and pin assignments for DP alternate mode | 12.5.2, 12.7 |
| DSI transcoders and the combo PHY in D-PHY mode | 12.15.1, registers in [DisplaySkylakeAndLater.DsiRegisters.md](DisplaySkylakeAndLater.DsiRegisters.md) |
| DSC engines, picture parameters, rate-control tables | 12.10, tables in [DisplaySkylakeAndLater.DscTables.md](DisplaySkylakeAndLater.DscTables.md) |
| HDR planes and their formats | 12.2.1 |
| Multi-segment gamma and the other LUT formats | 12.13.3 |
| Watermarks, DBUF slices (2 on version 11) and allocation | 12.9.1-12.9.3, 12.9.5 |
| SAGV block time (10 µs on version 11) and QGV point bandwidth checks | 12.9.4 |

### 12.1 Inventory

| Item | Ice Lake | Elkhart Lake / Jasper Lake |
|---|---|---|
| Pipes | A, B, C | A, B, C |
| Transcoders | A (0x60000), B (0x61000), C (0x62000), eDP (0x6F000), DSI0 (0x6B000), DSI1 (0x6B800) | same |
| Ports | A, B on combo PHY A, B; C, D, E, F on Type-C ports 1-4 (MG PHY) | A, B, C on combo PHY A, B, C; port D is an alternative pin-out of PHY A |
| Data buffer (DBUF) | 2048 blocks in 2 slices (S1 control 0x45008, S2 control 0x44FE8) | same |
| FBC | pipe A | pipe A |
| Colour | degamma LUT 33 entries, gamma LUT 262145 (multi-segment) | same |
| DSC | yes, eDP/DSI on PW2, others per pipe | yes |
| Max pipe width | see the common document | |
| PCH | Ice Point: south display at 0xC0000 | Mule Creek Canyon / Jasper Point |

The offsets in the transcoder row are the transcoder register blocks; the matching pipe register blocks are at 0x70000, 0x71000,
0x72000 (pipes A, B, C), 0x7F000 (eDP) and 0x7B000/0x7B800 (DSI0/DSI1).

Fuse register DFSM (0x51000) reports disabled features: pipes, HDCP, power management, DMC and DSC disable bits; honour them.

### 12.2 Display core initialisation

1. Disable DC states: DC_STATE_EN (0x45504) = 0.
2. Elkhart/Jasper Lake: set bit "DPMG unit clock gate disable" in the south clock gating register (workaround Wa_14011294188).
3. Enable the PCH reset handshake: set bit 4 of 0x46408 (NDE_RSTWRN_OPT).
4. Initialise all combo PHYs (12.3).
5. Enable power well 1 (12.5).
6. Initialise the CD clock (12.4).
7. Enable DBUF: for each slice set bit 31 (power request) of its control register and wait for bit 30 (power state); at boot only
   slice 1 is needed.
8. MBus: in MBUS_ABOX_CTL (0x45038) set BT credit pool 1 = 16 (bits 4:0), BT credit pool 2 = 16 (bits 12:8), B credit = 1 (bits 19:16),
   BW credit = 1 (bits 21:20).
9. On resume reload the DMC firmware.

Shutdown is the reverse: disable DC states and the DMC, disable DBUF, disable the CD clock PLL, disable power well 1, uninitialise the
combo PHYs.

### 12.3 Combo PHY

Register blocks: PHY A at 0x162000, PHY B at 0x6C000, PHY C (Elkhart/Jasper Lake) at 0x160000; layout in the display companion.
PHY_MISC registers: 0x64C00 (A), 0x64C04 (B): bit 23 DE-to-IO compensation power down, bit 28 (Elkhart/Jasper Lake, PHY A) select
port D pins instead of port A.

Initialisation of one PHY (skip if it is already in this state):

1. PHY_MISC: clear bit 23. On Elkhart/Jasper Lake PHY A also set or clear bit 28: set only if the board description (VBT) has port D
   and has neither port A nor DSI. PHY C on these platforms has no PHY_MISC register.
2. Read PORT_COMP_DW3 (base + 0x10C): bits 28:26 process (0 = dot-0, 1 = dot-1, 2 = dot-4), bits 25:24 voltage (0 = 0.85 V,
   1 = 0.95 V, 2 = 1.05 V). Program the process monitor reference values:

   | Voltage, process | COMP_DW1 (bits 23:16 and 7:0 only) | COMP_DW9 | COMP_DW10 |
   |---|---|---|---|
   | 0.85 V dot-0 | 0x00000000 | 0x62AB67BB | 0x51914F96 |
   | 0.95 V dot-0 | 0x00000000 | 0x86E172C7 | 0x77CA5EAB |
   | 0.95 V dot-1 | 0x00000000 | 0x93F87FE1 | 0x8AE871C5 |
   | 1.05 V dot-0 | 0x00000000 | 0x98FA82DD | 0x89E46DC1 |
   | 1.05 V dot-1 | 0x00440000 | 0x9A00AB25 | 0x8AE38FF1 |

   (COMP_DW1 at base + 0x104, COMP_DW9 at base + 0x124, COMP_DW10 at base + 0x128.) Unknown combinations fall back to the first row.
3. PHY A only (it is the compensation master): set bit 24 (IREFGEN) of PORT_COMP_DW8 (base + 0x120).
4. Set bit 31 (COMP_INIT) of PORT_COMP_DW0 (base + 0x100).
5. Set bit 4 (CL power down enable) of PORT_CL_DW5 (base + 0x14).

Uninitialisation: set PHY_MISC bit 23, clear COMP_INIT.

Lane power: PORT_CL_DW10 (base + 0x28) bits 7:4 are per-lane power-down bits. DisplayPort/HDMI with 4 lanes: 0; 2 lanes: 0xC
(0x3 with lane reversal); 1 lane: 0xE (0x7 reversed). DSI: 4 lanes 0, 3 lanes 0x8, 2 lanes 0xA, 1 lane 0xB.

Voltage swing programming for a port (before enabling the DDI buffer):

1. PORT_PCS_DW1: read lane 0 (base + 0x804), set bit 26 (common keeper enable) for DisplayPort/eDP or clear it for HDMI, write to the
   group register (base + 0x604).
2. Loadgen select, PORT_TX_DW4 bit 31 per lane (base + 0x890 + 0x100 x lane): for link rates up to 6 Gb/s set it on lanes 1, 2, 3
   when 4 lanes are used, on lanes 1 and 2 when 1 or 2 lanes are used; above 6 Gb/s clear it on all lanes. Lane 0 is always 0.
3. PORT_CL_DW5: set bits 1:0 (SUS clock config) to 3.
4. PORT_TX_DW5: read lane 0 (base + 0x894), clear bit 31 (training enable), write to the group register (base + 0x694).
5. For eDP: PORT_CL_DW10 bits 3:2 (eDP 4K2K mode override enable and optimised) are set only when the reduced-swing "HOBL" table is in
   use, otherwise cleared.
6. PORT_TX_DW5: from lane 0's value clear bits 20:18, 5:3, 25, 26, 30, 29; set scaling mode (bits 20:18) = 2, Rterm select
   (bits 5:3) = 6, bit 29 (tap 3 disable); write to the group register.
7. For each lane with its swing level: PORT_TX_DW2 (base + 0x888 + 0x100 x lane): swing select from the table (upper bit to bit 15,
   lower three bits to bits 13:11), Rcomp scalar (bits 7:0) = 0x98.
8. For each lane: PORT_TX_DW4: post-cursor 1 (bits 17:12), post-cursor 2 (bits 11:6), cursor coefficient (bits 5:0) from the table.
   Do not write the group register here: it would overwrite the per-lane loadgen bits.
9. For each lane: PORT_TX_DW7 (base + 0x89C + 0x100 x lane): N scalar (bits 30:24) from the table.
10. PORT_TX_DW5: read lane 0, set bit 31 (training enable), write to the group register: this latches the new values.

The table to use (display companion): HDMI uses the HDMI table on all three platforms. Ice Lake: DisplayPort uses the DP table; eDP
uses the DP table above 5.4 Gb/s or when the panel does not ask for low voltage swing, otherwise the eDP table. Elkhart Lake: DP and
normal-swing eDP use the EHL DP table; low-swing eDP uses the ICL eDP table up to 2.7 Gb/s and the EHL HBR2 table above. Jasper
Lake: low-swing eDP uses the JSL HBR table up to 2.7 Gb/s and the JSL HBR2 table above; everything else the ICL DP table. On
Elkhart/Jasper Lake the board firmware (VBT) may supply an override table.

### 12.4 CD clock

The CD clock PLL is controlled through 0x46070 (CDCLK PLL enable: bit 31 enable, bit 30 lock, bits 7:0 ratio) and CDCLK_CTL (0x46000:
bits 23:22 CD2X divider select (0 = divide by 1, 2 = divide by 2), bits 21:19 pipe to synchronise the divider change to (pipe number
shifted left by one, 7 = none), bits 10:0 frequency decimal = (CD clock in kHz - 1000) / 500 rounded). The reference clock is strapped:
read bits 31:29 of 0x51004 (DSSM): 0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz. CD clock = reference x ratio / 2 / CD2X divider. With the
PLL off the CD clock is a 50 MHz bypass.

| Reference kHz | CD clock kHz | PLL ratio | CD2X divider |
|---|---|---|---|
| 19200 | 172800 | 18 | 1 |
| 19200 | 192000 | 20 | 1 |
| 19200 | 307200 | 32 | 1 |
| 19200 | 326400 | 68 | 2 |
| 19200 | 556800 | 58 | 1 |
| 19200 | 652800 | 68 | 1 |
| 24000 | 180000 | 15 | 1 |
| 24000 | 192000 | 16 | 1 |
| 24000 | 312000 | 26 | 1 |
| 24000 | 324000 | 54 | 2 |
| 24000 | 552000 | 46 | 1 |
| 24000 | 648000 | 54 | 1 |
| 38400 | 172800 | 9 | 1 |
| 38400 | 192000 | 10 | 1 |
| 38400 | 307200 | 16 | 1 |
| 38400 | 326400 | 34 | 2 |
| 38400 | 556800 | 29 | 1 |
| 38400 | 652800 | 34 | 1 |

Maximum: Ice Lake 652.8 MHz (648 MHz with a 24 MHz reference); Elkhart/Jasper Lake 556.8 MHz (552 MHz). Voltage level to report to
PCODE: Ice Lake 0 up to 312 MHz, 1 up to 556.8 MHz, 2 above; Elkhart/Jasper Lake 0 up to 180 MHz, 1 up to 312 MHz, 2 up to 326.4 MHz,
3 above (some Jasper Lake boards boot at 652.8 MHz).

Changing the CD clock (all pipes that are not the synchronisation pipe must be off, or the change limited to the CD2X divider):

1. PCODE: repeat command 0x07 with data 0x3 ("prepare for change") until the reply data has bit 0 set ("ready"), for up to 3 ms.
2. If the PLL ratio changes: clear bit 31 of 0x46070 and wait for bit 30 to clear (up to 1 ms); write the new ratio to bits 7:0;
   then write ratio | bit 31 and wait for bit 30 to be set (up to 1 ms).
3. Write CDCLK_CTL with divider, synchronisation pipe and decimal; if a pipe was selected, wait for its next vertical blank.
4. PCODE: command 0x07 with data = the new voltage level.

At boot the driver reads the current state and, if the PLL is off or the values are inconsistent, programs the lowest table entry
that satisfies the requirement.

### 12.5 Power wells

Request registers hold two bits per well: `2 << (2 x index)` is the request bit, `1 << (2 x index)` the state bit. There are four
copies for the requesters BIOS, driver, KVMr and debug; a driver uses the driver copy and should clear its wells' request bits in the
BIOS copy when taking over.

| Register set | BIOS | Driver | KVMr | Debug |
|---|---|---|---|---|
| Main wells | 0x45400 | 0x45404 | 0x45408 | 0x4540C |
| AUX wells | 0x45440 | 0x45444 | - | 0x4544C |
| DDI IO wells | 0x45450 | 0x45454 | - | 0x4545C |

| Well | Set, index | Powers |
|---|---|---|
| PW1 | main, 0 | always-needed display core: pipe A, eDP/DSI transcoders, DDI A lanes, FBC, CD clock; kept on by the DMC in DC5 |
| PW2 | main, 1 | DSC for the eDP/DSI transcoders (VDSC) |
| PW3 | main, 2 | pipe B, transcoders A/B/C, DDI lanes B-F, AUX B-F and Thunderbolt AUX, VGA, audio |
| PW4 | main, 3 | pipe C |
| DDI IO A..F | DDI, 0..5 | the IO buffers of each port (Elkhart/Jasper Lake: A..D) |
| AUX A..F | AUX, 0..5 | AUX channel of each port |
| AUX TBT1..4 | AUX, 8..11 | AUX over Thunderbolt for Type-C ports 1-4 (Ice Lake) |

The wells nest: PW4 needs PW3, PW3 needs PW2, PW2 needs PW1; "DC off" (keeping DC states disabled) is modelled as a
pseudo-well required by everything in PW2 plus AUX A.

Enable sequence for a main well: power well n corresponds to power gate PGn, and FUSE_STATUS (0x42000) bit 27 - n reports "PGn fuse
distribution done" (PG0 is the always-on part). For PW1 only, first wait for the PG0 fuse bit (up to 1 ms). Set the request bit in
the driver copy, wait for the state bit (1 ms), then, for PW1-PW4, wait for the fuse bit of PGn (1 ms). After enabling a well that
contains pipes (PW3: pipe B, PW4: pipe C) re-initialise those pipes' interrupt registers (IMR/IER of the pipe interrupt group), since
they lost their contents while the well was off; before disabling such a well, mask them. Disable: clear the request bit; if no other
requester copy (BIOS, KVMr, debug) has the well's request bit set, wait up to 1 ms for the state bit to clear, otherwise do not wait
(it stays set while another requester holds it).

Combo PHY AUX wells (Ice Lake, AUX A and B): set the request bit, set bit 0 (lane enable AUX) of PORT_CL_DW12 (PHY base + 0x30), wait
for the state bit; then, unless the port is eDP, set bits 7 and 0 of PORT_TX_DW6_AUX (PHY base + 0x398) (display workaround 1178).
Disable in reverse (clear CL_DW12 bit 0, clear the request).

Type-C AUX wells (Ice Lake, AUX C-F and TBT): first set or clear bit 11 of the port's AUX control register according to whether the
port runs in Thunderbolt mode, then set the request bit. For a legacy (fixed DP/HDMI) Type-C port the PHY may be in "TC cold": send
PCODE command 0x12 (up to 3 tries 1 ms apart, then wait 1 ms) before waiting for the state bit; a timeout is expected when the
Thunderbolt tunnel is down.

### 12.6 Display PLLs

| PLL | Enable register | Configuration registers | Used by |
|---|---|---|---|
| DPLL0 | 0x46010 | CFGCR0 0x164000, CFGCR1 0x164004 | combo PHY ports |
| DPLL1 | 0x46014 | CFGCR0 0x164080, CFGCR1 0x164084 | combo PHY ports |
| DPLL4 (Elkhart/Jasper Lake) | 0x46030 | CFGCR0 0x164200, CFGCR1 0x164204 | combo PHY ports; needs DC states off |
| TBT PLL (Ice Lake) | 0x46020 | CFGCR0 0x164100, CFGCR1 0x164104 | Type-C ports in Thunderbolt mode |
| MG PLL 1-4 (Ice Lake) | 0x46030, 0x46034, 0x46038, 0x4603C | MG PHY PLL registers of the port | Type-C ports in DP-alternate or legacy mode |

Enable register bits: 31 enable, 30 lock, 27 power enable, 26 power state. CFGCR0: bits 9:0 DCO integer, bits 24:10 DCO fraction
(15 bits), bit 25 SSC enable, bit 30 HDMI mode (not used on Gen11 combo PLLs). CFGCR1: bits 17:10 Q divider ratio, bit 9 Q divider
mode, bits 8:6 K divider (1 = /1, 2 = /2, 4 = /3), bits 5:2 P divider (1 = /2, 2 = /3, 4 = /5, 8 = /7), bits 1:0 central frequency
(3 = 8400 MHz). DCO frequency = reference x (integer + fraction / 2^15), with a 38.4 MHz reference halved first; port clock =
DCO / (5 x P x Q x K).

Combo PLL enable: set power enable and wait for power state (1 ms); write CFGCR0 and CFGCR1 and read CFGCR1 back; set enable and wait
for lock (1 ms, nominally 600 microseconds). Disable: clear enable, wait for lock to clear, clear power enable, wait for power state to
clear. The CD clock must already be at a voltage level sufficient for the link rate.

Fixed DisplayPort values are in the display companion. For HDMI the dividers are computed:

1. AFE clock = 5 x port clock (kHz). For each divider d in {2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 50,
   52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98, 100, 102, 3, 5, 7, 9, 15, 21} compute DCO = AFE x d and keep
   the d whose DCO lies in [7 998 000, 10 000 000] kHz and is closest to the middle of that range (8 999 000 kHz).
2. Split d into P, Q, K: d = 2: P 2, Q 1, K 1; d divisible by 4: P 2, Q d/4, K 2; else divisible by 6: P 3, Q d/6, K 2; else divisible
   by 5 (even): P 5, Q d/10, K 2; else divisible by 14: P 7, Q d/14, K 2; odd d of 3, 5 or 7: P d, Q 1, K 1; odd d of 9, 15, 21: P d/3,
   Q 1, K 3. Q mode is 1 when Q is not 1.
   Candidates are tried in the order listed and only a strictly closer DCO replaces the best one, so the first of two equally
   central dividers wins. No candidate in range: the mode is rejected.
3. `x = floor(DCO x 2^15 / reference)` with the reference after the internal halving of 38.4 MHz (so 19.2 MHz); DCO integer =
   `x >> 15`, fraction = `x & 0x7FFF`. Register values: P 2/3/5/7 -> 1/2/4/8, K 1/2/3 -> 1/2/4, CFGCR1 central frequency = 3.

Elkhart Lake from stepping B0 with a 38.4 MHz reference (display workaround Wa_22010492432): write half of the nominal DCO fraction
(rounded to nearest) into CFGCR0 for both the DisplayPort table values and the HDMI result, and double the field when reading the
frequency back. Read-back: port clock = (integer x ref + fraction x ref / 2^15) / (P x Q x K x 5), Q = 1 when Q mode is 0.

PLL choice: Ice Lake combo ports use DPLL0 or DPLL1. On Elkhart/Jasper Lake DPLL4 is a third choice for every combo port except
port A, and the reference holds the "DC off" power domain while DPLL4 is enabled. DPLL4 shares its enable register (0x46030) with
what is MG PLL 1 on Ice Lake.

Routing a PLL to a combo PHY port: DPCLKA_CFGCR0 (0x164280): bits `2 x phy + 1 : 2 x phy` select the PLL (0 = DPLL0, 1 = DPLL1,
2 = DPLL4 on Elkhart/Jasper Lake), and a clock-off bit per port (PHY A bit 10, PHY B bit 11, PHY C bit 24) gates it: select the PLL
while the clock is off, then clear the clock-off bit in a second, separate register write (the two must not be combined). To stop
the clock set the clock-off bit again. On Elkhart/Jasper Lake ports C and D are combo-PHY ports that the driver treats like the
Type-C port numbers: before the DPCLKA_CFGCR0 steps write DDI_CLK_SEL of the port = 8 ("MG"; no MG PLL exists, the write only
ungates the DDI), and write 0 there after gating the clock on disable.

Ice Lake Type-C ports have clock-off bits 12 + n (n = 0..3 for Type-C ports 1-4) and select their clock source in DDI_CLK_SEL
(0x46100 + 4 x port, bits 31:28: 0 none, 8 MG PLL, 0xC/0xD/0xE/0xF Thunderbolt at 1.62/2.7/5.4/8.1 Gb/s): write DDI_CLK_SEL first,
then clear the port's clock-off bit; on disable set the clock-off bit, then write DDI_CLK_SEL = 0.

### 12.7 Type-C ports and MG PHY (Ice Lake)

Ports C-F are driven by MG PHYs behind a FIA (flexible I/O adapter, register base 0x163000) that multiplexes DisplayPort, USB and
Thunderbolt onto the Type-C pins. A port can be in one of three modes, read from the FIA's PORT_TX_DFLEXDPSP (FIA + 0x8A0), which
holds one byte per port: bits 3:0 DP lane assignment, bit 5 Type-C (DP alternate mode) live state, bit 6 Thunderbolt live state;
legacy (fixed) ports report through the PCH hotplug status instead.

- Before touching the PHY check that it is ready: PORT_TX_DFLEXDPPMS (FIA + 0x890) bit n "DP PHY mode status complete", and take
  ownership by setting the port's bit in PORT_TX_DFLEXDPCSSS (FIA + 0x894) ("not safe" = owned by display).
- In DP-alternate or legacy mode the MG PLL and the MG PHY registers (clock gating, DP mode x1/x2 per lane pair, TX swing override
  fields) must be programmed; the registers and the swing tables are in the display companion, and the sequence is the one of the
  common display document's Type-C section. In Thunderbolt mode only the TBT PLL and the DDI clock select are needed.
- The MG PLL registers (field positions in the display companion) are computed from the port clock `c` (kHz, link rate / 10) and
  the reference `r` (kHz, 19200, 24000 or 38400, not halved for the MG PLL). The reference always runs these steps with spread
  spectrum off; the variant with spread spectrum on, which it carries but never selects, is step 8:

  1. Divider search: for div1 in 7, 5, 3, 2 (outer loop) and div2 from 10 down to 1 (inner loop), DCO = div1 x div2 x c x 5; take
     the first pair whose DCO lies in the window: DisplayPort exactly 8 100 000 kHz; HDMI 7 992 000-10 000 000 kHz. None: reject.
  2. CLKTOP2 values: a_divratio = 10 (DP) or 5 (HDMI) when div2 >= 2, else 5; tlinedrv = 2 when div2 >= 2, else 0; inputsel =
     0 (DP) or 1 (HDMI); hsdiv field = 0/1/2/3 for div1 = 2/3/5/7; DSDIV ratio = div2. REFCLKIN_CTL OD_2_MUX = 1.
  3. Feedback: m1 = 2, m2_int = DCO / (r x m1) (integer); if m2_int > 255 use m1 = 4 and recompute; still above 255: reject.
     m2_rem = DCO mod (r x m1); m2_frac = floor(m2_rem x 2^22 / (r x m1)).
  4. Constants by reference: 19.2 MHz: iref_ndiv 1, iref_trim 28, iref_pulse_w 1; 24 MHz: 1, 25, 2; 38.4 MHz: 2, 28, 1.
     tdc_targetcnt = (2 x 1000 x 100000 x 10 / (132 x r) + 5) / 10 (integer arithmetic). feedfwgain = m1 x 1000000 x 100 /
     (DCO x 3 / 10) when m2_rem > 0, else 0. prop_coeff/int_coeff = 5/10 when DCO >= 9 000 000 kHz, else 4/8. SSC step size and
     length 0, step log 4.
  5. Register values: DIV0 = FRACNEN_H (when m2_rem > 0) | FBDIV_FRAC(m2_frac) | FBDIV_INT(m2_int). DIV1 = IREF_NDIVRATIO(iref_ndiv)
     | DITHER_DIV_2 | NDIVRATIO(1) | FBPREDIV(m1). LF = TDCTARGETCNT(tdc_targetcnt) | AFCCNTSEL_512 | GAINCTRL(1) |
     INT_COEFF(int_coeff) | PROP_COEFF(prop_coeff). FRAC_LOCK = TRUELOCK_CRIT_32 | EARLYLOCK_CRIT_32 | LOCKTHRESH(10) | DCODITHEREN |
     FEEDFWRDGAIN(feedfwgain), plus FEEDFWRDCAL_EN when m2_rem > 0. SSC = TYPE(2) | STEPLENGTH(0) | STEPNUM(4) | FLLEN | STEPSIZE(0).
     TDC_COLDST_BIAS = COLDSTART | IREFINT_EN | REFBIAS_START_PULSE_W(iref_pulse_w) | TDCOVCCORR_EN | TDCSEL(3). BIAS =
     BIAS_GB_SEL(3) | INIT_DCOAMP(0x3F) | BIAS_BONUS(10) | BIASCAL_EN | CTRIM(12) | VREF_RDAC(4) | IREFTRIM(iref_trim).
     With a 38.4 MHz reference only the COLDSTART bit of TDC_COLDST_BIAS is written and BIAS is left untouched (write masks
     COLDSTART and 0); with the other references both are written in full.
  6. Enable: set power enable in MG_PLL_ENABLE (0x46030 + 4 x n) and wait for power state (1 ms); read-modify-write REFCLKIN_CTL
     (OD_2_MUX field only), CLKTOP2_CORECLKCTL1 (A divratio only) and CLKTOP2_HSCLKCTL (tlinedrv, inputsel, hsdiv and dsdiv fields);
     write DIV0, DIV1, LF, FRAC_LOCK, SSC; read-modify-write BIAS and TDC_COLDST_BIAS with the masks of step 5; posting read; set
     enable and wait for lock (1 ms). Disable as for the combo PLLs.
  7. Read-back: port clock = (m1 x m2_int x r + ((m1 x m2_frac x r) >> 22)) / (5 x div1 x div2), with m2_frac taken as 0 when
     FRACNEN_H is clear and a DSDIV field of 0 read as 1.
  8. Spread spectrum (Linux `display/intel_dpll_mgr.c`, `icl_calc_mg_pll_state` and `icl_mg_pll_find_divisors`, where the flag is
     hard-wired off): the HDMI DCO window starts at 8 000 000 kHz instead of 7 992 000 (DP is unchanged); feedfwgain is computed
     with the step 4 formula even when m2_rem is 0, and FEEDFWRDCAL_EN is set; ssc_stepsize = floor(DCO x 47 x 32 / (r x m1 x
     10000)); ssc_steplen = ceil(DCO x 1000 / 2048); step log stays 4; the SSC register gets MG_PLL_SSC_EN (bit 28) in addition to
     TYPE(2), FLLEN, STEPNUM(4), STEPLENGTH(ssc_steplen) and STEPSIZE(ssc_stepsize). Because no driver has run this, whether the
     resulting modulation is within the DisplayPort or HDMI limits is untested (Open gaps, hardware tests).

### 12.8 Display interrupts and hotplug

Display interrupts hang off bit 16 of the Gen11 master register. Handling: read DISPLAY_INT_CTL (0x44200), write 0 to it, service the
pending groups (pipe, port, misc, hotplug, PCH) using the Gen8-style ISR/IMR/IIR/IER quadruples of the common document, then write
bit 31 to re-enable.

New in Gen11 is the hotplug group for Type-C ports:

| Register | Fields |
|---|---|
| 0x44470/74/78/7C DE_HPD ISR/IMR/IIR/IER | bits 16 + n: Type-C hotplug on Type-C port n (0-based); bits n: Thunderbolt hotplug on port n |
| 0x44030 TBT_HOTPLUG_CTL, 0x44038 TC_HOTPLUG_CTL | one nibble per port: bit 3 enable, bit 1 long pulse detected, bit 0 short pulse detected (write 1 to clear the status bits) |
| 0xC4030 SHOTPLUG_CTL_DDI (PCH) | one nibble per combo port (A, B, C, D): bit 3 enable, bits 1:0 status (1 short, 2 long) |
| 0xC4034 SHOTPLUG_CTL_TC (PCH) | one nibble per Type-C port: bit 3 enable, bit 1 long, bit 0 short |
| 0xC4038 SHPD_FILTER_CNT (PCH) | glitch filter: the reference writes 0xF8 (250 microseconds) for the Ice Point family, so that short pulses (DisplayPort IRQ) are seen; 0x1D9 (500 microseconds adjusted) is the older Cannon Point value |
| South interrupt bits (SDE IIR at 0xC4008) | bits 16 + n combo port n hotplug, bits 24 + n Type-C port n hotplug, bit 23 GMBUS |

To enable hotplug: unmask and enable the wanted bits in DE_HPD and the south interrupt registers, write the filter count, then set the
enable bit of every used nibble in the four control registers. On an interrupt read the control register, write the value back to clear
the latched pulse bits, and classify each port's event as long (connect/disconnect) or short (DisplayPort IRQ).

## 13. Video and other engines

Command layouts: [Gen11IceLake.VideoCommands.md](Gen11IceLake.VideoCommands.md).

- **VCS (VDBOX)**: MFX pipeline for AVC, MPEG-2, VC-1, JPEG and VP8 decode and AVC/MPEG-2/JPEG/VP8 encode (PAK); HCP pipeline for
  HEVC and VP9 decode and encode, including 10-bit and, new in Gen11, HEVC 4:2:2/4:4:4 and VP9 4:4:4; VDEnc low-power encoder for AVC,
  HEVC and VP9; HuC commands (HUC_PIPE_MODE_SELECT, HUC_IMEM_STATE, HUC_DMEM_STATE, HUC_VIRTUAL_ADDR_STATE, HUC_STREAM_OBJECT,
  HUC_START) to run firmware kernels for bitrate control and bitstream preparation. A frame is programmed as: pipe mode select,
  surface state, pipe buffer addresses, indirect object base addresses, picture state, per-slice state and objects, then a flush
  (MI_FLUSH_DW with the video pipeline cache invalidate bit) and optionally MFX_WAIT between pipeline switches.
- Ice Lake has two VDBOXes (VCS0, VCS2); a context may be load-balanced across them, but only a VDBOX with SFC access (VCS0 when both
  are present) can use the scaler, and HEVC/VP9 state is not shared between boxes.
- **VECS (VEBOX)**: denoise, deinterlace, colour processing (VEBOX_STATE, VEBOX_DNDI_STATE, VEBOX_IECP_STATE, VEB_DI_IECP), optional
  SFC output stage (SFC_STATE, SFC_AVS_STATE and coefficient tables, SFC_FRAME_START, SFC_LOCK).
- **SFC** is one unit shared between VDBOX and VEBOX; whichever engine issues SFC_LOCK owns it. This matters for reset (15.5).
- Engine-specific flush: MI_FLUSH_DW (post-sync write to the status page with the store-data-index bit for GGTT writes).
- Non-render context images are 2 pages and use the layout of section 10.2.

The programming model for each codec, taken from Intel's media driver (the reference for video on this generation), is in
[Gen11IceLake.Video.md](Gen11IceLake.Video.md): the command order for HEVC, VP9, AVC, MPEG-2, JPEG, VC-1 and VP8 decode, the HuC
short-to-long conversion and bitrate-control kernels with their descriptors and status bits, the outlines of HEVC/AVC/VP9 VDEnc
encode and of VEBOX with SFC, the status registers read after each frame, the size formula of every HCP scratch buffer, the
row-store cache placement, the relative-MMIO convention that lets one batch run on either VDBOX, and the two-VDBOX scalable decode.
What to put into each field from a bitstream follows the codec specifications.

## 14. Interrupts

### 14.1 Topology

One MSI. The master register GFX_MSTR_IRQ (0x190010) summarises: GT bank 0 (bit 0), GT bank 1 (bit 1), display (bit 16), GU_MISC
(bit 29), PCU (bit 30). GT sources are identified through a selector/identity pair per bank rather than by one IIR per engine.
Registers are in section 5.3.

### 14.2 Reset and enable

Reset (at load, before suspend):

1. Write 0 to 0x190010 (master disable).
2. Write 0 to all enable registers 0x190030-0x190044 and 0xFFFFFFFF to all mask registers 0x190090-0x1900F4.
3. PMINTRMSK (0xA168) = 0xFFFFFFFF.
4. Reset the display, GU_MISC and PCU quadruples: IMR = 0xFFFFFFFF, IER = 0, IIR = 0xFFFFFFFF twice.

Enable (execlists submission):

1. `irqs` = user interrupt (bit 0) | CS master error (bit 3) | context switch (bit 8) | wait on semaphore (bit 11) = 0x0909.
2. 0x190030 = `irqs << 16 | irqs`; 0x190034 = `irqs << 16 | irqs`.
3. Masks: 0x190090 = `~(irqs << 16)`; 0x1900A0 = `~(irqs << 16)`; 0x1900A8, 0x1900AC and 0x1900D0 = `~(irqs | irqs << 16)`. Engine
   interrupts are left unmasked permanently on Gen11: masking and unmasking them on demand would need forcewake and prevents RC6.
4. 0x19003C = 0 and 0x1900EC = 0xFFFFFFFF (frequency events are enabled on demand, see 15.2).
5. 0x190038 = 0, 0x1900E8 = 0xFFFFFFFF unless the GuC is used.
6. GU_MISC: IER and IMR for bit 27 if the ACPI OpRegion is used. Display as in the common document.
7. Write `1 << 31` to 0x190010.

### 14.3 Handler

1. Write 0 to the master register, then read it. If it reads 0: write `1 << 31` back and return "not ours".
2. For bank 0 and 1, if the master's GT bit for that bank is set:
   a. Read GT_INTR_DW(bank).
   b. For each set bit: write `1 << bit` to the selector of that bank; poll the identity register until bit 31 (valid) is set (up to
      about 100 microseconds); write `1 << 31` to the identity register to acknowledge; decode class (bits 18:16), instance
      (bits 25:20) and the interrupt bits (15:0); queue the event.
   c. Write the value read in (a) back to GT_INTR_DW(bank) to clear it.
3. If bit 16 is set: handle display interrupts (12.8).
4. If bit 29 is set: read GU_MISC IIR, write it back; bit 27 is the OpRegion event.
5. Write `1 << 31` to the master register.
6. Outside the hard interrupt context, dispatch: class 0-3 to the engine of that class and instance (bit 8: process the CSB; bit 0:
   wake waiters on request completion; bit 3: read the engine's EIR/ESR, report a hang and reset the engine); class 4 instance 0 to the
   GuC, instance 1 to the frequency logic.

To clear one stale source without the handler (for example before enabling GuC or RPS interrupts): if its bit is set in GT_INTR_DW,
perform steps 2b and then write that single bit to GT_INTR_DW.

## 15. Power, clocks, thermal, reset

### 15.1 RC6 (render standby)

With all forcewake domains held:

1. RC_CONTROL (0xA090) = 0.
2. RC6_WAKE_RATE_LIMIT (0xA09C) = `54 << 16 | 85`; MEDIA_WAKE_RATE_LIMIT (0xA0A0) = 150.
3. RC_EVALUATION_INTERVAL (0xA0A8) = 125000; RC_IDLE_HYSTERSIS (0xA0AC) = 25.
4. For every engine: MAX_IDLE (base + 0x54) = 10. GuC max idle count register (0xC3E4) = 10.
5. RC_SLEEP (0xA0B0) = 0; RC6_THRESHOLD (0xA0B8) = 50000 (the RC timers count 1.28 microsecond units: the GT enters RC6 when it was
   idle for 50000 of the 125000 units of an evaluation interval).
6. MEDIA_PG_IDLE_HYSTERESIS (0xA0C4) = 60; RENDER_PG_IDLE_HYSTERESIS (0xA0C8) = 60.
7. RC_CONTROL = bit 31 (hardware control) | bit 18 (RC6 enable) | bit 27 (evaluation interval mode) = 0x88040000.
8. PG_ENABLE (0xA210) = render (bit 0) | media (bit 1) | media sampler (bit 2) power gating = 0x7.

RC6 must not be enabled if the firmware has not set up the RC6 context location; a driver may check that RC6 residency (0x138108)
advances. When the driver wants the GT to fall asleep immediately on idle ("park"): RC_CONTROL = bit 18 only (software mode) and
RC_STATE (0xA094) = `4 << 16`. RC6 residency in microseconds = counter x 1.28.

### 15.2 RPS (frequency scaling)

Frequencies are in units of 50/3 MHz (16.67 MHz). Limits: read RP_STATE_CAP (0x145998): RP0 = bits 7:0, RPn = bits 23:16, each in 50 MHz
units, multiply by 3 to get register units; RP1/efficient = bits 15:8 of 0x145EF0 times 3, or from PCODE command 0x1A (reply bits
15:8, times 3).

Set a frequency: write `value << 23` to RPNSWREQ (0xA008). Read the current one: RPSTAT1 (0xA01C) bits 31:23.

Hardware-assisted autotuning (optional; a simple driver can pin a frequency or switch between RPn when idle and RP0 when busy):

1. RP_IDLE_HYSTERSIS (0xA070) = 10.
2. Choose a power mode and program evaluation intervals (EI) and thresholds. The table values are microseconds as the reference
   driver converts them (value x 1000 ns; a comment there says the hardware's effective unit is closer to 1.28 microseconds). The
   registers count in units of 16 timestamp ticks: register value = ceil(ns x timestamp frequency / 10^9 / 16), using the
   frequency of section 7.2 steps 1-2. Threshold nanoseconds = EI x percentage x 10.

   | Mode | Up EI | Down EI |
   |---|---|---|
   | Low power (running near the minimum) | 16000 | 32000 |
   | Between | 13000 | 32000 |
   | High power (running near the maximum) | 10000 | 32000 |

   Up threshold = 95 % of the up EI, down threshold = 85 % of the down EI (the reference driver's defaults, the same in all three
   modes). Registers: RP_UP_EI 0xA068, RP_UP_THRESHOLD 0xA02C, RP_DOWN_EI 0xA06C, RP_DOWN_THRESHOLD 0xA030.
3. RP_CONTROL (0xA024) = `2 << 9 | 1 << 8 | 1 << 7 | 2 << 3 | 2 << 0` = 0x592.
4. RP_INTERRUPT_LIMITS (0xA014) = `max << 23`, plus `min << 14` when the current frequency is at the minimum.
5. Enable events: on Gen9 and later the reference driver uses only up threshold (bit 5) and down threshold (bit 4); RP_DOWN_TIMEOUT
   is not programmed and the down-timeout event is not used. Set those bits shifted left by 16 in the GPM enable register 0x19003C
   and clear them in the GPM mask register 0x1900EC. In PMINTRMSK (written as a mask: a set bit blocks the event) unmask up
   threshold only while the request is below the maximum, and down threshold only while it is above the minimum.
6. On an up-threshold event raise the request (doubling the step each consecutive time), on a down-threshold event lower it;
   reprogram limits, thresholds and PMINTRMSK after each change.

When the GT goes idle request the efficient or minimum frequency and mask the events.

Ring (LLC) frequency table: every Gen11 part shares the LLC with the CPU, and after RPS is set up the reference driver programs the
PCODE minimum-frequency table once. For each GPU frequency `f` in 50 MHz units from the maximum down to the minimum (RP0 and RPn
from RP_STATE_CAP), send PCODE command 0x08 (write) with DATA0 = `f | f << 16`: bits 7:0 GPU ratio, bits 15:8 IA (CPU) ratio left
at 0 for the CPU frequency driver to choose, bits 23:16 ring ratio, which on Gen9 and later equals the GPU ratio with no floor.

### 15.3 Clocks

Timestamp clock: section 7.2. The CD clock and display PLLs: section 12. There is no driver-programmed PLL for the GT itself: the
power controller runs it at the requested ratio.

### 15.4 Slice, subslice and EU power gating

R_PWR_CLK_STATE (render context image dword 0x43, register 0x20C8): bit 31 enable, bit 18 slice count request enable with the count in
bits 17:12, bit 11 subslice count request enable with the count in bits 10:8, bits 7:4 maximum EUs per subslice, bits 3:0 minimum EUs
per subslice. Value 0 means "no request: everything on".

Gen11 peculiarity: the hardware describes the 8 subslices internally as 2 slices of 4. To request `n` subslices of the single slice:
if `n` is greater than min(4, enabled subslices / 2), `n` must be even and the request is "2 slices, no subslice count" (bits: enable,
slice enable, slice count 2); otherwise "1 slice, n subslices". EU limits are filled in when EU gating is used (min = max = wanted
count). The only sanctioned use is media (VME) workloads that need 4 subslices; changing the configuration of a running context
requires rewriting the context image register value while the context is not executing.

### 15.5 Reset

Engine reset (execlists), with forcewake held:

1. Stop the engine from fetching: masked set "stop ring" in MI_MODE (`0x01000100`) and wait for the "idle" bit 9 (up to 1 ms); proceed
   even if it does not idle.
2. Request reset readiness in RESET_CTL (base + 0xD0): if bit 2 (catastrophic error) is set, write `0x00040004` and wait for bit 2 to
   clear; otherwise, unless bit 1 (ready) is already set, write `0x00010001` and wait for bit 1. Either wait is a busy poll of up to
   700 microseconds; on timeout the reference logs an error and goes on with the reset. The published register reference (ICL
   PRM Vol 2c, "Reset Control Register") defines only bits 0 (request) and 1 (ready) and marks bit 2 reserved; Linux tests and clears
   bit 2 as a catastrophic-error flag on every generation from Gen8. Mainline follows Linux; a driver that does the same loses
   nothing when the bit is never set. The PRM does add a programming note that fits Linux's branch: when recovering from a
   catastrophic (CAT) error, do not perform the request/ready handshake. The PRM also allows software to withdraw a request by
   writing bit 0 back to 0, after which the engine continues.
3. SFC interlock, for a VDBOX with SFC access and for the VEBOX, because an SFC in use by the engine being reset must be reset with it:
   - VDBOX: if bit 0 of SFC_LOCK_STATUS (base + 0x890) is clear, nothing to do. Otherwise set bit 0 of SFC_FORCED_LOCK (base + 0x88C),
     wait up to 1 ms for bit 1 of SFC_LOCK_STATUS (acknowledge). If bit 0 (usage) is now clear the SFC was released: reset the engine
     alone. If it is still set and the acknowledge timed out, the engine reset fails (fall back to a full GT reset). Otherwise add
     the SFC reset bit `1 << (17 + instance / 2)` to the reset mask. Only VDBOXes whose bit is set in the SFC access fuse
     (section 7.3) take part.
   - VEBOX: the same with SFC_USAGE (base + 0x2014), SFC_FORCED_LOCK (base + 0x201C), SFC_LOCK_ACK (base + 0x2018) and reset bit
     `1 << (17 + instance)`.
4. Write the reset mask to GDRST (0x941C) and wait until the written bits read 0 (the reference waits up to 2 ms busy-polling, and
   does the whole write-and-wait twice because on Jasper Lake the engine state can change late), then wait 50 microseconds.

   | GDRST bit | Domain |
   |---|---|
   | 0 | full GT |
   | 1 | render |
   | 2 | blitter |
   | 3 | GuC |
   | 5 + n | VDBOX n (n = 0..7) |
   | 13 + n | VEBOX n (n = 0..3) |
   | 17 + n | SFC n (n = 0..3) |

5. Clear the forced-lock bits set in step 3 and the reset request: write `0x00010000` to RESET_CTL.
6. Re-initialise the engine (section 7.4 steps 2-8), reapply its workarounds and whitelist, reset the CSB pointers, fix the guilty
   context's image and resubmit.

Full GT reset: stop all engines as in steps 1-2, write 1 to GDRST and wait for it to clear; if the GuC firmware was loaded it is lost
and must be reloaded. Afterwards redo the GT workarounds, MOCS, PAT and every engine's initialisation; display state is unaffected.

### 15.6 Thermal

There is no GPU thermal register a graphics driver must service: throttling is done by the power controller. Package temperature and
power are exposed in the MCHBAR mirror (0x145978 temperature, 0x145930-0x1459A0 power units, energy and limits) for monitoring.

## 16. Quirks and workarounds

How to apply: each entry is a register, bits to clear, bits to set. For masked registers write `(mask << 16) | value`. GT and engine
lists are applied by MMIO (with forcewake, and steering for multicast registers a plain write suffices) at initialisation, after any
reset of the affected domain and on resume, and should be verified by reading back (`(read ^ expected) & mask == 0`) except where
noted. Context entries must be executed inside every context (section 16.3). Source: Linux `gt/intel_workarounds.c`.

### 16.1 GT list (all three platforms unless noted)

| Register | Change | Identifier / purpose |
|---|---|---|
| 0xFDC MCR_SELECTOR | clear bits 30:24, set default subslice << 24 | default steering (section 6.2) |
| 0x4B80 GACB_PERF_CTRL | clear bits 13:12 and 3:0, set bit 12 and bit 0 | WaModifyGamTlbPartitioning |
| 0xB43C LSN_UNSLCVC | set bits 7 and 9 | Wa_1405766107 |
| 0x4080 GAMW_ECO_DEV_RW_IA | set bit 7 | Wa_220166154 |
| 0x4AB8 GAMT_CHKN_BIT_REG | set bit 31 | Wa_1406463099 |
| 0x9434 UNSLICE_UNIT_LEVEL_CLKGATE | set bit 3 (VS unit) and bit 8 (HS unit) clock gate disable | Wa_1408615072, Wa_1407596294 |
| 0x94E4 UNSLICE_UNIT_LEVEL_CLKGATE2 | set bit 5 (PSD unit) | Wa_1407352427 |
| 0x9524 SUBSLICE_UNIT_LEVEL_CLKGATE (multicast) | set bit 16 (GW unit) | Wa_1406680159 |
| 0x94D4 SLICE_UNIT_LEVEL_CLKGATE | set bits 16 and 17 (L3 clock gate disables) | Wa_1607087056: Ice Lake always; Elkhart/Jasper Lake stepping A0 only |
| 0x9550 DFR_RATIO_EN_AND_CHICKEN (multicast) | clear bit 9 (DFR disable) | enables the sampler's dynamic frequency ratio power saving |

### 16.2 Engine lists

Render engine:

| Register | Change | Identifier / purpose |
|---|---|---|
| 0x2090 _3D_CHICKEN3 (masked) | set bit 5 | better antialiased line quality |
| 0xB004 GARBCNTL | set bits 27:22 | Wa_1405543622 |
| 0xB004 GARBCNTL | clear bits 6:0, set bit 0 | Wa_1604223664 |
| 0xB404 GLBLINVL | clear bits 11:5, set bit 5 | same |
| 0xB118 L3SQCREG4 (multicast) | set bit 6 | Wa_1405733216 |
| 0xB000 SARCHKMD | set bit 30 | Wa_1606682166 |
| 0xB140 SCRATCH2 (multicast) | clear bit 19 | Wa_1409178092 |
| 0x20D4 CSFE_CHICKEN1 (masked) | set bit 7 | enable 32 clip/cull plane mode |
| 0x20A0 FF_THREAD_MODE | set bit 19 (tessellation DOP gate disable) | Wa_1408767742, Wa_1605460711 |
| 0x20EC CS_DEBUG_MODE1 (masked) | set bit 1 (FF DOP clock gate disable) | Wa_22010271021 |
| 0x20E0 FF_SLICE_CS_CHICKEN1 (masked) | set bit 14 | per-context preemption granularity control |
| 0xE18C SAMPLER_MODE (masked, multicast) | set bit 0 | indirect state base address override for samplers |

Other engines have no workaround entries on Gen11.

### 16.3 Context list (render engine)

Emit in the first request of every render context: a flush (section 10.6 "invalidate"), `MI_LOAD_REGISTER_IMM` with a count of N
register/value pairs (masked registers with the mask in the value, others with the final value), `MI_NOOP`, and another flush.

| Register | Value / change | Identifier / purpose |
|---|---|---|
| 0x7034 L3CNTLREG | write the whole register as 0x00000200 (bit 9, error detection bank-hang mode disable; all other fields 0). User space then rewrites L3CNTLREG with its L3 configuration (section 11.2) | Wa_1406697149 (WaDisableBankHangMode) |
| 0xE5F4 HDC_MODE (masked, multicast) | set bit 4 (force non-coherent) | WaForceEnableNonCoherent |
| 0xE420 CACHE_MODE_SS (masked, multicast) | set bit 4 (float blend optimisation) | write-only register: do not verify |
| 0x2580 CS_CHICKEN1 (masked) | bits 2:1 = 1 (thread-group preemption): `0x00060002` | WaDisableGPGPUMidThreadPreemption |
| 0xE18C SAMPLER_MODE (masked, multicast) | set bit 5 | allow headerless sampler messages in preemptable contexts |
| 0x7020 FBC_RT_BASE | 0xFFFFFFFE | Wa_1604278689 (FBC render-tracking base to an address never rendered to, valid bit clear) |
| 0x7024 FBC_RT_BASE upper | 0xFFFFFFFF | same |
| 0xE48C ROW_CHICKEN4 (masked, multicast) | set bit 7 (disable pick 2nd EU) | Wa_1406306137 |
| 0x7000 CACHE_MODE_0 (masked) | set bit 15 | Elkhart/Jasper Lake only: disable repacking for compression |

### 16.4 Other quirks

- The forcewake acknowledge can be lost: implement the fallback of section 6.1.
- The CSB pointer reset write may be ignored: write it twice and verify (section 10.5).
- The GGTT must not be written through a write-combining mapping (section 4).
- Read-only PPGTT entries do not work (section 9.1).
- GDRST completion must be checked twice (Jasper Lake, section 15.5).
- Engine interrupts must stay unmasked for RC6 to be reachable (section 14.2).
- COMMON_SLICE_CHICKEN3 (0x7304) bit 13 "state cache perf fix disabled": Mesa's Vulkan driver writes it from the batch to make the
  render cache key use the binding table pointer as well as the index, but the Gen11 whitelist of the reference kernel does not
  contain the register (only Gen12's does), so on Gen11 the write is discarded and the render-target flush rule of section 11.5 applies.
- User-space workarounds: section 11.5. Workaround numbers Mesa lists for Ice Lake/Elkhart Lake without code that depends on them
  (the defect is avoided by construction or by a kernel entry above): 220579888, 220856683, 220981846, 1305770284, 1306055483,
  1406306137, 1406614636, 1406740894, 1406756463, 1406950495, 1407240128, 1407685933, 1408908852, 1604366864, 1805811773, 1806068545,
  1806230709, 2201039848, 2204296706, 14010013414, 22010893396 (Mesa `intel/dev/mesa_defs.json`).
- Display: Wa_14011294188 (Elkhart/Jasper Lake south clock gating, section 12.2), display workaround 1178 (AUX A/B, section 12.5).

## 17. Kernel-to-user interface

The reference stack splits the driver into a kernel part that owns the hardware (memory, contexts, submission, power, display) and
user-space parts that build batches. The kernel interface (Linux `include/uapi/drm/i915_drm.h`, DRM driver-private ioctls numbered
from DRM_COMMAND_BASE 0x40) is generic across generations and described in [MemoryAndSubmission.md](MemoryAndSubmission.md). The
operations a Gen11 user-space driver needs:

| Ioctl (number) | Purpose on Gen11 |
|---|---|
| GETPARAM (0x06) | chipset ID (4), revision (32), HAS_LLC (17), HAS_ALIASING_PPGTT (18: value 2 or more = full per-context PPGTT), HAS_EXEC_SOFTPIN (37), HAS_SCHEDULER (41), HAS_CONTEXT_ISOLATION (50), CS_TIMESTAMP_FREQUENCY (51), MMAP version (30) |
| QUERY (0x39) | topology (slice/subslice/EU masks: used for pixel-pipe hashing and thread counts), engine list (class, instance, capabilities such as SFC and HEVC on a VDBOX), perf configurations |
| GEM_CREATE (0x1B) / GEM_CREATE_EXT (0x3C), GEM_USERPTR (0x33) | allocate buffers |
| GEM_MMAP_OFFSET (0x24 with the extended structure), GEM_MMAP (0x1E) | CPU mappings: write-back for LLC-coherent buffers, write-combining for scan-out |
| GEM_SET_TILING (0x21), GEM_SET_CACHING (0x2F), GEM_MADVISE (0x26), GEM_BUSY (0x17), GEM_WAIT (0x2C) | buffer properties and synchronisation |
| GEM_VM_CREATE (0x3A) / GEM_VM_DESTROY (0x3B) | a PPGTT shared between the contexts of a process |
| GEM_CONTEXT_CREATE (0x2D, extended form), GEM_CONTEXT_DESTROY (0x2E) | hardware contexts; parameters: VM, engine map (for multiple VDBOXes and load balancing), priority, recoverable, persistence |
| GEM_CONTEXT_SETPARAM / GETPARAM (0x35 / 0x34) | includes I915_CONTEXT_PARAM_SSEU (0x7): per-context slice/subslice/EU request for the render engine, which the kernel accepts on Gen11 only, and only as a reduction to the VME-friendly configuration |
| GEM_EXECBUFFER2 (0x29) | submit: buffer list with soft-pinned PPGTT addresses (no relocations), batch offset and length, engine selector, fences in and out |
| GET_RESET_STATS (0x32) | detect that a context was guilty or innocent in a reset |
| REG_READ (0x31) | read the render timestamp register (0x2358) for timestamp queries |
| PERF_OPEN (0x36), PERF_ADD_CONFIG (0x37), PERF_REMOVE_CONFIG (0x38) | OA metrics |

What crosses the boundary: user space chooses all PPGTT addresses (softpin) and tells the kernel which buffers a batch uses; the kernel
binds them, adds its flushes, the breadcrumb and the context workarounds, and schedules. Registers user space may write from batches
are limited to the whitelist (section 10.7); statistics registers are read with MI_STORE_REGISTER_MEM.

Observability (OA) on Gen11 (`i915_perf.c`): OA unit registers 0x2B00 (control: bit 0 counter enable, bit 1 specific-context enable,
bits 4:2 report format), 0x2B08 status, 0x2B0C head, 0x2B10 tail, 0x2B14 buffer (bit 0: GGTT), 0x2360 OACTXCONTROL (bit 0 counter
resume, bit 1 timer enable, bits 7:2 timer period exponent). OACTXCONTROL is in the render context image at dword 0x124 and the
flex-EU counter selection registers (0xE458, 0xE558, 0xE658, 0xE758, 0xE45C, 0xE55C, 0xE65C) start at dword 0x78E. Metric sets
are programmed through mux registers that user space supplies; besides the Gen7/8 ranges Gen11 allows 0x91C8-0x91DC. The signal
network must be enabled with bit 9 of RPM_CONFIG1 (0xD04) while OA runs and cleared afterwards. While an OA stream is open the kernel
forces every context to a fixed slice/subslice configuration (half of the subslices, one slice) so that counters are comparable.

## 18. Implementation checklist

1. PCI probe, BAR 0 mapping, 39-bit DMA mask, MSI.
2. Forcewake (with fallback) and the range table; register accessors that take the right domain.
3. Fuse readout, engine list, topology; MCR default steering.
4. Interrupt tree reset; handler with selector/identity decoding.
5. GGTT probe and clear, stolen memory accounting, PAT, scratch pages; PPGTT (4-level) allocation, 2 MiB/64 KiB pages optional.
6. GT workarounds, engine workarounds, whitelists, MOCS (per engine and L3).
7. Context images (layouts of 10.2; render image size checked against CXT_SIZE), default-state capture for the render engine with
   restore inhibited on the first run, context workarounds. Zero CTX_TIMESTAMP in every new image.
8. Execlists: ELSQ submission, CSB processing, breadcrumbs, user interrupts; then preemption and timeslicing.
9. Engine reset and full reset including the SFC interlock; hang detection.
10. RC6, then RPS; PCODE mailbox. Measure the CS and context timestamp rates once at start-up (7.2) instead of trusting a constant.
11. Display: core init, combo PHYs, power wells, CD clock, combo PLLs, DDI on ports A/B, then hotplug; Type-C last.
12. User-space driver: context initialisation (11.4), the Gen11 draw rules (11.5), pixel hashing, L3 configuration, MOCS use.
13. Blitter: MI_FLUSH_DW discipline, BCS_SWCTRL for Tile-Y, XY_FAST_COPY_BLT rules ([Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md)).
14. Video engines and SFC: relative MMIO, status registers, scratch buffers, per-codec order
    ([Gen11IceLake.Video.md](Gen11IceLake.Video.md)); GuC/HuC only if HEVC short-format decode or VDEnc bitrate control is needed.
15. OA/perf.
16. Check the access type and reset value of every register the driver writes against
    [Gen11IceLake.RegisterAccess.md](Gen11IceLake.RegisterAccess.md) (masked, read-only and lock bits).

Minimal path to first triangle: steps 1-8 with a single context per engine, no preemption, no RC6/RPS (leave the firmware's
frequency), firmware-configured display.

## 19. Open gaps

Closed since the previous revision, with where the answer now is: register access types and reset values
([Gen11IceLake.RegisterAccess.md](Gen11IceLake.RegisterAccess.md), from ICL PRM Vol 2c); which listed registers exist on Gen11 (the
same companion is the PRM's own list; display registers are in [Gen11IceLake.Display.md](Gen11IceLake.Display.md) and
[DisplaySkylakeAndLater.Registers.md](DisplaySkylakeAndLater.Registers.md)); the display topics that belong to the common document
(table at the start of section 12); blitter command layouts, including XY_FULL_MONO_PATTERN_BLT and XY_MONO_PAT_FIXED_BLT from the
Gen11 (Lakefield) command reference, and BLIT_CCTL (section 11.8 and [Gen11IceLake.Blitter.md](Gen11IceLake.Blitter.md)); the
encoding of the chroma-key transparency range mode (Blitter companion 5.3, from the 965 PRM); MG PLL spread-spectrum formulas
(12.7 step 8); codec programming ([Gen11IceLake.Video.md](Gen11IceLake.Video.md)); GuC submission on Gen11 (section 8); the render
context image beyond the ring context (10.2: opaque by the PRM's design, sizes from CXT_SIZE and CXT_EL_OFFSET); Mesa's timestamp
frequency (7.2: it uses the kernel's value).

### Not needed by a driver

Hardware or firmware internals that a driver works without; recorded so that nobody searches for them again.

- **MOCS entry used by XY_FAST_COPY_BLT on Gen11.** BLIT_CCTL does not exist on this generation (11.8) and no source says which
  entry of the blitter MOCS table (0xCC00, section 9.4) a fast copy applies. A driver does not need to know: it programs all 64
  entries of that table, the unlisted ones with the values of index 1, as Linux does, so every possible choice is a defined entry.
- **Units of CXT_EL_OFFSET's ring context size (5) and CSFE context size (6).** ICL PRM Vol 8 gives the ring context as five
  cache lines, which matches the value if the unit is a cache line; the register entry itself does not say (10.2). The register must not be written and a driver allocates the reference driver's page
  counts, so it never uses these values.
- **Encoder internals.** The HuC kernels' DMEM structures are firmware ABI defined by the media driver's per-kernel structures
  (copied from there, not from hardware documentation); the rate-control and mode-decision algorithms are inside the firmware and the
  VDEnc hardware; status-register bits beyond those in the Video companion are given by no source read and the media driver does not
  read them.
- **The bit patterns of the ten fixed blitter patterns** (XY_MONO_PAT_FIXED_BLT, Blitter companion 5.8): no manual prints them; a
  driver that needs a given pattern sends it explicitly with XY_MONO_PAT_BLT.
- **Identity of device 0x8A70.** Searched: Linux and igt-gpu-tools ID lists (Ice Lake with port F), xf86-video-intel
  (`src/intel_module.c` calls it "HD Graphics"), Mesa `include/pci_ids/iris_pci_ids.h`, mesa-amber `include/pci_ids/i965_pci_ids.h`,
  intel-media-driver `media_sysinfo_g11.cpp`, intel-vaapi-driver, compute-runtime (absent from all but the first three). No source
  gives its GT level, EU count or L3 banks or names the product. A driver handles it like any other Ice Lake ID and takes the
  topology from the fuses (7.3); hardware test 2 records what a real part reports.

### Needs a hardware test

Each of these has documented or reference-driver behaviour to compare against; only a run on the device settles it.

1. **CTX_TIMESTAMP and TIMESTAMP rates** (7.2). Expected, by source: TIMESTAMP at the CTC_MODE/RPM_CONFIG0 frequency of steps 1-2;
   CTX_TIMESTAMP at 13.75 MHz (Linux), 12.5 MHz (igt) or TIMESTAMP / 8 (ICL PRM Vol 2c). Test: on each of Ice Lake, Elkhart Lake
   and Jasper Lake, read RPM_CONFIG0 and CTC_MODE, then run a batch that stores TIMESTAMP and CTX_TIMESTAMP (MI_STORE_REGISTER_MEM)
   before and after an MI_SEMAPHORE_WAIT released by the CPU after a delay measured with the CPU's TSC; divide the deltas.
2. **Device 0x8A70 topology.** On a device with that ID read GT_SLICE_ENABLE (0x9138), GT_SUBSLICE_DISABLE (0x913C), EU_DISABLE
   (0x9134), MIRROR_FUSE3 (0x9118) and GT_VEBOX_VDBOX_DISABLE (0x9140) and record the GT level they imply.
3. **PCODE request spacing and the RPS down-timeout event.** The Ice Lake PRM published in the open omits the RPS registers at
   0xA000-0xA2FF; it lists GTDRIVER_MAILBOX_INTERFACE (0x138124) and GTDRIVER_MAILBOX_DATA1 (0x13812C) without fields or commands
   (the data register at 0x138128 has no entry), and GTDRIVER_P2G_EVENTS (0x138160, write 1 to clear), through which PCODE can raise
   an interrupt when a mailbox command completes once that is enabled through the mailbox; the enabling command is not given and
   Linux polls instead. Linux's retry loop and its choice not to use the down-timeout event (15.2) are policy. Test: issue mailbox
   requests back to back with decreasing gaps and record when the busy bit stays set or the reply is an error; program
   RP_DOWN_TIMEOUT and enable only the down-timeout event (bit 6 in the GPM enable register) while the GPU idles, and see whether
   the interrupt arrives.
4. **MG PLL with spread spectrum** (12.7 step 8). The formulas are those of the reference driver, which never enables them. Program
   a DP or HDMI port with SSC enabled using the formulas, check PLL lock, then measure the modulation on the lanes with a scope or a
   DP/HDMI analyser against the specification limits (DP: down-spread 0.5 % at 30-33 kHz).
5. **XY_FAST_COPY_BLT with Tile-X** on Gen11. igt's `lib/intel_cmds_info.c` (gen11 table) lists no Tile-X for fast copy; the Linux
   blit self-test treats Tile-X as supported before Gen12; SKL Vol 2a and the Gen11 LKF Vol 2a give Tile-X an encoding. Mainline
   copies only linear buffers. Until tested, use XY_SRC_COPY_BLT for Tile-X. Test: copy a Tile-X surface to linear with fast copy
   and compare with an XY_SRC_COPY_BLT copy.
6. **Chroma-key transparency range mode on Gen11** (Blitter companion 5.3). The encoding is the Gen4 one (965 PRM); the Gen9-Gen11
   manuals keep the field but print no values. Test: blit a ramp with DW10/DW11 bracketing part of it for each of the eight values
   and compare the pixels kept with the table.
7. **Wa_1209644611 boundary**: fast copies of 3 and 7 rows (height mod 4 = 3, height <= 8) against other heights, to confirm the
   corruption the workaround avoids and that larger heights are safe.
8. **RESET_CTL bit 2** (15.5): whether the bit ever reads set on Gen11 (PRM: reserved; Linux: catastrophic error). Force an engine
   hang with a bad batch address and read RESET_CTL before the reset request.
9. **Everything else.** No sequence in this document has been run on Gen11 hardware by this project; they are those of the
   reference drivers at the commits in section 2 and of Intel's PRMs. Bring-up should follow section 18 and compare each step's
   register reads with the reset values in the RegisterAccess companion.
