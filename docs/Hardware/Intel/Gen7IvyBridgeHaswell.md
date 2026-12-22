# Intel Gen7 and Gen7.5 graphics: Ivy Bridge, Bay Trail, Haswell

## 1. Scope and identification

This document covers the Intel integrated graphics processors of generation 7 (Ivy Bridge and the Bay Trail / Valleyview system on
chip) and generation 7.5 (Haswell): the render, video, blitter and (Haswell) video-enhancement engines, their memory management,
command submission, power management and interrupts. The display engine, the generic kernel-to-user memory interface and the execution
unit instruction set are in their own documents; this one gives only what is specific to these chips and links to the rest:

- [DisplayLegacy.md](DisplayLegacy.md): display planes, pipes, ports, PCH, Bay Trail DPIO, Haswell DDI.
- [MemoryAndSubmission.md](MemoryAndSubmission.md): the buffer-object, execbuffer and context interface shared by all generations.
- [ExecutionUnitIsa.md](ExecutionUnitIsa.md): the shader/kernel instruction encoding.
- [Gen6SandyBridge.md](Gen6SandyBridge.md) and [Gen8Broadwell.md](Gen8Broadwell.md): the neighbouring generations.

Companion files of this document (generated tables):

- [Gen7IvyBridgeHaswell.Commands.md](Gen7IvyBridgeHaswell.Commands.md): bit-level layout of every MI, 3D and GPGPU/media-pipeline
  command, every indirect state structure and every command-visible register.
- [Gen7IvyBridgeHaswell.MediaCommands.md](Gen7IvyBridgeHaswell.MediaCommands.md): MFX (video codec) command layouts.
- [Gen7IvyBridgeHaswell.Registers.md](Gen7IvyBridgeHaswell.Registers.md): MMIO register, bit, mailbox and sideband constants, and the
  command parser tables.
- [Gen7IvyBridgeHaswell.GoldenState.md](Gen7IvyBridgeHaswell.GoldenState.md): the golden render state batch and the residual-clear
  kernels.
- [Gen7IvyBridgeHaswell.Formats.md](Gen7IvyBridgeHaswell.Formats.md): surface format values and what each of the three chips can do
  with each format, including chroma key, colour processing and each format's channel layout.
- [Gen7IvyBridgeHaswell.Video.md](Gen7IvyBridgeHaswell.Video.md): decode and encode sequences, scratch buffers and values for the
  video engine, and the Haswell VEBOX commands and state tables (partly generated).
- [Gen7IvyBridgeHaswell.PerfCounters.md](Gen7IvyBridgeHaswell.PerfCounters.md): the Haswell OA metric sets (register lists and
  counter equations).

### PCI identification

All devices are PCI class 0x0300 (VGA) or 0x0380, vendor 0x8086, bus 0 device 2 function 0. "GT" is the size tier of the render
engine.

| Family | Tier | Device IDs | Marketing names |
|---|---|---|---|
| Ivy Bridge mobile | GT1 | 0x0156 | HD Graphics 2500 |
| Ivy Bridge mobile | GT2 | 0x0166 | HD Graphics 4000 |
| Ivy Bridge desktop/server | GT1 | 0x0152, 0x015a | HD Graphics 2500 |
| Ivy Bridge desktop/server | GT2 | 0x0162, 0x016a | HD Graphics 4000 / P4000 |
| Bay Trail (Valleyview) | one tier | 0x0f30, 0x0f31, 0x0f32, 0x0f33, 0x0155, 0x0157 | HD Graphics (Atom/Celeron/Pentium) |
| Haswell desktop/mobile | GT1 | 0x0402, 0x0406, 0x040a, 0x040b, 0x040e | HD Graphics |
| Haswell desktop/mobile | GT2 | 0x0412, 0x0416, 0x041a, 0x041b, 0x041e | HD Graphics 4600 / P4600 |
| Haswell desktop/mobile | GT3 | 0x0422, 0x0426, 0x042a, 0x042b, 0x042e | HD Graphics 5000 |
| Haswell ULT/ULX | GT1 | 0x0a02, 0x0a06, 0x0a0a, 0x0a0b, 0x0a0e | HD Graphics |
| Haswell ULT/ULX | GT2 | 0x0a12, 0x0a16, 0x0a1a, 0x0a1b, 0x0a1e | HD Graphics 4200 / 4400 |
| Haswell ULT/ULX | GT3 | 0x0a22, 0x0a26, 0x0a2a, 0x0a2b, 0x0a2e | HD Graphics 5000, Iris 5100 |
| Haswell SDV | GT1/GT2/GT3 | 0x0c02.., 0x0c12.., 0x0c22.. (same low-nibble set 2, 6, a, b, e) | development vehicles |
| Haswell CRW (eDRAM) | GT1/GT2/GT3 | 0x0d02.., 0x0d12.., 0x0d22.. (same low-nibble set) | Iris Pro 5200 (GT3 with eDRAM) |

Rules to derive the variant from a Haswell ID: bits 7:4 of the device ID give the tier (0 = GT1, 1 = GT2, 2 = GT3); the high byte
gives the package (0x04 standard, 0x0a ULT, with low nibble 0xe = ULX, 0x0c SDV, 0x0d CRW). The Linux list contains 0x0f30 to 0x0f33
for Bay Trail; the Mesa list additionally has 0x0155 and 0x0157 (`include/pci_ids/crocus_pci_ids.h`).

One board-specific match must be tested before the generic table: device 0x016a with subsystem vendor 0x152d and subsystem device
0x8990 (a Quanta transcode server board) is an Ivy Bridge GT2 that has no display outputs.

The detailed stepping is not needed: no workaround in this document depends on the PCI revision.

### Feature summary

| Property | Ivy Bridge | Bay Trail | Haswell |
|---|---|---|---|
| Graphics generation | 7 | 7 | 7.5 |
| Engines | render, video (BSD), blitter | render, video, blitter | render, video, blitter, video enhancement (VEBOX) |
| Shared last-level cache with CPU (LLC) | yes | no (snooped memory) | yes; CRW parts add eDRAM (L4) |
| GGTT entries coherent without a flush register write | yes | no | yes |
| Per-process address space | aliasing PPGTT, 31 bits | same | same |
| DMA address width | 40 bits | 40 bits | 40 bits |
| RC6 states | RC6, RC6p (deep) | RC6 only | RC6 only |
| Dynamic frequency (RPS/turbo) | MMIO + pcode | Punit over sideband | MMIO + pcode |
| L3 parity error reporting and remapping | yes (1 slice) | no | yes (GT3 has 2 slices) |
| Single-engine reset | yes | yes | yes |
| Firmware blobs needed | none | none | none |

Sources: `linux/include/drm/intel/pciids.h`, `linux/drivers/gpu/drm/i915/i915_pci.c`, `mesa/include/pci_ids/crocus_pci_ids.h`,
`mesa/src/intel/dev/intel_device_info.c`.

## 2. Sources

Linux kernel, commit 21eda3ea (7.4-rc7), under `drivers/gpu/drm/i915/` unless a full path is given:

| File | Used for |
|---|---|
| `i915_pci.c`, `include/drm/intel/pciids.h` | device IDs, per-family feature flags |
| `gt/intel_ring_submission.c`, `gt/intel_ring.c`, `gt/gen6_engine_cs.c`, `gt/gen7_renderclear.c` | ring bring-up, context switch, flush and breadcrumb sequences, residual clear |
| `gt/gen6_ppgtt.c`, `gt/intel_ggtt.c`, `gt/intel_gtt.c`, `gem/i915_gem_stolen.c` | page tables, PTE encodings, stolen memory |
| `intel_uncore.c`, `gt/intel_reset.c` | forcewake, GT FIFO, unclaimed-access detection, reset |
| `gt/intel_gt.c`, `gt/intel_workarounds.c`, `intel_clock_gating.c` | GT initialization, workarounds, clock gating |
| `gt/intel_rc6.c`, `gt/intel_rps.c`, `gt/intel_llc.c`, `intel_pcode.c`, `vlv_iosf_sb.c`, `vlv_suspend.c` | power states, frequency scaling, mailbox and sideband |
| `gt/intel_gt_irq.c`, `gt/intel_gt_pm_irq.c`, `i915_irq.c` | interrupts, L3 parity |
| `i915_cmd_parser.c` | batch scanning tables and register whitelists |
| `gt/gen7_renderstate.c`, `gt/ivb_clear_kernel.c`, `gt/hsw_clear_kernel.c`, `gt/intel_renderstate.c` | golden state and clear kernels |
| `gt/intel_engine_regs.h`, `gt/intel_gt_regs.h`, `i915_reg.h`, `gt/intel_gpu_commands.h`, `include/drm/intel/*.h` | register and command constants |
| `gt/intel_ggtt_fencing.c`, `gem/i915_gem_tiling.c` | fence registers and tiled-pitch limits |
| `display/vlv_clock.c`, `include/drm/intel/vlv_iosf_sb_regs.h` | Bay Trail clock derivation, Punit/CCK/NC register numbers |
| `i915_perf.c`, `i915_perf_oa_regs.h` | Haswell observation (OA) unit |
| `gem/i915_gem_execbuffer.c` | stream-output offset reset, secure batches |

Mesa, commit 3a97c266 (27.0.0-devel):

| File | Used for |
|---|---|
| `src/intel/genxml/gen70.xml`, `gen75.xml` (and the files they import) | command, structure and register layouts |
| `src/intel/dev/intel_device_info.c` | thread counts, URB limits, L3 bank counts |
| `src/gallium/drivers/crocus/crocus_state.c`, `crocus_query.c`, `crocus_pipe_control.c` | state programming order, PIPE_CONTROL rules, per-chip quirks |
| `src/intel/vulkan_hasvk/genX_state.c`, `gfx7_cmd_buffer.c`, `genX_cmd_buffer.c`, `anv_device.c` | second user of the same hardware (Vulkan), requirements on the kernel |
| `src/intel/common/intel_l3_config.c`, `intel_urb_config.c`, `intel_sample_positions.c` | L3 partition tables, URB allocation, sample positions |
| `src/intel/isl/isl_gfx7.c`, `isl.c` | surface layout, alignment, tiling and multisample rules, HiZ/MCS surface creation, MOCS values |
| `src/intel/isl/isl_format.c`, `isl_format_layout.csv`, `isl_surface_state.c` | format support table, auxiliary-surface and clear-colour fields |
| `src/intel/blorp/blorp_genX_exec_elk.h`, `blorp_clear.c`, `blorp.c` | HiZ operations, fast colour clear and resolve draws |
| `src/gallium/drivers/crocus/crocus_clear.c`, `crocus_resource.c`, `crocus_blt.c` | fast-clear conditions, auxiliary surface selection, blitter use |
| `src/intel/perf/oa-hsw.xml`, `gen_perf.py`, `intel_perf.c`, `intel_perf_setup.h` | Haswell OA metric sets, equation language, report accumulation |
| `src/intel/blorp/blorp_nir_builder.h`, `blorp_blit.c` | MCS clear and "all samples in slice 0" values |

Linux files read in addition to the table above: `i915_gpu_error.c` (error capture), `gt/intel_engine_heartbeat.c` (hang detection),
`i915_pmu.c` and `include/uapi/drm/i915_drm.h` (software counters, execbuffer flags), `i915_getparam.c` (resource streamer
parameter).

Other trees (each fact taken from them names its file where it is used):

| Tree and files | Used for |
|---|---|
| mesa-amber (Mesa's classic-driver branch): `src/intel/genxml/gen7.xml`, `gen75.xml`; `src/mesa/drivers/dri/i965/brw_blit.c`, `brw_defines.h` | the fault register layout; blitter command use on Gen6/7 |
| igt-gpu-tools: `tools/intel_l3_parity.c`, `tools/intel_gtt.c`, `lib/intel/genxml/` | L3 remap table format and Haswell parity injection; Haswell PTE address decoding; fault register layout |
| xf86-video-intel: `src/sna/sna_blt.c`, `kgem.c`, `sna_reg.h`, `sna_accel.c` | blitter opcodes, lengths, BCS_SWCTRL handling, the same-object copy quirk |
| libva: `va/va.h` | scan order of the AVC scaling lists (Video companion section 3) |
| intel-vaapi-driver: `src/gen7_mfd.c`, `gen75_mfd.c`, `i965_decoder_utils.c`, `gen7_mfc.c`, `gen75_mfc.c`, `gen6_mfc_common.c`, `gen7_vme.c`, `gen75_vpp_vebox.c`, `i965_defines.h`, `i965_device_info.c`, `intel_batchbuffer.c`, `i965_drv_video.c` | everything in [Gen7IvyBridgeHaswell.Video.md](Gen7IvyBridgeHaswell.Video.md) |

intel-media-driver supports Broadwell and later only and has nothing for these chips. The Intel PRMs for Ivy Bridge and Haswell
are published but could not be fetched from this environment.

Nothing here was verified against hardware.

## 3. Hardware overview

The GPU is a PCI function with one 4 MiB register BAR and one aperture BAR. It has no memory of its own: all memory is system RAM
mapped through page tables that the driver writes, plus a firmware-reserved "stolen" region below the top of low memory.

Functional blocks:

- **Global GTT (GGTT)**: one flat table of 32-bit page table entries in the upper half of BAR 0. It maps a 1 or 2 GiB graphics address
  space used by the display, by ring buffers, hardware status pages, context images and privileged batches. The first part of it is
  also reachable from the CPU through the aperture BAR.
- **Aliasing PPGTT**: a second, two-level 2 GiB address space whose page directory lives inside the GGTT's own table. All engines
  load its directory through per-engine registers, and unprivileged batches execute from it. There is one such space per context if
  the driver switches the directory on context switch (the hardware has only the per-engine directory register, no per-context slot).
- **Command streamers**, one per engine, each with a ring buffer described by four registers (TAIL, HEAD, START, CTL). The driver
  appends commands and advances TAIL; the engine executes up to TAIL. Batches are called from the ring with MI_BATCH_BUFFER_START.
  - Render (RCS, base 0x2000): 3D pipeline, media/GPGPU pipeline, logical context save/restore with MI_SET_CONTEXT.
  - Video (VCS or BSD, base 0x12000): MFX multi-format codec.
  - Blitter (BCS, base 0x22000): 2D XY blit commands.
  - Video enhancement (VECS, base 0x1a000, Haswell only): VEBOX.
- **3D pipeline**: vertex fetch, VS, HS, TE, DS, GS, stream output, clip, SF, WM/PS, output merger, with execution units (EUs)
  running the programmable stages. State is partly inline in commands and partly "indirect" structures addressed relative to five
  base addresses set by STATE_BASE_ADDRESS. A unified return buffer (URB) carries vertices between stages and holds push constants.
- **L3 cache** inside the GPU, partitioned by registers between the URB, shader constants, sampler data, the data cluster (shader
  memory access) and shared local memory. Ivy Bridge and Haswell report parity errors per row and let the driver remap bad rows.
- **GT power management**: a power well that must be held awake ("forcewake") to access most GT registers; RC6 render standby;
  RPS frequency scaling. On Ivy Bridge and Haswell the CPU package's power control unit ("pcode") is reached through a three-register
  mailbox; on Bay Trail the Punit and other units are reached through the IOSF sideband.

Execution resources per chip (from `intel_device_info.c`):

| Chip | EUs | Threads per EU | Slices x subslices | L3 banks | Max VS/HS/DS/GS threads | Max PS threads | Max compute threads |
|---|---|---|---|---|---|---|---|
| Ivy Bridge GT1 | 6 | 6 | 1 x 1 | 2 | 36 / 36 / 36 / 36 | 48 | 36 |
| Ivy Bridge GT2 | 12 | 8 | 1 x 1 | 4 | 128 / 128 / 128 / 128 | 172 | 64 |
| Bay Trail | 4 | 8 | 1 x 1 | 1 | 36 / 36 / 36 / 36 | 48 | 32 |
| Haswell GT1 | 10 | 7 | 1 x 1 | 2 | 70 / 70 / 70 / 70 | 102 | 70 |
| Haswell GT2 | 20 | 7 | 1 x 2 | 4 | 280 / 256 / 280 / 256 | 204 | 70 per subslice |
| Haswell GT3 | 40 | 7 | 2 x 2 | 8 | 280 / 256 / 280 / 256 | 408 | 70 per subslice |

The render engine's timestamp counter (RING_TIMESTAMP, base + 0x358) ticks at 12.5 MHz (80 ns) on all three families. Each EU thread has
128 general registers (GRFs) of 32 bytes (256 bits); the plane-equation instruction (PLN) is available; Haswell allows SIMD16 for three-source
instructions.

## 4. Bus resources

| Resource | Location | Contents |
|---|---|---|
| BAR 0 (GTTMMADR) | PCI config 0x10, 64-bit memory, 4 MiB | 0x000000-0x1fffff registers; 0x200000-0x3fffff GGTT page table entries |
| BAR 2 (GMADR) | PCI config 0x18, 64-bit prefetchable memory, 64 to 512 MiB | CPU window onto the start of the GGTT address space (write-combined) |
| BAR 4 | PCI config 0x20, I/O, 8 bytes or more | legacy index/data access to registers; not needed |
| GMCH control word | PCI config 0x50, 16 bits | sizes of the GGTT and of stolen memory |
| Base of stolen memory (BSM) | PCI config 0x5c, 32 bits | physical address of stolen memory in bits 31:20 |
| Interrupt | INTx or one MSI vector | all GPU and display interrupts |

GMCH control word fields:

| Bits | Field | Meaning |
|---|---|---|
| 9:8 | GGMS | size of the GGTT page table: value x 1 MiB (1 = 1 MiB of entries = 262144 entries = 1 GiB of address space; 2 = 2 GiB) |
| 7:3 | GMS | size of stolen memory: value x 32 MiB |

The number of GGTT entries is (GGMS x 1 MiB) / 4; the GGTT address space is that number times 4 KiB. The part reachable through BAR 2
("mappable") is the size of BAR 2.

Stolen memory is excluded from the firmware memory map. The top of it is reserved for the hardware: read GEN6_STOLEN_RESERVED
(0x1082c0). On Ivy Bridge and Haswell, if bit 0 (enable) is set, the reserved range starts at the address in bits 31:18
(mask 0x3fff << 18 on the register value, already a byte address) and its size is 1 MiB when bit 5 is 0 and 256 KiB when bit 5 is 1.
On Bay Trail, if bit 0 is set, the address field is left 0 by the hardware and the reserved range is the last 1 MiB of stolen
memory (bit 5 is expected to be 0; the kernel treats any other value as 1 MiB too). The driver must not place anything in the reserved range.

Register sub-ranges of BAR 0 used here:

| Range | Contents |
|---|---|
| 0x02000-0x02fff | render engine registers, 3D statistics and indirect draw registers |
| 0x04000-0x04fff | memory arbiter (GAM), hardware status page addresses, fault registers |
| 0x05000-0x07fff | stream-output registers, cache mode and slice-common chicken registers |
| 0x09000-0x09fff | clock gating, reset |
| 0x0a000-0x0afff | RPS, RC6, forcewake request (Ivy Bridge, Haswell) |
| 0x0b000-0x0bfff | L3 cache control, parity and remap |
| 0x0e000-0x0ffff | half-slice and row chicken registers |
| 0x12000-0x12fff | video engine |
| 0x1a000-0x1afff | video enhancement engine (Haswell) |
| 0x22000-0x22fff | blitter engine |
| 0x40000-0xbffff | display engine and interrupt registers (Ivy Bridge, Haswell) |
| 0x100000-0x13ffff | fence registers, GTT flush, GT FIFO, forcewake acknowledge, RC6 residency, pcode mailbox |
| 0x140000-0x147fff | mirror of the host bridge MCHBAR (frequency capabilities, memory clock) |
| 0x180000-0x1fffff | Bay Trail only: display engine, Gunit and sideband doorbell ("VLV display base" 0x180000) |

## 5. Register reference

The complete constant list is in [Gen7IvyBridgeHaswell.Registers.md](Gen7IvyBridgeHaswell.Registers.md). This section gives the
registers a driver must understand. All registers are 32 bits wide and little-endian. "Masked" means bits 31:16 are write enables for
bits 15:0: writing `(m << 16) | v` changes only the bits set in `m`. Masked registers read back the low 16 bits; never read-modify-write
them.

### Per-engine registers (offset from the engine base)

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x30 | RING_TAIL | RW | bits 20:3 tail offset in bytes (always a multiple of 8) |
| 0x34 | RING_HEAD | RW | bits 31:21 wrap count; bits 20:2 head offset |
| 0x38 | RING_START | RW | GGTT address of the ring buffer, page aligned |
| 0x3c | RING_CTL | RW | bits 20:12 ring length in pages minus 1 (write `size - 4096`); bit 11 RING_WAIT (engine waits for an event, write 1 to kick); bit 10 waiting on a semaphore; bits 2:1 automatic head report (0 = off); bit 0 ring valid |
| 0x40, 0x44, 0x48 | RING_SYNC_0..2 | RW | inter-engine semaphore mailboxes; unused by the sequences here |
| 0x50 | RING_PSMI_CTL | masked | bit 0 disable the RC6 sleep message of this engine |
| 0x54 | RING_MAX_IDLE | RW | idle time before the engine counts as idle for RC6 |
| 0x64 | RING_IPEIR | RO | error identity of the faulting instruction |
| 0x68 | RING_IPEHR | RO | header (DW0) of the last instruction parsed |
| 0x6c | RING_INSTDONE | RO | per-unit "done" bits, for hang diagnosis |
| 0x70 | RING_INSTPS | RO | instruction parser state |
| 0x74 | RING_ACTHD | RO | address of the instruction being executed (in the ring or in a batch) |
| 0x78 | RING_DMA_FADD | RO | fetch address of the memory front end |
| 0x94 | RING_NOPID | RO | identifier written by the last MI_NOOP that carried one |
| 0x98 | RING_HWSTAM | RW | mask for interrupt-status writes into the status page; write 0xffffffff (render: 0xfffffffe) |
| 0x9c | RING_MI_MODE | masked | bit 14 disable the asynchronous-flip performance mode; bit 9 MODE_IDLE (read only: ring idle); bit 8 STOP_RING; bit 6 VS timer dispatch |
| 0xa8 | RING_IMR | RW | interrupt mask of this engine: 1 = masked. Bit positions are those of the engine in GTIIR (see section 14) |
| 0xb0, 0xb4, 0xb8 | RING_EIR, RING_EMR, RING_ESR | RW | error identity, mask and status |
| 0xc0 | RING_INSTPM | masked | bit 9 TLB_INVALIDATE (self-clearing request); bit 7 FORCE_ORDERING; bit 6 CONSTANT_BUFFER address offset disable (Gen7.0); bit 5 SYNC_FLUSH (self-clearing) |
| 0x110 | RING_BBSTATE | RO | batch state |
| 0x140 | RING_BBADDR | RO | address in the current batch |
| 0x220 | RING_PP_DIR_DCLV | RW | page directory cache-line valid mask; write 0xffffffff |
| 0x228 | RING_PP_DIR_BASE | RW | PPGTT page directory location (see section 9) |
| 0x29c | RING_MODE_GEN7 (GFX_MODE) | masked | bit 13 explicit TLB invalidation; bit 11 replay mode; bit 9 PPGTT enable; bits 6:5 vblank forwarding |
| 0x358 | RING_TIMESTAMP | RO | 32-bit free-running counter, 80 ns units (64-bit register, upper half at 0x35c) |
| 0x400, 0x408 | MI_PREDICATE_SRC0, SRC1 | RW (LRI) | 64-bit operands of MI_PREDICATE (render engine) |
| 0x410 | MI_PREDICATE_DATA | RW | 64-bit |
| 0x418, 0x41c | MI_PREDICATE_RESULT, RESULT_1 | RW | bit 0 predicate result |

Hardware status page address registers are not at a base-relative offset on Gen7: render 0x4080, video 0x4180, blitter 0x4280,
video enhancement 0x4380. Each holds the GGTT address of a 4 KiB page.

Per-engine page-fault registers: render RCS_FAULT_REG 0x4094, video VCS_FAULT_REG 0x4194, blitter BCS_FAULT_REG 0x4294, video
enhancement VECS_FAULT_REG 0x4394 (Haswell only), the same order as the status-page registers. mesa-amber's `gen7.xml` and
`gen75.xml` give all four addresses with this layout; mainline Mesa's `gen75.xml` and IGT's copy (`lib/intel/genxml/gen75.xml`)
define only VECS_FAULT_REG, at 0x4394, with the same layout; neither tree's `gen70.xml` defines any of them:

| Bits | Field |
|---|---|
| 31:12 | virtual page address of the fault |
| 11 | GTT select: 0 the fault was in the PPGTT, 1 in the GGTT |
| 10:3 | source ID (the requesting unit) |
| 2:1 | fault type: 0 page fault (PTE not valid), 1 invalid page-directory entry, 2 page directory not loaded, 3 invalid and not loaded |
| 0 | valid |

The kernel's constants in `gt/intel_gt_regs.h` agree, but its accessor (`RING_FAULT_REG`, used by error capture through
`GEN6_RING_FAULT_REG_READ` in `gt/intel_engine.h` and by the clear in `gt/intel_gt.c`) computes 0x4094 + 0x100 x engine class
(render 0, video 1, video enhancement 2, blitter 3) and so reads 0x4294 for the video enhancement engine and 0x4394 for the blitter.
mesa-amber's description files and the kernel's own named constants put the blitter at 0x4294 and the VEBOX at 0x4394 (mainline
Mesa and IGT agree on the VEBOX address, the only one they define); the mainline kernel's accessor has the two swapped, and this document
follows the description files. A driver should read and clear all four registers and report each by its address, which is correct
whichever is right (confirming the blitter address on hardware is in the hardware-test list of section 19). Clear a fault by writing
the register back with bit 0 cleared, then read it.

### Render engine and pipeline registers

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x2024 | PGTBL_ER | RW | page table error bits; write back to clear |
| 0x2064 | IPEIR | RO | instruction error identity |
| 0x2090 | _3D_CHICKEN3 | masked | bit 10 disable the SF "object end" cull (workaround) |
| 0x20a0 | GEN7_FF_THREAD_MODE | RW | bit 15 VS reference count full-force-miss enable; scheduling fields bits 18:16 (tessellation), bits 14:12 (VS), bits 6:4 (DS), together mask 0x0077070; field values 0 = hardware scheduling, 1 = load balance, 3 = HS0, 5 = HS1 |
| 0x20b0 | EIR | RW | global error identity; write 1s to clear |
| 0x20c0 | INSTPM | masked | render engine's RING_INSTPM |
| 0x21a8 | GEN7_CXT_SIZE | RO | logical context size: bits 15:9 extended state size, bits 5:0 VF state size, both in 64-byte units (Ivy Bridge, Bay Trail) |
| 0x2214 | HSW_MI_PREDICATE_RESULT_2 | RW | bit 0: 1 = lower slice enabled (GT3), 0 = lower slice disabled |
| 0x2300-0x2357 | pipeline statistics | RO, 64-bit each | HS invocations 0x2300, DS 0x2308, IA vertices 0x2310, IA primitives 0x2318, VS invocations 0x2320, GS invocations 0x2328, GS primitives 0x2330, clipper invocations 0x2338, clipper primitives 0x2340, PS invocations 0x2348, PS depth count 0x2350 |
| 0x2420-0x2440 | indirect draw parameters | RW (LRI/LRM) | end offset 0x2420, start vertex 0x2430, vertex count 0x2434, instance count 0x2438, start instance 0x243c, base vertex 0x2440 |
| 0x2500, 0x2504, 0x2508 | GPGPU dispatch dimensions X, Y, Z | RW (LRI/LRM) | indirect compute dispatch |
| 0x2600-0x267f | CS_GPR0..15 (Haswell) | RW, 64-bit each | general registers for MI_MATH |
| 0x2290 | GPGPU threads dispatched | RO, 64-bit | statistics |
| 0x5200 + 8n | GEN7_SO_NUM_PRIMS_WRITTEN(n), n = 0..3 | RO, 64-bit | primitives written to stream n |
| 0x5240 + 8n | GEN7_SO_PRIM_STORAGE_NEEDED(n) | RO, 64-bit | primitives generated for stream n |
| 0x5280 + 4n | GEN7_SO_WRITE_OFFSET(n) | RW (LRI/LRM/SRM) | byte write offset of stream-output buffer n |
| 0x7000 | CACHE_MODE_0_GEN7 | masked | bit 2 disable the HiZ raw stall optimization; bit 0 RC op flush enable |
| 0x7004 | CACHE_MODE_1 | masked | bit 6 disable the pixel subspan collect optimization |
| 0x7008 | GEN7_GT_MODE | masked | bits 9 and 7: windower hashing mode (0 = 8x8, bit 7 = 8x4, bit 9 = 16x4) |
| 0x7010 | GEN7_COMMON_SLICE_CHICKEN1 | masked | bit 10: must be cleared on Ivy Bridge |
| 0xe100 | GEN7_HALF_SLICE_CHICKEN1 | masked | bits 15:12 maximum PS thread dependency; bit 3 PS single-port dispatch enable |
| 0xe184 | HSW_HALF_SLICE_CHICKEN3 | masked | bit 9 sample_c performance mode |
| 0xe49c | HSW_ROW_CHICKEN3 | masked | bit 6 disable L3 global atomics |
| 0xe4f4, 0xf4f4 | GEN7_ROW_CHICKEN2, GEN7_ROW_CHICKEN2_GT2 | masked | bit 0 disable DOP clock gating |

The stated offsets 0x2290 and 0x2600 come from the command parser whitelist; see Part 2 of the Registers companion.

### Memory arbiter, L3 and clock gating

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x4030 | ARB_MODE | masked | bit 5 Ivy Bridge/Haswell bit-6 swizzling of tiled surfaces |
| 0x4090 | GAM_ECOCHK | RW | bit 6 Haswell arbitration priority for stream output; bit 4 GFDT; bits 4:3 PPGTT cache control: 1 << 3 LLC (Ivy Bridge, Bay Trail), 3 << 3 write-back (Haswell) |
| 0x14090 | GAC_ECO_BITS | RW | bits 9:8 = 3: PPGTT entries cached in 64-byte lines; bit 13 is a Sandy Bridge-only bit, not set on Gen7 |
| 0x101000 | TILECTL | RW | bit 0 swizzle enable |
| 0x101008 | GFX_FLSH_CNTL_GEN6 | RW | bit 0: write 1 to flush GGTT entry caches and TLBs |
| 0x9008 | HSW_IDICR | RW | bits 21:16 IDI hash mask (write 0xf into the field on eDRAM parts) |
| 0x120010 | HSW_EDRAM_CAP | RO | bit 0: eDRAM present and enabled (Haswell: 128 MiB when set) |
| 0x900c | GEN6_MBCUNIT_SNPCR | RW | bits 22:21 snoop priority (0 max, 1 medium, 2 low, 3 min) |
| 0x9030 | GEN7_SQ_CHICKEN_MBCUNIT_CONFIG | RW | bit 11 override message-channel clock gating |
| 0x9400-0x940c | GEN6_UCGCTL1..3, GEN7_UCGCTL4 | RW | unit clock-gate disables; UCGCTL2 bit 13 RCZ unit; UCGCTL4 bit 25 second L3 bank |
| 0x941c | GEN6_GDRST | RW | reset requests: bit 0 full GT, bit 1 render, bit 2 media, bit 3 blitter, bit 4 video enhancement; self-clearing |
| 0x9424 | GEN7_MISCCPCTL | RW | bit 0 DOP clock gating enable |
| 0xb008 + 0x200 x slice | GEN7_L3CDERRST1 | RW | bits 24:14 failing row; bit 13 error valid; bits 12:11 bank; bits 10:8 sub-bank; bit 7 enable |
| 0xb010 | GEN7_L3SQCREG1 | RW | L3 squash credits and "convert to uncached" bits; see section 11 |
| 0xb01c | GEN7_L3CNTLREG1 | RW | Ivy Bridge workaround value 0x3c47ff8c |
| 0xb020, 0xb024 | GEN7_L3CNTLREG2, GEN7_L3CNTLREG3 | RW | L3 partition allocation; see section 11 |
| 0xb030 | GEN7_L3_CHICKEN_MODE_REGISTER | RW | Ivy Bridge workaround value 0x20000000 |
| 0xb034 | GEN7_L3SQCREG4 | RW | bit 27 disable URB read CAM matching: clear it (Ivy Bridge, Bay Trail) |
| 0xb038 | HSW_SCRATCH1 | RW | bit 27 disable L3 data atomics |
| 0xb070 + 0x200 x slice + 4i | GEN7_L3LOG(slice, i), i = 0..31 | RW | L3 row remap table, 128 bytes per slice |
| 0x4200c | IVB_CHICKEN3 | RW | bit 5 and bit 2: disable two display-related clock gates |
| 0x182060 | VLV_GUNIT_CLOCK_GATE | RW | bit 8 disable GCFG clock gating (Bay Trail) |

### Forcewake, FIFO, power and mailbox

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0xa180 | ECOBUS | RW | bit 5 multi-threaded forcewake enabled (Ivy Bridge probe) |
| 0xa188 | FORCEWAKE_MT | masked, WO | bit 0 kernel wake request (other bits: firmware, user, media requesters) |
| 0xa18c | FORCEWAKE | WO | legacy single-bit request (Ivy Bridge without MT mode) |
| 0x130040 | FORCEWAKE_MT_ACK | RO | bit 0 acknowledge (Ivy Bridge, MT mode) |
| 0x130044 | FORCEWAKE_ACK_HSW | RO | bit 0 acknowledge (Haswell) |
| 0x130090 | FORCEWAKE_ACK | RO | bit 0 acknowledge (legacy mode). Same offset is VLV_GTLC_WAKE_CTRL on Bay Trail |
| 0x1300b0, 0x1300b4 | FORCEWAKE_VLV, FORCEWAKE_ACK_VLV | masked WO, RO | Bay Trail render well |
| 0x1300b8, 0x1300bc | FORCEWAKE_MEDIA_VLV, FORCEWAKE_ACK_MEDIA_VLV | masked WO, RO | Bay Trail media well |
| 0x13805c | GEN6_GT_THREAD_STATUS_REG | RO | bits 2:0 must read 0 before the GT core is usable after wake |
| 0x120000 | GTFIFODBG | RW1C | FIFO error flags: bit 0 IA read error, bit 1 IA write error, bit 2 overflow, bit 3 drop, bit 4 sideband read abort, bit 5 and bit 6 drop errors |
| 0x120008 | GTFIFOCTL | RO | bits 6:0 free entries of the GT write FIFO |
| 0x42300 | FPGA_DBG | RW1C | bit 31: an access hit an unimplemented register (Haswell) |
| 0x182028 | CLAIM_ER | RW | Bay Trail unclaimed access: bit 31 clear, bit 16 overflow, bits 15:0 count |
| 0xa008 | GEN6_RPNSWREQ | RW | frequency request: Haswell bits 31:24; Ivy Bridge bits 31:25 frequency, bits 24:19 offset, bit 15 aggressive turbo |
| 0xa010 | GEN6_RP_DOWN_TIMEOUT | RW | time without activity before a "down timeout" event |
| 0xa014 | GEN6_RP_INTERRUPT_LIMITS | RW | bits 31:24 upper limit, bits 23:16 lower limit for hardware events |
| 0xa01c | GEN6_RPSTAT1 | RO | current frequency: Ivy Bridge bits 14:8, Haswell bits 13:7 |
| 0xa024 | GEN6_RP_CONTROL | RW | bit 11 media turbo; bits 10:9 media mode (2 = hardware normal); bit 8 media is graphics; bit 7 enable; bits 5:3 up mode (2 = busy average); bits 2:0 down mode (2 = idle average, 1 = idle continuous) |
| 0xa02c, 0xa030 | GEN6_RP_UP_THRESHOLD, GEN6_RP_DOWN_THRESHOLD | RW | busy time thresholds, 1.28 us units |
| 0xa050-0xa064 | GEN6_RP_CUR_UP_EI, CUR_UP, PREV_UP, CUR_DOWN_EI, CUR_DOWN, PREV_DOWN | RO | running counters, bits 23:0 |
| 0xa068, 0xa06c | GEN6_RP_UP_EI, GEN6_RP_DOWN_EI | RW | evaluation interval lengths, 1.28 us units |
| 0xa070 | GEN6_RP_IDLE_HYSTERSIS | RW | |
| 0xa090 | GEN6_RC_CONTROL | RW | bit 31 hardware control enable; bit 28 timeout mode (used on Bay Trail); bit 27 evaluation-interval mode; bit 24 Bay Trail parallel context restore; bit 22 RC7 enable; bit 20 RC1e enable; bit 18 RC6 enable; bit 17 RC6p enable; bit 16 RC6pp enable |
| 0xa094 | GEN6_RC_STATE | RW | bits 18:16 software target state (4 RC6, 5 RC6p, 6 RC6pp) |
| 0xa098-0xa0c0 | RC wake-rate limits, evaluation interval, hysteresis, thresholds | RW | values in section 15 |
| 0xa168 | GEN6_PMINTRMSK | RW | mask of RPS events delivered to the interrupt logic: 1 = masked |
| 0x138104 | GEN6_GT_GFX_RC6_LOCKED / VLV_COUNTER_CONTROL | RO / masked | Bay Trail: bit 15 count range high; bits 5, 4, 1, 0 counter enables |
| 0x138108, 0x13810c, 0x138110 | RC6, RC6p, RC6pp residency | RO | time in state, 1.28 us units, 32-bit wrapping. Bay Trail: 0x13810c is media RC6 |
| 0x138118, 0x13811c | VLV_RENDER_C0_COUNT, VLV_MEDIA_C0_COUNT | RO | Bay Trail busy counters |
| 0x138124 | GEN6_PCODE_MAILBOX | RW | bit 31 ready/busy; bits 7:0 command (and error code on completion) |
| 0x138128, 0x13812c | GEN6_PCODE_DATA0, DATA1 | RW | mailbox data |
| 0x145998 | GEN6_RP_STATE_CAP | RO | bits 7:0 RP0 (maximum), bits 15:8 RP1 (efficient), bits 23:16 RPn (minimum), 50 MHz units |
| 0x145d10 | MCH_SSKPD | RO | bits 5:0 display watermark 0 latency; expected 12 |
| 0x145e04 | DCLK | RO | bits 3:0 memory clock, in units of 266.67 MHz |
| 0x182100, 0x182104, 0x182108 | VLV_IOSF_DOORBELL_REQ, DATA, ADDR | RW | Bay Trail sideband; see section 6 |
| 0x182120 | VLV_PCBR | RW | Bay Trail physical address of the 24 KiB power context area |

Interrupt registers are in section 14.

## 6. Access patterns

### Forcewake

Most GT registers (everything below 0x40000 on Ivy Bridge and Haswell) return garbage or drop writes while the GT power well is in
RC6. Before touching them, take forcewake; release it afterwards (with a short delay or reference count so bursts do not toggle it).

Which request/acknowledge pair to use:

| Chip | Request | Acknowledge | Domains |
|---|---|---|---|
| Haswell | FORCEWAKE_MT 0xa188 (masked) | 0x130044 | one, covers 0x0-0x3ffff |
| Ivy Bridge, MT mode | FORCEWAKE_MT 0xa188 (masked) | 0x130040 | one, covers 0x0-0x3ffff |
| Ivy Bridge, legacy mode | FORCEWAKE 0xa18c (write 1 / 0, not masked) | 0x130090 | one |
| Bay Trail render | 0x1300b0 (masked) | 0x1300b4 | 0x2000-0x3fff, 0x5000-0x7fff, 0xb000-0x11fff, 0x2e000-0x2ffff |
| Bay Trail media | 0x1300b8 (masked) | 0x1300bc | 0x12000-0x13fff, 0x22000-0x23fff, 0x30000-0x3ffff |

Ivy Bridge mode probe, done once at start: write 0 to FORCEWAKE (0xa18c) and read ECOBUS to post it; take forcewake through the MT
registers; read ECOBUS (0xa180); release. If bit 5 was set the firmware enabled MT mode and the MT pair is used, otherwise the legacy
pair.

Reset of the forcewake state at start and resume: write 0xffff0000 to each masked request register (clears every requester bit).

Acquire sequence for one domain:

1. Wait until bit 0 of the acknowledge register reads 0 (timeout 50 ms; a previous release may still be in flight).
2. Write the request: masked registers get 0x00010001; the legacy register gets 1.
3. Wait until bit 0 of the acknowledge register reads 1 (timeout 50 ms).
4. Ivy Bridge and Haswell only: wait until `GEN6_GT_THREAD_STATUS_REG (0x13805c) & 0x7` reads 0 (timeout 5 ms).

Release: write 0x00010000 to the masked request register (legacy: write 0), then read a register outside the well to post the write.

### GT write FIFO

On Ivy Bridge, Haswell and Bay Trail, writes to GT registers that are made without holding forcewake go through a FIFO. Before each
such write, make sure there is room: the free-entry count is `GTFIFOCTL (0x120008) & 0x7f`; if 20 or fewer entries are free, poll until
more than 20 are free (give up after 10 ms and report an error), then count one entry as used. Ivy Bridge and Haswell may keep a
software copy of the count between writes and re-read the register only when the copy reaches 20; Bay Trail must read it every time,
because its hardware uses the same FIFO. After a burst, read GTFIFODBG
(0x120000); a non-zero value signals an overflow or underflow, and writing the value back clears it.

### Unclaimed register detection

Haswell: after an access, bit 31 of FPGA_DBG (0x42300) set means the access hit no register; write the bit back to clear. Bay Trail:
CLAIM_ER (0x182028) counts such accesses in bits 15:0; write bit 31 to clear. Useful as a driver self-check, not required.

### Masked registers

See section 5. A helper `masked_enable(bits) = (bits << 16) | bits`, `masked_disable(bits) = bits << 16`,
`masked_field(mask, value) = (mask << 16) | value` covers all uses in this document.

### Pcode mailbox (Ivy Bridge, Haswell)

Used for frequency tables and overclocking queries. One transaction at a time (serialize with a lock):

1. If GEN6_PCODE_MAILBOX (0x138124) has bit 31 set, the mailbox is busy: fail and retry later.
2. Write DATA0 (0x138128) with the request value and DATA1 (0x13812c) with 0 (or the second value).
3. Write MAILBOX = `0x80000000 | command`.
4. Poll until bit 31 of MAILBOX clears. Reads: busy-poll up to 500 us, then sleeping polls up to 20 ms. Writes: busy-poll up to
   250 us, then sleeping polls up to 1 ms (the kernel's default write budget). On timeout report failure; do not clear the mailbox.
5. For a read, the reply is in DATA0 (and DATA1 when a second value is expected).
6. The low byte of MAILBOX is the completion code (Gen7 meanings): 0 success, 1 illegal command, 2 timed out, 3 illegal data, 0x10 a
   frequency in the minimum-frequency table is out of range. (Sandy Bridge used different numbers: 2 out of range, 3 timeout, 0xff
   unimplemented; do not reuse them here.) Bits 15:8 and 23:16 of MAILBOX carry optional command parameters; none of the commands
   below uses them.

Commands used on these chips:

| Command | Name | Direction | Data |
|---|---|---|---|
| 0x08 | write minimum frequency table | write | `gpu_freq \| (ia_freq << 8) \| (ring_freq << 16)`; see section 15 |
| 0x09 | read minimum frequency table | read | same layout |
| 0x0c | read overclocking parameters | read | bit 31: overclocking supported; bits 7:0 the overclocked maximum frequency |
| 0x1a | Haswell dynamic duty cycle control | read (DATA0 = 0 in) | bits 15:8 the efficient frequency (RPe), clamp to [RPn, RP0] |

### IOSF sideband (Bay Trail)

The Punit, clock unit and other blocks of the system on chip are reached through a doorbell in the Gunit. One transaction at a time:

1. Wait until bit 0 (busy) of VLV_IOSF_DOORBELL_REQ (0x182100) is 0 (timeout 5 ms). If it is still set, fail.
2. Write VLV_IOSF_ADDR (0x182108) with the register address inside the target unit.
3. For a write, write VLV_IOSF_DATA (0x182104) with the value; for a read write 0.
4. Write the doorbell: `(devfn << 24) | (opcode << 16) | (port << 8) | (0xf << 4) | (bar << 1) | 1`. `devfn` and `bar` are 0 for
   every unit used here (the display PHY's devfn constant is also 0); the 0xf field is the byte-enable mask (all four bytes).
5. Wait until bit 0 of the doorbell clears (timeout 10 ms).
6. For a read, the value is in VLV_IOSF_DATA.

| Opcode | Meaning |
|---|---|
| 0x00 / 0x01 | memory read / write (used for the DPIO port) |
| 0x06 / 0x07 | control-register read / write (used for all other ports) |

| Port | Unit |
|---|---|
| 0x03 | Bunit |
| 0x04 | Punit (power: GPU frequency, power gates) |
| 0x11 | NC (fuses: frequency limits) |
| 0x12 | DPIO (display PHY) |
| 0x13 | GPIO NC |
| 0x14 | CCK (clocks) |
| 0x1a | DPIO_2 (second display PHY; Cherry View, not Bay Trail) |
| 0x1b | FLISDSI |
| 0x48 | GPIO SC |
| 0xa8 | GPIO SUS |
| 0xa9 | CCU |

Memory opcodes (0x00/0x01) are used for the DPIO ports only; every other port, FLISDSI included, uses the control-register opcodes.

While talking to the Punit the kernel keeps the CPU out of deep C-states (C6 and deeper) for the duration of the transaction on Bay
Trail, because the Punit can otherwise miss the request; a driver should ask its platform layer for the same.

### GGTT entry writes and flush

GGTT entries are written directly into BAR 0 at 0x200000 + 4 x index. After a batch of entry writes that change existing mappings,
write 1 to GFX_FLSH_CNTL_GEN6 (0x101008) and read it back. On Bay Trail this flush is always needed before the new mapping is used
(its GGTT is not coherent with the engines' TLBs); on Ivy Bridge and Haswell it is needed when replacing an entry that may be cached.

## 7. Initialization

The sequence below brings the GT from firmware hand-off (or resume) to the point where batches can run. Display bring-up is in
[DisplayLegacy.md](DisplayLegacy.md). Registers named without an offset are in section 5.

1. **Map resources.** Map BAR 0 (uncached) and BAR 2 (write-combined). Read the GMCH control word and BSM (section 4) and compute the
   GGTT size, stolen base and size, and the reserved part of stolen memory.
2. **Forcewake setup.** Select the forcewake registers for the chip (Ivy Bridge: run the MT probe), write 0xffff0000 to each masked
   request register, and clear stale state: write FORCEWAKE (0xa18c) = 0 on Ivy Bridge legacy mode. Clear GTFIFODBG by writing its
   value back. Clear FPGA_DBG bit 31 (Haswell) or CLAIM_ER (Bay Trail).
3. **Take forcewake** for all domains and hold it until step 12.
4. **Sanitize the engines.** If the firmware or a previous driver left engines running, reset them: for each engine stop the ring
   (procedure in section 10), then request a full reset through GEN6_GDRST (section 15).
5. **GGTT.** Allocate one scratch page. Fill every GGTT entry that the driver does not use with the scratch-page entry (firmware
   mappings of the boot framebuffer may be kept until the display is taken over). Flush with GFX_FLSH_CNTL_GEN6.
6. **Clock gating and platform chicken bits** (once after reset and after resume; values are plain writes unless "masked"):
   - Ivy Bridge: IVB_CHICKEN3 (0x4200c) = bit 5 | bit 2. GEN7_ROW_CHICKEN2 (0xe4f4) masked-enable bit 0; on GT2 also
     GEN7_ROW_CHICKEN2_GT2 (0xf4f4) masked-enable bit 0. GEN6_UCGCTL2 (0x9404) = bit 13. GEN7_SQ_CHICKEN_MBCUNIT_CONFIG (0x9030):
     set bit 11. GEN6_MBCUNIT_SNPCR (0x900c): set field 22:21 to 1 (medium). MCH_SSKPD bits 5:0 should read 12; any other value means
     the firmware programmed display latencies that the driver's watermark code must not trust.
   - Bay Trail: IVB_CHICKEN3 = bit 5 | bit 2. GEN7_ROW_CHICKEN2 masked-enable bit 0. GEN7_SQ_CHICKEN_MBCUNIT_CONFIG set bit 11.
     GEN6_UCGCTL2 = bit 13. GEN7_UCGCTL4 (0x940c): set bit 25. VLV_GUNIT_CLOCK_GATE (0x182060) = bit 8.
   - Haswell: GEN7_SQ_CHICKEN_MBCUNIT_CONFIG set bit 11. GAM_ECOCHK (0x4090): set bit 6.
7. **GT hardware setup.**
   - Haswell with eDRAM: HSW_IDICR (0x9008): set bits 19:16 (value 0xf << 16) by read-modify-write. Detect eDRAM by reading
     HSW_EDRAM_CAP (0x120010, outside the forcewake range) at probe: bit 0 set means eDRAM is present and enabled; its size on Haswell
     is always 128 MiB (the size fields exist only from Gen9). Do not infer it from the device ID: the same flag also selects the
     eDRAM page-table cache values of section 9.
   - Haswell: HSW_MI_PREDICATE_RESULT_2 (0x2214) = 1 on GT3, 0 on GT1 and GT2.
   - GT workarounds from section 16 (the "GT" list of the chip).
   - Swizzling, only if the memory configuration needs it (the display document says how to detect bit-6 swizzling from the memory
     controller): DISP_ARB_CTL (0x45000) set bit 13; TILECTL (0x101000) set bit 0; ARB_MODE (0x4030) masked-enable bit 5.
8. **PPGTT enable.**
   - GAC_ECO_BITS (0x14090): set bits 9:8 to 3.
   - GAM_ECOCHK (0x4090): Haswell: set bits 4:3 to 3 (write-back). Ivy Bridge and Bay Trail: set bit 3, clear bit 4.
   - Create the aliasing PPGTT (section 9).
9. **Engines.** For each engine run the ring bring-up of section 10, which also programs the status page, loads the page directory
   and sets GFX_PPGTT_ENABLE. Then apply the engine workarounds of section 16 (render engine only has any).
10. **Interrupts.** Program the masks of section 14 and enable the master interrupt.
11. **Default render context.** Create a context image of the size in section 10. Submit, on the render engine with this context
    selected (first MI_SET_CONTEXT with restore inhibit): a flush, the context workaround register writes of section 16 as one
    MI_LOAD_REGISTER_IMM, a flush, then the golden state batch
    ([Gen7IvyBridgeHaswell.GoldenState.md](Gen7IvyBridgeHaswell.GoldenState.md)) as a privileged batch, then switch to another context
    so that the image is saved. Keep a copy of the saved image; every new context starts from that copy and its first MI_SET_CONTEXT
    is then a normal restore.
12. **Power management.** Enable RC6 and RPS (section 15), program the ring/IA frequency table (Ivy Bridge, Haswell), release
    forcewake.

On resume from suspend repeat steps 2 to 10 and 12; context images and the golden copy are in system memory and survive. The L3
remap table (section 14) is lost on reset and is rewritten on the next context switch.

## 8. Firmware

None. These generations predate the GuC, HuC and DMC firmware of later chips ([GuCHuC.md](GuCHuC.md) does not apply). The only
binary data the driver carries are the golden state batch and the two clear kernels in
[Gen7IvyBridgeHaswell.GoldenState.md](Gen7IvyBridgeHaswell.GoldenState.md), which are command and shader data, not firmware. The
system firmware's Video BIOS Table (panel and port description) is covered in [DisplayLegacy.md](DisplayLegacy.md).

## 9. Memory management

The generic object, mapping and eviction model is in [MemoryAndSubmission.md](MemoryAndSubmission.md). This section gives the Gen7
formats.

### GGTT entry formats

Entries are 32 bits. Bit 0 is "valid". Physical addresses are up to 40 bits; bits 39:32 of the address are stored in bits 11:4 of the
entry (Haswell stores only bits 38:32, in bits 10:4, and uses bit 11 for cache control):

- Encode: `pte = (addr & 0xfffff000) | ((addr >> 28) & 0xff0)` (Haswell: `& 0x7f0`), then OR the control bits.
- Decode: `addr = ((pte & 0xff0) << 28) | (pte & 0xfffff000)`.

Control bits by chip:

| Chip | Bits | Meaning |
|---|---|---|
| Ivy Bridge | 2:1 cache level | 1 = uncached, 2 = cached in LLC, 3 = cached in L3 and LLC |
| Bay Trail | 1 writable; 2 snooped | set bit 1 unless the mapping is read-only; set bit 2 for any mapping that the CPU also accesses through its caches (every "cached" object) |
| Haswell | 3:1 and 11: a 4-bit cache control value `c`, stored as `((c & 7) << 1) \| ((c & 8) << 8)` | see below |

Haswell cache control values:

| Value | Meaning | Used for |
|---|---|---|
| 0x0 | uncached | uncached objects, scratch |
| 0x2 | write-back in LLC, age 3 | all cached objects on parts without eDRAM |
| 0x3 | write-back in LLC, age 0 | not used by the sources |
| 0x6 | write-through in eDRAM and LLC, age 0 | not used by the sources |
| 0x7 | write-through in eDRAM and LLC, age 3 | display (scan-out) objects on eDRAM parts |
| 0x8 | write-back in eDRAM and LLC, age 3 | other cached objects on eDRAM parts |
| 0xb | write-back in eDRAM and LLC, age 0 | not used by the sources |

Which level to choose: objects that the CPU and GPU share are "cached in LLC" on Ivy Bridge and Haswell (the GPU sees CPU cache
contents, no clflush needed); scan-out buffers are uncached on Ivy Bridge and write-through on Haswell eDRAM parts; the logical
context image on Ivy Bridge uses level 3 (L3 and LLC). On Bay Trail there is no shared cache: CPU-written pages must be flushed with
clflush before the GPU reads them unless mapped "snooped", and snooped mappings are slower.

The entry for unused slots points at the scratch page (valid, uncached). An entry with bit 0 clear faults if an engine touches it.

### Aliasing PPGTT

A two-level table covering 2 GiB (31 bits): 512 page directory entries (PDEs), each pointing to a page table of 1024 entries, each
mapping one 4 KiB page. Address split: bits 30:22 directory index, bits 21:12 table index.

- **Page directory location.** The 512 PDEs are not in a separate page: they occupy 512 consecutive slots of the GGTT's own entry
  array (2 KiB of BAR 0 at 0x200000 + 4 x first_slot). Reserve 512 GGTT entries (2 MiB of GGTT address space that then cannot map
  anything else) starting at a slot index that is a multiple of 16 (64 KiB of address space alignment).
- **PDE format.** `pde = (pt_phys & 0xfffff000) | ((pt_phys >> 28) & 0xff0) | 1`: the 40-bit address encoding with only the valid
  bit, on all three chips (Haswell too uses the 0xff0 form here, not its 0x7f0 GGTT form).
- **PTE format.** The GGTT entry format of the chip for the control bits. For the address part the sources disagree on Haswell:
  - The kernel (`gt/gen6_ppgtt.c`) builds every Gen6/7 PTE as the chip's control bits ORed with the 0xff0 address form, on Haswell
    too, so bit 11 receives both address bit 39 and cache-control bit 3.
  - IGT's GTT dump tool (`tools/intel_gtt.c`) decodes Haswell entries with the 0x7f0 form (a 39-bit address, bit 11 a control bit) and
    Ivy Bridge and Bay Trail entries with 0xff0.
  - The kernel's PCI table (`i915_pci.c`) gives Ivy Bridge, Bay Trail and Haswell a 40-bit DMA mask, so it can hand the GPU a page
    above 512 GiB, for which the two readings differ.

  The collision only matters for a page at or above 512 GiB (bit 39 set) or a cache value of 8 or more. Encode Haswell PTEs with the
  0x7f0 form (as the GGTT), limit the GPU's DMA addresses to 39 bits on Haswell, and use cache values below 8 in PPGTT entries
  unless the hardware test in section 19 shows otherwise. That avoids both readings' failure cases. The mainline kernel follows the
  0xff0 form.
- **Scratch.** Every PDE that has no page table points at one shared scratch page table whose 1024 entries all map the scratch page
  (read-only on Bay Trail, uncached).
- **Directory register value.** `pp_dir = first_slot x 4 << 10`, that is the byte offset of the first PDE inside the GGTT entry array,
  in units of 64 bytes, placed in bits 31:16. This value is written to RING_PP_DIR_BASE.

Procedure to change PDEs: write the PDEs through BAR 0, read back the last one written to post the writes, then flush with
GFX_FLSH_CNTL_GEN6. Changing PTEs inside an existing page table needs no register write, but the engines cache PDEs and PTEs: after
changing mappings that an engine may have used, the next request on that engine must reload the directory (see "Switching address
spaces" in section 10) or at least issue a TLB invalidation.

Per-engine enable, done in the ring bring-up: RING_PP_DIR_DCLV = 0xffffffff, RING_PP_DIR_BASE = pp_dir, RING_MODE_GEN7 masked-enable
bit 9.

A driver that wants one address space per process allocates one such table per process (each takes 512 GGTT slots for its directory)
and switches between them from the ring.

### Addressing rules for commands

- Ring buffers, status pages, context images, and addresses in MI_SET_CONTEXT, MI_STORE_DWORD_INDEX and (with the GGTT bit set)
  PIPE_CONTROL, MI_FLUSH_DW and MI_STORE_REGISTER_MEM are GGTT addresses.
- Addresses inside non-privileged batches (STATE_BASE_ADDRESS, vertex buffers, surface state, relocated pointers) are PPGTT addresses.
- A batch started without the "non-secure" bit is privileged and, on Ivy Bridge and Bay Trail, is addressed through the GGTT. On
  Haswell the address space of a batch is chosen by a separate bit (section 10).

### Tiling, fences and stolen memory

X tiling (512-byte x 8-row tiles) and Y tiling (128-byte x 32-row tiles in 32-row columns of 16 bytes) are as on earlier generations;
W tiling (64 x 64 byte tiles) is used only for separate stencil buffers. Two more tile geometries exist only for auxiliary surfaces:
the HiZ buffer and the single-sample MCS (fast-clear) buffer both use the physical 128-byte x 32-row tile of Y tiling (section 11).
Stolen memory is used for the firmware framebuffer, framebuffer compression and, on Bay Trail, the power context (section 15).

CPU access to an X- or Y-tiled buffer through the aperture (BAR 2) goes through a fence register, which makes the hardware de-tile
the accesses in a GGTT range. The generic policy (when to take and steal fences) is in
[MemoryAndSubmission.md](MemoryAndSubmission.md); the Gen7 facts are:

- Count: 32 fences on Ivy Bridge and Haswell, 16 on Bay Trail.
- Location: 64-bit registers at 0x100000 + 8 x n (low half) and 0x100004 + 8 x n (high half). They are not behind forcewake.
- Value for a fenced range `[start, start + size)` of GGTT addresses with row pitch `stride` bytes:
  `((start + size - 4096) << 32) | start | ((stride / 128 - 1) << 32) | (y_tiled << 1) | 1`. That is: bits 63:44 the page number of the
  last page of the range, bits 43:32 the pitch in 128-byte units minus 1, bits 31:12 the page number of the first page, bit 1 set for
  Y tiling (clear for X), bit 0 valid. A disabled fence is 0.
- Constraints: the pitch is a multiple of 128 bytes and, in 128-byte units, at most 0x800 (262144 bytes); the pitch must also be a
  multiple of the tile width (512 bytes for X, 128 for Y). The fenced size is the object size rounded up to a whole number of tile
  rows (`stride x 8` for X, `stride x 32` for Y); start and size are page aligned, with no power-of-two requirement.
- Write order (the two halves are not written atomically, so the fence must be off while it is inconsistent): write 0 to the low
  half and read it back; write the high half; write the low half; read the low half back.
- Before changing a fence that maps a buffer a CPU mapping still points at, remove those CPU mappings first. Fence registers are
  lost in a GT reset and on resume and must be rewritten.

Bit-6 swizzling (ARB_MODE bit 5, TILECTL bit 0) changes the order of bytes inside tiles on some dual-channel memory configurations;
when it is on, a driver that reads or writes tiled pages directly (not through a fence) must apply the same swap, so the kernel pins
such pages against swap-out instead.

### Memory object control (MOCS)

Every command or state structure that names a buffer has a small "memory object control" field that selects how the GPU caches that
buffer. It is 3 bits on Ivy Bridge and Bay Trail, 3 bits with a different layout on Haswell (most commands store it in a 4-bit field):

| Chip | Bit 0 | Other bits |
|---|---|---|
| Ivy Bridge, Bay Trail | L3 cacheable | bit 1: LLC cacheable (0 = use the page table entry's setting); bit 2: graphics data type (GFDT) |
| Haswell | L3 cacheable | bits 2:1: LLC/eDRAM control: 0 = use the page table entry's setting, 1 = uncached, 2 = write-back in LLC and eDRAM, 3 = write-back in eDRAM only |

Values Mesa uses: 1 (cache in L3, LLC behaviour from the page table entry) for every buffer on all three chips; for buffers that
must bypass the caches, 0 on Ivy Bridge and Bay Trail and 2 on Haswell (LLC uncached, not in L3).

## 10. Command submission

Gen7 has only ring-buffer ("legacy") submission: no execlists, no GuC. The driver serializes all work of an engine into that engine's
single ring.

### Ring buffer and status page

- The ring is a GGTT-mapped buffer whose size is a multiple of 4 KiB, up to 2 MiB; the kernel uses 16 KiB. Commands are written at
  TAIL; the engine reads from HEAD to TAIL and wraps at the size. Commands must not straddle the end: pad with MI_NOOP (0) to the end
  and start the command at offset 0. TAIL must be a multiple of 8 bytes (pad with one MI_NOOP). Keep at least one cache line (64 bytes)
  free between TAIL and HEAD, and never let TAIL land in the same cache line as HEAD when the ring is otherwise full.
- The hardware status page is one GGTT page per engine. The hardware writes interrupt status at its start; dword indices 0x10 upward
  are free for the driver. The kernel stores the last completed sequence number at dword index 0x40 (byte offset 0x100) and uses
  dword index 0x80 (byte offset 0x200) as a scratch target for flush commands. MI_STORE_DWORD_INDEX writes a dword at a byte offset
  of this page.

### Stopping a ring

1. RING_MI_MODE masked-enable STOP_RING (bit 8).
2. Wait for MODE_IDLE (bit 9) of RING_MI_MODE: busy-poll 1 ms, then up to the caller's timeout (the kernel uses 0 to 20 ms depending
   on the path). A timeout is tolerable before a reset.
3. Write RING_HEAD = RING_TAIL (read TAIL, write it to HEAD), RING_CTL = 0, RING_HEAD = 0, RING_TAIL = 0.
4. Read RING_HEAD; `(HEAD & 0x001ffffc)` must be 0. If not, the engine is still executing: retry or reset.

### Ring bring-up (per engine, forcewake held)

1. Stop the ring as above.
2. Write the status page GGTT address to the engine's status page register (0x4080 / 0x4180 / 0x4280 / 0x4380) and read it back.
3. RING_HWSTAM = 0xffffffff (the render engine may leave bit 0 clear; the value is not critical because status-page interrupt
   reporting is unused).
4. Flush the engine's TLB: if RING_MI_MODE has MODE_IDLE set, write RING_INSTPM masked-enable (bit 9 | bit 5) and wait until bit 5
   reads 0 (timeout 2 ms). Skip if the ring is not idle.
5. Read RING_HEAD (posting), then write RING_START = GGTT address of the ring.
6. Load the address space: RING_PP_DIR_DCLV = 0xffffffff, RING_PP_DIR_BASE = pp_dir, RING_MODE_GEN7 masked-enable bit 9.
7. Write RING_HEAD = the offset to resume at (0 for a fresh ring), and repeat the write until it reads back (up to 50 ms; some
   Haswell machines ignore the first write). Write RING_TAIL = the same offset. Check that HEAD equals TAIL.
8. RING_CTL = `(ring_size - 4096) | 1`.
9. Wait until bit 0 of RING_CTL reads 1 (timeout 5 ms).
10. RING_MI_MODE masked-disable STOP_RING (bit 8).
11. If commands are already queued, write RING_TAIL with the real tail.

### Submitting

Write the commands, then write RING_TAIL (after a memory barrier so the engine cannot read unwritten commands). That is the whole
submission. Completion is observed by the sequence number the request stores into the status page and by the user interrupt.

Each request the kernel builds has this shape (the pieces are defined below):

1. Cache/TLB invalidating flush.
2. If the address space differs from the engine's current one: address-space switch.
3. Render engine, if the context differs: residual clear (when required), MI_SET_CONTEXT, L3 remap.
4. MI_BATCH_BUFFER_START to the user batch.
5. Flush (so results are in memory), then the breadcrumb: store the sequence number, raise the user interrupt.

### Command encodings used by the sequences

MI commands have DW0 = `(opcode << 23) | flags | length`. Full layouts are in the Commands companion.

| Command | DW0 | Operands |
|---|---|---|
| MI_NOOP | 0x00000000 | none |
| MI_USER_INTERRUPT | 0x01000000 | none |
| MI_ARB_ON_OFF | 0x04000000 | bit 0: 1 = arbitration (preemption points) on, 0 = off |
| MI_BATCH_BUFFER_END | 0x05000000 | none |
| MI_SET_CONTEXT | 0x0c000000 | DW1 = context GGTT address (page aligned) ORed with: bit 8 must be 1 (GGTT), bit 3 save extended state, bit 2 restore extended state, bit 1 force restore, bit 0 restore inhibit. (The kernel header gives the Haswell resource-streamer save and restore enables the same bit positions 3 and 2.) |
| MI_STORE_DWORD_INDEX | 0x10800001 | DW1 = byte offset in the status page, DW2 = value |
| MI_LOAD_REGISTER_IMM (n pairs) | 0x11000000 \| (2n - 1) | then n pairs of register offset, value |
| MI_STORE_REGISTER_MEM | 0x12000001 | bit 22 of DW0: address is in the GGTT; DW1 = register offset, DW2 = address |
| MI_FLUSH_DW | 0x13000001 (3 dwords; the kernel follows it with one MI_NOOP to keep the ring qword aligned) | DW0 bit 21 store index (address is a status-page offset), bit 18 TLB invalidate, bits 15:14 post-sync operation (1 = store dword), bit 7 invalidate the video engine's caches; DW1 = address \| bit 2 (GGTT); DW2 = value |
| MI_BATCH_BUFFER_START | 0x18800000 | DW1 = batch address. Ivy Bridge, Bay Trail: DW0 bit 8 = non-secure (runs from the PPGTT, privileged commands disabled). Haswell: DW0 bit 8 = address is in the PPGTT, bit 13 = non-secure |
| PIPE_CONTROL (render engine) | 0x7a000000 \| (length - 2); 4 dwords on Gen7 (5 is accepted) | DW1 = flag bits below; DW2 = address; DW3, DW4 = immediate data |

PIPE_CONTROL DW1 bits: 0 depth cache flush; 1 stall at pixel scoreboard; 2 state cache invalidate; 3 constant cache invalidate;
4 vertex-fetch cache invalidate; 5 data cache (DC) flush; 7 pipe-control flush enable; 8 notify (interrupt); 9 indirect state pointers
disable; 10 texture cache invalidate; 11 instruction cache invalidate; 12 render target cache flush; 13 depth stall; 15:14 post-sync
operation (1 write immediate, 2 write PS depth count, 3 write timestamp); 16 generic media state clear; 18 TLB invalidate; 19 global
snapshot count reset; 20 command streamer stall; 21 store data index; 23 load-register post-sync operation (Haswell); 24 the address is
a GGTT address.

### Flushes

Render engine, "flush": PIPE_CONTROL (4 dwords) with CS stall (20) | write immediate (14) | GGTT address (24) | render target flush
(12) | depth cache flush (0) | DC flush (5) | flush enable (7), DW2 = the GGTT address of a scratch dword, DW3 = 0. The write target
only has to be a GGTT-mapped dword nobody reads: the kernel uses offset 128 of a dedicated GT scratch page (any otherwise unused
dword, such as one in the status page above index 0x80, works the same).

Render engine, "invalidate": first a PIPE_CONTROL with only CS stall (20) | stall at scoreboard (1) (required before any
PIPE_CONTROL that sets TLB invalidate on Gen7), then PIPE_CONTROL with CS stall | write immediate | GGTT address | TLB invalidate (18) |
instruction (11), texture (10), vertex-fetch (4), constant (3) and state (2) cache invalidates | media state clear (16), address =
the scratch dword. (A combined flush-and-invalidate sets both sets of bits in one PIPE_CONTROL, after the stall.) The kernel emits
invalidate at the start of every request.

Other engines: MI_FLUSH_DW with store index (21) and store-dword (14), DW1 = 0x200 | bit 2 (the scratch slot of the status page),
DW2 = 0, then MI_NOOP. When invalidating add TLB invalidate (18), and on the video engine bit 7.

### Breadcrumb (end of request)

Render engine: PIPE_CONTROL with render target flush | depth cache flush | DC flush | flush enable | write immediate | GGTT address |
CS stall, address = status page GGTT address + 0x100, data = sequence number; then MI_USER_INTERRUPT; MI_NOOP.

Other engines: MI_FLUSH_DW with TLB invalidate, store-dword and store-index, DW1 = 0x100 | bit 2, DW2 = sequence number; then 32
repetitions of MI_STORE_DWORD_INDEX { 0x100, sequence number } (a workaround: on Gen7 the interrupt can arrive before the single store
is visible, the repeated stores delay it long enough); then MI_FLUSH_DW, 0, 0; MI_USER_INTERRUPT; MI_NOOP.

### Starting a batch

MI_BATCH_BUFFER_START followed by the address:

| Chip | Unprivileged batch (PPGTT) | Privileged batch (GGTT) |
|---|---|---|
| Ivy Bridge, Bay Trail | DW0 = 0x18800000 \| (1 << 8) | DW0 = 0x18800000 |
| Haswell | DW0 = 0x18800000 \| (1 << 8) \| (1 << 13) | DW0 = 0x18800000 |

A batch ends with MI_BATCH_BUFFER_END and must be padded to an even number of dwords.

### Switching address spaces (from the ring)

Used when the next request's PPGTT differs from the one the engine has loaded, and also after PPGTT entries the engine may have
cached were changed. (The kernel, which has only the aliasing PPGTT, simply does this at the start of every request on every engine,
after the initial invalidate; that is the safe default.)

1. Flush (as above).
2. MI_LOAD_REGISTER_IMM: RING_PP_DIR_DCLV = 0xffffffff.
3. MI_LOAD_REGISTER_IMM: RING_PP_DIR_BASE = pp_dir of the new space.
4. MI_STORE_REGISTER_MEM (GGTT bit set): RING_PP_DIR_BASE to a GGTT scratch dword (the kernel uses offset 0 of its GT scratch
   page). This read forces the engine to complete the directory load before continuing.
5. MI_LOAD_REGISTER_IMM: RING_INSTPM = masked-enable TLB_INVALIDATE (bit 9).
6. Flush, then invalidate.

### Logical context switch (render engine)

Only the render engine has a hardware context image. Size: Haswell 17 pages (68 KiB; the hardware-reported size is not used). Ivy
Bridge and Bay Trail: read GEN7_CXT_SIZE (0x21a8) once; size = `(bits 15:9 + bits 5:0) x 64` bytes, rounded up to a page. The image
is an ordinary object bound in the GGTT (cache level 3 on Ivy Bridge). The driver does not need to know the internal layout; a new
image is a copy of the default image from section 7 step 11. The internal layout is not in any source read (section 19).

Sequence:

1. MI_ARB_ON_OFF with arbitration off (DW0 = 0x04000000).
2. Haswell only: one MI_LOAD_REGISTER_IMM covering every other engine's RING_PSMI_CTL (video 0x12050, blitter 0x22050, video
   enhancement 0x1a050) with value masked-enable bit 0 (0x00010001). This keeps the other engines from entering RC6 sleep during the
   switch.
3. Optional forced reload of the same context: MI_SET_CONTEXT to the kernel's default context with GGTT (bit 8) and restore inhibit
   (bit 0), so that the following switch is not optimized away.
4. MI_NOOP; MI_SET_CONTEXT; DW1 = image address | bit 8 | bit 3 (save extended state) | either bit 2 (restore extended state, for an
   image that holds valid state) or bit 0 (restore inhibit, for a never-used image); MI_NOOP. The MI_NOOP after it is required (the
   command needs a following dword on the same cache line group).
5. Haswell only: MI_LOAD_REGISTER_IMM of the same registers with masked-disable bit 0 (0x00010000); then MI_STORE_REGISTER_MEM of the
   last of those registers into a GGTT scratch dword (offset 0 of the GT scratch page) as a serializing delay; MI_NOOP.
6. MI_ARB_ON_OFF with arbitration on (DW0 = 0x04000001).
7. If L3 remap data exists (section 14) and this context has not loaded it yet: for each slice that has remap data one
   MI_LOAD_REGISTER_IMM of 32 pairs writing GEN7_L3LOG(slice, 0..31), then MI_NOOP. The kernel marks every slice as "to load" in a
   newly created context and in every context when the remap table changes, and clears the mark after emitting the load.

The hardware saves the outgoing context into the image named by the previous MI_SET_CONTEXT when it executes the next one. To force
a context to be saved (before suspend or before freeing it), switch to another context.

### Residual clear before a context switch (security mitigation, render engine)

When switching from one unprivileged context to a different one, execution-unit register and scratch state of the old context can
be read by the new one. The mitigation runs a media-pipeline batch that executes a kernel on every hardware thread. It is run after
switching to the kernel's own address space and default context (MI_SET_CONTEXT with restore inhibit), and is followed by a flush and
an invalidate; then the normal switch to the new context follows.

Parameters:

| Chip | Threads | Surface height x width (bytes) | Kernel |
|---|---|---|---|
| Ivy Bridge GT1, Bay Trail | 36 | 128 x 512 | Ivy Bridge kernel |
| Ivy Bridge GT2 | 128 | 128 x 512 | Ivy Bridge kernel |
| Haswell GT1 | 70 | 256 x 1024 | Haswell kernel |
| Haswell GT2 | 140 | 256 x 1024 | Haswell kernel |
| Haswell GT3 | 280 | 256 x 1024 | Haswell kernel |

Buffer layout (one object, mapped in the GGTT, run as a privileged batch): commands from offset 0; `state_start =
round_up(1024 + threads x 64, 4096)`; `surface_start = state_start + 4096`; total size = `surface_start + height x width`. The state
area holds, in this order: the kernel binary (64-byte aligned); one RENDER_SURFACE_STATE (8 dwords, 32-byte aligned); a binding
table of 8 dwords whose first entry points at it (32-byte aligned); one interface descriptor (8 dwords, 32-byte aligned). Gaps are
zero-filled.

State contents:

- Surface state: DW0 = `(1 << 29)` (2D surface) `| (0x0c0 << 18)` (B8G8R8A8_UNORM) `| (1 << 8)` (render cache read/write); DW1 =
  buffer address + surface_start; DW2 = `((height / 4 - 1) << 16) | (width / 4 - 1)` with the height and width of the table above;
  DW3 = the width value of the table (it lands in the pitch field); DW4 to DW6 = 0; DW7 = `(4 << 25) | (5 << 22) | (6 << 19) |
  (7 << 16)` (the Haswell shader channel selects red, green, blue, alpha; the same value is written on Ivy Bridge and Bay Trail).
- Binding table: 8 dwords; the first is the offset of the surface state from state_start, the rest 0.
- Interface descriptor: DW0 = kernel offset within the buffer; DW1 = `(1 << 7) | (1 << 13)`; DW2 = 0; DW3 = `(binding table offset -
  state_start) | 1`; DW4 to DW7 = 0.

Command stream, in order ("flush" here = PIPE_CONTROL, 4 dwords, with render target flush | depth cache flush | DC flush | CS stall;
"invalidate" = PIPE_CONTROL, 5 dwords, with stall at scoreboard | CS stall, then PIPE_CONTROL, 5 dwords, with state cache
invalidate; address and data dwords are 0):

1. flush; invalidate.
2. MI_LOAD_REGISTER_IMM, two pairs: CACHE_MODE_0_GEN7 (0x7000) = 0xffff0000, with bit 2 also set in the low half (0xffff0004) on
   Ivy Bridge GT1 and Bay Trail; CACHE_MODE_1 (0x7004) = 0xffff0040.
3. invalidate; flush; invalidate.
4. PIPELINE_SELECT media (DW0 = 0x69040001); MI_NOOP.
5. invalidate; flush.
6. STATE_BASE_ADDRESS (DW0 = 0x61010008), 10 dwords: general state base = buffer address | 1; surface state base = (buffer address
   + offset of the interface descriptor) | 1; dynamic state base = buffer address | 1; indirect object base = buffer address | 1;
   instruction base = buffer address | 1; then the four bound dwords 0, 1, 0, 1 (general bound not modified, dynamic bound modified to
   0, indirect bound not modified, instruction bound modified to 0; a bound of 0 with the modify bit means "no bound").
7. invalidate.
8. MEDIA_VFE_STATE (DW0 = 0x70000006), 8 dwords: DW1 = 0 (no scratch); DW2 = `((threads - 1) << 16) | (1 << 8)` (maximum threads,
   one URB entry); DW3 = 0; DW4 = 0 (URB entry size and CURBE size zero); DW5 to DW7 = 0.
9. MEDIA_INTERFACE_DESCRIPTOR_LOAD (DW0 = 0x70020002), 4 dwords: DW1 = 0, DW2 = 32 (descriptor bytes), DW3 = descriptor offset.
10. For each thread index i from 0 to threads - 1: MEDIA_OBJECT (DW0 = 0x71000007), 9 dwords: DW1 to DW5 = 0 (interface descriptor
    0, no indirect data); DW6 = `(y << 16) | x` with `x = (i mod 16) x 64` and `y = (i / 16) x 16`, so each thread works on its own
    block of the surface; DW7 = 0 and DW8 = 0x1e00 are inline data for the kernel.
11. MI_BATCH_BUFFER_END.

### Batch scanning (command parser)

On Gen7 a batch run from the aliasing PPGTT with the non-secure bit cannot be confined by hardware to harmless commands on all
engines, and user-space drivers need a few privileged registers. The kernel therefore copies each user batch to a shadow buffer,
checks every command, and if the scan accepts it runs the shadow copy as a privileged batch from the GGTT. The parser runs on every
Gen7 engine (`i915_cmd_parser.c`, `gem/i915_gem_execbuffer.c`). Scanning rules:

- Scan from the start until MI_BATCH_BUFFER_END. A batch without one inside its length fails.
- Look the command up in the engine's tables (Part 2 of the Registers companion) by masking DW0. A command found there has a fixed
  length or a length field mask (total length = masked field + 2) and follows its "Action".
- A command not in the tables is passed over using a default length mask chosen from DW0 bits 31:29 (the client: 0 MI, 2 blitter, 3
  render/media) and, for client 3, bits 28:27 (the sub-client; 2 = media): render engine: MI 0x3f, media sub-client 0xffff, other
  render commands 0xff; video engine: MI 0x3f, media sub-client 0xfff (0xffff when bits 26:24 are 6), other 0xff; blitter engine: MI
  0x3f, blitter client 0xff. A client outside these has no default and the batch fails.
- A command whose length runs past the end of the batch fails the batch.
- MI_BATCH_BUFFER_START inside a batch (chaining) is a violation on Gen7 (there is no jump whitelist).
- MI_LOAD_REGISTER_IMM, MI_LOAD_REGISTER_MEM, MI_STORE_REGISTER_MEM (and MI_LOAD_REGISTER_REG on Haswell) may name only whitelisted
  registers, and memory operands must not use the GGTT bit. A register with a required value (the "masked" entries of the whitelist)
  must receive exactly that value through MI_LOAD_REGISTER_IMM, and may not be the target of MI_LOAD_REGISTER_MEM or
  MI_LOAD_REGISTER_REG. Commands with a bit-mask check (the "B" action) must match it.

There are two kinds of failure, with different outcomes:

1. **Structural errors** (no MI_BATCH_BUFFER_END, a command running past the end, an unknown client, a bad length): the parser
   returns -EINVAL and the execbuffer call fails; nothing runs.
2. **Policy violations** (a command marked "rejected", a register outside the whitelist or with the wrong value, a failed bit-mask
   check, a chained MI_BATCH_BUFFER_START): the parser returns -EACCES internally and the batch still runs, but unprivileged from its
   original location, so the hardware's own non-secure restrictions apply to it.

How the shadow buffer and the "trampoline" implement both outcomes (`gem/i915_gem_execbuffer.c`, `i915_cmd_parser.c`):

1. The kernel allocates the shadow buffer from a pool, write-back cached, with room for the batch plus 8 bytes, and copies the batch
   into it (starting at the batch start offset; both the start offset and the length must be multiples of 8).
2. It binds the shadow twice: read-only in the context's PPGTT (the trampoline mapping) and in the GGTT (Gen7 uses the GGTT for the
   privileged copy; the dispatch is then flagged secure).
3. It scans the copy. On success it writes MI_BATCH_BUFFER_END at the batch's end in the shadow. On a policy violation it instead
   writes MI_BATCH_BUFFER_END at shadow offset 0 and, at the batch's end, an MI_BATCH_BUFFER_START that jumps to the user's
   original batch with the non-secure bit: bit 8 on Ivy Bridge and Bay Trail, bit 13 alone on Haswell (`i915_cmd_parser.c`; the
   kernel's own Haswell non-secure batch start from the ring sets bits 13 and 8, but this chained start sets only bit 13).
4. Submission emits two batch starts: first the GGTT shadow at offset 0, privileged; then a non-secure start of the trampoline
   mapping at offset batch length. After a clean scan the first runs the commands with privilege and the second lands on an
   MI_BATCH_BUFFER_END; after a violation the first ends at once and the second jumps to the original batch, which runs unprivileged.

Other execbuffer rules that are specific to Gen7 (the generic interface is in [MemoryAndSubmission.md](MemoryAndSubmission.md)):

- I915_EXEC_SECURE (a privileged batch submitted by a privileged client) needs DRM master and CAP_SYS_ADMIN (-EPERM otherwise). The
  batch object is then pinned in the GGTT, because on Ivy Bridge and Bay Trail one bit selects both the PPGTT and the non-secure
  mode, so a privileged batch must be a GGTT batch.
- I915_EXEC_GEN7_SOL_RESET is accepted only on the render engine of Gen7 (-EINVAL elsewhere): before the batch the kernel emits
  MI_LOAD_REGISTER_IMM of the four GEN7_SO_WRITE_OFFSET registers with 0, then MI_NOOP.
- A batch that has relocations is placed at or above 256 KiB of the address space (hangs were seen on Gen7 when a relocation's
  negative delta pointed below the batch's own address). Relocations are 32-bit on Gen7, must be 4-byte aligned and inside the
  object, may name only one write domain, and are skipped when the presumed offset is already right. Objects without the 48-bit flag
  stay below 4 GiB.

Register whitelist, render engine (64-bit registers allow both halves): GPGPU threads dispatched 0x2290; the pipeline statistics
0x2300 to 0x2357; RING_TIMESTAMP of the render (0x2358), video (0x12358) and blitter (0x22358) engines (read only in practice);
MI_PREDICATE_SRC0 0x2400, SRC1 0x2408; the indirect draw registers 0x2420 to 0x2440; GPGPU dispatch dimensions 0x2500 to 0x2508;
GEN7_SO_NUM_PRIMS_WRITTEN(0..3); GEN7_SO_PRIM_STORAGE_NEEDED(0..3); GEN7_SO_WRITE_OFFSET(0..3); GEN7_L3SQCREG1 0xb010;
GEN7_L3CNTLREG2 0xb020; GEN7_L3CNTLREG3 0xb024. Haswell adds CS_GPR0..15 (0x2600 + 8n); HSW_SCRATCH1 (0xb038), where only bit 27 may be
written and every other bit must be 0; HSW_ROW_CHICKEN3 (0xe49c), where only bit 6 and its mask bit 22 may be set. Blitter engine:
the three RING_TIMESTAMP registers and BCS_SWCTRL (0x22200). Video and video-enhancement engines: no register access.

The parser version reported to user space (I915_PARAM_CMD_PARSER_VERSION) tells Mesa which of these it may rely on: version 4 or later
lets a batch program the L3 registers and HSW_SCRATCH1/ROW_CHICKEN3; version 5 or later lets it load the GPGPU dispatch dimension
registers (indirect compute dispatch).

## 11. Rendering and compute state

All command and structure layouts are in [Gen7IvyBridgeHaswell.Commands.md](Gen7IvyBridgeHaswell.Commands.md). This section gives the
order, the rules and the per-chip differences a user-mode driver must respect. Shader code generation is in
[ExecutionUnitIsa.md](ExecutionUnitIsa.md).

### What changed against Gen6

- The geometry pipeline gains hull shader, tessellator and domain shader stages (3DSTATE_HS, _TE, _DS), each with its own URB
  allocation, constants, binding table and sampler pointers.
- State pointers are split into one command per stage (3DSTATE_BINDING_TABLE_POINTERS_VS/HS/DS/GS/PS,
  3DSTATE_SAMPLER_STATE_POINTERS_xS, 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP and _CC, 3DSTATE_BLEND_STATE_POINTERS,
  3DSTATE_CC_STATE_POINTERS, 3DSTATE_DEPTH_STENCIL_STATE_POINTERS), replacing the combined commands.
- The URB is configured per stage (3DSTATE_URB_VS/HS/DS/GS) with a start offset, entry size and entry count; push constants live in
  the first part of the URB, sized by 3DSTATE_PUSH_CONSTANT_ALLOC_xS.
- 3DSTATE_CONSTANT_xS takes up to four buffer ranges with read lengths (push constants from buffers).
- Setup is split: 3DSTATE_SBE carries the attribute routing, 3DSTATE_SF the rasterizer setup. Depth, stencil and HiZ buffers are three
  commands (3DSTATE_DEPTH_BUFFER, 3DSTATE_STENCIL_BUFFER, 3DSTATE_HIER_DEPTH_BUFFER) followed by 3DSTATE_CLEAR_PARAMS; stencil is
  always separate and W-tiled; depth has no combined depth-stencil formats.
- Stream output is a hardware stage: 3DSTATE_STREAMOUT, 3DSTATE_SO_DECL_LIST, 3DSTATE_SO_BUFFER, with write offsets in registers.
- RENDER_SURFACE_STATE is 8 dwords with multisample control-surface (MCS) fields; Haswell adds per-channel shader channel selects
  (texture swizzle in hardware) and integer border colours in a different layout.
- GPGPU: MEDIA_VFE_STATE with GPGPU mode, MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, then GPGPU_OBJECT (DW0 0x71040000) or
  GPGPU_WALKER (DW0 0x71050000); both exist on both generations, with different layouts.
- Haswell adds: 3DSTATE_VF (cut index for primitive restart, replacing the bit in 3DSTATE_INDEX_BUFFER), MI_MATH and the CS_GPR
  registers, MI_LOAD_REGISTER_REG, MI_PREDICATE result registers per slice, the resource streamer (hardware binding tables and gather
  constants: 3DSTATE_BINDING_TABLE_POOL_ALLOC, 3DSTATE_BINDING_TABLE_EDIT_xS, 3DSTATE_GATHER_*), PS "UAV only" mode, line stipple
  enable in 3DSTATE_SF, vertex buffers needing no end-address padding.

### Context start-up state (render engine, each new context)

1. PIPELINE_SELECT 3D (rules below).
2. STATE_SIP with offset 0 (system routine pointer; no system routine is used).
3. L3 configuration (below).
4. Ivy Bridge and Bay Trail only: MI_LOAD_REGISTER_IMM INSTPM (0x20c0) = masked-enable bit 6 (0x00400040), which makes
   3DSTATE_CONSTANT buffer addresses absolute instead of relative to the dynamic state base.
5. 3DSTATE_AA_LINE_PARAMETERS with zeros; 3DSTATE_POLY_STIPPLE_OFFSET with zeros.
6. Push constant allocation (below).
7. Vulkan-style drivers also set 3DSTATE_DRAWING_RECTANGLE to (0, 0)-(65535, 65535) with origin 0.

A compute-only context does PIPELINE_SELECT GPGPU and the L3 configuration.

### PIPELINE_SELECT

Before every PIPELINE_SELECT emit: PIPE_CONTROL with render target flush | depth cache flush | DC flush | CS stall; then PIPE_CONTROL
with texture, constant, state and instruction cache invalidates. On Ivy Bridge and Bay Trail (not Haswell), after selecting the 3D
pipeline the hardware needs one primitive to pass before state is reliable: emit a CS-stall PIPE_CONTROL with a write-immediate to a
scratch buffer, then a dummy 3DPRIMITIVE (point list, vertex count 0).

### STATE_BASE_ADDRESS

Five bases (general, surface, dynamic, indirect object, instruction) and four upper bounds, each with a modify-enable bit 0. Before
it: PIPE_CONTROL with render target flush | depth cache flush | DC flush, as an end-of-pipe sync (CS stall with a post-sync write).
After it: PIPE_CONTROL with texture, constant, state and instruction cache invalidates, also as an end-of-pipe sync. After changing
the surface state base, all binding table pointers must be re-emitted, and after changing the dynamic base all sampler, viewport, blend
and colour-calc pointers.

### PIPE_CONTROL rules on Gen7

A driver should funnel every PIPE_CONTROL through one function that applies these:

| Rule | Chips |
|---|---|
| State cache invalidate requires CS stall in the same command. | all |
| TLB invalidate requires CS stall and a post-sync operation (write immediate, depth count or timestamp) in the same command. | all |
| Media state clear and indirect-state-pointers disable require CS stall. | all |
| Depth stall must not be combined with render target flush or depth cache flush. | Ivy Bridge, Bay Trail |
| Stall at scoreboard must not be combined with depth stall or render target flush. Render target flush and stall at scoreboard must not be combined with write depth count or write timestamp. | all |
| Every fourth PIPE_CONTROL must have CS stall: count PIPE_CONTROLs since the last one with CS stall and set the bit on the fourth. | Ivy Bridge, Bay Trail |
| A CS stall needs one of: render target flush, depth cache flush, DC flush, stall at scoreboard, depth stall, or a post-sync operation. If none is present add stall at scoreboard. | all |
| "Flush LLC" requires a post-sync write immediate. Store-data-index and sync-GFDT require a post-sync operation. | all |
| Global snapshot count reset must not be used. | all |

### L3 cache configuration

The L3 is divided into "ways"; each partition gets a number of ways. Way size = 2 KiB x number of L3 banks (section 3), so the size
of a partition in KiB is `ways x 2 x banks`. Partitions: SLM (shared local memory for compute), URB, ALL (one shared data partition),
DC (data cluster), RO (all read-only data together), IS (instruction and state), C (constants), T (textures). A configuration uses
either RO or the three IS/C/T, and either ALL or DC.

Valid configurations for Ivy Bridge and Haswell (ways as SLM, URB, ALL, DC, RO, IS, C, T):

| # | SLM | URB | ALL | DC | RO | IS | C | T |
|---|---|---|---|---|---|---|---|---|
| 0 | 0 | 32 | 0 | 0 | 32 | 0 | 0 | 0 |
| 1 | 0 | 32 | 0 | 16 | 16 | 0 | 0 | 0 |
| 2 | 0 | 32 | 0 | 4 | 0 | 8 | 4 | 16 |
| 3 | 0 | 28 | 0 | 8 | 0 | 8 | 4 | 16 |
| 4 | 0 | 28 | 0 | 16 | 0 | 8 | 4 | 8 |
| 5 | 0 | 28 | 0 | 8 | 0 | 16 | 4 | 8 |
| 6 | 0 | 28 | 0 | 0 | 0 | 16 | 4 | 16 |
| 7 | 0 | 32 | 0 | 0 | 0 | 16 | 0 | 16 |
| 8 | 0 | 28 | 0 | 4 | 32 | 0 | 0 | 0 |
| 9 | 16 | 16 | 0 | 16 | 16 | 0 | 0 | 0 |
| 10 | 16 | 16 | 0 | 8 | 0 | 8 | 8 | 8 |
| 11 | 16 | 16 | 0 | 4 | 0 | 8 | 4 | 16 |
| 12 | 16 | 16 | 0 | 4 | 0 | 16 | 4 | 8 |
| 13 | 16 | 16 | 0 | 0 | 32 | 0 | 0 | 0 |

Valid configurations for Bay Trail:

| # | SLM | URB | ALL | DC | RO | IS | C | T |
|---|---|---|---|---|---|---|---|---|
| 0 | 0 | 64 | 0 | 0 | 32 | 0 | 0 | 0 |
| 1 | 0 | 80 | 0 | 0 | 16 | 0 | 0 | 0 |
| 2 | 0 | 80 | 0 | 8 | 8 | 0 | 0 | 0 |
| 3 | 0 | 64 | 0 | 16 | 16 | 0 | 0 | 0 |
| 4 | 0 | 60 | 0 | 4 | 32 | 0 | 0 | 0 |
| 5 | 32 | 32 | 0 | 16 | 16 | 0 | 0 | 0 |
| 6 | 32 | 40 | 0 | 8 | 16 | 0 | 0 | 0 |
| 7 | 32 | 40 | 0 | 16 | 8 | 0 | 0 | 0 |

Choosing: build a weight vector of what the workload needs (Mesa's default: URB 1.0, RO 1.0 (0.5 on Bay Trail), DC 0.1 if shaders
access memory through the data cluster, SLM 1 if compute needs shared local memory), normalize it to sum 1, normalize each
configuration's way counts the same way, and pick the configuration with the smallest sum of absolute differences; a configuration
that lacks a partition the workload needs (SLM, URB, or DC with no ALL) is excluded. With the defaults and no DC or SLM this selects
configuration 0. The URB size the 3D pipeline can use is the URB partition size: for example Ivy Bridge GT2, configuration 0: 32 ways
x 2 KiB x 4 banks = 256 KiB.

Programming (inside a batch, needs parser version 4, or done by the kernel):

1. PIPE_CONTROL: DC flush | CS stall. PIPE_CONTROL: texture, constant, instruction and state cache invalidates (plus CS stall by the
   rules above). PIPE_CONTROL: DC flush | CS stall. The L3 must be idle when its partitioning changes.
2. MI_LOAD_REGISTER_IMM GEN7_L3SQCREG1 (0xb010): set "convert to uncached" for each of DC, IS, C and T whose partition (or the RO
   partition that contains it) has zero ways; general-priority squash credit field = its default (7 on Ivy Bridge, 0xd on Bay Trail,
   0xc on Haswell); high-priority credit field = its default (3 on Gen7, 4 on Haswell). Field positions are in the Commands companion
   under the L3SQCREG1 register.
3. MI_LOAD_REGISTER_IMM GEN7_L3CNTLREG2 (0xb020): SLM enable = (SLM ways > 0); URB low bandwidth = SLM enabled and not Bay Trail; URB
   allocation = URB ways (minus 32 on Bay Trail); on Ivy Bridge and Bay Trail the "ALL" allocation field = ALL ways (the field does not
   exist on Haswell); RO allocation = RO ways, low bandwidth 0; DC allocation = DC ways, low bandwidth 0.
4. MI_LOAD_REGISTER_IMM GEN7_L3CNTLREG3 (0xb024): IS, C and T allocations = their ways; low-bandwidth bits 0.
5. Haswell: HSW_SCRATCH1 (0xb038) bit 27 = 1 when there is no DC partition, else 0; HSW_ROW_CHICKEN3 (0xe49c) = mask bit 22 with
   bit 6 = the same value. L3 atomics must stay disabled whenever no DC partition exists, or the machine can hang.

Field positions of the L3 registers (all plain, not masked, except ROW_CHICKEN3):

| Register | Ivy Bridge, Bay Trail | Haswell |
|---|---|---|
| L3SQCREG1 0xb010 | 19:16 high-priority credits (default 3); 23:20 general-priority credits (default 7, Bay Trail 0xd); 24 convert DC to uncached; 25 IS; 26 C; 27 T | 18:14 high-priority credits (default 4); 23:19 general-priority credits (default 0xc); 24 to 27 as on Gen7 |
| L3CNTLREG2 0xb020 | 0 SLM enable; 6:1 URB ways; 7 URB low bandwidth; 13:8 ALL ways; 19:14 RO ways; 20 RO low bandwidth; 26:21 DC ways; 27 DC low bandwidth | same without the ALL field (bits 13:8 unused) |
| L3CNTLREG3 0xb024 | 6:1 IS ways; 7 IS low bandwidth; 13:8 C ways; 14 C low bandwidth; 20:15 T ways; 21 T low bandwidth | same |
| HSW_SCRATCH1 0xb038 | (not present) | 27 L3 data atomics disable |
| HSW_ROW_CHICKEN3 0xe49c | (not present) | masked: 6 L3 global atomics disable, 22 its write enable |

With these defaults the "credits only" value of L3SQCREG1 is 0x00730000 on Ivy Bridge, 0x00d30000 on Bay Trail (the kernel also
writes this value at initialization as a workaround) and 0x00610000 on Haswell; OR in the convert bits.

### URB and push constant allocation

The URB is addressed in 8 KiB chunks. Push constants take the first chunks: the push constant space is 16 KiB (32 KiB on Haswell GT3)
and 3DSTATE_PUSH_CONSTANT_ALLOC_VS/HS/DS/GS/PS (sub-opcodes 0x12 to 0x16) give each stage an offset and size in KiB (multiples of
2 KiB on Haswell GT3). A simple split is one fifth each for VS, HS, DS and GS and the remainder for PS; the golden state gives all
of it to PS (8 KiB at offset 0). On Ivy Bridge, follow the allocation commands with a CS-stall PIPE_CONTROL (with a post-sync write)
or the new allocation may not take effect; Haswell and Bay Trail do not need it. Changing the allocation invalidates the constants:
re-emit 3DSTATE_CONSTANT_xS for all stages.

Entry limits (entries per stage, and the entry size unit is 64 bytes):

| Chip | Min VS / HS / DS / GS entries | Max VS / HS / DS / GS entries |
|---|---|---|
| Ivy Bridge GT1, Bay Trail | 32 / 1 / 10 / 2 | 512 / 32 / 288 / 192 |
| Ivy Bridge GT2 | 32 / 1 / 10 / 2 | 704 / 64 / 448 / 320 |
| Haswell GT1 | 32 / 1 / 10 / 2 | 640 / 64 / 384 / 256 |
| Haswell GT2, GT3 | 64 / 1 / 10 / 2 | 1664 / 128 / 960 / 640 |

Allocation algorithm (stages VS, HS, DS, GS; `size[s]` = entry size in 64-byte units from the shader's output layout):

1. `urb_chunks = urb_size_KiB / 8`; `push_chunks = push_constant_KiB / 8`.
2. Entry counts must be multiples of `granularity[s]` = 8 when `size[s] < 9`, else 1.
3. `min_entries[s]` = the chip minimum for an active stage (HS at least 1), 0 for an inactive one, rounded up to the granularity; an
   active stage with granularity 8 and minimum 0 gets 8.
4. `chunks[s] = ceil(min_entries[s] x size[s] x 64 / 8192)`; `wants[s] = ceil(max_entries[s] x size[s] x 64 / 8192) - chunks[s]` (both 0
   for inactive stages).
5. `remaining = min(urb_chunks - push_chunks - sum(chunks), sum(wants))`. Give VS, HS and DS in that order
   `round(wants[s] x remaining / total_wants)` extra chunks, reducing `remaining` and `total_wants` as each is served; give what is left
   to GS.
6. `entries[s] = chunks[s] x 8192 / (size[s] x 64)`, clamped to the chip maximum and rounded down to the granularity.
7. Starting offsets: the first stage starts at `push_chunks`; each following stage with entries starts after the previous one's
   chunks; a stage with no entries is given the first offset.
8. Emit 3DSTATE_URB_VS, _HS, _DS, _GS (sub-opcodes 0x30 to 0x33) with start (in 8 KiB units), entry size minus 1 and entry count.
   All four must be emitted together. On Ivy Bridge (not Bay Trail, not Haswell), emit a PIPE_CONTROL with depth stall | write
   immediate (to a scratch buffer) before 3DSTATE_URB_VS, and likewise before 3DSTATE_CONSTANT_VS and 3DSTATE_VS: the VS state
   commands are otherwise not latched reliably on that chip. The Gallium driver applies the rule to exactly these three commands;
   it does not emit the extra PIPE_CONTROL before 3DSTATE_BINDING_TABLE_POINTERS_VS or 3DSTATE_SAMPLER_STATE_POINTERS_VS.

### Draw-time rules and per-chip differences

- **Constants.** 3DSTATE_CONSTANT_xS: up to four ranges (address, read length in 32-byte units). On Ivy Bridge and Bay Trail place
  used ranges in slots starting at 0, with range 0 relative to the dynamic state base unless INSTPM bit 6 is set; on Haswell fill the
  highest slots first (a command with slot 3 empty followed by one with slot 0 used needs a flush in between otherwise). The sum of
  the read lengths of the four ranges of one stage is at most 64 units (2048 bytes).
- **Primitive restart.** Ivy Bridge and Bay Trail: cut index enable bit in 3DSTATE_INDEX_BUFFER; the cut index is the all-ones value
  of the index format, other values need software handling. Haswell: 3DSTATE_VF with the enable bit and an arbitrary cut index.
- **Vertex buffers.** The end address in 3DSTATE_VERTEX_BUFFERS is inclusive. Ivy Bridge reads up to 2 bytes past the last element of
  some formats: map 2 extra bytes beyond the buffer (Haswell and Bay Trail do not need it).
- **Vertex formats needing shader fix-ups** on Ivy Bridge and Bay Trail: the 2_10_10_10 scaled/normalized/integer formats are fetched
  as R10G10B10A2_UINT and converted in the vertex shader; three-component 8 and 16 bit integer formats are fetched as their
  four-component form. Haswell fetches them natively.
- **Geometry shader.** On Ivy Bridge GT2, when the GS enable bit changes between two 3DSTATE_GS commands, emit a CS-stall PIPE_CONTROL
  first. The "reorder" bit of 3DSTATE_GS has different meanings: on Ivy Bridge setting it gives triangle-strip vertex order that keeps
  orientation (clearing it does not); on Haswell setting it gives the order of the OpenGL specification. Set it on both.
- **3DSTATE_SF** needs the depth buffer format (D16, D24X8, D32F) in its own field for depth bias scaling; set D16 when no depth buffer
  is bound.
- **Samplers.** For 1D textures program the T wrap mode as "wrap"; the hardware wrongly looks at it. Cube maps must use the same mode
  on all three coordinates, CUBE or CLAMP only (before Haswell); on Ivy Bridge and Bay Trail integer-format cube maps misbehave with
  CUBE mode: use CLAMP. Border colour state is 32-byte aligned; on Haswell integer formats use a different layout (per channel-size)
  that must be 512-byte aligned, with missing channels 0 and missing alpha 1.
- **Texture swizzle.** Haswell: shader channel select fields in RENDER_SURFACE_STATE. Ivy Bridge and Bay Trail: the shader must swizzle.
- **PS without render targets.** Haswell: if the shader has side effects (stores, atomics) but no writable render target and no depth
  write, set the "PS UAV only" field of 3DSTATE_WM. Use early depth/stencil control
  "PSEXEC" when the shader has side effects and "PREPS" when early tests are forced.
- **Stream output.** Program buffer write offsets by loading GEN7_SO_WRITE_OFFSET(n) (0x5280 + 4n) with MI_LOAD_REGISTER_IMM (0 to
  restart) or MI_LOAD_REGISTER_MEM (to resume), and save them with MI_STORE_REGISTER_MEM when pausing. Counters
  GEN7_SO_NUM_PRIMS_WRITTEN(n) and GEN7_SO_PRIM_STORAGE_NEEDED(n) are read with MI_STORE_REGISTER_MEM around the draws. SO_DECL_LIST
  entries for all four streams are interleaved per row; a stream with fewer declarations pads with "hole" entries.
- **Indirect draws.** Load the 3DPRIM registers (0x2430 to 0x2440) with MI_LOAD_REGISTER_MEM and set the "indirect parameter enable"
  bit of 3DPRIMITIVE. Draw-count predication and transform-feedback draw counts use MI_PREDICATE with the SRC0/SRC1 registers;
  arithmetic on register values (MI_MATH) exists only on Haswell, so Ivy Bridge and Bay Trail must read back on the CPU.
- **End of batch.** Before MI_BATCH_BUFFER_END emit PIPE_CONTROL with stall at scoreboard | CS stall, then PIPE_CONTROL with
  indirect-state-pointers disable | CS stall, so that a context saved here does not hold push-constant pointers into buffers that may
  be freed; then re-emit constants in the next batch. Haswell render batches additionally emit, before those: a flush, a
  3DSTATE_CC_STATE_POINTERS with a valid pointer, and a PIPE_CONTROL with render target flush | CS stall (a workaround for state lost
  across context switches).
- **Compute.** Before MEDIA_VFE_STATE emit a CS-stall PIPE_CONTROL. MEDIA_VFE_STATE: GPGPU mode bit set; maximum threads =
  `max_compute_threads x subslices - 1`; "bypass gateway control" set; "reset gateway timer" set; per-thread scratch space field:
  Haswell `log2(bytes) - 11` (0 = 2 KiB up to 10 = 2 MiB), Ivy Bridge and Bay Trail `bytes / 1024 - 1` (0 = 1 KiB to 11 = 12 KiB).
  Interface descriptor data is 64-byte aligned in the dynamic state; Haswell adds a cross-thread constant read length. Indirect
  dispatch loads 0x2500, 0x2504 and 0x2508 with MI_LOAD_REGISTER_MEM and uses MI_PREDICATE to skip the walker when any dimension is 0.

### Depth, stencil and HiZ buffers

The depth buffer, the stencil buffer and the hierarchical depth (HiZ) buffer are bound with 3DSTATE_DEPTH_BUFFER,
3DSTATE_STENCIL_BUFFER and 3DSTATE_HIER_DEPTH_BUFFER, always emitted together and followed by 3DSTATE_CLEAR_PARAMS (DW1 = the depth
clear value in the buffer's own format, DW2 bit 0 = value valid). Before the group emit three PIPE_CONTROLs: depth stall; depth cache
flush; depth stall. When a buffer is absent emit its command with a null surface type / zero address.

- Depth formats (3-bit field of 3DSTATE_DEPTH_BUFFER): 1 = D32_FLOAT, 3 = D24_UNORM_X8_UINT, 5 = D16_UNORM. There is no packed
  depth-stencil format: stencil is always its own R8_UINT, W-tiled surface, whose pitch field is programmed as twice the real pitch.
- The same depth format must be repeated in 3DSTATE_SF (depth buffer surface format field) on Ivy Bridge, Bay Trail and Haswell.
- The HiZ buffer covers the depth buffer at 16 bytes per 8 x 4 pixel block (one byte per two pixels). It is laid out like the depth
  surface (same levels, layers and sample count, interleaved for multisampling) in its own tiling whose physical tile is the 128-byte x
  32-row Y tile holding 16 x 16 blocks. 3DSTATE_HIER_DEPTH_BUFFER takes its pitch (bytes minus 1), MOCS and address; HiZ is enabled by
  the "hierarchical depth buffer enable" bit of 3DSTATE_DEPTH_BUFFER. Mesa gives a depth buffer a HiZ buffer whenever it is not also
  used as a stencil buffer.

The three HiZ maintenance operations are draws of one rectangle (RECTLIST, 3 vertices, viewport transform off, clipper perspective
divide off, solid fill, no cull) with all geometry stages, stream output and blending off, no pixel shader kernel (thread dispatch
off in 3DSTATE_WM, but 16-pixel dispatch enabled in 3DSTATE_PS because the hardware requires at least one dispatch mode; maximum
threads programmed; on Haswell sample mask 1), covering the whole level with the rectangle's right and bottom edges rounded up to
multiples of 8 and 4 pixels, one layer per draw:

| Operation | 3DSTATE_WM DW1 bit | DEPTH_STENCIL_STATE | Use |
|---|---|---|---|
| Depth clear (fast clear) | bit 30 (depth buffer clear) | depth write on, depth test off; when stencil is cleared too: stencil test on, function ALWAYS, pass op REPLACE, write mask = the cleared bits, reference (in COLOR_CALC_STATE) = the clear value | clears depth to the 3DSTATE_CLEAR_PARAMS value through the HiZ buffer |
| Depth resolve (full resolve) | bit 28 (depth buffer resolve enable) | depth write on, depth test on with function NEVER | writes the values implied by HiZ into the depth buffer, so that it can be sampled or read by the CPU |
| HiZ resolve (ambiguate) | bit 27 (hierarchical depth buffer resolve enable) | depth write on, depth test off | recomputes HiZ from the depth buffer after the depth buffer was written without HiZ |

The depth buffer of a level must be resolved before it is sampled as a texture (the sampler cannot read HiZ on these chips), before
CPU access, and before it is rendered to with HiZ disabled; HiZ must be re-derived (or the level marked as having no valid HiZ) after
such writes.

### Fast colour clear and multisample control surfaces (MCS)

RENDER_SURFACE_STATE DW6 binds an auxiliary "MCS" surface: bit 0 MCS enable, bits 11:3 its pitch in tiles minus 1, bits 31:12 its
page address (the low 12 bits of DW6 carry the control bits, so the address is relocated as `address + low_bits`). Two uses share the
field:

1. **Multisampled colour surfaces** (4x and 8x, array layout): the MCS stores, per pixel, which of the sample slices each sample
   refers to: 1 byte per pixel for 4x and 4 bytes per pixel for 8x, one level, the same number of layers, any tiling (Mesa uses
   Y). With MCS enabled the surface is "compressed": samples are only valid as interpreted through the MCS, which the sampler does
   itself when the MCS is bound in the texture's surface state.
2. **Single-sampled render targets** (fast clear only): the buffer holds 1 bit per block of pixels saying "this block is clear".
   Only for formats of 32, 64 or 128 bits per pixel that are render targets (the "Fast clear" column of the Formats companion),
   only X- or Y-tiled surfaces, and on Gen7 only surfaces with one level and one layer. Block size (pixels) and the alignment and
   scale factors that follow from it:

| Main surface | Block w x h | Fast clear: align rectangle to | then divide x, y by | Resolve: round up and divide x, y by |
|---|---|---|---|---|
| 32 bpp, X-tiled | 16 x 2 | 256 x 64 | 128, 32 | 8, 1 |
| 64 bpp, X-tiled | 8 x 2 | 128 x 64 | 64, 32 | 4, 1 |
| 128 bpp, X-tiled | 4 x 2 | 64 x 64 | 32, 32 | 2, 1 |
| 32 bpp, Y-tiled | 8 x 4 | 128 x 128 | 64, 64 | 4, 2 |
| 64 bpp, Y-tiled | 4 x 4 | 64 x 128 | 32, 64 | 2, 2 |
| 128 bpp, Y-tiled | 2 x 4 | 32 x 128 | 16, 64 | 1, 2 |

   The buffer has width / block width by height / block height bits and uses the Y tile geometry. On Haswell the fast-clear rectangle
   must be aligned to twice the values in the "align" column (the divisors do not change).

Operations (each is a RECTLIST draw to the surface bound as render target 0 with its MCS enabled, pixel shader writing a constant
colour, blending off, all colour channels written, clamps to the render target format enabled):

- **Fast clear**: set "render target fast clear enable" (3DSTATE_PS DW4 bit 8). Rectangle = the area to clear, with its left/top
  rounded down and right/bottom rounded up to the alignment and then all four coordinates divided by the scale factors: for the
  single-sampled case from the table; for multisampled surfaces align to 16 x 4 (4x) or 4 x 4 (8x) and divide by 8, 2 (4x) or 2, 2
  (8x). The hardware writes only the MCS; the colour buffer keeps stale data.
- The clear colour is not stored in the MCS but in every surface state that names the surface: RENDER_SURFACE_STATE DW7 bits 31
  (red), 30 (green), 29 (blue), 28 (alpha), one bit per channel. So only colours whose channels are each 0 or 1 can be fast cleared;
  Mesa also refuses integer formats, partial rectangles, and a view format that would interpret the colour differently from the
  surface's own format.
- **Resolve** (single-sampled case): set "render target resolve enable" (3DSTATE_PS DW4 bit 6). Rectangle = the whole surface, right
  and bottom rounded up to and divided by the "resolve" factors of the table. The hardware writes the clear colour into the blocks
  marked clear and clears the marks. Required before the surface is sampled (the sampler ignores the single-sample MCS on these
  chips), scanned out, read by the CPU, or rendered to with a surface state that lacks the MCS or has another clear colour.
- A multisampled surface with MCS is not resolved in place: it stays compressed, and a multisample resolve (a draw sampling it with
  its MCS bound) produces the single-sampled result.
- Multisampled render targets with a signed-integer channel must not use MCS (or multisampling at all) unless all channels are
  written; Mesa does not multisample such formats on Gen7.
- MCS values of a multisampled surface that software must know (`blorp/blorp_nir_builder.h`, `blorp/blorp_blit.c`,
  `gallium/drivers/crocus/crocus_resource.c`):
  - **All ones means "fast-cleared"**: the pixel has the clear colour of the surface state. For 4x the byte is 0xFF, for 8x the
    dword is 0xFFFFFFFF (for 2x, which Gen7 does not use for colour, the low two bits are 0b11). A newly allocated MCS must
    therefore be filled with 0xFF bytes, which marks the whole surface cleared; crocus does this on allocation and then performs a
    fast clear (or writes the clear colour) before first use, so that the stale colour data is never seen.
  - **Zero means every sample of the pixel is stored in sample slice 0.** A resolve or a multisample fetch may then read slice 0
    alone (the `ld2dss` sampler message) instead of all samples; Mesa's resolve shader skips the other fetches in that case and
    also when the value is all ones.
  - Other values say which slice holds each sample. How the bits are assigned to samples (2 bits per sample for 4x fits the byte; 8x
    needs 3 bits per sample in the dword) is not stated in any source read; software never needs it, since the sampler decodes
    the MCS itself (`ld_mcs` then `ld2dms` messages), but it is listed in section 19.

### Surface layout rules

Format values and per-chip capabilities are in [Gen7IvyBridgeHaswell.Formats.md](Gen7IvyBridgeHaswell.Formats.md).


Mip levels of 2D and cube surfaces are laid out as on earlier generations: level 0 at the top, level 1 below it, levels 2 and up in a
column to the right of level 1. Each level is aligned to (halign, valign) samples:

| Surface | halign | valign |
|---|---|---|
| Depth, D16 | 8 | 4 |
| Depth, other formats | 4 | 4 |
| Stencil | 8 | 8 |
| Compressed formats | block size | block size |
| Multisampled | 4 | 4 |
| Y-tiled render target | 4 | 4 |
| Everything else | 4 | 2 |

YUV formats, and R32G32B32_FLOAT on Ivy Bridge and Bay Trail, only work with valign 2: such a format cannot be multisampled and, as a
render target, cannot be Y-tiled. The chosen alignments are written into RENDER_SURFACE_STATE (vertical alignment 2 or 4, horizontal 4
or 8).

Array layers: each layer is a full mip chain; the row distance between layers ("QPitch") is the aligned height of the layer's chain
when the surface has one level or is not depth/stencil ("compact"), otherwise `h0 + h1 + 12 x valign` where h0 and h1 are the aligned
heights of levels 0 and 1; a single-layer surface uses the compact form. 3D surfaces store level l as rows of `2^l` slices.

Multisampling: sample counts 1, 4 and 8 (there is no 2x mode on Gen7). Depth, stencil
and HiZ are always "interleaved" (IMS): the surface is physically 2x wide and 2x high for 4x, 4x wide and 2x high for 8x, with samples
interleaved in pixel blocks; logical dimensions are first rounded up to even. Colour surfaces are "array" layouts (each sample a
separate slice, UMS, or with a multisample control surface, CMS: MCS format with 1 byte per pixel for 4x and 4 bytes for 8x) unless a
limit forces interleaving: 8x wider than 8192 must be array; 8x higher than 4194304 or 4x higher than 8388608 rows, and the formats
I24X8, L24X8, A24X8 and R24_UNORM_X8, must be interleaved. Multisampled surfaces have one level and cannot be linear. MCS surfaces are
Y-tiled. Standard sample positions (x, y in pixels): 1x (0.5, 0.5); 4x (0.375, 0.125), (0.875, 0.375), (0.125, 0.625), (0.625, 0.875);
8x (0.5625, 0.3125), (0.4375, 0.6875), (0.8125, 0.5625), (0.3125, 0.1875), (0.1875, 0.8125), (0.0625, 0.4375), (0.6875, 0.9375),
(0.9375, 0.0625); 3DSTATE_MULTISAMPLE takes them as 4-bit fractions (multiply by 16).

Tiling constraints: depth must be Y-tiled; stencil must be W-tiled (allocate it with a row pitch as if it were Y-tiled and tell the
hardware twice the pitch); display surfaces linear or X-tiled; multisampled surfaces Y-tiled (or W for stencil). Size limits follow
from the field widths of RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER in the Commands companion (width and height fields of 14 bits,
value minus 1); the Vulkan driver advertises 8192 as the largest 2D dimension on Gen7.

### Resource streamer, hardware binding tables and gather constants (Haswell)

Haswell's render engine has a resource streamer: a second command reader that runs alongside the command streamer and builds binding
tables and push constants in hardware. Mainline Mesa's `gen75.xml` defines its commands and structures (they are in the Commands
companion); this is what they do:

| Command or structure | Layout | Purpose |
|---|---|---|
| BINDING_TABLE_EDIT_ENTRY (structure, one dword) | bits 15:0 surface state pointer (an offset; the description file gives no unit or base, see section 19), bits 23:16 binding table index | one edit of a hardware-built binding table |
| 3DSTATE_BINDING_TABLE_EDIT_VS/HS/DS/GS/PS (opcode 0, sub-opcodes 0x43 to 0x47) | DW1 bits 1:0 edit target (1 core 0, 2 core 1, 3 all cores), bits 31:16 binding table block clear mask; then one edit entry per dword | edits the stage's binding table in place instead of uploading a new one |
| 3DSTATE_BINDING_TABLE_POOL_ALLOC (opcode 1, sub-opcode 0x19, 3 dwords) | DW1 bits 31:12 pool base address, bit 11 pool enable, bits 10:7 MOCS; DW2 bits 31:12 pool upper bound | memory where the hardware keeps the binding tables it builds; with the pool enabled, binding table pointers are offsets in the pool |
| GATHER_CONSTANT_ENTRY (structure, 16 bits) | bits 15:8 constant buffer offset, bits 7:4 channel mask, bits 3:0 binding table index offset | one 16-byte constant gathered from a buffer |
| 3DSTATE_GATHER_CONSTANT_VS/HS/DS/GS/PS (VS: opcode 0, sub-opcode 0x34) | DW1 bits 31:16 constant buffer valid mask, bits 15:12 constant buffer binding table block; DW2 bits 22:6 gather buffer offset, bit 4 DX9 constant enable; then two entries per dword | builds a stage's push constants from buffers |
| 3DSTATE_GATHER_POOL_ALLOC (opcode 1, sub-opcode 0x1A, 3 dwords) | DW1 base address, bit 11 enable, bits 5:4 must be one, bits 3:0 MOCS; DW2 upper bound | memory for gathered constants |
| MI_RS_CONTROL (MI opcode 0x06) | bit 0: 1 start, 0 stop | runs or stops the resource streamer |
| MI_RS_CONTEXT (MI opcode 0x0F) | bit 0: 1 save, 0 restore | saves or restores the streamer's state |
| MI_RS_STORE_DATA_IMM (MI opcode 0x2B, 4 dwords) | address and data | a store done by the resource streamer |
| MI_BATCH_BUFFER_START bit 10 | resource streamer enable for the batch | |
| MI_SET_CONTEXT DW1 bits 3 and 2 | resource streamer state save enable, restore enable | |

The resource streamer cannot be used under Linux: I915_PARAM_HAS_RESOURCE_STREAMER (36) reports 0, I915_EXEC_RESOURCE_STREAMER
(bit 15 of the execbuffer flags) is in the invalid-flags mask and fails with -EINVAL (`i915_getparam.c`,
`gem/i915_gem_execbuffer.c`). The command parser's Haswell render table lets MI_RS_CONTROL, MI_RS_CONTEXT and MI_RS_STORE_DATA_IMM
through without further checks (action "S", `i915_cmd_parser.c`), but since only the kernel writes the batch-start command that
would enable the streamer (a chained MI_BATCH_BUFFER_START is a violation, section 10), a user batch cannot run with it enabled. The
classic i965 driver once used it for hardware binding tables; that code is gone from mesa-amber, and no current driver uses it.
A driver should leave the pools disabled and program binding tables and push constants the ordinary way (section 11). The rules for
enabling it (ordering against the command streamer, pool sizing, what the context image holds) are not in any source read (section
19).

## 12. Display

The display engine is documented in [DisplayLegacy.md](DisplayLegacy.md) (Ivy Bridge: three pipes on the CPU with FDI links to the
Panther Point or Cougar Point PCH; Bay Trail: two pipes with DPIO PHYs reached over the IOSF sideband of section 6; Haswell: DDI ports,
power wells and the Lynx Point PCH). GT-side items that touch the display:

- The interrupt registers of both are shared (section 14).
- Scan-out buffers are GGTT mapped, X-tiled or linear, uncached on Ivy Bridge and Bay Trail and write-through on Haswell eDRAM parts
  (section 9).
- The clock gating writes of section 7 step 6 include display-related chicken bits (IVB_CHICKEN3) because they sit in the same
  hardware block.
- Bit-6 swizzling (section 7 step 7) is decided from the memory controller state that the display document describes.
- RING_MI_MODE bit 14 (asynchronous-flip performance mode disable) is set as a render engine workaround (section 16).
- Where the display-side power and memory features of these chips are specified in DisplayLegacy.md: frame buffer compression in
  section 12.20, the panel power sequencer in 12.16, display power wells (Haswell's power well and the Bay Trail Punit islands) in
  7.7 and 15.1, Haswell intermediate pixel storage in 15.4, LCPLL off and package C8 in 15.5; panel self refresh is listed among
  Haswell's eDP features there.

## 13. Video and other engines

- **Video engine (BSD).** One ring at base 0x12000 with the bring-up, flush and breadcrumb sequences of section 10 (MI_FLUSH_DW with
  bit 7 when invalidating). It has no logical context. It executes the MFX commands listed in
  [Gen7IvyBridgeHaswell.MediaCommands.md](Gen7IvyBridgeHaswell.MediaCommands.md): pipe mode select, surface state, pipe and indirect
  buffer addresses, picture states and slice/bitstream objects for AVC, VC-1, MPEG-2 and JPEG decode and AVC/MPEG-2 encode. The
  order in which a decoder or encoder emits them, the values it writes, the scratch buffer sizes, the Ivy Bridge JPEG workaround and
  the encoder's motion estimation on the render engine's media pipeline are in
  [Gen7IvyBridgeHaswell.Video.md](Gen7IvyBridgeHaswell.Video.md) (from the VA-API driver, intel-vaapi-driver).
- **Video enhancement engine (VEBOX, Haswell).** One ring at base 0x1a000; its user interrupt and error interrupt are delivered
  through the PM interrupt registers (section 14), not through GTIIR. Its three commands (VEB_STATE, VEB_SURFACE_STATE,
  VEB_DNDI_IECP_STATE) and the denoise/deinterlace and image-enhancement state tables are in
  [Gen7IvyBridgeHaswell.Video.md](Gen7IvyBridgeHaswell.Video.md) sections 8 and 9; the Mesa description files do not contain them.
- **Blitter engine.** One ring at base 0x22000 with the non-render flush and breadcrumb sequences. Its commands are the XY blits of
  the earlier generations (client 2 in DW0 bits 31:29, opcode in bits 28:22, length minus 2 in the low bits), whose full layouts are
  in [Gen4Gen5.Commands.md](Gen4Gen5.Commands.md). The Gen7 description files of Mesa do not redefine them and mainline Mesa does not
  use the blitter on Gen7, but two drivers that did use it on Gen6 and Gen7 confirm the encodings and add the Gen7 rules: the
  classic i965 driver (mesa-amber `src/mesa/drivers/dri/i965/brw_blit.c`, `brw_defines.h`) and the X.org driver's SNA back end
  (xf86-video-intel `src/sna/sna_blt.c`, `kgem.c`, `sna_reg.h`). See "Blitter commands on Gen7" below.
- **Media/GPGPU pipeline on the render engine**: section 11 ("Compute") and the residual clear of section 10 are complete examples.

### Blitter commands on Gen7

Opcodes (DW0 = `2 << 29 | opcode << 22 | flags | (length - 2)`):

| Opcode | Command | Length on Gen6/7 | Notes |
|---|---|---|---|
| 0x01 | XY_SETUP_BLT | 8 | sets BR13, clip rectangle, colours and pattern base for the following XY_PIXEL, XY_SCANLINE and XY_TEXT commands |
| 0x03 | XY_SETUP_CLIP_BLT | 3 | clip rectangle only |
| 0x11 | XY_SETUP_MONO_PATTERN_SL_BLT | 9 | setup with a mono pattern (SNA's solid fills) |
| 0x24 | XY_PIXEL_BLT | 2 | |
| 0x25 | XY_SCANLINES_BLT | 3 | |
| 0x31 | XY_TEXT_IMMEDIATE_BLT | 3 + data | bit 16 byte-packed glyph data; the mono data follows inline |
| 0x40 | COLOR_BLT | 5 | non-XY form |
| 0x43 | SRC_COPY_BLT | 6 | non-XY form |
| 0x50 | XY_COLOR_BLT | 6 | solid fill |
| 0x51 | XY_PAT_BLT | 6 | |
| 0x52 | XY_MONO_PAT_BLT | 9 | |
| 0x53 | XY_SRC_COPY_BLT | 8 | copy |
| 0x54 | XY_MONO_SRC_COPY_BLT | 8 | |
| 0x57 | XY_FULL_MONO_PATTERN_BLT | not used by the sources | |
| 0x58 | XY_FULL_MONO_PATTERN_MONO_SRC_BLT | 12 | |
| 0x71 | XY_MONO_SRC_COPY_IMM_BLT | 7 + data dwords | |
| 0x72 | XY_PAT_BLT_IMMEDIATE | not used by the sources | |

The lengths are those SNA and i965 emit for generations before Broadwell; on Broadwell and later every address takes two dwords and
the lengths grow.

DW0 flags: bit 21 write alpha and bit 20 write colour (both set for 32-bit pixels, otherwise neither); bit 15 source tiled; bit 11
destination tiled.

BR13 (DW1 of the XY commands): bits 15:0 the destination pitch; bits 23:16 the raster operation (the 4-bit logic op replicated into
both nibbles: 0xCC source copy, 0xF0 pattern (solid) fill, 0x00 clear, 0xFF set); bits 25:24 colour depth: 0 8 bit, 1 RGB565, 2
ARGB1555, 3 32 bit. i965 treats the field as bits 26:24 and also defines 4 (16:16:16:16) and 5 (32:32:32:32), but never emits them
on Gen6/7: it copies wider pixels as two or four times as many 32-bit (or narrower) pixels. In XY_SETUP_BLT i965 also sets BR13 bit 29
for its text blits (the field's name is not in the source).

Coordinates are packed `(y << 16) | x`, 16 bits each, with the right and bottom edges exclusive. XY_COLOR_BLT: DW2 top-left, DW3
bottom-right, DW4 destination address, DW5 colour. XY_SRC_COPY_BLT: DW2, DW3 destination rectangle, DW4 destination address, DW5
source top-left, DW6 source pitch, DW7 source address. XY_SETUP_BLT: DW2 clip top-left, DW3 clip bottom-right, DW4 destination
address, DW5 background colour, DW6 foreground colour, DW7 pattern base address. XY_TEXT_IMMEDIATE_BLT: DW1 top-left, DW2
bottom-right, then the glyph bits.

Rules:

1. Pitch is a signed 16-bit value: bytes for a linear surface, dwords for a tiled one, so a linear pitch must be below 32 KiB and a
   tiled pitch below 128 KiB. Pitches must be dword aligned, and a tiled pitch must be a multiple of the tile width (512 bytes X,
   128 bytes Y).
2. Offsets and addresses must be aligned to the pixel size. A tiled surface's base address must be 4 KiB aligned.
3. Coordinates are 16-bit: i965 splits larger copies into pieces of at most 16384 pixels in each direction.
4. The tiled bits select X tiling. For Y tiling set BCS_SWCTRL (0x22200, masked; bit 0 source Y-tiled, bit 1 destination Y-tiled)
   with MI_LOAD_REGISTER_IMM. The register is saved with the engine's power context, not with any logical context (mesa-amber
   `brw_blit.c`, `set_blitter_tiling`), so a batch must
   set it before its Y-tiled blits and reset it before it ends. Before changing it, idle the blitter with MI_FLUSH_DW (4 dwords on
   Gen7); SNA emits the flush whenever the batch already holds blits. SNA probes whether the kernel lets it load the register (the
   command parser's whitelist) and falls back to the render engine for Y-tiled surfaces if not.
5. SNA follows an XY_SRC_COPY_BLT whose source and destination are the same object with a dummy XY_SETUP_CLIP_BLT (three dwords,
   all zero after DW0) on Gen6 and later; the source gives no reason, and a driver should do the same for overlapping copies.
6. i965 ends a batch of blits with a flush so that the results are visible to the render engine. SNA sizes its blitter batches at 16
   KiB on Gen7.

## 14. Interrupts

All sources are delivered through one PCI interrupt. Registers come in sets of four: ISR (live status, read only), IMR (1 = masked),
IIR (latched, write 1 to clear), IER (1 = enabled to raise the CPU interrupt). A bit must be unmasked in IMR to latch in IIR and
enabled in IER to interrupt.

### Ivy Bridge and Haswell

| Offset | Name | Contents |
|---|---|---|
| 0x44000-0x4400c | DEISR, DEIMR, DEIIR, DEIER | display; DEIER bit 31 is the master enable for everything, including GT and PM |
| 0x44010-0x4401c | GTISR, GTIMR, GTIIR, GTIER | GT |
| 0x44020-0x4402c | GEN6_PMISR, PMIMR, PMIIR, PMIER | RPS events, and VEBOX on Haswell |
| 0xc4000-0xc400c | SDEISR, SDEIMR, SDEIIR, SDEIER | PCH (south display) |

GT interrupt bits (GTIIR and the engine's RING_IMR use the same positions):

| Bit | Source |
|---|---|
| 0 | render engine user interrupt (MI_USER_INTERRUPT) |
| 3 | render engine command streamer error |
| 5 | L3 parity error, slice 0 |
| 11 | L3 parity error, slice 1 (Haswell GT3) |
| 12 | video engine user interrupt |
| 15 | video engine command streamer error |
| 22 | blitter engine user interrupt |
| 25 | blitter engine command streamer error |

PM interrupt bits:

| Bit | Source |
|---|---|
| 1 | RPS down evaluation interval expired |
| 2 | RPS up evaluation interval expired |
| 4 | RPS down threshold |
| 5 | RPS up threshold |
| 6 | RPS down timeout |
| 10 | VEBOX user interrupt (Haswell) |
| 12 | VEBOX command streamer error (Haswell) |

Setup:

1. Reset: write DEIER = 0; for each set write IMR = 0xffffffff, IER = 0, then IIR = 0xffffffff twice with a read in between (a
   second event can be queued behind the first).
2. GTIMR = 0xffffffff with the parity bits cleared on chips with L3 parity (bit 5, plus bit 11 on Haswell GT3); GTIER = parity bits |
   bit 0 | bit 12 | bit 22.
3. PMIMR = 0xffffffff; PMIER = bit 10 on Haswell, else 0. RPS bits are added to PMIER and unmasked in PMIMR when RPS is enabled.
4. Per engine, when a waiter needs the user interrupt: clear the engine's bit in GTIMR (VEBOX: bit 10 in PMIMR) and write the
   engine's RING_IMR = ~(user interrupt bit); the render engine also keeps the parity bits unmasked in its RING_IMR. Write RING_IMR
   first and read it back before unmasking GTIMR (or PMIMR), so the engine mask is in effect first. When no waiter
   remains write RING_IMR = 0xffffffff (render: all but the parity bits) and set the GTIMR bit again.
5. Program the display and PCH sets, then set DEIER bit 31.

Handler:

1. Read DEIER, write it back with bit 31 cleared (blocks new interrupts while handling). On Ivy Bridge with a PCH also write SDEIER
   = 0 and restore it at the end (prevents a lost PCH interrupt).
2. Read GTIIR; if non-zero write the value back (acknowledge) and dispatch: user interrupts wake the waiters of the engine, whose
   completion is judged by the sequence number in the status page; error bits are logged; parity bits start the parity procedure.
3. Read DEIIR, acknowledge, dispatch (display document).
4. Read GEN6_PMIIR; if non-zero acknowledge and dispatch: RPS bits go to the frequency algorithm of section 15 (mask them in PMIMR
   until the deferred work has run), bit 10 wakes VEBOX waiters.
5. Restore DEIER (and SDEIER).

### L3 parity error handling (Ivy Bridge, Haswell)

On a parity interrupt (deferred work, forcewake held):

1. Mask the parity bits in GTIMR.
2. Read GEN7_MISCCPCTL (0x9424), write it with bit 0 cleared (DOP clock gating off), read back.
3. For each slice whose bit fired: read GEN7_L3CDERRST1(slice) (0xb008 + 0x200 x slice). Row = bits 24:14, bank = bits 12:11, sub-bank
   = bits 10:8. Write the register = bit 13 (valid, write 1 to clear) | bit 7 (enable), read back. Report row, bank, sub-bank and
   slice to the administrator.
4. Restore GEN7_MISCCPCTL.
5. Unmask the parity bits in GTIMR.

Remapping: the administrator (or a driver policy) supplies a 128-byte table per slice; the driver writes it to GEN7_L3LOG(slice, 0..31)
with MI_LOAD_REGISTER_IMM on the next context switch of every context (section 10) and again after each reset. Linux exposes the
tables as the sysfs files `l3_parity` (slice 0) and `l3_parity_slice_1`; IGT's `tools/intel_l3_parity.c`, the tool that writes them,
defines the table format:

- 32 dwords per slice, one per (bank, sub-bank) pair: dword index = bank x 8 + sub-bank, with banks 0 to 3 and sub-banks 0 to 7.
- Each dword can disable (remap to spare) up to two rows of its bank and sub-bank:

  | Bits | Field |
  |---|---|
  | 31:21 | second row number (11 bits, 0 to 2047) |
  | 20:17 | reserved, 0 |
  | 16 | second row valid |
  | 15:5 | first row number |
  | 4:1 | reserved, 0 |
  | 0 | first row valid |

- The same row must not be entered twice; a third row of the same bank and sub-bank cannot be remapped. A row number comes straight
  from the parity report (GEN7_L3CDERRST1 bits 24:14), so the usual policy is: on a parity error, add the reported row to the
  dword of the reported bank and sub-bank, and write the table.
- IGT treats the part as having 8 banks on GT2 and 4 on GT1 (2 otherwise), 8 sub-banks per bank and 128 KiB per bank, while its
  table (and the 32-register GEN7_L3LOG array) has room for banks 0 to 3 only. It accepts row numbers below 4096 although the row
  fields hold 11 bits, and notes that the row size is fixed on Ivy Bridge and variable on Haswell. Rows above 2047 and banks above 3
  therefore cannot be expressed in the table; a parity report naming one cannot be remapped. IGT refuses Gen6 and Bay Trail.

Haswell only, for testing: HSW_SCRATCH1 (0xb038) can inject a parity error. Write bit 0 (inject enable) with bit 1 the slice, bits
3:2 the bank, bits 6:4 the sub-bank and bits 17:7 the row; bit 28 makes the injected error hang the GPU instead of only reporting
it. Bank 3 cannot be injected. Ivy Bridge has no injection. (The command parser lets a user batch write only bit 27 of this
register, section 10, so injection is a kernel or debugfs-level operation.)

### Bay Trail

| Offset | Name | Contents |
|---|---|---|
| 0x4400c | VLV_MASTER_IER | bit 31 master enable |
| 0x1820a0, 0x1820a4, 0x1820a8, 0x1820ac | VLV_IER, VLV_IIR, VLV_IMR, VLV_ISR | display (pipe events, port hotplug) |
| 0x44010-0x4401c | GT set | as above (no parity bits) |
| 0x44020-0x4402c | PM set | as above (no VEBOX) |

Handler: read GTIIR, GEN6_PMIIR and VLV_IIR; if all are zero return. Write VLV_MASTER_IER = 0; save VLV_IER and write VLV_IER = 0;
acknowledge GTIIR and PMIIR by writing them back; handle pipe status and hotplug status (display document) and write VLV_IIR back;
restore VLV_IER; write VLV_MASTER_IER = bit 31; then dispatch the GT and PM bits as above.

### Error state

After an engine error or a hang: read per engine RING_IPEIR, RING_IPEHR, RING_INSTDONE, RING_ACTHD, RING_BBADDR, RING_HEAD/TAIL/CTL,
the fault register and, for the render engine, the slice-common (0x7100), sampler (0xe160) and row (0xe164) INSTDONE registers; read
ERROR_GEN6 (0x40a0) and DONE_REG (0x40b0). Clear PGTBL_ER (0x2024) by writing it back, clear RING_IPEIR, clear EIR (0x20b0) by writing
it back (bits that stay set must be masked in EMR 0x20b4 to stop an interrupt storm), and clear the fault registers.

The full set the kernel captures on Gen7 for a hang report (`i915_gpu_error.c`), which is the useful list for a driver's own
crash dump:

| Scope | Registers |
|---|---|
| Per engine (offset from the engine base unless an address is given) | RING_PSMI_CTL (0x50), the engine's fault register (section 5), RING_ESR (0xb8), RING_DMA_FADD (0x78), RING_IPEIR (0x64), RING_IPEHR (0x68), RING_INSTPS (0x70), RING_BBADDR (0x140), RING_BBSTATE (0x110), RING_INSTDONE and, for render, the slice-common/sampler/row INSTDONE set, RING_INSTPM (0xc0), RING_ACTHD (0x74), RING_START/HEAD/TAIL/CTL, RING_MI_MODE (0x9c), the status-page address register (0x4080/0x4180/0x4280/0x4380), RING_MODE_GEN7 (0x29c), RING_PP_DIR_BASE (0x228), CCID (0x180: bit 0 valid, bit 2 extended state restore enable, bit 3 extended state save enable; meaningful on the render engine, which alone has a context image) |
| Global | GTIER, EIR (0x20b0), PGTBL_ER (0x2024), FORCEWAKE_MT, ERROR_GEN6 (0x40a0), DONE_REG (0x40b0), GAM_ECOCHK (0x4090), GAC_ECO_BITS (0x14090), every fence register as a 64-bit value (FENCE_REG_GEN6, 0x100000 + 8n). On Bay Trail the kernel reads FORCEWAKE_VLV first and then overwrites the value with FORCEWAKE_MT, because the Gen7 rule runs after the Bay Trail one; a driver should record FORCEWAKE_VLV there |

The context-size registers (GEN7_CXT_SIZE 0x21a8, CXT_SIZE 0x21a0) are not part of the kernel's capture; it reads them once at
engine set-up (`gt/intel_engine_cs.c`, section 10). The kernel also copies the guilty batch, the ring contents and the context image into the report.

## 15. Power, clocks, thermal, reset

### Reset

Registers: GEN6_GDRST (0x941c). Bits: 0 full GT, 1 render, 2 media (video engine), 3 blitter, 4 video enhancement.

1. Take forcewake. For each engine being reset: stop it (section 10 "Stopping a ring"; retry with a 20 ms wait if it does not idle).
2. Write GEN6_GDRST with the bits to reset (a plain write, not a masked one).
3. Wait until `GDRST & bits` reads 0 (timeout 2 ms). On success the kernel repeats steps 2 and 3 once more (a second, no-op reset
   serializes with the first, whose register clearing can lag the acknowledge). Then wait 50 us. GDRST is outside the forcewake
   range and needs no FIFO check.
4. Full reset clears every GT register (rings, modes, workarounds, RC6/RPS, L3 remap) but not the GGTT contents or display. Re-run
   section 7 steps 6 to 9 and 12, restore fence registers, and force a context reload on the render engine. Requests that were in the
   ring are lost: resubmit the innocent ones after moving HEAD past the guilty request (set RING_HEAD during bring-up to the offset
   after it).
5. Single-engine reset resets only that engine's registers; re-run the ring bring-up and the engine workarounds.

Hang detection is left to the driver: the hardware raises no "hang" interrupt. An engine stuck with RING_CTL bit 11 (RING_WAIT) set
can be kicked by writing RING_CTL back with that bit set. The policy Linux uses on Gen7 (`gt/intel_engine_heartbeat.c`,
`gt/intel_reset.c`, `gt/intel_ring_submission.c`, `i915_gpu_error.c`), a reasonable model to copy:

1. **Heartbeat.** Every engine has a heartbeat interval, 2500 ms by default (`heartbeat_interval_ms` in the engine's sysfs
   directory; 0 turns hang detection off). When the engine is busy, the kernel submits a minimum-priority request from its own
   kernel context every interval. Ring submission has no scheduler, so that request simply queues behind the work.
2. **Declaring a hang.** If the previous heartbeat request has still not completed when the next interval expires, the engine is
   declared hung and an engine reset with error capture follows. If the kernel cannot even take the lock of its own timeline twice
   in a row, it reports "no heartbeat" and resets the same way.
3. **Reset.** Try a single-engine reset (GEN6_GDRST engine bit); fall back to a full GT reset if that fails. Stopping a ring before
   reset waits up to 100 ms ("stop timeout").
4. **Blame.** On the hung engine the first request that has not completed is guilty. Its fence completes with -EIO, the commands of
   its payload in the ring are overwritten with MI_NOOP (the breadcrumb at its end is kept, so the request still signals), and
   RING_HEAD restarts at the beginning of that request. Every later request on the engine is innocent: it gets -EAGAIN internally and
   is replayed unchanged.
5. **Banning.** A guilty context's hang count goes up. The context is banned (all its future submissions fail) if it is marked
   non-recoverable, or if this hang is its third within 120 seconds (the kernel keeps the times of the two previous hangs and bans
   when the older of them is less than 120 s ago). A context created as not bannable is exempt. Repeated bans also
   count against the client (file descriptor).
6. **Capture.** The error state above is recorded once per reset and kept until user space reads and clears it.

### RC6 (render standby), Ivy Bridge and Haswell

Enable (forcewake held):

| Register | Value |
|---|---|
| GEN6_RC_CONTROL 0xa090 | 0 first (disable while programming) |
| GEN6_RC1_WAKE_RATE_LIMIT 0xa098 | 1000 << 16 |
| GEN6_RC6_WAKE_RATE_LIMIT 0xa09c | (40 << 16) \| 30 |
| GEN6_RC6pp_WAKE_RATE_LIMIT 0xa0a0 | 30 |
| GEN6_RC_EVALUATION_INTERVAL 0xa0a8 | 125000 |
| GEN6_RC_IDLE_HYSTERSIS 0xa0ac | 25 |
| RING_MAX_IDLE (base + 0x54), every engine | 10 |
| GEN6_RC_SLEEP 0xa0b0 | 0 |
| GEN6_RC1e_THRESHOLD 0xa0b4 | 1000 |
| GEN6_RC6_THRESHOLD 0xa0b8 | 50000 |
| GEN6_RC6p_THRESHOLD 0xa0bc | 150000 |
| GEN6_RC6pp_THRESHOLD 0xa0c0 | 64000 |
| GEN6_RC_CONTROL 0xa090 | bit 31 \| bit 27 \| bit 18, plus bit 17 (RC6p) on Ivy Bridge |

Time values are in units of 1.28 us. The kernel writes the final control value when the GT becomes busy ("unpark"). When the GT is
known idle ("park") it writes GEN6_RC_CONTROL = bit 18 only (software control) and GEN6_RC_STATE (0xa094) = target << 16 to enter
the deepest enabled state immediately (target 4 for RC6, 5 when RC6p is enabled, 6 when RC6pp is enabled). Disable: GEN6_RC_CONTROL
= 0, GEN6_RC_STATE = 0.

Residency counters (0x138108 RC6, 0x13810c RC6p, 0x138110 RC6pp) count in units of 1.28 us and wrap at 32 bits; read them without
forcewake.

### RC6, Bay Trail

1. Power context: VLV_PCBR (0x182120) must hold the physical address of a 24 KiB area in stolen memory. If the firmware left it 0,
   allocate 24 KiB from stolen memory and write its physical address (bits 31:12). If it is non-zero, mark that range as in use.
2. GEN6_RC_CONTROL = 0. GEN6_RC6_WAKE_RATE_LIMIT = 0x00280000. GEN6_RC_EVALUATION_INTERVAL = 125000. GEN6_RC_IDLE_HYSTERSIS = 25.
   RING_MAX_IDLE = 10 for every engine. GEN6_RC6_THRESHOLD = 0x557.
3. VLV_COUNTER_CONTROL (0x138104) = masked-enable bits 15, 5, 4, 1 and 0 (residency counters on, high range).
4. GEN6_RC_CONTROL = bit 28 (timeout mode) | bit 24.

Bay Trail residency counters are 40 bits wide behind a 32-bit register: with VLV_COUNTER_CONTROL bit 15 set the register shows the
upper 32 bits, with it clear the lower 32. Read: set the high range, read upper; clear it, read lower; set it, read upper again and
repeat (at most twice) until two consecutive upper reads agree; value = `(upper << 8) | lower` (the upper read shows bits 39:8, the
lower read bits 31:0). Convert to nanoseconds by multiplying with 1000000 and dividing by the CZ clock frequency in kHz (see "Bay
Trail clocks" below). For comparison, Ivy Bridge and Haswell counters convert with a factor of 1280 ns per count.

Bay Trail loses the contents of its Gunit and of many GT registers when the SoC enters S0ix (system suspend, and run-time suspend of
the device). Registers used:

| Offset | Name | Bits |
|---|---|---|
| 0x130090 | VLV_GTLC_WAKE_CTRL | bit 0 allow wake requests; bit 24 media context exists; bit 25 render context exists |
| 0x130094 | VLV_GTLC_PW_STATUS | bit 0 allow-wake acknowledge; bit 1 a GT register was accessed while wake was forbidden (write 1 to clear); bit 5 media well is up; bit 7 render well is up |
| 0x130098 | VLV_GTLC_SURVIVABILITY_REG | bit 2 force the GFX clock on; bit 3 GFX clock is running |

Suspend, after the driver has quiesced the engines and disabled RC6 and interrupts:

1. Wait until bits 5 and 7 of VLV_GTLC_PW_STATUS are both 0 (GT wells down; timeout 3 ms, a timeout is only logged). Bits 24 and 25
   of VLV_GTLC_WAKE_CTRL should both be set. If VLV_GTLC_PW_STATUS bit 1 is set, write it back to clear it.
2. Set VLV_GTLC_SURVIVABILITY_REG bit 2 and wait until bit 3 is set (timeout 20 ms; fail the suspend on timeout).
3. Clear VLV_GTLC_WAKE_CTRL bit 0, read the register back, wait until VLV_GTLC_PW_STATUS bit 0 reads 0 (timeout 3 ms). On failure
   set the bit again and abort.
4. Save the registers of the list below.
5. Clear VLV_GTLC_SURVIVABILITY_REG bit 2.

Resume: set the GFX clock force (step 2); restore the saved registers; set VLV_GTLC_WAKE_CTRL bit 0 and wait for the acknowledge;
clear the clock force; clear a pending "access while forbidden" flag; after a run-time resume redo the clock gating writes of
section 7 step 6.

Registers saved and restored (restore in this order; plain 32-bit writes except where noted):

| Offset | Name | Note |
|---|---|---|
| 0x4028 | GEN7_WR_WATERMARK | |
| 0x402c | GEN7_GFX_PRIO_CTRL | |
| 0x4030 | ARB_MODE | masked register: restore as `value \| 0xffff0000` |
| 0x4034, 0x4038 | GEN7_GFX_PEND_TLB0, GEN7_GFX_PEND_TLB1 | |
| 0x403c + 4n, n = 0..12 | GEN7_LRA_LIMITS(n) | 13 registers |
| 0x4070, 0x4074 | GEN7_MEDIA_MAX_REQ_COUNT, GEN7_GFX_MAX_REQ_COUNT | |
| 0x4080 | render status page address | |
| 0x4090 | GAM_ECOCHK | |
| 0x4180, 0x4280 | video and blitter status page addresses | |
| 0x4700 | GEN7_TLB_RD_ADDR | |
| 0x9024, 0x9028 | VLV_G3DCTL, VLV_GSCKGCTL | |
| 0x907c | GEN6_MBCTL | |
| 0x9400, 0x9408 | GEN6_UCGCTL1, GEN6_UCGCTL3 | |
| 0x9410, 0x9414 | GEN6_RCGCTL1, GEN6_RCGCTL2 | |
| 0x9420 | GEN6_RSTCTL | |
| 0x9424 | GEN7_MISCCPCTL | |
| 0xa000 | GEN6_GFXPAUSE | |
| 0xa080, 0xa084 | GEN6_RPDEUHWTC, GEN6_RPDEUC | |
| 0xa180 | ECOBUS | |
| 0xa294 | VLV_PWRDWNUPCTL | |
| 0xa010 | GEN6_RP_DOWN_TIMEOUT | |
| 0xa088 | GEN6_RPDEUCSW | |
| 0xa0b0 | GEN6_RCUBMABDTMR | |
| 0xa0bc | VLV_RCEDATA | |
| 0xa194 | VLV_SPAREG2H | |
| 0x44014, 0x4401c | GTIMR, GTIER | |
| 0x44024, 0x4402c | GEN6_PMIMR, GEN6_PMIER | |
| 0x4f100 + 4n, n = 0..7 | GEN7_GT_SCRATCH(n) | 8 registers |
| 0x101000 | TILECTL | |
| 0x120008 | GTFIFOCTL | |
| 0x130090 | VLV_GTLC_WAKE_CTRL | restore every bit except bit 0 (keep the live allow-wake bit) |
| 0x130098 | VLV_GTLC_SURVIVABILITY_REG | restore every bit except bit 2 (keep the live clock force) |
| 0x1300a4 | VLV_PMWGICZ | |
| 0x182030, 0x182034 | VLV_GU_CTL0, VLV_GU_CTL1 | |
| 0x182120 | VLV_PCBR | |
| 0x182064 | VLV_GUNIT_CLOCK_GATE2 | |

The meaning of most of these registers is not given in the sources; they are saved and restored as opaque values.

Punit power gates for the GT: the Punit's power-gate registers (PUNIT_REG_PWRGT_CTRL 0x60 and PUNIT_REG_PWRGT_STATUS 0x61, two bits
per island: 0 power on, 1 clock gated, 2 reset, 3 power gated) number the render island 0 and the media island 1
(`include/drm/intel/vlv_iosf_sb_regs.h`). i915 never writes those two islands: the GT wells go down and up on their own with RC6 and
forcewake, and the driver only observes them through VLV_GTLC_PW_STATUS bits 7 (render) and 5 (media) as in the suspend sequence
above. A driver should do the same and leave islands 0 and 1 alone. The display islands of the same registers (3 display, 5 and up
the DPIO PHY lanes) and their sequence are in [DisplayLegacy.md](DisplayLegacy.md) section 7.7.

### Bay Trail clocks

Two clock frequencies are needed by the power code, both read from the clock control unit (CCK, sideband port 0x14):

1. HPLL VCO: CCK register 0x08 bits 1:0 select 800, 1600, 2000 or 2400 MHz (values 0 to 3).
2. A CCK clock divider register holds the divider in bits 4:0 (bits 12:8 are the divider currently in effect; if they differ a
   change is in progress). Output frequency = `round(2 x reference / (divider + 1))`.
3. CZ clock = CCK register 0x62 applied to the HPLL VCO frequency.
4. GPLL reference = CCK register 0x67 applied to the CZ clock. This is `gpll_ref_kHz` of the frequency-code formula below.

(The display core clock uses the same formula with CCK register 0x6b, and the display reference clock with 0x6c.)

### RPS (frequency scaling), Ivy Bridge and Haswell

Frequencies are 8-bit values in units of 50 MHz.

Limits: read GEN6_RP_STATE_CAP (0x145998): RP0 = bits 7:0 (maximum non-overclocked), RP1 = bits 15:8 (default efficient), RPn = bits
23:16 (minimum). Haswell: efficient frequency RPe = pcode command 0x1a, bits 15:8 of the reply, clamped to [RPn, RP0]. Overclocking:
pcode command 0x0c; if bit 31 of the reply is set, the maximum becomes the reply's low byte.

Requesting a frequency `f`:

1. Choose the power mode from `f` (below) and program it if it changed.
2. GEN6_RPNSWREQ (0xa008) = `f << 24` on Haswell; `(f << 25)` on Ivy Bridge (offset field and aggressive-turbo bit 0).
3. GEN6_RP_INTERRUPT_LIMITS (0xa014) = `max_limit << 24`, plus `min_limit << 16` when `f <= min_limit`.
4. GEN6_PMINTRMSK (0xa168) = ~(wanted events), where wanted = (down threshold | down timeout | up EI expired, when `f > min_limit`) |
   (up threshold | up EI expired, when `f < max_limit`), restricted to the events enabled (up threshold, down threshold, down timeout
   on these chips). On all Gen7 chips bit 2 (up EI expired) must never be masked in this register, whatever the wanted set: with it
   masked, a batch that loops forever can hard-hang the machine. Always clear bit 2 in the value written.

Enable: GEN6_RP_DOWN_TIMEOUT (0xa010) = 50000; GEN6_RP_IDLE_HYSTERSIS (0xa070) = 10; program a power mode; request the efficient
frequency; unmask and enable PM bits 4, 5 and 6.

Power modes (written when the mode changes):

| Mode | Up interval | Up threshold | Down interval | Down threshold |
|---|---|---|---|---|
| Low | 16000 us | 95 % | 32000 us | 85 % |
| Between | 13000 us | 95 % | 32000 us | 85 % |
| High | 10000 us | 95 % | 32000 us | 85 % |

Registers: GEN6_RP_UP_EI (0xa068) = up interval; GEN6_RP_UP_THRESHOLD (0xa02c) = up interval x up %; GEN6_RP_DOWN_EI (0xa06c) = down
interval; GEN6_RP_DOWN_THRESHOLD (0xa030) = down interval x down %; all converted to 1.28 us units (microseconds x 1000 / 1280).
GEN6_RP_CONTROL (0xa024) = bit 11 | (2 << 9) | bit 8 | bit 7 | (2 << 3) | 2 = 0x00000d92.

Mode choice for a new frequency `f` given the current one `cur`: from Low go to Between when `f > RPe + 1` and `f > cur`; from Between
go to Low when `f <= RPe` and `f < cur`, or to High when `f >= RP0` and `f > cur`; from High go to Between when `f < (RP1 + RP0) / 2`
and `f < cur`. Then force Low when `f <= min_limit` and High when `f >= max_limit`.

Frequency algorithm on a PM interrupt (state: `adj`, the last step, initially 0):

- Up threshold: `adj = adj > 0 ? 2 x adj : 1`; if `cur >= max_limit` then `adj = 0`.
- Down timeout: if `cur > RPe` the new frequency is RPe, else if `cur > min_limit` it is `min_limit`; `adj = 0`.
- Down threshold: `adj = adj < 0 ? 2 x adj : -1`; if `cur <= min_limit` then `adj = 0`.
- New frequency = `cur + adj`, clamped to [min_limit, max_limit]; request it; re-enable the PM bits.
- A waiter that needs a result urgently may "boost": request the maximum (or a configured boost frequency) and set `adj = 0`.
- While a display flip is pending ("interactive" mode) the kernel forces the High power mode whatever the frequency.
- When the GT idles ("park"): request the idle frequency (the minimum, or RPe), mask all RPS events (GEN6_PMINTRMSK = 0xfffffffb,
  keeping bit 2 clear).

Current actual frequency: GEN6_RPSTAT1 (0xa01c) bits 14:8 on Ivy Bridge, bits 13:7 on Haswell.

### Ring and CPU minimum frequency table (Ivy Bridge, Haswell)

The pcode needs to know which CPU and ring (LLC) frequency to hold for each GPU frequency, so that the shared cache is fast enough.
For each GPU frequency `g` from the maximum down to the minimum, send pcode command 0x08 with data `g | (ia << 8) | (ring << 16)`:

- `min_ring` = `(DCLK (0x145e04) & 0xf) x 8 / 3` rounded, in 100 MHz units (the memory clock in 266.67 MHz units, converted).
- Haswell: `ring = max(min_ring, g x 5 / 4)`, `ia = 0`.
- Ivy Bridge: `ring = 0`; `ia` = 800 MHz when `g < 15` (below 750 MHz), else `max_cpu_MHz - (max_gpu - g) x 180 / 2`, where
  `max_cpu_MHz` is the CPU's maximum frequency and `max_gpu` the largest GPU frequency value; then divide by 100 and round to nearest.

### RPS, Bay Trail

The frequency is requested from the Punit over the sideband (port 0x04):

- Request: write Punit register 0xd4 (GPU_FREQ_REQ) = the 8-bit frequency code.
- Status: Punit register 0xd8 (GPU_FREQ_STS): bits 15:8 current frequency code; bit 4 GPLL enabled.
- Limits: maximum = NC-port (0x11) fuse register 0x1c bits 10:3, capped at 0xea; guaranteed (RP1) = the same register bits 18:11;
  efficient (RPe) = `(fuse 0x30 bits 31:27) | ((fuse 0x34 bits 2:0) << 5)`; minimum = `max(Punit 0xd3 & 0xff, 0xc0)`.
- Code to frequency: `MHz = gpll_ref_kHz x (code - 0xb7) / 1000`, rounded; frequency to code: `round(1000 x MHz / gpll_ref_kHz) +
  0xb7`. The GPLL reference frequency comes from the clock unit ("Bay Trail clocks" above).
- Enable (MMIO, forcewake held): GEN6_RP_DOWN_TIMEOUT = 1000000; GEN6_RP_UP_THRESHOLD = 59400; GEN6_RP_DOWN_THRESHOLD = 245000;
  GEN6_RP_UP_EI = 66000; GEN6_RP_DOWN_EI = 350000; GEN6_RP_IDLE_HYSTERSIS = 10; GEN6_RP_CONTROL = bit 11 | (2 << 9) | bit 8 | bit 7 |
  (2 << 3) | 1. Punit register 0x04 (turbo SoC override) = 1 | 2 | (6 << 2). The only hardware event used is "up EI expired" (PM bit
  2): on each one the driver compares the render and media C0 residency counters (0x138118, 0x13811c) over the interval and treats
  more than 95 % busy as an up-threshold event and less than 85 % as a down-threshold event, then runs the algorithm above.
  Exact comparison: let `elapsed_us` be the wall-clock time since the previous sample and `c0` the larger of the two counter deltas
  (render, media; 32-bit wrapping subtraction). With `time = elapsed_us x cz_clock_kHz` and `busy = c0 x 1000 x 100 x 256`: up
  when `busy > time x 95`, down when `busy < time x 85`. The first sample after enabling only records the counters.

### Performance observation (OA) unit, Haswell

Haswell is the only chip of this document on which the kernel drives the observation architecture: a block of the render engine
that samples sets of performance counters into a memory buffer, periodically or on events. It is optional for a driver.

| Offset | Name | Fields |
|---|---|---|
| 0x2360 | GEN7_OACONTROL | bits 31:12 context to restrict counting to (the page-aligned GGTT address of its context image); bits 11:6 timer period exponent; bit 5 timer enable; bits 4:2 report format; bit 1 per-context mode; bit 0 enable |
| 0x2364 | GEN7_OASTATUS1 | bits 31:6 tail pointer (GGTT address, 64-byte units); bits 5:3 buffer size select when written (7 = 16 MiB); bit 2 counter overflow; bit 1 buffer overflow; bit 0 report lost |
| 0x2368 | GEN7_OASTATUS2 | bits 31:6 head pointer; bit 0 buffer is addressed through the GGTT (0 = PPGTT) |
| 0x23b0 | GEN7_OABUFFER | buffer GGTT address (page aligned); bit 3 overrun disable; bit 2 edge trigger; bit 1 stop/resume enable; bit 0 resume |
| 0x2710-0x272c | OASTARTTRIG1..8 | start trigger configuration (part of a counter configuration) |
| 0x2740-0x275c | OAREPORTTRIG1..8 | report trigger configuration |
| 0x2770-0x27ac | OACEC0..7, two registers each | custom event counter configuration |
| 0x9840 | GDT_CHICKEN_BITS | bit 7 enable the signal network (NOA) that feeds the counters |

Report formats (OACONTROL bits 4:2) and the size of one report: 0 = A13, 64 bytes; 1 = A29, 128; 2 = A13 + B8 + C8, 128; 4 = B4 + C8,
64; 5 = A45 + B8 + C8, 256; 6 = B4 + C8 + A16, 128; 7 = C4 + B8, 64 (format 3, A29 + B8 + C8, is 192 bytes and is not used because it
does not divide the buffer size). Each report starts with a report id dword (0 means "not written") and a timestamp dword.
Sampling period = `2^(exponent + 1)` ticks of the 12.5 MHz timestamp clock (80 ns x 2^(exponent + 1)); the exponent is at most 31.

Sequence:

1. Allocate a 16 MiB buffer, zero it, map it in the GGTT.
2. Open the clock gates the unit needs: clear GEN7_MISCCPCTL (0x9424) bit 0 (DOP clock gating) and set the CS-unit clock gate
   disable bit, bit 7, of GEN6_UCGCTL1 (0x9400).
3. Write the counter configuration: a list of (register, value) pairs chosen by the tool that wants the counters, restricted to
   the "mux" ranges 0x9800-0x9888, 0x91b8-0x91cc, 0xe180, 0x9e80-0x9ea4, 0x9ec0 and 0x25100-0x2ff90 and to the trigger and
   event-counter ranges of the table. The kernel emits it as MI_LOAD_REGISTER_IMM commands on the render engine. The six Haswell
   metric sets of Mesa (`src/intel/perf/oa-hsw.xml`: RenderBasic, ComputeBasic, ComputeExtended, MemoryReads, MemoryWrites,
   SamplerBalance), each a NOA list and an OA list of register writes plus the equations that turn the A45_B8_C8 report (format 5)
   into named counters, are in [Gen7IvyBridgeHaswell.PerfCounters.md](Gen7IvyBridgeHaswell.PerfCounters.md).
4. Buffer pointers: GEN7_OASTATUS2 = buffer address | bit 0 (head); GEN7_OABUFFER = buffer address; GEN7_OASTATUS1 = buffer
   address | (7 << 3) (tail and size).
5. GEN7_OACONTROL = context address (per-context mode only) | (exponent << 6) | bit 5 (if periodic) | (format << 2) | bit 1 (per-context
   mode) | bit 0.
6. Reading: tail = GEN7_OASTATUS1 & 0xffffffc0 (the hardware may still be writing the newest report: only trust a tail that has
   been stable for about 100 us). Consume reports from head to tail modulo 16 MiB, skipping any whose first dword is 0, and zero the
   first two dwords of each consumed report. Then write GEN7_OASTATUS2 = `((buffer address + head) & 0xffffffc0) | bit 0`.
7. Status: bit 1 of GEN7_OASTATUS1 (buffer overflow) means reports were lost: disable, reinitialize the pointers and enable again.
   Bit 0 (report lost) stays set once raised, so remember that it was seen and ignore it until the next re-enable.
8. Disable: GEN7_OACONTROL = 0, wait until bit 0 reads 0 (timeout 50 ms); restore the clock gates of step 2 and clear
   GDT_CHICKEN_BITS bit 7.

### Software counters (the i915 PMU), all three chips

Besides the OA unit, Linux exports counters that it computes by sampling registers (`i915_pmu.c`); a driver that wants the same
"engine busy" and "frequency" figures can copy the method:

1. A timer samples every 5 ms (200 Hz) while any counter is open and the GT is awake.
2. Per engine: RING_CTL reads 0 when the engine is idle (no ring); otherwise RING_CTL bit 11 (RING_WAIT) counts the period as
   "wait" and bit 10 (waiting on a semaphore) as "sema"; the period counts as "busy" when the engine is waiting or RING_MI_MODE bit 9
   (MODE_IDLE) is clear. The three counters accumulate sample periods in nanoseconds.
3. Gen7 quirk: two CPUs reading registers in the same 64-byte cache line of the register BAR at the same time can hang the machine,
   so the sampler takes the same lock as all other register access (the uncore lock) around its reads.
4. Other counters: actual frequency (the CAGF field of the RPS status register, read without taking forcewake; when the GT is
   asleep the last requested frequency is reported instead), requested frequency, the number of GPU interrupts, RC6 residency (the
   sum of the RC6, RC6p and RC6pp residency counters, section 15, made monotonic across the counters' wrap and across suspend), and
   the time the GT has been awake.
5. Counter identifiers (perf `config`): an engine counter is `class << 12 | instance << 4 | sample` (sample 0 busy, 1 wait, 2 sema);
   the other counters are numbered after the engine range; bits 63:60 carry the GT number (0 on these chips).

### Thermal

No GPU-specific thermal registers are programmed by the sources read on these chips; throttling is done by the CPU package (pcode or
Punit) and shows up only as a lower granted frequency.

## 16. Quirks and workarounds

Apply after every full reset and resume. "GT" entries are plain MMIO writes; "engine" entries are MMIO writes to render engine
registers; "context" entries must be written with MI_LOAD_REGISTER_IMM while the default context is current so they are saved in the
context image (section 7 step 11). Workaround identifiers from the kernel are given where known, as search keys.

| Scope | Chips | Register | Operation | Purpose |
|---|---|---|---|---|
| context | all Gen7 | INSTPM 0x20c0 | masked-enable bit 7 | force command ordering |
| context | all Gen7 | CACHE_MODE_0_GEN7 0x7000 | masked-disable bit 0 | RC op flush off (WaDisable_RenderCache_OperationalFlush) |
| context | all Gen7 | CACHE_MODE_1 0x7004 | masked-enable bit 6 | pixel subspan collect optimization off (WaDisable4x2SubspanOptimization) |
| GT | Ivy Bridge | GEN7_COMMON_SLICE_CHICKEN1 0x7010 | masked-disable bit 10 | WaDisableRHWOOptimizationForRenderHang |
| GT | Ivy Bridge | GEN7_L3CNTLREG1 0xb01c | = 0x3c47ff8c | L3 control default (WaApplyL3ControlAndL3ChickenMode) |
| GT | Ivy Bridge | GEN7_L3_CHICKEN_MODE_REGISTER 0xb030 | = 0x20000000 | same |
| GT | Ivy Bridge, Bay Trail | GEN7_L3SQCREG4 0xb034 | clear bit 27 | WaForceL3Serialization |
| GT | Bay Trail | GEN7_L3SQCREG1 0xb010 | = 0x00d30000 | more L3 credits (WaIncreaseL3CreditsForVLVB0) |
| GT | Haswell | HSW_SCRATCH1 0xb038 | = bit 27 | L3 data atomics off by default |
| GT | Haswell | HSW_ROW_CHICKEN3 0xe49c | masked-enable bit 6 | L3 global atomics off by default |
| GT | Haswell | GEN7_FF_THREAD_MODE 0x20a0 | clear bit 15 | WaVSRefCountFullforceMissDisable |
| engine | Haswell | HSW_HALF_SLICE_CHICKEN3 0xe184 | masked-enable bit 9 | sample_c performance (WaSampleCChickenBitEnable) |
| engine | Haswell | CACHE_MODE_0_GEN7 0x7000 | masked-disable bit 2 | keep the HiZ raw stall optimization on |
| engine | Ivy Bridge, Bay Trail | _3D_CHICKEN3 0x2090 | masked-enable bit 10 | WaDisableEarlyCull |
| engine | Ivy Bridge, Bay Trail | GEN7_FF_THREAD_MODE 0x20a0 | clear mask 0x0077070 (all three fields 0) | hardware scheduling (WaVSThreadDispatchOverride) |
| engine | Bay Trail | GEN7_HALF_SLICE_CHICKEN1 0xe100 | masked-enable (8 << 12) \| bit 3 | WaPsdDispatchEnable, WaDisablePSDDualDispatchEnable |
| engine | Ivy Bridge GT1 | GEN7_HALF_SLICE_CHICKEN1 0xe100 | masked-enable bit 3 | WaDisablePSDDualDispatchEnable |
| engine | all Gen7 | RING_MODE_GEN7 0x229c | masked-enable bit 13 \| bit 11 | explicit TLB invalidation, replay mode (WaBCSVCSTlbInvalidationMode) |
| engine | all Gen7 | GEN7_GT_MODE 0x7008 | masked field: mask bit 9 \| bit 7, value bit 9 | 16x4 windower hashing |
| engine | all Gen7 | RING_MI_MODE 0x209c | masked-enable bit 14 | asynchronous flip performance mode off (WaDisableAsyncFlipPerfMode) |
| clock gating | see section 7 step 6 | | | |

Command-stream and driver-behaviour quirks (all detailed where they apply):

| Chips | Quirk | Section |
|---|---|---|
| all Gen7 | TLB-invalidating PIPE_CONTROL must be preceded by a CS-stall + stall-at-scoreboard PIPE_CONTROL and carry a post-sync write | 10, 11 |
| all Gen7 | non-render breadcrumb repeats the sequence-number store 32 times before the user interrupt | 10 |
| all Gen7 | residual-clear batch between unprivileged render contexts | 10 |
| all Gen7 | user batches must be scanned; parser tables and whitelists | 10 |
| Haswell | RING_PSMI_CTL sleep-message disable on the other engines around MI_SET_CONTEXT | 10 |
| Haswell | RING_HEAD write may not stick on the first attempt during ring bring-up | 10 |
| Ivy Bridge, Bay Trail | CS stall on every fourth PIPE_CONTROL (WaCsStallAtEveryFourthPipecontrol) | 11 |
| Ivy Bridge, Bay Trail | dummy primitive after PIPELINE_SELECT to 3D | 11 |
| Ivy Bridge | depth-stall PIPE_CONTROL before VS state commands | 11 |
| Ivy Bridge | CS-stall PIPE_CONTROL after push constant allocation | 11 |
| Ivy Bridge GT2 | CS-stall PIPE_CONTROL when the GS enable changes | 11 |
| Ivy Bridge | vertex buffers need 2 bytes of readable padding | 11 |
| Ivy Bridge, Bay Trail | integer cube maps cannot use CUBE address mode; 2_10_10_10 and 3-component integer vertex formats need shader fix-up; R32G32B32_FLOAT cannot be a Y-tiled or multisampled render target | 11 |
| Haswell | L3 atomics must be disabled when the L3 has no DC partition | 11 |
| Haswell | end-of-batch CC state pointer re-emit and render target flush | 11 |
| Bay Trail | GGTT not coherent: flush register write after entry updates; snooped PTE bit for CPU-shared pages | 6, 9 |
| Bay Trail | Punit sideband needs CPU C-states limited during a transaction | 6 |
| Ivy Bridge | device 0x016a with subsystem 0x152d:0x8990 has no display | 1 |
| all Gen7 | concurrent register reads by several CPUs within one 64-byte line of the register BAR can hang the machine: serialize register access | 15 (software counters) |
| all Gen7 | Linux's fault-register accessor swaps the blitter and VEBOX addresses; read all four by address | 5 |
| all Gen7 | BCS_SWCTRL (Y-tiled blits) is not context-saved: set and reset inside one batch, idle the blitter with MI_FLUSH_DW first | 13 |
| all Gen7 | blitter copy with the same source and destination object is followed by a dummy XY_SETUP_CLIP_BLT | 13 |
| Ivy Bridge | every JPEG decode must be preceded by a one-macroblock AVC decode in the same batch | 13, [Video](Gen7IvyBridgeHaswell.Video.md) section 6 |
| all Gen7 | an AVC picture whose first slice does not start at macroblock 0 needs a phantom slice; never bind an AVC slice's references when no reference surface exists | [Video](Gen7IvyBridgeHaswell.Video.md) sections 1 and 3 |
| Haswell | MFX commands change length at stepping B0 (PCI revision 2) | [Video](Gen7IvyBridgeHaswell.Video.md) section 1 |
| all Gen7 | relocated batches are placed at or above 256 KiB of the address space | 10 |

## 17. Kernel-to-user interface

The interface is the generic one of [MemoryAndSubmission.md](MemoryAndSubmission.md). What a Gen7 driver must add or do differently:

- **Address space model.** One aliasing PPGTT; user-space drivers use relocations (the kernel patches addresses into the batch and
  reports the final offsets) rather than choosing addresses themselves. The Vulkan driver in Mesa uses relocations on every Gen7
  device.
- **Engine selection.** Render, video (BSD), blitter and, on Haswell, video enhancement, chosen per submission.
- **Privileged batches.** A "secure" submission flag, restricted to the display server or root, starts the batch without the
  non-secure bit. Every other batch goes through the command parser's shadow copy and trampoline (section 10): a batch the parser
  rejects for policy reasons still runs, unprivileged.
- **Command parser version.** A parameter query returns the parser version (0 when batches are not scanned). Mesa's Vulkan driver
  refuses to start on Gen7 when the query fails; it needs version 4 to program L3 atomics on Haswell and version 5 for indirect
  compute dispatch. The whitelist of section 10 is therefore part of the interface contract.
- **Stream-output offset reset.** A per-submission flag (Gen7 render engine only) makes the kernel emit, before the batch, one
  MI_LOAD_REGISTER_IMM writing 0 to GEN7_SO_WRITE_OFFSET(0..3).
- **Context creation.** Each context owns a render context image (section 10) and may own a PPGTT; a "no error capture / bannable"
  policy and reset statistics apply as on other generations.
- **L3 parity.** An event to user space on a parity error (slice, row, bank, sub-bank) and a per-slice 128-byte remap table that an
  administrator can read and write (the kernel exposes it as the binary sysfs files `l3_parity` and `l3_parity_slice_1`; the table
  format is in section 14).
- **Resource streamer.** Not offered: the parameter reports 0 and the execbuffer flag is refused (section 11).
- **Hang reporting.** Per-engine heartbeat interval and stop timeout in sysfs, a per-context "bannable" and "recoverable" policy, the
  error state as a readable file (section 15).
- **Software counters.** The i915 PMU (perf events for engine busy/wait/semaphore time, frequencies, interrupts and RC6 residency,
  section 15) and, on Haswell, the OA stream with the metric sets of the PerfCounters companion.
- **Parameters user space reads:** device ID and revision, whether the LLC is shared (Ivy Bridge, Haswell: yes; Bay Trail: no),
  aliasing-PPGTT presence, the number of fences, sub-slice and EU totals, the timestamp frequency (12.5 MHz), and the GT frequency
  limits (as sysfs values in MHz).

## 18. Implementation checklist

1. PCI match from the ID table; map BAR 0 and BAR 2; read GMCH control and BSM; compute GGTT and stolen sizes. Test: sizes match the
   firmware memory map hole.
2. Forcewake (with the Ivy Bridge MT probe), GT FIFO wait, masked-write helper. Test: RING_TAIL of the render engine reads back a
   written value only while forcewake is held; GEN6_GT_THREAD_STATUS reads 0 after wake.
3. Pcode mailbox (Ivy Bridge, Haswell) or IOSF sideband (Bay Trail). Test: read the overclocking parameters / Punit frequency status.
4. GGTT: scratch page, PTE encode/decode for the chip, insert and clear with flush. Test: map a page, write through BAR 2, read it
   back through its kernel mapping.
5. Stolen memory allocator honouring the reserved range.
6. Reset through GEN6_GDRST and the "stop ring" procedure.
7. Clock gating and GT workarounds of sections 7 and 16.
8. Aliasing PPGTT: directory in GGTT slots, page tables, scratch table. Enable in GAC_ECO_BITS / GAM_ECOCHK.
9. Ring bring-up per engine with status page. Test: submit MI_STORE_DWORD_INDEX + MI_USER_INTERRUPT on each engine; the value
   appears in the status page.
10. Interrupts: reset, masks, handler, user-interrupt waiters.
11. Flush and breadcrumb sequences; request construction; MI_BATCH_BUFFER_START with the right bits per chip. Test: a batch of
    MI_NOOPs ending in MI_BATCH_BUFFER_END completes on each engine from the GGTT and from the PPGTT.
12. Render context: size, image allocation, MI_SET_CONTEXT sequence (with the Haswell PSMI bracket), default image recording with the
    context workarounds and the golden state batch. Test: two contexts load different values into a saved register (for example
    CACHE_MODE_1 mask bits) and each reads its own back after switches.
13. Address-space switch from the ring, for per-process PPGTTs.
14. Residual-clear batch between unprivileged contexts.
15. Batch scanning with the parser tables and whitelists; shadow copy execution.
16. L3 parity interrupt handling and remap loading.
17. RC6, then RPS with the ring frequency table. Test: residency counters advance when idle; requested frequency shows up in
    GEN6_RPSTAT1 (or Punit status).
18. User-mode 3D: context start-up state, L3 configuration, PIPE_CONTROL rule function, URB and push-constant allocation, then the
    per-stage state from the Commands companion. Test: the golden-state batch draws its rectangle into a bound render target; then a
    textured triangle. Then depth with HiZ (clear, draw, resolve, sample), then fast colour clear and resolve, then multisampling
    with MCS.
19. Blitter fills and copies (section 13 rules, BCS_SWCTRL for Y tiling); compute dispatch; stream output; queries. Test: fill and
    copy rectangles in linear, X- and Y-tiled surfaces and compare with a CPU copy.
    - Video decode on the BSD engine ([Video](Gen7IvyBridgeHaswell.Video.md) sections 1 to 6): MPEG-2 first (simplest), then AVC with
      the phantom slice and direct-MV buffers, VC-1 with the bitplane buffer, JPEG with the Ivy Bridge workaround. Test: decode
      conformance streams and compare the output planes with a software decoder: bit for bit for AVC (its decoding process is
      exactly specified), within the standards' inverse-transform tolerance for MPEG-2, VC-1 and JPEG.
    - Video encode ([Video](Gen7IvyBridgeHaswell.Video.md) section 7): VME kernels on the render engine, PAK on the BSD engine, coded
      size by end marker. Test: the coded stream decodes with a software decoder.
    - VEBOX on Haswell ([Video](Gen7IvyBridgeHaswell.Video.md) sections 8 and 9): first a CSC-only format conversion, then denoise and
      deinterlace with the STMM pair. Test: NV12 to RGBA conversion matches the BT.601 formula within rounding.
    - Hang detection and recovery: heartbeat timer, engine reset, guilty-request blanking and replay, context banning (section 15).
      Test: a batch that waits forever on a semaphore is reset within two heartbeat intervals and later requests still complete.
20. Suspend/resume: save nothing on the GT side except by switching the render engine to the default context; on resume repeat
    initialization and rewrite the fence registers. Bay Trail: the wake-control handshake and the register save list of section 15.
21. Optional: fences for CPU access to tiled buffers through the aperture; the Haswell observation unit with the metric sets of
    [Gen7IvyBridgeHaswell.PerfCounters.md](Gen7IvyBridgeHaswell.PerfCounters.md) (test: RenderBasic's GpuTime over a 1-second
    window reads about 10^9 ns and GpuCoreClocks / GpuTime matches the requested frequency); the software engine-busy counters.

## 19. Open gaps

Gaps that no source read answers. Each says what is unknown, what was searched, and the experiment that would settle it. They are
grouped by what closing them would take.

### Not needed by a driver (hardware internals)

A driver works without these; they are listed so that nobody searches again.

- **Render context image layout.** Only the size is known (section 10); the driver allocates the image and lets the hardware save
  and restore it as an opaque block. Searched: Linux (`gt/`, `gvt/`, which supports Broadwell and later only), IGT
  (`gem_ctx_isolation` lists which registers are context-saved, with Gen8+ masks, not where), Mesa, mesa-amber, intel-vaapi-driver.
  Experiment: create two contexts, load distinct known values into each context-saved register with MI_LOAD_REGISTER_IMM, switch
  away so the image is saved, dump both images from the GGTT and locate each value; repeat with 3DSTATE packets to map the state
  section.
- **HiZ buffer contents.** How the 16 bytes per 8 x 4 block encode depth ranges is not in any source (Mesa, mesa-amber, IGT only
  allocate it and run the hardware operations). Experiment: fast-clear a depth buffer with known values, draw known planes, dump the
  HiZ buffer and correlate.
- **MCS bit assignment per sample.** The meanings of 0 and all-ones, which are what software needs, are known (section 11); which
  bits hold which sample's slice is not, and the sampler decodes it itself. Searched: Mesa `blorp`, `isl` (including `docs/isl`),
  the compiler's MCS lowering, mesa-amber, IGT. Experiment: render a 4x or 8x surface where each sample gets a distinct colour via
  the sample mask, dump the MCS and the slices.
- **Bay Trail S0ix registers.** The list and the save/restore order are known (section 15); the meaning of most of the saved
  registers is not, and the driver saves and restores them as opaque values. Searched: Linux (`vlv_suspend.c`, `i915_reg.h`), IGT,
  intel-vaapi-driver; the Bay Trail datasheets were not reachable.
- **Haswell resource streamer programming model.** The commands are known (section 11); the order of operations against the
  command streamer, pool sizing, the unit and base of BINDING_TABLE_EDIT_ENTRY's surface state pointer, and what the context image
  holds are not. A driver does not need it: Linux refuses the feature (I915_PARAM_HAS_RESOURCE_STREAMER reports 0) and binding
  tables and push constants work the ordinary way. Searched: mainline Mesa (only the description file), mesa-amber and the
  mesa-19.3 tree (the i965 hardware binding-table code was removed before both), Linux. The i965 patches that used it (mesa-dev
  list, 2013 to 2015) exist but could not be fetched from this environment. Experiment: run the streamer with a privileged batch and
  check the binding tables it writes into the pool.
- **VEBOX tables beyond the driver's defaults.** Field meanings and units of the DN/DI, STD/STE, ACE and TCC parameters, the gamut
  and vertex tables, and the statistics output layout ([Video](Gen7IvyBridgeHaswell.Video.md) section 10). A driver can run the
  engine with the VA driver's defaults (denoise, deinterlace, colour conversion and ProcAmp, whose fields are documented, all work
  with them). Searched: intel-vaapi-driver (defaults only), intel-media-driver (no Haswell support). Experiment: vary one field at a
  time on a test image and measure the output.
- **Cause of the Ivy Bridge JPEG workaround.** The required sequence is fully given ([Video](Gen7IvyBridgeHaswell.Video.md) section
  6); only the reason is unknown.
- **L3 rows above 2047 and banks above 3.** The remap table cannot express them (section 14); whether the hardware has such rows on
  GT2 parts is not in IGT or Linux. A driver can only report such a parity error, which is what Linux does. Experiment: inject
  parity errors at increasing rows on a Haswell GT2 and read the reported row width.

### No public source

- **Bay Trail video engine differences.** The VA driver gives Bay Trail the Ivy Bridge code paths and never tests its Bay Trail
  flag; whether a difference exists is not in any source read ([Video](Gen7IvyBridgeHaswell.Video.md) section 10). A driver
  that uses the Ivy Bridge sequences on Bay Trail matches the only public driver.

### Documentation tooling

- **Registers companion grouping.** The script that produced [Gen7IvyBridgeHaswell.Registers.md](Gen7IvyBridgeHaswell.Registers.md)
  can list a field under a neighbouring register (the companion's header names the known cases); the main document's field lists
  take precedence. Fixing it needs the generator to group by the headers' indentation rather than by position. This is a defect of
  the companion, not a hardware unknown.

### Needs a hardware test

Documented behaviour that only hardware can confirm:

- Everything in this document and its companions: nothing has been run on an Ivy Bridge, Bay Trail or Haswell machine.
- Fault register addresses: mesa-amber's description files give the blitter at 0x4294 and the VEBOX at 0x4394, Linux's accessor
  the reverse (section 5). Test: cause a blitter page fault (a blit to an unmapped PPGTT address) and see which register latches it.
- Haswell PPGTT bit 11: address bit 39 (the kernel's encoding) or cache-control bit 3 (IGT's decoding) (section 9). Test: map a page
  with cache value 8 and a physical address below 512 GiB through the PPGTT, access it, and check whether the access lands at the
  page or 512 GiB above it (or faults); or, on a machine with memory above 512 GiB, map such a page with the 0x7f0 encoding.
- The resource streamer's unavailability under the command parser (section 11): whether MI_RS_CONTROL in an unprivileged batch is
  ignored or faults.
- The VEBOX field widths inferred from the driver's shifts ([Video](Gen7IvyBridgeHaswell.Video.md) section 9), including the width
  of VEB_STATE's state surface control field.
- The JPEG_HUFF_TABLE_STATE length: 53 dwords (the VA driver, and the field placement of Mesa's description file) against the
  description file's stated 831 ([Video](Gen7IvyBridgeHaswell.Video.md) section 6).
- The Gen7 concurrent-MMIO hang (section 15): which access patterns trigger it.
