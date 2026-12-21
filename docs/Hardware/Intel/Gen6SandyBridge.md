# Intel Gen6 Sandy Bridge: render, blitter and video engines

This document describes the graphics core of the second-generation Intel Core processors ("Sandy Bridge", graphics generation 6,
marketed as HD Graphics 2000 and 3000): its registers, address spaces, the three command streamers, the 3D pipeline state, power
management and reset. The display engine of the same device is in [DisplayLegacy.md](DisplayLegacy.md), the shader instruction set in
[ExecutionUnitIsa.md](ExecutionUnitIsa.md).

Companion files (generated from the machine-readable command descriptions):

- [Gen6SandyBridge.Commands.md](Gen6SandyBridge.Commands.md): every command packet, bit by bit (MI, 3D, media, MFX video, blitter).
- [Gen6SandyBridge.State.md](Gen6SandyBridge.State.md): indirect state structures, enumerations, and the registers the description
  files model.
- [Gen6SandyBridge.Formats.md](Gen6SandyBridge.Formats.md): surface format numbers and what each can be used for.
- [Gen6SandyBridge.GoldenState.md](Gen6SandyBridge.GoldenState.md): the default render state batch Linux runs in a new context.

Conventions: registers are 32 bits wide and little-endian unless a width is given. Bit 0 is the least significant bit. "Masked
register" means the upper 16 bits are a write-enable mask for the lower 16: to set bit n write `(1 << (n + 16)) | (1 << n)`, to
clear it write `1 << (n + 16)`; bits whose mask bit is zero keep their value. A fact marked "(unverified)" could not be confirmed in
the two source trees and is repeated under Open gaps.

## 1. Scope and identification

### Chips covered

| PCI device ID | Form | Tier | Marketing name | Notes |
|---------------|------|------|----------------|-------|
| 0x0102 | desktop | GT1 | HD Graphics 2000 | |
| 0x010A | desktop (Linux lists it with the desktop GT1 IDs; often called the server part, unverified) | GT1 | HD Graphics 2000 (the name Mesa gives it) | same core as 0x0102 |
| 0x0112 | desktop | GT2 | HD Graphics 3000 | |
| 0x0122 | desktop | GT2 | HD Graphics 3000 | |
| 0x0106 | mobile | GT1 | HD Graphics 2000 | |
| 0x0116 | mobile | GT2 | HD Graphics 3000 | |
| 0x0126 | mobile | GT2 | HD Graphics 3000 | |

All are PCI vendor 0x8086, class 0x0300 (VGA) or 0x0380, at bus 0, device 2, function 0. Sources: Linux
`include/drm/intel/pciids.h`, Mesa `include/pci_ids/crocus_pci_ids.h`.

There is no chip-ID register beyond the PCI device ID and revision ID (config offset 0x08). The tier (GT1/GT2) follows from the
device ID as in the table. The two tiers differ only in the numbers below; the register map and command set are identical.

### Per-tier limits

| Property | GT1 | GT2 | Source |
|----------|-----|-----|--------|
| Execution units | 6 | 12 | Mesa `src/intel/dev/intel_device_info.c` |
| Hardware threads per EU | 6 (unverified) | 6 (unverified) | same; the file marks both values as not confirmed (the GT2 VS limit of 60 threads would allow only 5 per EU) |
| Maximum VS threads | 24 | 60 | same |
| Maximum GS threads | 21 (24 when rendering is disabled) | 60 | same |
| Maximum pixel-shader (WM) threads | 40 | 80 | same |
| URB size | 32 KiB | 64 KiB | same |
| URB entries, VS (min / max) | 24 / 256 | 24 / 256 | same |
| URB entries, GS (min / max) | 2 / 256 | 2 / 256 | same |

Common to both tiers:

- Three engines: render (RCS), video decode/encode (VCS, also called BSD), blitter (BCS). No video-enhancement engine, no second
  video engine.
- The GPU shares the CPU's last-level cache ("LLC"): CPU writes to graphics memory are coherent without a cache flush, and pages
  mapped with the LLC cache level are snooped.
- Hierarchical depth and separate stencil are supported and, when either is used, both must be enabled together.
- A 2-level per-process GTT exists (2 GiB). Only one is active at a time per engine and it is switched with register loads.
- Legacy ring-buffer submission only: no execlists, no GuC, no firmware of any kind.
- Engine timestamp counter runs at 12.5 MHz (80 ns per tick).
- DMA addresses are 40 bits wide.
- RC6 is supported; the deeper RC6p state exists in hardware but the Linux driver leaves it off because it is unreliable.
- No per-engine reset is used: a reset always resets the whole GT.
- The EUs implement the plane-equation instruction (`pln`); see [ExecutionUnitIsa.md](ExecutionUnitIsa.md) for the instruction set.

Source: Linux `drivers/gpu/drm/i915/i915_pci.c`, Mesa `src/intel/dev/intel_device_info.c`.

### Limits of the 3D pipeline

| Limit | Value | Source |
|-------|-------|--------|
| Maximum 2D / cube texture and render target size | 8192 x 8192 | Mesa `src/gallium/drivers/crocus/crocus_screen.c` |
| Maximum 3D texture size | 2048 per axis | same |
| Maximum array layers | 512 | same |
| Mip levels | 14 (LOD 0 to 13) | same; sampler LOD clamp 0..13 |
| Render targets | 8 | BLEND_STATE has 8 entries |
| Multisampling | 1x and 4x only | Mesa `src/intel/isl/isl_gfx6.c`, 3DSTATE_MULTISAMPLE |
| Vertex buffers / elements | 33 buffers, 34 elements | command layouts |
| Viewports | 16 | 3DSTATE_CLIP Maximum VP Index |
| Point size | 0.125 to 255.875 pixels | crocus rasterizer state |
| Anisotropy | 2:1 to 16:1 | SAMPLER_STATE |

## 2. Sources

Linux (commit 21eda3ea, 7.4-rc7), all under `drivers/gpu/drm/i915/` unless a full path is given:

- `include/drm/intel/pciids.h`, `include/drm/intel/i915_drm.h` (the kernel-internal header: SNB_GMCH_CTRL, BSM),
  `include/drm/intel/pci_config.h`, `include/drm/intel/mchbar_regs.h`: IDs, PCI config fields, MCHBAR mirror.
- `include/drm/intel/intel_pcode_regs.h`, `include/drm/intel/intel_gmd_misc_regs.h` (INSTPM bits),
  `include/drm/intel/intel_gmd_interrupt_regs.h`: power-controller mailbox, legacy GT registers.
- `arch/x86/kernel/early-quirks.c`: stolen-memory size decoding.
- `i915_pci.c`, `intel_device_info.h`: per-platform feature flags.
- `i915_reg.h`, `gt/intel_gt_regs.h`, `gt/intel_engine_regs.h`, `gt/intel_gpu_commands.h`: registers and command opcodes.
- `intel_uncore.c`, `intel_uncore.h`: forcewake, the GT FIFO, register access rules.
- `gt/intel_ggtt.c`, `gt/intel_gtt.h`, `gt/intel_gtt.c`, `gt/gen6_ppgtt.c`, `gt/gen6_ppgtt.h`, `gt/intel_ggtt_fencing.c`,
  `gem/i915_gem_stolen.c`: global and per-process GTT, fences, stolen memory.
- `gt/intel_ring_submission.c`, `gt/gen6_engine_cs.c`, `gt/intel_ring.c`, `gt/intel_engine_cs.c`: ring bring-up, flushes,
  breadcrumbs, context switch, engine stop.
- `gt/intel_gt.c`, `gt/intel_workarounds.c`, `intel_clock_gating.c`: initialisation order, workarounds, clock gating.
- `gt/intel_reset.c`: reset.
- `gt/intel_rc6.c`, `gt/intel_rps.c`, `gt/intel_llc.c`, `intel_pcode.c`: RC6, frequency scaling, the ring-frequency table, the
  power-controller mailbox.
- `i915_irq.c`, `gt/intel_gt_irq.c`, `gt/intel_gt_pm_irq.c`: interrupts.
- `gem/i915_gem_execbuffer.c`, `i915_getparam.c`, `include/uapi/drm/i915_drm.h`: the user interface.
- `gt/gen6_renderstate.c`, `gt/intel_renderstate.c`: the default ("golden") render state batch and how it is relocated and run.

Mesa (commit 3a97c266, 27.0.0-devel):

- `src/intel/genxml/gen60.xml` (with `gen50.xml`, `gen45.xml`, `gen40.xml`): command and state layouts.
- `src/intel/dev/intel_device_info.c`: per-tier limits.
- `src/gallium/drivers/crocus/`: `crocus_state.c`, `crocus_pipe_control.c`, `crocus_draw.c`, `crocus_clear.c`, `crocus_resolve.c`,
  `crocus_query.c`, `crocus_batch.c`, `crocus_batch.h`, `crocus_bufmgr.c`, `crocus_screen.c`, `crocus_resource.c`, `crocus_blorp.c`,
  `crocus_blit.c`, `crocus_formats.c`: the state a working 3D driver emits and in which order.
- `src/intel/isl/`: `isl.c`, `isl_gfx6.c`, `isl_surface_state.c`, `isl_emit_depth_stencil.c`: surface layout rules and surface state.
- `src/intel/blorp/blorp_genX_exec_elk.h`: HiZ operations, blits and clears through the 3D pipeline.
- `src/intel/common/intel_sample_positions.h`, `.c`: sample positions.
- `src/intel/common/intel_guardband.h`: the guard band computation.
- `src/gallium/drivers/crocus/crocus_blt.c`: the rules of the XY blit commands (the file drives the blitter on the two older
  generations only; the command family is the same).

## 3. Hardware overview

```
                 +--------------------------- PCI 00:02.0 ----------------------------+
 CPU  --MMIO-->  |  BAR0: registers (2 MiB) + global GTT entries (2 MiB)              |
                 |  BAR2: aperture: CPU window onto the global GTT address space      |
                 |                                                                    |
                 |  GT ("render well", power-gated by RC6, woken by forcewake)        |
                 |   +-- RCS  0x02000  render ring -> 3D pipeline and media pipeline  |
                 |   |         VF -> VS -> GS -> CLIP -> SF -> WM -> output merger    |
                 |   |         EU array (6 or 12), samplers, data ports, URB          |
                 |   +-- VCS  0x12000  video ring  -> MFX (AVC, VC-1, MPEG-2)         |
                 |   +-- BCS  0x22000  blitter ring -> 2D BLT engine                  |
                 |   GTT walker: global GTT (1 level), per-process GTT (2 levels)     |
                 |                                                                    |
                 |  Always-on part: display engine, interrupt registers, pcode mailbox|
                 +--------------------------------------------------------------------+
```

- Each engine has a command streamer that reads 32-bit command dwords from a ring buffer in the global GTT, and from batch buffers
  the ring points to. Software advances a tail register; the hardware advances a head register.
- The render engine runs either the 3D pipeline or the media pipeline, chosen with PIPELINE_SELECT. The fixed-function stages hand
  work to programs running on the execution units (EUs). Vertex data travels between stages through the URB, an on-chip buffer
  divided between the VS and GS outputs by 3DSTATE_URB.
- The video engine (MFX) decodes AVC, VC-1 and MPEG-2 bitstreams and has an AVC encoding back end (PAK).
- The blitter engine executes 2D copy and fill commands.
- Engines synchronise with one another through semaphore mailbox registers, or (as Linux does today) not at all in hardware: software
  waits for the earlier request's completion interrupt.
- The GT part loses power in RC6. Registers below offset 0x40000 belong to it and must only be read with forcewake held (section 6).
  The interrupt, display, pcode and forcewake registers sit outside it.
- A power controller in the CPU package ("pcode") owns voltages and the frequency tables and is reached through a mailbox register.

## 4. Bus resources

### PCI configuration space

| Offset | Width | Name | Fields |
|--------|-------|------|--------|
| 0x10 | 64 | BAR0, GTTMMADR | 4 MiB memory BAR. Bytes 0x000000-0x1FFFFF: registers. Bytes 0x200000-0x3FFFFF: global GTT entries. |
| 0x18 | 64 | BAR2, GMADR | Prefetchable aperture (its size is the BAR size; the range of sizes a board may report is unverified). Maps the first part of the global GTT address space. |
| 0x20 | 32 | BAR4, IOBAR | Legacy I/O index/data pair; not needed. |
| 0x50 | 16 | GMCH control (SNB_GMCH_CTRL) | Bits 9:8 GGMS: size of the GTT entry table in MiB (0 = none, 1 = 1 MiB, 2 = 2 MiB). Bits 7:3 GMS: stolen memory size code. |
| 0x5C | 32 | BSM | Base of stolen memory: bits 31:20 are the physical address, the low 20 bits are not address bits. |

- Global GTT address space size = GGMS MiB / 4 bytes per entry * 4 KiB. 2 MiB of entries gives 2 GiB of address space. The part
  above the aperture size is reachable by the GPU only, not through BAR2.
- GMS decoding: stolen size = GMS * 32 MiB; 0 means none (Linux `arch/x86/kernel/early-quirks.c`).
- Map BAR0 uncached. Map the GTT half write-combining if many entries are written at once. Map BAR2 write-combining.

Source: Linux `include/drm/intel/i915_drm.h` (SNB_GMCH_CTRL: GGMS shift 8 mask 3, GMS shift 3 mask 0x1F; INTEL_BSM 0x5C, mask
0xFFF00000), `gt/intel_ggtt.c` (BAR0 is 4 MiB with the entry table at its half).

### Interrupt

One interrupt line, usable as MSI (one vector) or legacy INTx. All engine, power-management and display sources are multiplexed
behind the registers in section 14.

### Stolen memory

The firmware reserves a block of system RAM below the top of low memory for the GPU ("stolen"). Its base is BSM, its size comes from
GMS. The top of it may be reserved for the hardware's own use, described by GEN6_STOLEN_RESERVED (section 5.9): do not use that part.
Stolen memory has no `struct page`-style backing in a host OS, is not preserved across suspend, and is useful for the scratch page,
the compressed framebuffer and the power context. A driver can ignore it entirely.

### MCHBAR mirror

The host bridge's MCHBAR registers are visible read/write inside BAR0 at offset 0x140000 + MCHBAR offset. The ones this driver needs
are in section 5.8.

## 5. Register reference

All offsets are into BAR0. "FW" in the access column means the register is in the GT power well: reads need forcewake, writes need
free GT FIFO space (section 6). "M" marks a masked register. Registers the Mesa description files model bit by bit are also listed
in [Gen6SandyBridge.State.md](Gen6SandyBridge.State.md#registers-described-in-genxml).

### 5.1 Per-engine registers

Each engine has the same block at its own base: RCS 0x02000, VCS 0x12000, BCS 0x22000.

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| base+0x30 | RING_TAIL | RW FW | Bits 20:3: byte offset of the next free qword in the ring (mask 0x001FFFF8). Writing it starts execution up to that offset. |
| base+0x34 | RING_HEAD | RW FW | Bits 20:2: byte offset the streamer has reached (mask 0x001FFFFC). Bits 31:21: wrap counter. |
| base+0x38 | RING_START | RW FW | Global GTT address of the ring buffer, page aligned (bits 31:12). |
| base+0x3C | RING_CTL | RW FW | Bit 0: ring valid (enable). Bits 2:1: automatic head-report interval (Linux: 0 = off, 1 = every 64 KiB, 2 = every 128 KiB; Mesa's description gives 3 for 128 KiB, so the encoding of 128 KiB is unverified; leave 0). Bit 10: the streamer is waiting on a semaphore. Bit 11: the streamer is waiting for an event (MI_WAIT_FOR_EVENT). Bits 10 and 11 are read as status; whether writing them releases the wait is unverified. Bits 20:12: ring length in pages minus one (so the byte value written is `size - 4096`). |
| base+0x40 | RING_SYNC_0 | RW FW | Semaphore mailbox 0. Pairs this engine with: RCS: the video engine ("RV"). VCS: the blitter ("VB"). BCS: the render engine ("BR"). |
| base+0x44 | RING_SYNC_1 | RW FW | Semaphore mailbox 1. RCS: the blitter ("RB"). VCS: the render engine ("VR"). BCS: the video engine ("BV"). |
| base+0x50 | RING_PSMI_CTL | RW FW M | Bit 0: disable the RC "sleep" message (keeps the engine awake). Bit 2: BSD sleep flush disable. Bit 3: BSD sleep indicator (read: 1 = the video engine is asleep). Bit 4: BSD go indicator. Bits 3 and 4 matter on VCS only. |
| base+0x54 | RING_MAX_IDLE | RW FW | Bits 19:0: idle time, in RC evaluation units, after which the engine reports idle to the RC6 logic. |
| base+0x64 | RING_IPEIR | RO FW | Error identity of the last faulting instruction. |
| base+0x68 | RING_IPEHR | RO FW | Header dword of the instruction being executed when an error was latched. |
| base+0x6C | RING_INSTDONE | RO FW | Per-unit "done" bits; all ones in the implemented bits when the engine is idle. Bit layout in the State companion (INSTDONE_1 for RCS, VCS_INSTDONE, BCS_INSTDONE). |
| base+0x70 | RING_INSTPS | RO FW | Instruction parser state (debug only). |
| base+0x74 | RING_ACTHD | RO FW | Global or per-process address of the instruction being executed (ring or batch). Used for hang detection: it must move. |
| base+0x78 | RING_DMA_FADD | RO FW | Address of the dword being fetched. |
| base+0x94 | RING_NOPID | RO FW | Identifier field of the last MI_NOOP that had its "write identification" bit set. |
| base+0x98 | RING_HWSTAM | RW FW | Hardware status mask: a 1 stops the matching interrupt source from updating the status page's interrupt-status dword. Write 0xFFFFFFFF (RCS: 0xFFFFFFFE, leaving bit 0, the user interrupt, unmasked). |
| base+0x9C | RING_MI_MODE | RW FW M | Bit 6: VS timer dispatch enable. Bit 8: stop ring (the streamer stops fetching at the next command boundary). Bit 9: ring idle (read-only status). Bit 14: disable the asynchronous-flip performance mode. |
| base+0xA8 | RING_IMR | RW FW | Engine interrupt mask: a 1 keeps the source from reaching the GT interrupt registers. Bit numbers are those of GTIIR (section 14). |
| base+0xB0 | RING_EIR | RW FW | Engine error identity (write 1 to clear). |
| base+0xB4 | RING_EMR | RW FW | Engine error mask. |
| base+0xB8 | RING_ESR | RO FW | Engine error status. |
| base+0xC0 | RING_INSTPM | RW FW M | Bit 1: 3D state instruction disable. Bit 2: 3D rendering instruction disable. Bit 3: media instruction disable. Bit 6: CONSTANT_BUFFER address offset disable. (Bits 1, 2, 3 and 6 from Mesa's description of the render engine's INSTPM; never written by either driver.) Bit 5: sync flush enable (set by software, cleared by hardware when the flush has completed). Bit 7: force ordering. Bit 9: TLB invalidate (set by software, self-clearing). |
| base+0x110 | RING_BBSTATE | RO FW | Batch buffer state (bit 5: per-process GTT in use for the batch). |
| base+0x140 | RING_BBADDR | RO FW | Address of the next dword of the active batch buffer (debug, error capture). |
| base+0x180 | CCID (RCS only) | RW FW | Current context: bits 31:12 global GTT address of the context image, bit 0 valid, bit 2 extended state restore enable, bit 3 extended state save enable. |
| base+0x1D0 | RING_ECOSKPD | RW FW M | Engineering change bits; not written by the driver. |
| base+0x220 | RING_PP_DIR_DCLV | RW FW | Page-directory valid mask: one bit per 16 directory entries (32 bits cover 512 entries). Write 0xFFFFFFFF for the full 2 GiB. |
| base+0x228 | RING_PP_DIR_BASE | RW FW | Bits 31:16: position of the page directory inside the global GTT entry table, in units of 64 bytes (16 entries). Writing it loads the directory and switches address space. |
| base+0x358 | RING_TIMESTAMP | RO FW | Free-running 64-bit counter (low dword here, high dword at +4), 80 ns per tick. Usable width 36 bits. |
| base+0x518 | RING_PP_DIR_BASE_READ | RO FW | Read-back of the page-directory base in use. |
| base+0x2080 | RING_HWS_PGA | RW FW | Global GTT address of the 4 KiB hardware status page, page aligned. Note the offset: 0x4080 for RCS, 0x14080 for VCS, 0x24080 for BCS. |

Note on the status-page register: on Sandy Bridge it is at base+0x2080 for every engine, not at base+0x80 as on Ironlake and Ivy
Bridge's render engine. Source: Linux `gt/intel_engine_regs.h`, `gt/intel_ring_submission.c`.

The layout has room for a third mailbox (RING_SYNC_2, base+0x48), which pairs with the video-enhancement engine of later generations
and is unused here. A mailbox belongs to the engine that waits: the two-letter name is "waiter, signaller" in the register names
(RVSYNC = the render engine waits for the video engine), and the engine that finishes work is expected to write its sequence
number into the mailbox of each engine that may wait for it (section 10.6). Source: Linux `gt/intel_engine_regs.h`,
`gt/intel_gpu_commands.h`.

Video-engine-only register:

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x12198 | GEN6_BSD_RNCID | RW FW, 64 bits | Ring context ID of the video engine. Written with 0 as part of the video tail-write sequence (section 10.3). |

### 5.2 Render-engine control and workaround registers

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x2024 | PGTBL_ER | RW FW | Page-table error flags (legacy). Linux clears it by writing 0 after a reset. |
| 0x2064 | IPEIR_I965 (legacy alias of the render IPEIR) | RW FW | Linux clears it by writing 0 after a reset. |
| 0x20A4 | GEN2_IIR (legacy instruction-parser interrupt identity) | RW FW | Bit 15: master error. Written with bit 15 when EIR bits are stuck (section 15.5); otherwise unused on this generation. |
| 0x207C | INSTDONE_1 | RO FW | Second "done" register of the render engine (per-stage and sampler/data-port bits; layout in the State companion as INSTDONE_2). |
| 0x2084 | 3D_CHICKEN | RW FW M | Bit 10: disable the HiZ plane optimisation for 4x multisampling (must be set). |
| 0x2090 | 3D_CHICKEN3 | RW FW M | Bit 1: disable pipelined attribute fetch in SF. Bit 5: disable SF fast-clip culling. Both must be set. |
| 0x20B0 | EIR | RW FW | Global error identity; write 1s to clear. |
| 0x20B4 | EMR | RW FW | Global error mask (1 = masked). |
| 0x20B8 | ESR | RO FW | Global error status. |
| 0x20D0 | GT_MODE | RW FW M | Bit 5: disable four-row thread dispatch (not set). Bits 9 and 7: windower hashing mode: 00 = 8x8, bit 7 = 8x4, bit 9 = 16x4. |
| 0x2120 | CACHE_MODE_0 | RW FW M | Bit 0: render-cache operational flush enable (must be 0). Bit 5: on Sandy Bridge, select the LRA eviction policy of the sampler texture cache (must be 0: not supported). Bit 8: disable the pipelined render flush (not written). Bits 1, 3, 4: depth write, colour eviction and depth eviction disables (not written). |
| 0x21A0 | CXT_SIZE | RO FW | Size of the render context image in 64-byte units, as five 6-bit fields: bits 29:24 power, 23:18 ring, 17:12 render, 11:6 extended, 5:0 pipeline. |
| 0x2520 | GFX_MODE | RW FW M | Bit 9: per-process GTT enable. Bit 12: surface fault enable (not set). Bit 13: explicit TLB invalidation (the TLB is flushed only on request). Bit 15: run-list enable (not on this generation; leave 0). |
| 0x4030 | ARB_MODE | RW FW M | Bit 4: bit-6 swizzling of tiled surfaces (set only on machines whose memory controller swizzles, section 9.6). |

Statistics counters (render engine, 64 bits each, low dword first, read-only, FW). They count only while the matching "statistics
enable" bit of the stage's state command is set:

| Offset | Name | Counts |
|--------|------|--------|
| 0x2280 | SO_PRIM_STORAGE_NEEDED | Primitives the GS wanted to write to stream output |
| 0x2288 | SO_NUM_PRIMS_WRITTEN | Primitives actually written to stream output |
| 0x2310 | IA_VERTICES_COUNT | Vertices fetched |
| 0x2318 | IA_PRIMITIVES_COUNT | Primitives assembled |
| 0x2320 | VS_INVOCATION_COUNT | Vertex shader runs |
| 0x2328 | GS_INVOCATION_COUNT | Geometry shader runs |
| 0x2330 | GS_PRIMITIVES_COUNT | Primitives emitted by the GS |
| 0x2338 | CL_INVOCATION_COUNT | Primitives entering the clipper |
| 0x2340 | CL_PRIMITIVES_COUNT | Primitives leaving the clipper |
| 0x2348 | PS_INVOCATION_COUNT | Pixel shader runs |
| 0x2350 | PS_DEPTH_COUNT | Samples passing the depth test (occlusion queries) |
| 0x2358 | TIMESTAMP (RCS) | The engine timestamp, same as base+0x358 |

Unprivileged batches cannot write registers; they read these counters with MI_STORE_REGISTER_MEM. Source: Mesa
`src/gallium/drivers/crocus/crocus_query.c`, Linux `i915_reg.h`.

### 5.3 Memory-management registers

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x4090 | GAM_ECOCHK | RW FW | Bit 10: Sandy Bridge enable bit (must be set when the per-process GTT is used). Bits 4:3: cacheability of per-process page-table pages: 0 = uncached, 1 = write-combining, 2 = write-back LLC only, 3 = write-back with 64-bit-aligned data (the value to use). |
| 0x4094 | RCS fault register | RW FW | Bit 0: fault valid. Bits 2:1: fault type (0 = page fault, 1 = invalid page-directory fault, 2 = unloaded page-directory fault, 3 = both invalid and unloaded; from Mesa's description of this register, while the Linux header marks the field as Ivy Bridge and later). Bits 10:3: source unit ID. Bit 11: 1 = fault in the global GTT, 0 = per-process. Bits 31:12: faulting page address. |
| 0x4194 | VCS fault register | RW FW | Same layout. |
| 0x4294 | BCS fault register | RW FW | Same layout. |
| 0x40A0 | ERROR_GEN6 | RW FW | Latched memory-interface error bits; write the value back to clear. |
| 0x40B0 | DONE_REG | RO FW | Memory-interface "done" bits (debug). |
| 0x14090 | GAC_ECO_BITS | RW FW | Bit 13: Sandy Bridge enable bit. Bits 9:8: per-process page-table cacheability, same encoding as GAM_ECOCHK (use 3). |
| 0x24000 | GAB_CTL | RW FW | Bit 8: continue after a page fault instead of hanging the blitter. |
| 0x100000 + 8*n | FENCE_REG_LO(n), n = 0..15 | RW | Fence register low dword (section 9.5). |
| 0x100004 + 8*n | FENCE_REG_HI(n) | RW | Fence register high dword. |
| 0x101000 | TILECTL | RW | Bit 0: swizzle control (set with ARB_MODE bit 4). |
| 0x101008 | GFX_FLSH_CNTL | RW | Bit 0: write 1 to flush the GTT TLBs after changing GTT entries; read back to post. |
| 0x1082C0 | GEN6_STOLEN_RESERVED | RO | Bit 0: a reserved area exists. Bits 5:4: its size (0 = 1 MiB, 1 = 512 KiB, 2 = 256 KiB, 3 = 128 KiB). Bits 31:20: its base address (MiB granularity). |
| 0x45000 | DISP_ARB_CTL | RW | Bit 13: display reads tiled surfaces with bit-6 swizzling. |

To clear a fault register write back the value with bit 0 cleared (read-modify-write), then read to post.

### 5.4 Clock gating, reset and message registers

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x900C | GEN6_MBCUNIT_SNPCR | RW | Bits 22:21: LLC snoop policy (not changed by the driver on this generation). |
| 0x907C | GEN6_MBCTL | RW | Message-bus control. Bit 2: BME update enable. Bit 3: context fetch needed. Bit 4: boot fetch enable. Not written on Sandy Bridge. |
| 0x9400 | GEN6_UCGCTL1 | RW | Unit clock-gating disables. Bit 5: blitter BLB unit. Bit 7: command-streamer unit. Bit 16: EU thread control. Bit 22: GAM. |
| 0x9404 | GEN6_UCGCTL2 | RW | Bit 11: RCC unit. Bit 12: RCPB unit. Bit 13: RCZ unit. Bit 31: VF unit. A 1 disables clock gating of that unit. |
| 0x9408 | GEN6_UCGCTL3 | RW | Not written. |
| 0x9410 | GEN6_RCGCTL1 | RW | Not written. |
| 0x9414 | GEN6_RCGCTL2 | RW | Not written. |
| 0x941C | GEN6_GDRST | RW | Graphics reset request. Bit 0: full GT. Bit 1: render. Bit 2: media. Bit 3: blitter. Software sets a bit; hardware clears it when the reset has finished. The register is outside the GT power well for the purpose of the FIFO check: write it without the FIFO wait. Linux still holds forcewake around the whole reset, because a request made while the well powers down can be lost. |
| 0x9420 | GEN6_RSTCTL | RW | Reset control; not written. |

### 5.5 Power-state (RC6) registers

All times are in units of 1.28 microseconds unless stated.

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0xA000 | GEN6_GFXPAUSE | RW FW | Not written. |
| 0xA090 | GEN6_RC_CONTROL | RW FW | Bit 31: hardware control of RC states enabled. Bit 27: evaluation-interval mode (1 = time based). Bit 22: RC7 enable. Bit 20: RC1e enable. Bit 18: RC6 enable. Bit 17: RC6p (deep) enable. Bit 16: RC6pp (deepest) enable. |
| 0xA094 | GEN6_RC_STATE | RW FW | Bits 18:16: software-requested RC state (4 = RC6); 0 = none. |
| 0xA098 | GEN6_RC1_WAKE_RATE_LIMIT | RW FW | Wake-rate limit for RC1 (count in bits 31:16). |
| 0xA09C | GEN6_RC6_WAKE_RATE_LIMIT | RW FW | Bits 31:16: RC6 limit. Bits 15:0: RC6p limit. |
| 0xA0A0 | GEN6_RC6pp_WAKE_RATE_LIMIT | RW FW | RC6pp limit. |
| 0xA0A8 | GEN6_RC_EVALUATION_INTERVAL | RW FW | Length of one idleness evaluation window. |
| 0xA0AC | GEN6_RC_IDLE_HYSTERSIS | RW FW | Hysteresis before promoting. |
| 0xA0B0 | GEN6_RC_SLEEP | RW FW | Sleep time; 0. |
| 0xA0B4 | GEN6_RC1e_THRESHOLD | RW FW | Idle time needed for RC1e. |
| 0xA0B8 | GEN6_RC6_THRESHOLD | RW FW | Idle time needed for RC6. |
| 0xA0BC | GEN6_RC6p_THRESHOLD | RW FW | Idle time needed for RC6p. |
| 0xA0C0 | GEN6_RC6pp_THRESHOLD | RW FW | Idle time needed for RC6pp. |
| 0xA180 | ECOBUS | RW | Carries the "multithreaded forcewake enabled" flag on Ivy Bridge; not needed on Sandy Bridge. |
| 0xA18C | FORCEWAKE | RW M | Bit 0: keep the GT awake (kernel request). |
| 0x130090 | FORCEWAKE_ACK | RO | Bit 0: the GT is awake and will stay awake. |
| 0x120000 | GTFIFODBG | RW | Bits 6:0: FIFO error flags (overflow, illegal access while asleep); write 1 to clear. |
| 0x120008 | GTFIFOCTL | RO | Bits 6:0: free entries in the GT write FIFO. |
| 0x13805C | GEN6_GT_THREAD_STATUS | RO | Bits 2:0: non-zero while EU threads are still waking; must read 0 before the GT is used. |
| 0x138060 | GEN6_GT_CORE_STATUS | RO | Bits 2:0: current RC state: 0 = RC0, 2 = RC3, 3 = RC6, 4 = RC7. |
| 0x138104 | GEN6_GT_GFX_RC6_LOCKED | RO | Residency counter, RC6 with PLL locked. |
| 0x138108 | GEN6_GT_GFX_RC6 | RO | Residency counter, RC6. 32 bits, wraps; 1.28 microsecond units. |
| 0x13810C | GEN6_GT_GFX_RC6p | RO | Residency counter, RC6p. |
| 0x138110 | GEN6_GT_GFX_RC6pp | RO | Residency counter, RC6pp. |

### 5.6 Frequency-scaling (RPS) registers

Frequencies are in units of 50 MHz. Times are in units of 1.28 microseconds.

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0xA008 | GEN6_RPNSWREQ | RW FW | Software frequency request: frequency starting at bit 25 (`freq << 25`), an offset field starting at bit 19 (0). The Linux header also names bit 31 "turbo disable"; it is never set. |
| 0xA00C | GEN6_RC_VIDEO_FREQ | RW FW | Video frequency request; not written on Sandy Bridge. |
| 0xA010 | GEN6_RP_DOWN_TIMEOUT | RW FW | Time without a request after which a down-timeout event fires. |
| 0xA014 | GEN6_RP_INTERRUPT_LIMITS | RW FW | Bits 31:24: upper limit; no up interrupts at or above it. Bits 23:16: lower limit; no down interrupts at or below it. |
| 0xA01C | GEN6_RPSTAT1 | RO FW | Bits 14:8: current actual frequency (CAGF), as Linux reads it. Mesa's description instead gives bits 14:7 "current GT frequency" and bits 6:0 "previous GT frequency"; which is right is unverified (use 14:8, the value Linux reports). |
| 0xA024 | GEN6_RP_CONTROL | RW FW | Bit 11: media turbo. Bits 10:9: mode (2 = hardware-timed, the normal mode). Bit 8: treat media as graphics. Bit 7: enable. Bits 5:3: up-evaluation mode (2 = average busy). Bits 2:0: down-evaluation mode (2 = average idle). |
| 0xA02C | GEN6_RP_UP_THRESHOLD | RW FW | Busy time inside an up interval above which an up event fires. |
| 0xA030 | GEN6_RP_DOWN_THRESHOLD | RW FW | Busy time inside a down interval below which a down event fires. |
| 0xA050 | GEN6_RP_CUR_UP_EI | RO FW | Elapsed time of the current up interval (bits 23:0). |
| 0xA054 | GEN6_RP_CUR_UP | RO FW | Busy time of the current up interval. |
| 0xA058 | GEN6_RP_PREV_UP | RO FW | Busy time of the previous up interval. |
| 0xA05C | GEN6_RP_CUR_DOWN_EI | RO FW | Elapsed time of the current down interval. |
| 0xA060 | GEN6_RP_CUR_DOWN | RO FW | Busy time of the current down interval. |
| 0xA064 | GEN6_RP_PREV_DOWN | RO FW | Busy time of the previous down interval. |
| 0xA068 | GEN6_RP_UP_EI | RW FW | Length of the up evaluation interval. |
| 0xA06C | GEN6_RP_DOWN_EI | RW FW | Length of the down evaluation interval. |
| 0xA070 | GEN6_RP_IDLE_HYSTERSIS | RW FW | Idle hysteresis. |
| 0xA168 | GEN6_PMINTRMSK | RW FW | Mask of power-management events that may wake the interrupt logic; bit numbers as in PMIIR (section 14). 1 = masked. |

### 5.7 Power-controller mailbox

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x138124 | GEN6_PCODE_MAILBOX | RW | Bit 31: ready/busy: software sets it to start a command, the controller clears it when done. Bits 7:0: command on write, error code on completion. |
| 0x138128 | GEN6_PCODE_DATA | RW | Data word in and out. |
| 0x13812C | GEN6_PCODE_DATA1 | RW | Second data word (write 0). |

Commands used on Sandy Bridge:

| Command | Name | Data in | Data out |
|---------|------|---------|----------|
| 0x04 | Write RC6 voltage IDs | bits 7:0 RC6, 15:8 RC6p, 23:16 RC6pp voltage ID | |
| 0x05 | Read RC6 voltage IDs | 0 | same layout |
| 0x08 | Write minimum-frequency table entry | bits 7:0 GPU frequency (50 MHz units), 15:8 CPU frequency (100 MHz units), 23:16 ring frequency (0) | |
| 0x09 | Read minimum-frequency table entry | bits 7:0 GPU frequency | bits 7:0 CPU frequency |
| 0x0C | Read overclocking parameters | 0 | bit 31: overclocking supported; bits 7:0: highest overclocked frequency |

Completion codes (mailbox bits 7:0 after bit 31 clears): 0 success, 1 illegal command, 2 minimum-frequency table GT ratio out of
range, 3 timeout, 0xFF command not implemented.

A voltage ID v means `245 + 5 * v` millivolts.

### 5.8 MCHBAR mirror

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x145994 | GEN6_RP_STATE_LIMITS | RO | Frequency limits set by the platform. |
| 0x145998 | GEN6_RP_STATE_CAP | RO | Bits 7:0: RP0, the highest non-overclocked frequency. Bits 15:8: RP1, the most efficient frequency. Bits 23:16: RPn, the lowest frequency. 50 MHz units. |
| 0x145D10 | MCH_SSKPD | RW | Bits 5:0: memory latency value WM0; expected to read 12. Any other value means the firmware programmed the latency wrongly and display watermarks may underrun. |
| 0x145E04 | DCLK | RO | Bits 3:0: memory clock in units of 266.67 MHz. The Linux header describes it for Haswell and "possibly" Sandy Bridge (unverified here); Linux reads it on every LLC part but uses the result only from Haswell on, so a Sandy Bridge driver does not need it. |

### 5.9 Interrupt registers

Listed with their bit assignments in section 14: DEISR/DEIMR/DEIIR/DEIER at 0x44000/04/08/0C, GTISR/GTIMR/GTIIR/GTIER at
0x44010/14/18/1C, PMISR/PMIMR/PMIIR/PMIER at 0x44020/24/28/2C. They are outside the GT power well.

## 6. Access patterns

### 6.1 Forcewake

The GT power well may be in RC6 at any time once RC6 is enabled. While it is, registers in the range 0x00000 to 0x3FFFF return
garbage on read and reads set an error flag in GTFIFODBG.

Before reading any register below 0x40000:

1. Read GTFIFODBG; if any of bits 6:0 is set, write those bits back to clear them (and log it: it means an earlier access was made
   while asleep).
2. Wait until FORCEWAKE_ACK bit 0 reads 0 (previous release has completed). Time out after 50 ms. If the timed-out read returns
   0xFFFFFFFF the device has fallen off the bus: treat the GT as dead (Linux declares it wedged). Any other timeout is logged and
   the sequence continues.
3. Write FORCEWAKE = 0x00010001.
4. Wait until FORCEWAKE_ACK bit 0 reads 1. Time out after 50 ms; Linux logs a timeout as an error and carries on (register reads
   may then return garbage).
5. Wait until GEN6_GT_THREAD_STATUS bits 2:0 read 0. Time out after 5 ms. Skipping this step makes the first commands after wake-up
   go wrong.

To release: write FORCEWAKE = 0x00010000.

Keep a reference count and release from a timer (about 1 ms after the last user) instead of toggling around each access: a wake
cycle costs tens of microseconds. To drop every holder at once (driver start, after reset, resume) write FORCEWAKE = 0xFFFF0000.

Sandy Bridge has the single, non-multithreaded forcewake only: one domain, one request bit. The masked write format is used anyway.

### 6.2 GT write FIFO

Writes to registers below 0x40000 do not need forcewake: they go through a 64-entry FIFO that wakes the GT by itself. The FIFO must
not overflow.

Before each such write, when forcewake is not held:

1. Keep a cached count of free entries. If the cached count is 20 or less, read GTFIFOCTL and take bits 6:0 as the new count.
2. While the count is 20 or less: poll GTFIFOCTL (bits 6:0) until it is above 20; give up after 10 ms and log an error.
3. Decrement the cached count and perform the write.

GTFIFODBG is checked (and cleared by writing back what was read) each time forcewake is acquired and once at start-up; a non-zero
value means a FIFO overflow or an access while the GT slept.

The 20 entries kept in reserve are for writes the hardware itself queues. When forcewake is held, writes still go through the FIFO,
so the same accounting applies.

### 6.3 Registers outside the GT well

Registers at 0x40000 and above (interrupts, display, forcewake, pcode, MCHBAR mirror, fences, GFX_FLSH_CNTL) are always accessible.
GEN6_GDRST (0x941C) is the exception inside the range: it is written raw, without the FIFO wait, because it is used when the GT may
be hung (Linux holds forcewake across the reset all the same, section 15.5).

Linux's own access helpers treat every offset below 0x40000, and every offset at or above 0x116000, as needing forcewake for reads;
on Sandy Bridge only the 0x00000-0x3FFFF range maps to the single (render) forcewake domain, so reads above 0x116000 (pcode,
FORCEWAKE_ACK, the MCHBAR mirror) are done without it.

### 6.4 Masked registers

RING_MI_MODE, RING_INSTPM, RING_PSMI_CTL, GFX_MODE, GT_MODE, CACHE_MODE_0, 3D_CHICKEN, 3D_CHICKEN3, ARB_MODE, FORCEWAKE: the high
half selects which low bits the write changes. Never read-modify-write these; write only the bits meant to change. Reading returns
the low half; the high half reads as zero.

Some of them (CACHE_MODE_0, GT_MODE, INSTPM, MI_MODE, the chicken registers) are part of the render context image: a value written
by MMIO is lost when the next context is restored. Write them once before the first context is saved (so they land in the default
image), or load them with MI_LOAD_REGISTER_IMM in each context (section 7.3).

### 6.5 Posting and ordering

MMIO writes are posted. Where the sequences below say "read back", perform a read of the same register so that the write is known
to have been applied before the next step. For the global GTT entry table, which is ordinary memory-mapped storage, a write of
GFX_FLSH_CNTL followed by a read of it both posts the entries and flushes the TLBs.

### 6.6 Power-controller mailbox transaction

1. Read GEN6_PCODE_MAILBOX. If bit 31 is set the controller is busy: fail (the caller retries later).
2. Write the data word to GEN6_PCODE_DATA and 0 to GEN6_PCODE_DATA1.
3. Write GEN6_PCODE_MAILBOX = 0x80000000 | command.
4. Poll GEN6_PCODE_MAILBOX until bit 31 is clear: spin for up to 500 microseconds, then sleep-poll for up to 20 ms more for reads
   (for writes: 250 microseconds of spinning and the caller's timeout). A timeout is an error.
5. For a read command, read the result from GEN6_PCODE_DATA.
6. Bits 7:0 of GEN6_PCODE_MAILBOX hold the completion code (section 5.7).

Serialise all mailbox users with one lock.

## 7. Initialization

The sequence below brings the GT from firmware hand-off (or from resume, or from a reset) to three running engines. Steps that
belong to the display side (planes, PCH, watermarks) are in [DisplayLegacy.md](DisplayLegacy.md).

### 7.1 Probe

1. Match the PCI ID (section 1). Enable memory decoding and bus mastering. Set the DMA mask to 40 bits.
2. Map BAR0: bytes 0 to 2 MiB uncached for registers, bytes 2 MiB to 4 MiB for the global GTT entries.
3. Read GMCH control (config 0x50): compute the GTT entry count = GGMS MiB / 4. Read BAR2's size: the mappable part of the address
   space. Read BSM and GMS for stolen memory, then GEN6_STOLEN_RESERVED.
4. Reset forcewake: write FORCEWAKE = 0xFFFF0000. Read GTFIFODBG and write back any set bits.
5. Mask and clear all interrupts (section 14.3).
6. Optional but recommended when the previous owner's state is unknown: full GT reset (section 15.5).

### 7.2 Global GTT

1. Allocate one zeroed page as the scratch page. Compute its entry: address encoded as in section 9.1, cache level LLC, valid.
2. Write that entry to every slot of the entry table that the firmware framebuffer does not occupy. If the firmware's framebuffer
   must stay visible (flicker-free hand-over), read the entry table first and keep the slots that back the active scanout.
3. Write GFX_FLSH_CNTL (0x101008) = 1 and read it back.
4. Keep the last page of the address space unused, so that prefetch past the end of the last object stays inside the table.
5. Clear the 16 fence registers (write 0 to low then high dword of each).

### 7.3 GT hardware set-up

Hold forcewake for the whole of this section.

1. Clock gating:
   1. GEN6_UCGCTL1 = old value | bit 5 | bit 7 (blitter BLB unit and command-streamer unit never gated: gating them breaks blits and
      causes hangs).
   2. GEN6_UCGCTL2 = bit 12 | bit 11 (RCPB and RCC units never gated: gating them corrupts rendering). The register is written
      whole, not OR-ed.
   3. Read MCH_SSKPD (0x145D10); if bits 5:0 are not 12, log that the firmware's memory latency is wrong.
2. Render-engine workarounds, written by MMIO before the first context is created so that they end up in every context image:
   1. RING_MI_MODE (0x209C) = masked set of bit 14 (asynchronous-flip performance mode off: it breaks flip-done reporting).
   2. GFX_MODE (0x2520) = masked set of bit 13 (explicit TLB invalidation).
   3. 3D_CHICKEN (0x2084) = masked set of bit 10.
   4. 3D_CHICKEN3 (0x2090) = masked set of bits 5 and 1.
   5. GT_MODE (0x20D0) = write `0x02800200`: mask bits 9 and 7, value bit 9 (16x4 windower hashing).
   6. CACHE_MODE_0 (0x2120) = masked clear of bit 5.
   7. RING_MI_MODE (0x209C) = masked set of bit 6 (VS timer dispatch).
3. Context workarounds, which must be part of each context's saved state. Either write them by MMIO now and again after every reset,
   or emit them with MI_LOAD_REGISTER_IMM in the first batch of every new context:
   1. RING_INSTPM (0x20C0) = masked set of bit 7 (force ordering).
   2. CACHE_MODE_0 (0x2120) = masked clear of bit 0 (operational render-cache flush off).
4. Swizzling, only if the memory controller swizzles bit 6 (section 9.6): DISP_ARB_CTL (0x45000) |= bit 13; TILECTL (0x101000) |=
   bit 0; ARB_MODE (0x4030) = masked set of bit 4.
5. Per-process GTT enable, if it will be used (section 9.2):
   1. GAC_ECO_BITS (0x14090) = old value | bit 13 | (3 << 8).
   2. GAB_CTL (0x24000) = old value | bit 8.
   3. GAM_ECOCHK (0x4090) = old value | bit 10 | (3 << 3).
   4. GFX_MODE (0x2520) = masked set of bit 9.
6. Start each engine (section 7.4), in the order RCS, VCS, BCS.
7. Enable interrupts (section 14.3).
8. Program RPS (section 15.2), the ring-frequency table (section 15.3) and RC6 (section 15.1). On resume and after a reset Linux
   orders it: steps 1 to 5 (with forcewake held), then RPS, then the ring-frequency table, then the engine start of step 6, then
   RC6 last, so that the GT is not allowed to power down before the rings are running.
9. Create the default render context: allocate the context image (size from CXT_SIZE, section 10.5), submit a request on RCS that
   switches to it with "restore inhibit" and then programs a complete, valid pipeline state. The first switch away from it saves the
   image; copy that image as the starting image of every new context. Linux ships such a state batch as a table of dwords,
   reproduced and decoded in [Gen6SandyBridge.GoldenState.md](Gen6SandyBridge.GoldenState.md): in that first request it emits the
   context workarounds of step 3 as MI_LOAD_REGISTER_IMM, then starts the table as a privileged batch. A driver whose user-mode part
   programs all state itself after context creation, as Mesa does, does not depend on the table's content.

### 7.4 Starting one engine

Inputs: a ring buffer whose size is a multiple of 4 KiB, at most 2 MiB (Linux uses 16 KiB for every engine), bound in the global GTT;
and one 4 KiB status page per engine, bound in the global GTT (layout in section 10.2).

1. Stop the ring: write RING_HEAD = the current RING_TAIL value, then RING_CTL = 0, RING_HEAD = 0, RING_TAIL = 0. Read RING_HEAD;
   if bits 20:2 are not zero the ring failed to stop: fail.
2. Write RING_HWS_PGA (base+0x2080) = status page address. Read back.
3. Write RING_HWSTAM = 0xFFFFFFFF (RCS: 0xFFFFFFFE).
4. Read RING_MI_MODE: bit 9 (idle) should be set. If not, the engine was not idle; continue but log it.
5. Write RING_INSTPM = masked set of bits 9 and 5 (TLB invalidate, sync flush). Wait up to 2 ms for bit 5 to clear by itself; a
   timeout is logged ("sync flush never finished").
6. Read RING_HEAD once (posting).
7. Write RING_START = ring address.
8. If the per-process GTT is used: write RING_PP_DIR_DCLV = 0xFFFFFFFF, then RING_PP_DIR_BASE = the directory value (section 9.2).
9. Write RING_HEAD = the head offset to resume from (0 for a new ring). Read back; if it does not match, rewrite and retry for up
   to 50 ms.
10. Write RING_TAIL = the same offset. Read back and check HEAD == TAIL.
11. Write RING_CTL = (ring size - 4096) | 1.
12. Wait up to 5 ms until RING_CTL bit 0 (valid) reads 1. Failure: the engine is dead (log CTL, HEAD, TAIL and START, and compare
    START with the ring address).
13. Write RING_MI_MODE = masked clear of bit 8 (stop ring).
14. If requests are already queued, write RING_TAIL = the queued tail (video engine: with the sequence of section 10.3).

### 7.5 Resume from suspend and after reset

Run sections 7.2 step 2 and 3 with the real entries (the entry table is lost in S3), restore the fences, then all of 7.3. Engine
context images in memory stay valid, but the hardware's notion of the current context is lost: the next request on RCS must load
its context with MI_SET_CONTEXT again, and every engine must reload the page directory.

## 8. Firmware

None. Sandy Bridge graphics loads no firmware image: there is no GuC, HuC or DMC. The only "firmware" interface is the power
controller's mailbox (section 6.6), which is part of the CPU package. See [GuCHuC.md](GuCHuC.md) for the generations that have
loadable firmware.

## 9. Memory management

### 9.1 Global GTT (GGTT)

One level. The entry table sits in BAR0 at 0x200000; entry n maps global address n * 4096. Entries are 32 bits:

| Bits | Meaning |
|------|---------|
| 0 | Valid |
| 2:1 | Cache level: 1 = uncached, 2 = LLC (write-back, shared last-level cache). Other values are not used on Sandy Bridge. |
| 3 | Not set by Linux; leave 0. (Whether it is a graphics-data-type flag, as the GFDT bits of later PTE formats and of Mesa's MEMORY_OBJECT_CONTROL_STATE suggest, is unverified.) |
| 11:4 | Physical address bits 39:32 |
| 31:12 | Physical address bits 31:12 |

Encoding: `entry = phys | ((phys >> 28) & 0xFF0) | (cache << 1) | 1`. Decoding: `phys = ((entry & 0xFF0) << 28) | (entry &
0xFFFFF000)`.

- Normal objects use the LLC level. Scanout buffers and anything the display engine reads use uncached. There is no read-only bit.
- Unused slots point to the scratch page (valid, LLC), never to an invalid entry: the hardware prefetches past the end of buffers
  and an invalid entry raises a fault.
- After changing any entry: write GFX_FLSH_CNTL = 1, read it back. Do this before the address is used by the GPU or through the
  aperture.
- What must live in the GGTT: ring buffers, status pages, the render context images, the per-process page directory slots, the
  targets of PIPE_CONTROL and MI_FLUSH_DW post-sync writes, scanout buffers, anything accessed through the aperture or a fence, and
  privileged batch buffers.

### 9.2 Per-process GTT (aliasing PPGTT)

Two levels, 32-bit entries, 4 KiB pages:

- Page directory: 512 entries, each covering 4 MiB, for 2 GiB of address space (addresses 0 to 0x7FFFFFFF). Directory index =
  address bits 30:22; table index = bits 21:12.
- Page table: one 4 KiB page of 1024 entries with the same format as GGTT entries (valid, cache level, address split).
- Directory entry: `page_table_phys | ((page_table_phys >> 28) & 0xFF0) | 1`.

The directory is not a page of its own: its 512 entries are stored in 512 consecutive slots of the global GTT entry table. Reserve
512 pages (2 MiB) of global address space, aligned to 64 KiB (16 pages, so that the slots start on a 64-byte boundary of the entry
table), preferably at the top of the address space, and never map anything else there. Then:

- Slot index S = reserved address / 4096. Directory entry i is written to entry-table slot S + i (BAR0 offset 0x200000 + 4 * (S +
  i)).
- The value for RING_PP_DIR_BASE is `(S * 4) << 10`, which is the byte offset of the first slot within the entry table, in 64-byte
  units, placed in bits 31:16. (Numerically this equals the reserved global address.)
- RING_PP_DIR_DCLV = 0xFFFFFFFF marks all 512 entries valid.

Rules:

- Fill every unused directory entry with a pointer to one shared scratch page table whose 1024 entries all point to the scratch
  page. Fill unused table entries with the scratch entry.
- The hardware caches directory entries when PP_DIR_BASE is loaded. Changing a directory entry later (adding a page table) only
  takes effect after PP_DIR_BASE is written again on each engine, so: after writing directory entries, issue a memory barrier, read
  back the last entry written, write GFX_FLSH_CNTL = 1, and make the next request on every engine reload the directory
  (section 10.4). Never remove a page table while the directory may still be cached; only reset its entries to scratch.
- Linux uses a single such address space for all clients ("aliasing"): every object is bound at the same offset in both the GGTT
  range and the PPGTT, unprivileged batches execute from the PPGTT, and nothing isolates clients from each other. A driver may
  instead give each context its own directory (each needs its own 2 MiB slot reservation) and switch with the sequence of section
  10.4. (unverified on hardware: Linux does this only on Ivy Bridge and later.)
- Sandy Bridge erratum: addresses written by MI commands and by PIPE_CONTROL post-sync operations from an unprivileged batch are
  not translated through the PPGTT. Any buffer that is the target of MI_STORE_REGISTER_MEM, MI_STORE_DATA_IMM or a PIPE_CONTROL
  write must also be bound in the GGTT at the address the command carries, and PIPE_CONTROL must have its "GGTT" address-type bit
  set. Source: Linux `gem/i915_gem_execbuffer.c`, Mesa `crocus_state.c` (PIPE_CONTROL emission).

Source: Linux `gt/gen6_ppgtt.c`, `gt/intel_gtt.h`.

### 9.3 TLB invalidation

- GGTT and PPGTT entries: GFX_FLSH_CNTL write as above.
- Per-engine TLBs are flushed on request because GFX_MODE bit 13 is set. From the ring: a PIPE_CONTROL with the TLB-invalidate bit
  (RCS; needs a post-sync write and a CS stall in the same command), an MI_FLUSH_DW with its TLB-invalidate bit (VCS, BCS), or an
  MI_LOAD_REGISTER_IMM of RING_INSTPM with a masked set of bit 9. By MMIO, only while the engine is idle: RING_INSTPM masked set of
  bits 9 and 5, then wait for bit 5 to clear.
- Do one of these before a batch runs whenever any mapping the batch could use has changed since the engine's previous flush.

### 9.4 Cache levels and CPU access

Because the LLC is shared, CPU writes through a normal (write-back) mapping of an LLC-level page are seen by the GPU without
`clflush`, and GPU writes are seen by the CPU once the GPU's own render or depth cache has been flushed to memory (PIPE_CONTROL
flush bits, MI_FLUSH_DW). Uncached-level pages (scanout) need `clflush` after CPU writes through a write-back mapping, or a
write-combining mapping. Aperture (BAR2) access is write-combining and goes through the GGTT and, for tiled objects, a fence.

### 9.5 Fence registers

16 fences. A fence makes a range of the aperture present a tiled buffer as if it were linear, for CPU access through BAR2 and for
legacy scanout and blitter paths that take tiling from the fence. Each is 64 bits at 0x100000 + 8 * n:

| Bits | Meaning |
|------|---------|
| 0 | Valid |
| 1 | Tiling: 0 = X, 1 = Y |
| 31:12 | Start address (page aligned, global) |
| 43:32 | Pitch in 128-byte units, minus one |
| 63:44 | Address of the last page covered (start + size - 4096), bits 31:12 |

The pitch must be a multiple of 128 bytes and at most 0x400 units of 128 bytes (128 KiB) on Sandy Bridge; Ivy Bridge raised the
limit to 0x800 (Linux `gem/i915_gem_tiling.c`). The object size must be a multiple of the tile height times the pitch.

Update sequence (the 64-bit value cannot be written atomically):

1. Write the low dword = 0. Read it back (fence now off).
2. Write the high dword.
3. Write the low dword (with the valid bit). Read it back.

Before changing a fence make sure no GPU command that relies on it is outstanding, and remove CPU mappings of the old range.

Source: Linux `gt/intel_ggtt_fencing.c`, `i915_reg.h`.

### 9.6 Bit-6 swizzling

With symmetric dual-channel memory the hardware stores tiled surfaces with address bit 6 "swizzled". Whether it applies is decided
once at start-up:

- If the firmware's framebuffer is being taken over, keep what the firmware chose: swizzling is on if DISP_ARB_CTL bit 13 is set.
- Otherwise read MAD_DIMM_C0 (0x145004) and MAD_DIMM_C1 (0x145008); bits 7:0 are the size of DIMM A and bits 15:8 the size of DIMM
  B of each channel. Swizzling is on if the low 16 bits of the two registers are equal.

When it is on, set the three enable bits of section 7.3 step 4. The mode is then "9/10" for X tiling and "9" for Y tiling, which by
the names of the modes means that bit 6 of a byte's offset is XOR-ed with offset bits 9 and 10 (X) or bit 9 (Y). The GPU, the
display and fenced aperture access handle this by themselves; only software that tiles or detiles through a plain CPU mapping of
the pages must apply the same XOR (the exact transform is taken from the mode names and is unverified). Sandy Bridge never uses the
physical-address-bit-17 modes of older chipsets, so pages need no fix-up when they move.

Source: Linux `gt/intel_ggtt_fencing.c`, `include/drm/intel/mchbar_regs.h`.

### 9.7 Tiling formats

All tiles are 4 KiB.

| Format | Tile size (bytes x rows) | Layout inside a tile | Used for |
|--------|--------------------------|----------------------|----------|
| Linear | - | - | Buffers, vertex data, small or CPU-mapped textures |
| X | 512 x 8 | 8 rows of 512 bytes, row-major | Scanout, blitter, colour render targets and textures |
| Y | 128 x 32 | 8 columns, each 16 bytes wide and 32 rows tall, stored column after column | Depth buffers (mandatory), textures, render targets |
| W | 64 x 64 (one byte per pixel) | 8 x 8-pixel blocks in Y-like column order, pixels inside a block in Z (Morton) order | Separate stencil buffers (mandatory) |
| HiZ | 128 x 32 bytes holding 16 x 16 elements of 16 bytes | Content is opaque to software | Hierarchical depth buffer |

Byte offset of a pixel inside a tile, from its x byte offset u and row v within the tile (bit i of the result listed from most to
least significant):

- X: `v[2:0] u[8:0]`.
- Y: `u[6:4] v[4:0] u[3:0]`.
- W: `u[5:3] v[5:2] u[2] v[1] u[1] v[0] u[0]` (u and v are pixel coordinates within the 64 x 64 tile).

Tile address = base + (tile_row * tiles_per_row + tile_column) * 4096 where tiles_per_row = pitch / tile width in bytes. A W tile
is 64 pixels wide but counts as 128 bytes of pitch (it is a Y-shaped tile holding 64 rows of 64 bytes), so the pitch of a stencil
buffer is twice its width in pixels rounded up to whole tiles, and that doubled value (minus one) is what 3DSTATE_STENCIL_BUFFER
takes. Depth and stencil surfaces are never linear and never X-tiled.

Source: Mesa `src/intel/isl/isl.c` (tile descriptions), `isl_emit_depth_stencil.c`.

### 9.8 Surface layout

Texture and render-target memory layouts are computed by software and must match what the sampler and render cache expect.
Notation: W0, H0, D0 are the level-0 size in samples; level l has `minify(x, l) = max(1, x >> l)`; `align(x, a)` rounds up.

Alignment of each mip image (horizontal i, vertical j), in samples:

| Surface kind | i | j |
|--------------|---|---|
| Compressed formats | block width (4) | block height (4) |
| Separate stencil (R8_UINT, W-tiled) | 4 | 2 |
| Depth, or combined depth/stencil | 4 | 4 |
| Multisampled colour | 4 | 4 |
| Everything else | 4 | 2 |

The surface state's "vertical alignment" field is set from j (0 = 2, 1 = 4).

Multisampling: only 4x. Storage is interleaved ("IMS"): the surface is physically 2 * W by 2 * H, with the four samples of a pixel
in a 2 x 2 block (sample s at x * 2 + (s & 1), y * 2 + (s >> 1)). Multisampled surfaces must be 2D, tiled, single-level, and not
scanout. The surface state still carries the logical width and height and a sample count of 4.

2D, 1D and cube surfaces (cube = 6-layer array; "gen4 2D layout"):

- Level 0 at (0, 0). Level 1 below it at (0, align(H0, j)). Level 2 to the right of level 1 at (align(W1, i), same y). Levels 3 and
  up stacked below level 2, each y advanced by the aligned height of the previous level.
- One array slice is as wide as max(aligned W0, aligned W1 + aligned W2) and as tall as max(h0 + h1, h0 + h2 + h3 + ...), with hl =
  align(Hl, j).
- Array layers are stacked vertically. For a single-layer surface the layer pitch is irrelevant. For arrays the pitch between
  layers ("QPitch") is `h0 + h1 + 11 * j` rows, plus 4 more rows when the surface is multisampled and its height modulo 4 is 1;
  for compressed formats divide by the block height. Layer n starts at row n * QPitch.
- Total height = QPitch * (layers - 1) + slice height. Row pitch = slice width in bytes, rounded up to the tile width (512 for X,
  128 for Y) or to the format's element size for linear; scanout additionally needs 64-byte alignment. Size = pitch * height
  rounded up to the tile height (8 rows X, 32 rows Y), then to 4 KiB.

3D surfaces ("gen4 3D layout"): level l holds its minify(D0, l) slices in a grid `2^l` slices wide. Level l starts at row sum over
earlier levels k of `align(Hk, j) * ceil(Dk / 2^k)`; slice z of level l is at x = align(Wl, i) * (z mod 2^l), y = level start +
align(Hl, j) * (z / 2^l). Total width = max over levels of align(Wl, i) * min(Dl, 2^l).

Separate stencil and HiZ ("gen6 stencil/HiZ layout"): these two buffers cannot be addressed by LOD in the depth-buffer commands on
Sandy Bridge, so each level is laid out with all its array layers stacked and tile-aligned, and the driver points the hardware at
one level at a time:

- Let H = align(H0, j), A = the number of layers, and T = the area one tile covers in samples: 64 x 64 for a W-tiled stencil
  buffer, 128 x 64 for HiZ (16 x 16 elements, each standing for 8 x 4 samples).
- Level 0 at (0, 0) occupying align(W0, T.w) by align(H * A, T.h). Level 1 directly below. Levels 2 and up to the right of level 1,
  each x advanced by align(Wl, T.w) of the previous one, all at the y of level 1. Every level reserves the full H * A height (not
  the minified one).
- Layer n of level l is at y(level) + H * n.
- To render to level l, layer range from n: program the buffer base address = buffer + byte offset of the tile containing
  (x(l), y(l)), keep the intra-tile remainder zero (it is zero by construction because levels are tile aligned), and select the
  layer with the depth buffer's "minimum array element".

The HiZ buffer is created with the logical width, height, level count, layer count and sample count of its depth buffer. For layout
purposes its format is a block format: one 16-byte element per 8 x 4 samples (Mesa `src/intel/isl/isl_format_layout.csv`), and a
tile holds 16 x 16 elements. With the rule above, a single-level, single-layer depth buffer of W x H samples needs a HiZ buffer of
`align(W, 128) / 8 * 16` bytes of pitch and `align(align(H, 4), 64) / 4` element rows. The image alignment of a HiZ surface on this
generation is one element, that is i = 8 and j = 4 samples, which is the j to use for H in the rule above.

Depth buffer formats: D32_FLOAT, D24_UNORM_X8 and D16_UNORM, always Y-tiled, never combined with stencil when HiZ or separate
stencil is on (so D24_UNORM_S8 and D32_FLOAT_S8X24 are not used: Mesa always enables separate stencil and HiZ together on this
generation). Stencil is a separate R8_UINT W-tiled buffer.

Source: Mesa `src/intel/isl/isl.c`, `isl_gfx6.c`.

## 10. Command submission

### 10.1 Rings

Each engine executes commands from one ring buffer: a page-aligned buffer in the GGTT whose size is a multiple of 4 KiB up to 2
MiB (Linux uses 16 KiB per engine, shared by all clients). Software writes command dwords at the tail offset and then writes
RING_TAIL; the streamer executes from RING_HEAD to RING_TAIL and stops when they are equal.

Rules:

- The tail must be qword aligned: pad with MI_NOOP (0) to an even number of dwords before each tail write.
- Never let the tail catch up with the head: free space = (head - tail - 64 bytes of guard) modulo size. Keep at least one
  cache line between tail and head.
- A command must not straddle the end of the ring: fill the rest with MI_NOOP and wrap to offset 0.
- Read RING_HEAD (bits 20:2) to learn the consumed position; or avoid the register read by tracking completed requests through
  the status page.
- Writing RING_TAIL with the same value does nothing; the write is what wakes the streamer.

### 10.2 Hardware status page

One 4 KiB page per engine, address in RING_HWS_PGA. The hardware owns the first dwords (interrupt status at dword 0, ring head
copies when automatic reporting is on; Linux treats everything below dword 0x10 as reserved for the hardware). The rest is free
for software and is written from the ring with MI_STORE_DATA_INDEX (index = byte offset within the status page) or by a
PIPE_CONTROL / MI_FLUSH_DW post-sync write. Linux uses:

| Byte offset | Use |
|-------------|-----|
| 0x100 (dword 0x40) | Sequence number of the last completed request |
| 0x200 (dword 0x80) | Scratch target for flushes that need a post-sync write but have nothing to say |

On RCS the PIPE_CONTROL workaround writes go to a separate scratch page in the GGTT rather than the status page.

### 10.3 Submitting a request

A request is: an optional preamble (flush, address-space switch, context switch), a batch-buffer start, a flush, a sequence-number
write ("breadcrumb") and a user interrupt. After writing it into the ring:

- RCS and BCS: write RING_TAIL = new tail.
- VCS: the video engine may be in its own sleep state and must be woken explicitly. With forcewake held:
  1. RING_PSMI_CTL (0x12050) = masked set of bit 0 (stop the engine from going to sleep).
  2. Write the 64-bit GEN6_BSD_RNCID (0x12198) = 0.
  3. Wait until RING_PSMI_CTL bit 3 (sleep indicator) reads 0; spin up to 1 ms. Log a timeout.
  4. Write RING_TAIL = new tail. Read it back.
  5. RING_PSMI_CTL = masked clear of bit 0.

Batch buffer start: `MI_BATCH_BUFFER_START` is two dwords: `0x18800000 | flags`, then the batch address.

- Bit 8 of dword 0 set: unprivileged batch. On Sandy Bridge the same bit also selects the per-process GTT for the batch's own
  address, so an unprivileged batch always runs from the PPGTT when one is enabled. The hardware refuses privileged commands in
  such a batch (register loads, context switches); the exact list of commands it refuses was not checked (unverified).
- Bit 8 clear: privileged batch, fetched through the GGTT.

A batch ends with MI_BATCH_BUFFER_END (0x05000000), padded with one MI_NOOP if needed to make the batch length a multiple of 8
bytes.

Generation 6 has no hardware command parser requirement and Linux runs no software command parser for it: unprivileged batches are
confined by the hardware's own privilege check only.

Completion: after the batch returns, the request's tail writes the sequence number and raises the user interrupt.

Render engine request tail:

1. PIPE_CONTROL (4 dwords: `0x7A000002`, flags, address, data) with CS stall (bit 20) and stall at pixel scoreboard (bit 1),
   address 0, data 0.
2. PIPE_CONTROL with post-sync "write immediate" (bits 15:14 = 1), address = scratch page | 4 (bit 2: GGTT), data 0.
3. PIPE_CONTROL with render-target cache flush (bit 12), depth cache flush (bit 0), data-cache flush (bit 5, a bit the Linux
   header names but the Mesa description does not), post-sync write immediate, CS stall; address = (status page + 0x100) | 4; data
   = sequence number.
4. MI_USER_INTERRUPT (0x01000000).
5. MI_NOOP.

Steps 1 and 2 are the mandatory Sandy Bridge preamble before any PIPE_CONTROL that flushes the render-target cache or sets depth
stall (section 11.9). Step 2 is itself the "PIPE_CONTROL with a non-zero post-sync operation" the rule asks for, and step 1 is the
CS stall that must come before it.

Video and blitter request tail:

1. MI_FLUSH_DW, 3 dwords: `0x13000001 | (1 << 21) | (1 << 14)`: bit 21 = the address is an index into the status page, bits 15:14
   = 1 = write an immediate dword. Dword 1 = `0x100 | 4` (status-page offset; bit 2: use the GGTT). Dword 2 = sequence number. (The
   Mesa description gives the command 4 dwords, header `0x13000002`, with a 64-bit immediate; Linux uses the 3-dword form.)
2. MI_USER_INTERRUPT.

The video engine cannot reliably execute MI_STORE_DATA_IMM / MI_STORE_DATA_INDEX on Sandy Bridge; use MI_FLUSH_DW's post-sync
write for all status-page updates on VCS.

Flush before and after a batch:

| Engine | "Flush" (make results visible; after a batch that wrote) | "Invalidate" (before a batch, after mappings or buffer contents changed) |
|--------|-----------------------------------------------------------|---------------------------------------------------------------------------|
| RCS | The preamble pair, then PIPE_CONTROL with RT cache flush, depth cache flush, CS stall | The preamble pair, then PIPE_CONTROL with TLB invalidate (18), instruction (11), texture (10), VF (4), constant (3) and state (2) cache invalidates, post-sync write immediate to the scratch page (GGTT), CS stall |
| VCS | MI_FLUSH_DW (3-dword form) with post-sync write of 0 to status-page index 0x200, followed by MI_NOOP | Same plus TLB invalidate (bit 18) and BSD invalidate (bit 7) |
| BCS | MI_FLUSH_DW with post-sync write of 0 to index 0x200, followed by MI_NOOP | Same plus TLB invalidate (bit 18) |

MI_FLUSH_DW's TLB invalidate is only honoured together with a post-sync operation, hence the dummy write.

### 10.4 Switching the address space from the ring

When the next request uses a different page directory than the engine currently has loaded (or when directory entries changed), put
this in front of it, on any engine. Linux does not track whether a reload is needed: with its single aliasing PPGTT it emits this
sequence at the start of every request on every engine.

1. Engine flush ("flush" row above).
2. MI_LOAD_REGISTER_IMM (`0x11000001`), register RING_PP_DIR_DCLV (engine base + 0x220), value 0xFFFFFFFF.
3. MI_LOAD_REGISTER_IMM, register RING_PP_DIR_BASE (engine base + 0x228), value as in section 9.2.
4. MI_STORE_REGISTER_MEM (`0x12000001 | (1 << 22)`, bit 22: GGTT address), register RING_PP_DIR_BASE, address = scratch in the
   GGTT. This read stalls the streamer until the load has finished.
5. MI_LOAD_REGISTER_IMM, register RING_INSTPM (engine base + 0xC0), value `0x02000200` (masked set of TLB invalidate).
6. MI_NOOP to keep qword alignment where needed.
7. Engine flush, then engine invalidate.

With two MI_LOAD_REGISTER_IMM pairs in one command the header is `0x11000003` followed by register, value, register, value
(header = `0x11000000 | (2 * pairs - 1)`; keep to 16 pairs or fewer). Put an MI_NOOP before an MI_LOAD_REGISTER_IMM in the ring:
the Linux header warns that the hardware can otherwise ignore the load under conditions it does not name.

### 10.5 Render contexts

Only the render engine has hardware context save and restore. A context image is a GGTT-bound buffer of
`align((ring + extended + pipeline fields of CXT_SIZE) * 64, 4096)` bytes; the hardware defines its content.

Switch command, placed in the ring before the batch start (4 dwords):

1. MI_NOOP.
2. MI_SET_CONTEXT, `0x0C000000`.
3. Context image GGTT address (bits 31:12) | flags.
4. MI_NOOP. A MI_NOOP must follow MI_SET_CONTEXT or the streamer can hang.

Flags in dword 3:

| Bit | Meaning |
|-----|---------|
| 0 | Restore inhibit: do not load state from the new image (used the first time a context runs, because its image is empty) |
| 1 | Force restore: reload even if this context is already current |
| 2 | Extended state restore enable |
| 3 | Extended state save enable |
| 8 | Must be 1 (the address is a GGTT address) |

Behaviour: the streamer saves the outgoing context's state to the image named in CCID (if CCID is valid), loads the new one (unless
inhibited) and updates CCID. Use: bits 8 and 3 always; bit 2 if the image has been saved before, otherwise bit 0.

- Force restore cannot be combined with restore inhibit. Linux does not use bit 1 on this generation: to force a reload of the same
  context it first switches to the kernel's own context with restore inhibit, then back.
- The image being left must stay bound until another MI_SET_CONTEXT has completed, because the save happens then. Before unbinding
  the last user context (suspend, idle), switch to a kernel-owned context.
- After a reset CCID is zero: the next switch saves nothing.
- Linux does not rely on the context image for the page-directory registers on this generation: it reloads them as in section
  10.4.
- VCS and BCS have no context image. State that must persist there is re-emitted by each batch.

### 10.6 Synchronisation between engines

Hardware semaphores: MI_SEMAPHORE_MBOX (`0x0B000001`, 3 dwords) either updates a mailbox register with a sequence number (bit 21
"update") or makes the executing engine wait on one of its own mailboxes (bit 20 "compare", bit 18 "register": compare against the
mailbox register; bit 22: the address form uses the global GTT). In a wait, bits 17:16 select the mailbox:

| Bits 17:16 | Executed on RCS | Executed on VCS | Executed on BCS |
|------------|-----------------|-----------------|-----------------|
| 0 | wait for VCS (RVSYNC, 0x2040) | wait for BCS (VBSYNC, 0x12040) | wait for RCS (BRSYNC, 0x22040) |
| 1 | (video-enhancement engine: not on this generation) | same | same |
| 2 | wait for BCS (RBSYNC, 0x2044) | wait for RCS (VRSYNC, 0x12044) | wait for VCS (BVSYNC, 0x22044) |
| 3 | invalid (Linux); Mesa's description names it "use general register select", whose meaning is unverified | same | same |

The signalling engine is expected to store its new sequence number into the waiter's mailbox at the end of each request, for
example the video engine writing 0x2040 so that the render engine can wait for it (unverified: the code that did this is no longer
in Linux; the pairing above is from the register and command definitions). Current Linux no longer uses hardware semaphores on
Sandy Bridge and orders requests across engines in software: the dependent request is not written to its ring until the earlier engine's user
interrupt has reported completion. That is the recommended design. The comparison the wait performs (which of "greater" or "greater
or equal" releases the waiter, and how wrap-around is treated) and the dword layout of the update form are not in the two trees
(unverified); the field list is in the Commands companion.

MI_WAIT_FOR_EVENT (display events) and MI_DISPLAY_FLIP exist on RCS and BCS; they belong to the display path
([DisplayLegacy.md](DisplayLegacy.md)).

### 10.7 Stopping an engine

To stop an engine cleanly (before reset, on suspend):

1. RING_MI_MODE = masked set of bit 8 (stop ring).
2. Wait for RING_MI_MODE bit 9 (idle): spin 1 ms, then poll up to about 100 ms.
3. If it never goes idle, accept it as stopped if RING_HEAD equals RING_TAIL (bits 20:2); otherwise report failure and go on to the
   reset anyway.
4. Then RING_HEAD = RING_TAIL value, RING_CTL = 0, RING_HEAD = 0, RING_TAIL = 0 as in 7.4 step 1.

## 11. Rendering and compute state

Packet layouts are in [Gen6SandyBridge.Commands.md](Gen6SandyBridge.Commands.md), indirect structures in
[Gen6SandyBridge.State.md](Gen6SandyBridge.State.md), surface format numbers in
[Gen6SandyBridge.Formats.md](Gen6SandyBridge.Formats.md). This section explains how they fit together and the rules that are not
visible in the layouts. Sandy Bridge has no compute pipeline (no GPGPU walker, no compute shaders): the "media" pipeline
(MEDIA_VFE_STATE, MEDIA_OBJECT) is the only way to run EU kernels outside 3D and is covered in section 13. There is no
tessellation and no hardware stream-output stage: stream output is done by the geometry shader kernel.

### 11.1 Batch model

A render batch consists of commands plus the indirect state they point to. Mesa keeps the two in separate buffers:

- A command buffer (20 KiB to start, growing to at most 256 KiB), ended by MI_BATCH_BUFFER_END. Sixteen bytes are kept in reserve
  for the end command and its padding.
- A state buffer (16 KiB to start, at most 64 KiB) that holds every indirect object of the batch: viewports, blend, colour
  calculator, depth/stencil, scissor, sampler states and border colours, surface states, binding tables, push constants. It is
  written afresh for each batch; nothing in it survives a batch.
- A long-lived buffer holding shader kernels.

All three are referenced through STATE_BASE_ADDRESS, and every pointer in a state command is an offset from one of its bases:

| Base | Mesa points it at | Used by |
|------|-------------------|---------|
| General state | 0 (unused) | Scratch space pointers are full addresses relative to it |
| Surface state | state buffer | Binding table pointers; binding table entries (offsets to RENDER_SURFACE_STATE) |
| Dynamic state | state buffer | Viewport, blend, colour-calculator, depth/stencil, scissor, sampler-state pointers, border-colour pointers, push-constant buffer 0 |
| Indirect object | 0 | Media objects only |
| Instruction | shader kernel buffer | Kernel start pointers in 3DSTATE_VS / GS / WM |

Upper bounds: dynamic state upper bound = 0xFFFFF000, all others 0 with their modify-enable bits set (0 means no bound). All
modify-enable bits are set every time.

Addresses of buffers (render targets, textures, vertex buffers, the bases themselves) are written into the batch as absolute GPU
addresses of the address space the batch runs in (the PPGTT for unprivileged batches) and fixed up by relocation (section 17).

Alignment of indirect objects within the state buffer:

| Object | Size | Alignment |
|--------|------|-----------|
| RENDER_SURFACE_STATE | 6 dwords | 32 bytes |
| Binding table | 1 dword per entry | 32 bytes |
| SAMPLER_STATE array | 4 dwords per sampler | 32 bytes |
| SAMPLER_BORDER_COLOR_STATE | 12 dwords | 32 bytes |
| CC_VIEWPORT, SF_VIEWPORT, CLIP_VIEWPORT arrays | 2 / 8 / 4 dwords per viewport | 32 bytes |
| BLEND_STATE | 2 dwords per render target | 64 bytes |
| COLOR_CALC_STATE | 6 dwords | 64 bytes |
| DEPTH_STENCIL_STATE | 3 dwords | 64 bytes |
| SCISSOR_RECT array | 2 dwords per viewport | 64 bytes |
| Push constants | multiples of 32 bytes | 32 bytes |
| Shader kernel | - | 64 bytes |

### 11.2 Context set-up at the start of a batch

Emit once per batch (the kernel restores the rest from the context image, but Mesa does not rely on it and re-emits all state):

1. PIPE_CONTROL: render-target cache flush, depth cache flush, CS stall (after the mandatory preamble of section 11.9).
2. PIPE_CONTROL: texture cache, constant cache, state cache and instruction cache invalidate.
3. PIPELINE_SELECT = 3D (`0x69040000`).
4. STATE_SIP with system instruction pointer 0.
5. 3DSTATE_AA_LINE_PARAMETERS, all zero.
6. 3DSTATE_POLY_STIPPLE_OFFSET, zero.
7. STATE_BASE_ADDRESS (section 11.3).

### 11.3 STATE_BASE_ADDRESS

The command must be bracketed:

1. Before: an end-of-pipe sync: PIPE_CONTROL with render-target cache flush, depth cache flush, CS stall and a post-sync
   write-immediate to a scratch buffer (with the preamble of section 11.9).
2. STATE_BASE_ADDRESS with the values of section 11.1.
3. After: PIPE_CONTROL with instruction, texture, constant and state cache invalidate.
4. Then mark as stale and re-emit before the next draw: the colour-calculator/blend/depth-stencil pointers, the binding table
   pointers, the sampler state pointers, the viewport pointers and the scissor pointer. The hardware latches the resolved addresses
   when the pointer commands execute, not when they are used.

### 11.4 Order of state for a draw

Emit, for every item whose inputs changed since it was last emitted in this batch (everything, at the start of a batch), in this
order:

1. The mandatory PIPE_CONTROL preamble (section 11.9) once before the first state command of every draw.
2. 3DSTATE_VF_STATISTICS (enable when pipeline statistics are being collected).
3. Viewports: write the CC_VIEWPORT array (depth min/max), the SF_VIEWPORT array (scale and translate: m00 = width / 2, m11 =
   height / 2 with the sign chosen by the y-flip, m22 = depth scale, m30/m31/m32 = translate) and the CLIP_VIEWPORT array (the
   guard band, explained below), then 3DSTATE_VIEWPORT_STATE_POINTERS with all three change bits.
4. 3DSTATE_URB (section 11.5).
5. BLEND_STATE (one 2-dword entry per render target, at least one), COLOR_CALC_STATE and DEPTH_STENCIL_STATE, then
   3DSTATE_CC_STATE_POINTERS with the change bit of each pointer that changed.
6. Surface states and binding tables for VS, GS and PS, then 3DSTATE_BINDING_TABLE_POINTERS with the three change bits.
7. Sampler state arrays for VS, GS, PS, then 3DSTATE_SAMPLER_STATE_POINTERS with change bits.
8. 3DSTATE_MULTISAMPLE and 3DSTATE_SAMPLE_MASK.
9. 3DSTATE_GS_SVB_INDEX (four commands) when stream output is active (section 11.8).
10. 3DSTATE_CLIP.
11. 3DSTATE_CONSTANT_VS, 3DSTATE_VS, then PIPE_CONTROL with depth stall, instruction cache invalidate and state cache invalidate
    (required after VS constants change, or the new constants may not be used).
12. 3DSTATE_CONSTANT_GS, 3DSTATE_GS.
13. 3DSTATE_SF.
14. 3DSTATE_CONSTANT_PS, 3DSTATE_WM.
15. 3DSTATE_SCISSOR_STATE_POINTERS (SCISSOR_RECT array; the scissor is always enabled in 3DSTATE_SF and set to the full
    framebuffer when the API scissor is off; maxima are inclusive, so an empty scissor is expressed with a minimum above the
    maximum).
16. Depth, stencil and HiZ buffers (section 11.7).
17. 3DSTATE_POLY_STIPPLE_PATTERN (32 dwords of pattern), 3DSTATE_LINE_STIPPLE.
18. 3DSTATE_DRAWING_RECTANGLE: (0, 0) to (framebuffer width - 1, height - 1), origin (0, 0).
19. 3DSTATE_VERTEX_BUFFERS, 3DSTATE_VERTEX_ELEMENTS, 3DSTATE_INDEX_BUFFER (section 11.6).
20. 3DPRIMITIVE.

The guard band: CLIP_VIEWPORT holds, in units of the viewport's half-size (so the viewport itself is -1 to +1), the extent within
which the clipper may leave primitives unclipped. It must not exceed what the rasteriser can represent in screen space, which on
Sandy Bridge is taken to be 8192 pixels either side of the centre of the render area. With the guard band clip test enabled, only
primitives crossing the guard band are clipped. Computation, with m00, m11 the viewport scale and m30, m31 the viewport translate of
SF_VIEWPORT, and (x_min, y_min) to (x_max, y_max) the framebuffer area being rendered:

1. Erratum: if any of x_min, x_max, y_min, y_max is odd, use the viewport itself as the guard band (-1, 1, -1, 1). Guard band
   clipping with odd dimensions can hang the GPU.
2. If m00 or m11 is zero, nothing is drawn: use 0, 0, 0, 0.
3. Screen-space render area: rx0 = min(x_min, m30 + m00, m30 - m00), rx1 = max(x_max, m30 + m00, m30 - m00), and ry0, ry1 likewise
   with y_min, y_max, m31 and m11.
4. Centre a 16384-pixel square on it: gx0 = (rx0 + rx1) / 2 - 8192, gx1 = (rx0 + rx1) / 2 + 8192; gy0, gy1 likewise.
5. Convert to viewport units: X min = (gx0 - m30) / m00, X max = (gx1 - m30) / m00; Y a = (gy0 - m31) / m11, Y b = (gy1 - m31) /
   m11, and because m11 may be negative (y flip) Y min = min(a, b), Y max = max(a, b).

Source: Mesa `src/intel/common/intel_guardband.h`.

Per-stage command contents (fields not mentioned are zero):

3DSTATE_VS:

- Kernel start pointer (offset from instruction base, 64-byte aligned), binding table entry count, sampler count field left 0,
  floating-point mode (0 IEEE, 1 "alternate" for fixed-function-like kernels).
- Dispatch GRF start register for URB data, vertex URB entry read length (in units of two vec4 slots, that is 32 bytes) and read
  offset 0.
- Per-thread scratch space: the size is a power of two and the field is log2(bytes) - 10 (1 KiB = 0, doubling per step); scratch
  base = address of a buffer of `bytes * maximum thread count`.
- Maximum threads = tier limit - 1. Statistics enable = 1. Enable = 1. The VS stage is always enabled.

3DSTATE_GS, three cases:

- User geometry shader: as VS plus reorder mode = TRAILING, single program flow = 1, vector mask enable = 1, SO statistics enable =
  1, SVBI payload enable when the kernel writes stream output and stream output is active, maximum threads = tier limit - 1,
  enable = 1.
- No user geometry shader but stream output active (or a primitive type the hardware cannot rasterise directly needs conversion): a
  small driver-supplied GS kernel is bound: single program flow, vector mask enable, dispatch GRF start = 2, vertex URB entry read
  length from the kernel, SVBI payload enable = 1, SVBI post-increment enable = 1 with post-increment value = the number of
  vertices written per primitive, SO statistics enable, enable = 1.
- Neither: enable = 0, dispatch GRF start = 1.
- In all cases statistics enable = 1 and rendering enabled = 1.

3DSTATE_CLIP: clip enable = 1, API mode (OGL: z from -1 to 1, D3D: 0 to 1), guard band clip test enable = 1, viewport Z clip test
enable when depth clipping is on, user clip distance enable bitmask, provoking vertex selects (first-vertex convention: fan 1,
others 0; last-vertex convention: tri list/strip 2, fan 2, line 1), minimum point width 0.125, maximum 255.875, maximum VP index =
viewport count - 1, clip mode normal (REJECT_ALL when rasterisation is discarded), non-perspective barycentric enable when the
pixel shader uses any non-perspective interpolation mode, statistics enable.

3DSTATE_SF (20 dwords):

- Dword 1: number of SF output attributes (pixel shader inputs), vertex URB entry read length and read offset (the offset is half
  the first VUE slot the pixel shader needs), attribute swizzle enable = 1, point sprite texture coordinate origin.
- Erratum: the read length must be computed from the highest source attribute actually selected by the swizzle table:
  `ceil((max_source_attribute + 1) / 2)`, not from the VUE size.
- Rasteriser part: statistics enable, viewport transform enable, front winding, front/back fill modes, cull mode, global depth
  offset enables with constant (API units * 2), scale and clamp, line width (u3.7), anti-aliasing enable and end-cap width, last
  pixel enable, scissor rectangle enable = 1, multisample rasterisation mode, point width and its source (vertex or state),
  provoking vertex selects (same values as in 3DSTATE_CLIP), AA line distance mode = 1.
- Dwords 8 to 15: sixteen 16-bit attribute override entries (SF_OUTPUT_ATTRIBUTE_DETAIL), one per pixel shader input: the source
  attribute index relative to the read offset, a swizzle select (INPUTATTR_FACING picks the following attribute for back faces,
  used for two-sided colour: front colour at slot n, back colour at n + 1), per-component constant overrides, and a constant source
  (0000, 0001, 1111 or the primitive ID). An input the vertex pipeline does not produce is overridden in all four components with
  the primitive ID source selected. Layer and viewport index inputs are fed from the header slot with the absent components
  overridden to 0.
- Dword 16: point sprite enable bitmask (per input). Dword 17: constant interpolation (flat shading) enable bitmask. Dwords 18,
  19: wrap-shortest enables (0).

3DSTATE_WM (9 dwords):

- Three kernel start pointers. Pointer 0 holds the 8-pixel dispatch kernel when there is one; otherwise it holds the 16-pixel
  kernel if 32-pixel dispatch is off, or the 32-pixel kernel if 16-pixel dispatch is off. Pointer 1 holds the 32-pixel kernel when
  another width is also enabled. Pointer 2 holds the 16-pixel kernel when another width is also enabled. The three dispatch-enable
  bits say which widths exist. Each pointer has its own "dispatch GRF start register for constant/setup data" (Mesa
  `src/intel/compiler/elk/elk_compiler.h`).
- Maximum threads = tier limit - 1 (40 or 80 threads). This field must be non-zero even when thread dispatch is disabled, or the
  GPU hangs.
- Thread dispatch enable: set when the kernel can have an effect: a writable render target is bound, or it writes depth, kills
  pixels, writes a sample mask, or has other side effects. "Pixel shader kills pixel" must be set when the kernel discards, when
  alpha test or alpha-to-coverage is on, or when the kernel writes a sample mask.
- Uses source depth / source W, computed depth, dual-source blend enable, oMask present, number of SF output attributes (again),
  barycentric interpolation mode bitmask (which of the six barycentric sets the kernel wants), position XY offset select (sample
  position for per-sample kernels).
- Line anti-aliasing region width = 1.0 pixel, end-cap width = 0.5, point rasterisation rule = upper right, line and polygon
  stipple enables, statistics enable.
- Multisample rasterisation mode: OFF_PIXEL for single-sampled targets or when multisampling is disabled; ON_PATTERN otherwise (the
  same value must be in 3DSTATE_SF). Multisample dispatch mode: PERSAMPLE for single-sampled targets (required encoding) and for
  per-sample shading; PERPIXEL for multisampled targets shaded per pixel.
- Per-thread scratch space and base as for VS.
- The depth-buffer clear, depth resolve and HiZ resolve bits select the HiZ operations of section 11.7.

Push constants (3DSTATE_CONSTANT_VS / GS / PS, sub-opcodes 0x15, 0x16, 0x17): only buffer 0 is used. Its pointer is an offset from
the dynamic state base, 32-byte aligned; the 5-bit read length field is the number of 32-byte units minus one; the "buffer 0
valid" bit in dword 0 enables it. The data is
delivered in the thread payload starting at the stage's dispatch GRF start register. Larger constant data is read with pull loads
through a buffer surface in the binding table.

Surfaces and binding tables:

- A binding table is an array of dwords, each the offset (from the surface state base) of a 6-dword RENDER_SURFACE_STATE. Pixel
  shader tables start with one entry per render target (a null surface with the framebuffer's dimensions stands in for a missing
  target, and one null entry is needed when there are no targets at all), followed by textures, then constant and other buffers.
- Texture: surface type, format, width - 1, height - 1, depth or array length - 1, pitch - 1, tiling bits, MIP count = levels - 1,
  minimum LOD = base level, minimum array element, vertical alignment bit, sample count, all six cube face enables for cubes.
- Render target: same, but the "MIP count / LOD" field holds the LOD to render to, and render target view extent = layer count -
  1. Write-disable and blend state do not live in the surface state on this generation (they are in BLEND_STATE).
- Multisampled render target whose height modulo 4 is 1: program height one larger than the real value (hardware quirk).
- Buffer surface (constants, stream output): type BUFFER, entry count n - 1 split over the fields: width = bits 6:0, height = bits
  19:7, depth = bits 26:20; pitch = element stride - 1.
- Null surface: type NULL, format R32_UINT (0x0D7), tiled, Y-major walk, with real dimensions.
- X/Y offset fields (units of 4 pixels in X and 2 in Y) shift the surface origin within a tile; used to bind one mip slice of a
  texture as a 2D render target when the layout cannot express it.
- Reads of the render target from the same shader use render cache read-write mode; otherwise leave 0.

Samplers (SAMPLER_STATE, 4 dwords each, indexed by sampler number):

- Min/mag/mip filter, anisotropy ratio field = `min((max_aniso - 2) / 2, 7)` with both filters switched to ANISOTROPIC when the API
  filter is linear and anisotropy is at least 2, address modes for the three coordinates, shadow compare function, LOD bias
  (clamped to -16..15, s4.6), min and max LOD (clamped to 0..13, u4.6), base mip level, LOD pre-clamp enable = 1, "min and mag
  state not equal" = whether the two filter modes differ, non-normalised coordinates enable.
- Address rounding enables: set the three "min filter rounding" bits when the min filter is not nearest and the three "mag
  filter rounding" bits when the mag filter is not nearest.
- Cube maps: use address mode CUBE on all three coordinates for seamless filtering, otherwise CLAMP on all three. 1D textures: force
  the T address mode to WRAP.
- Border colour pointer: offset from the dynamic state base to a 12-dword SAMPLER_BORDER_COLOR_STATE holding the same colour in
  every representation the sampler may need (8-bit unorm, float, half float, 16-bit unorm, 16-bit snorm, 8-bit snorm = the snorm16
  value shifted right by 8). For alpha-only and luminance formats, swizzle the colour first so that the channel the hardware reads
  holds the right value. Integer border colours are not supported by this layout (unverified whether the hardware supports
  integer-format border colours at all).

### 11.5 URB allocation

The URB is divided between VS output entries and GS output entries. Entry sizes are in units of 128 bytes (8 vec4 slots), at most
5 units.

1. vs_size = units needed for one vertex of VS output (at least 1); gs_size likewise for the GS output.
2. If a GS (user or driver-supplied) is active: VS entries = (URB bytes / 2) / (vs_size * 128), GS entries = (URB bytes / 2) /
   (gs_size * 128). Otherwise VS entries = URB bytes / (vs_size * 128), GS entries = 0. URB bytes is 32768 (GT1) or 65536 (GT2).
3. Clamp each count to 256, then round down to a multiple of 4. The VS count must be at least 24.
4. 3DSTATE_URB: VS number of entries, VS entry allocation size = vs_size - 1, GS number of entries, GS entry allocation size =
   gs_size - 1.
5. Workaround: when the previous 3DSTATE_URB in this context had a GS section and the new one has none (the VS takes over GS URB
   space), emit a full pipeline flush right after the 3DSTATE_URB. Mesa uses PIPE_CONTROL (not the MI_FLUSH command) with
   render-target cache flush, depth cache flush, data-cache flush, CS stall and the instruction, constant, VF and texture cache
   invalidates; because flushes and invalidates must not share one PIPE_CONTROL (section 11.9 rule 6) this becomes an end-of-pipe
   sync followed by an invalidating PIPE_CONTROL, each preceded by the preamble where rule 1 requires it. The documented
   requirement (a "GS NULL fence" plus a dummy draw) names a command that does not exist on this generation; the flush is Mesa's
   stand-in for it.

Re-emit 3DSTATE_URB whenever either entry size or the presence of a GS changes.

### 11.6 Vertex input and drawing

3DSTATE_VERTEX_BUFFERS: header plus one 4-dword VERTEX_BUFFER_STATE per buffer: buffer index, access type (per-vertex or
per-instance), pitch in bytes, start address, end address = address of the last valid byte (inclusive; the hardware returns zeros
beyond it), instance step rate (0 for per-vertex data).

3DSTATE_VERTEX_ELEMENTS: header plus one 2-dword VERTEX_ELEMENT_STATE per attribute (at least one: with no attributes, emit one
valid element that stores constants 0, 0, 0, 1.0): buffer index, valid, source offset, source format, and a control per component:
STORE_SRC for components the format has, STORE_0 for missing x/y/z, and STORE_1_FP (or STORE_1_INT for integer formats) for a
missing w.

- Vertex ID and instance ID are delivered by adding an element whose component controls are STORE_VID / STORE_IID.
- Edge flags: the element carrying the edge flag must be the last one and have its "edge flag enable" bit set; only its first
  component is used.
- Formats the vertex fetcher cannot convert are fetched in a wider or raw form and fixed up in the vertex shader:
  10-10-10-2 scaled, normalised and BGRA variants are fetched as R10G10B10A2_UINT; 3-component 8- and 16-bit integer formats are
  fetched as their 4-component counterparts.

3DSTATE_INDEX_BUFFER: index format (0 = 8-bit, 1 = 16-bit, 2 = 32-bit), cut index enable (primitive restart with the all-ones
index; other restart values need software handling), start address and inclusive end address.

3DPRIMITIVE (6 dwords): topology in dword 0 bits 14:10, access type bit 15 (0 = sequential, 1 = indexed), vertex count per
instance, start vertex (or start index), instance count (1 for non-instanced), start instance, base vertex (signed; added to each
index). "Internal vertex count" (bit 9) makes the hardware use the count recorded by stream output instead of dword 1.

Topologies the pipeline rasterises natively include points, lines, line strips and loops, triangle lists, strips and fans, quads,
quad strips, polygons and rectangle lists (three vertices describe an axis-aligned rectangle; used for clears and blits). Adjacency
topologies are only meaningful with a geometry shader.

Indirect draws are not supported by the command (no register-sourced parameters are used on this generation): read the parameters
on the CPU.

### 11.7 Depth, stencil and HiZ

Sandy Bridge supports a hierarchical depth buffer and a separate stencil buffer, and requires that both be enabled or both be
disabled. Mesa always uses the pair. The four commands are emitted together, in this order, and always all four:

1. 3DSTATE_DEPTH_BUFFER (7 dwords): surface type (1D/2D/3D; cube depth buffers are bound as 2D arrays; NULL = 7 when there is
   neither depth nor stencil), format (1 = D32_FLOAT, 3 = D24_UNORM_X8, 5 = D16_UNORM; D32_FLOAT is also used when only stencil
   exists), pitch - 1, tiled = 1, tile walk = Y, "hierarchical depth buffer enable" and "separate stencil buffer enable" both 1
   whenever either exists, width - 1 and height - 1 of level 0, LOD, depth = layer count - 1 (or 3D depth - 1), minimum array
   element, render target view extent = layer count - 1, MIP layout BELOW, address.
2. 3DSTATE_STENCIL_BUFFER (3 dwords): pitch - 1 (the doubled W-tile pitch of section 9.7) and address.
3. 3DSTATE_HIER_DEPTH_BUFFER (3 dwords): pitch - 1 and address.
4. 3DSTATE_CLEAR_PARAMS (2 dwords): the depth clear value as the raw bits the buffer stores (float bits for D32_FLOAT, value *
   (2^24 - 1) for D24, value * 65535 for D16) with "depth clear value valid" = 1 whenever a HiZ buffer is bound.

Before these four, emit three PIPE_CONTROLs, each a separate command: depth stall; depth cache flush; depth stall. (Preceded by the
preamble of section 11.9, because the middle one flushes a cache.)

Mip levels: the stencil and HiZ commands have no LOD field. For LOD > 0 the driver programs their base address to the start of
that level inside the buffer (tile-aligned by the layout of section 9.8) while the depth buffer command carries the real LOD. The
address of a level is the buffer address plus the byte offset of the tile at (x, y) of the level.

HiZ operations: clear, resolve and "ambiguate" are draws of a rectangle list covering the area with the pixel shader disabled and
special bits in 3DSTATE_WM:

| Operation | 3DSTATE_WM bit | DEPTH_STENCIL_STATE | Purpose |
|-----------|----------------|---------------------|---------|
| Depth clear | Depth Buffer Clear | depth write enable, depth test disabled | Fast-clear: sets HiZ to "cleared to the clear value" (the depth buffer itself is not all written) |
| Depth resolve | Depth Buffer Resolve Enable | depth write enable, depth test enabled with function NEVER | Write the true depth of cleared/compressed pixels back into the depth buffer, making it valid for sampling or CPU access |
| HiZ resolve | Hierarchical Depth Buffer Resolve Enable | depth write enable, depth test disabled | Rebuild HiZ from the depth buffer after the depth buffer was written without HiZ |

Rules:

- Mesa only fast-clears depth when the clear covers the whole level (no scissor) and does HiZ operations on whole levels.
- A depth clear needs the clear value loaded with 3DSTATE_CLEAR_PARAMS in the same state.
- Do not fast-clear a D16_UNORM buffer whose level width is not a multiple of 16 pixels (corruption on Sandy Bridge): use a slow
  clear.
- Before a HiZ operation: PIPE_CONTROL with render-target cache flush, depth cache flush and CS stall. After it: PIPE_CONTROL with
  depth stall, then PIPE_CONTROL with depth cache flush and CS stall.
- Software tracks, per level and layer, whether the depth buffer is valid, the HiZ buffer is valid, or both, and resolves before
  any access that needs the invalid one (texturing from the depth buffer needs a depth resolve; rendering with HiZ after CPU writes
  needs a HiZ resolve).
- Even with no pixel shader the WM maximum thread count must be non-zero.

Stencil: 8-bit, in its own W-tiled buffer. The DEPTH_STENCIL_STATE structure carries test enables, functions, operations and masks
for front and back faces; reference values are in COLOR_CALC_STATE dword 0.

### 11.8 Stream output (transform feedback)

There is no stream-output stage. The geometry shader kernel (the user's, or a driver-supplied pass-through when the user has
none) writes each vertex with data-port "streamed vertex buffer write" messages to buffer surfaces in the GS binding table.

- Binding table: one buffer surface per output varying (not per buffer), placed at the front of the GS binding table. Each surface:
  format R32_FLOAT, R32G32_FLOAT, R32G32B32_FLOAT or R32G32B32A32_FLOAT according to the component count, pitch = the vertex stride
  of the target buffer, base = buffer start + the varying's offset within a vertex. Its size is chosen so that a vertex that would
  not fit completely is rejected by the surface bounds check: with all quantities in dwords, `n = max(buffer_end - varying_offset -
  components, 0) + stride`, and the surface is declared `n * 4` bytes long (entry count = that size divided by the stride in
  bytes).
- The write position is a streamed vertex buffer index (SVBI) register, one of four; index 0 is used for all buffers.
  3DSTATE_GS_SVB_INDEX, emitted four times (index number 0 to 3): for index 0 the current vertex count and maximum index = the
  smallest `buffer_size / stride` over the bound buffers; for 1 to 3 zero and 0xFFFFFFFF. The hardware drops writes at or beyond
  the maximum index.
- 3DSTATE_GS: SVBI payload enable so the kernel receives the indices; for the driver-supplied kernel also SVBI post-increment
  enable with the per-primitive vertex count, so the hardware advances index 0 itself. A user GS kernel increments through its own
  messages.
- Software keeps the running vertex count across batches (the SVBI registers are not part of what Mesa relies on being saved) and
  reloads it with 3DSTATE_GS_SVB_INDEX.
- Counters: SO_NUM_PRIMS_WRITTEN (0x2288) and SO_PRIM_STORAGE_NEEDED (0x2280) advance when "SO statistics enable" is set in
  3DSTATE_GS; read them with MI_STORE_REGISTER_MEM at query begin and end.
- Only one vertex stream is supported.

### 11.9 PIPE_CONTROL rules

PIPE_CONTROL is the flush, stall and post-sync-write command of the render engine. Sandy Bridge has several restrictions; breaking
them causes hangs or lost flushes.

1. Mandatory preamble ("post-sync non-zero workaround"). The hardware requires a PIPE_CONTROL with a non-zero post-sync operation
   (and nothing else) before any PIPE_CONTROL that sets render-target cache flush and before any depth stall, including the
   implicit depth stalls of non-pipelined state commands; and a PIPE_CONTROL with a post-sync operation but no cache flush must
   itself be preceded by a CS-stall PIPE_CONTROL. So, before every render-target-flushing or depth-stalling PIPE_CONTROL, and once
   before the state of every draw or blit (Mesa does it per draw "for safety"), emit two commands:
   1. PIPE_CONTROL with CS stall and stall-at-pixel-scoreboard, nothing else.
   2. PIPE_CONTROL with post-sync write-immediate, address = a scratch buffer, GGTT address type, data 0, nothing else.

   A PIPE_CONTROL that only writes a post-sync value (a query, a breadcrumb) does not by itself need the pair; Mesa emits it only
   ahead of render-target flushes (in its PIPE_CONTROL helper) and per draw or blit, and relies on the per-draw pair to cover the
   depth stalls of the depth-buffer sequence (section 11.7).
2. A post-sync address on this generation must be a GGTT address and the "destination address type" bit (dword 2 bit 2) must be
   set; the buffer must be bound in the GGTT (section 9.2).
3. Depth stall must not be combined with render-target cache flush or depth cache flush in the same command.
4. CS stall must be accompanied by at least one of: render-target cache flush, depth cache flush, a post-sync operation, stall at
   pixel scoreboard, depth stall. If none applies, add stall at pixel scoreboard.
5. TLB invalidate requires a post-sync operation in the same command (and therefore the preamble) and a CS stall.
6. Do not put cache flush bits and cache invalidate bits in one command: emit the flushes first as an end-of-pipe sync (flush bits +
   CS stall + post-sync write), then the invalidates.
7. Before sampling from a surface that was rendered to earlier in the same batch: render-target cache flush + CS stall, then
   texture cache invalidate. Before rendering to a surface that was a depth buffer (or the reverse): flush the corresponding cache
   and stall.
8. Write-depth-count (occlusion queries) must have depth stall set in the same command.
9. Post-sync operations: 1 = write the 64-bit immediate, 2 = write PS_DEPTH_COUNT, 3 = write the timestamp (36 significant bits,
   80 ns units). The 5-dword form carries a 64-bit immediate; the 4-dword form (`0x7A000002`) a 32-bit one.

### 11.10 Queries

| Query | Method |
|-------|--------|
| Occlusion (samples passed) | PIPE_CONTROL write-PS-depth-count with depth stall at begin and end; subtract |
| Timestamp / elapsed time | PIPE_CONTROL write-timestamp; scale by 80 ns; values wrap at 36 bits |
| Primitives generated | MI_STORE_REGISTER_MEM of CL_INVOCATION_COUNT (0x2338, low and high dwords separately) at begin and end |
| Primitives written to stream output | MI_STORE_REGISTER_MEM of SO_NUM_PRIMS_WRITTEN (0x2288) |
| Pipeline statistics | MI_STORE_REGISTER_MEM of the 0x2310 to 0x2350 counters |

MI_STORE_REGISTER_MEM stores 32 bits: read a 64-bit counter with two commands (offset and offset + 4). The destination must be
bound in the GGTT (section 9.2) and the command needs its GGTT bit when used from the ring; from an unprivileged batch the address
is still interpreted as a GGTT address on this generation. Emit a PIPE_CONTROL with CS stall and scoreboard stall before
sampling counters so that the pipeline has drained.

### 11.11 Clears, copies and blits through the 3D pipeline

Mesa does colour clears, depth/stencil slow clears, surface copies, scaled blits and multisample resolves on Sandy Bridge with
ordinary 3D draws, not with the blitter engine:

- A rectangle list of three vertices in screen space, vertex data in a small buffer, the vertex and geometry stages and the clipper
  disabled, the viewport transform disabled in 3DSTATE_SF, and a small pixel shader that writes a constant or samples the source.
- Multisample resolves and stencil blits are done by pixel shader kernels that compute sample or tile coordinates themselves
  (multisampled surfaces are interleaved, W-tiled stencil cannot be bound to the sampler or as a colour target). The kernels are
  generated by Mesa's blit-shader builder (`src/intel/blorp/blorp_blit.c`), which was not read: the details are an open gap.
- Before and after such an operation the same flush rules apply (section 11.9), and afterwards all pipeline state is stale and must
  be re-emitted for the next normal draw.

Known sampler limitation: the gather-four message returns wrong results for integer formats on this generation; bind the texture
through a UNORM or FLOAT view of the same size and convert in the kernel.

## 12. Display

The display engine of Sandy Bridge systems (planes, pipes, the FDI link, the Cougar Point PCH's ports and PLLs, watermarks, FBC,
hot plug) is the "Ironlake-style" PCH-split display and is documented in [DisplayLegacy.md](DisplayLegacy.md) with
[DisplayLegacy.Registers.md](DisplayLegacy.Registers.md). What the GT driver must know about it:

- Scanout buffers must be mapped in the GGTT with the uncached cache level, X-tiled or linear, with pitch a multiple of 64 bytes.
- The display interrupt registers share the master enable bit with the GT interrupts (section 14).
- Page flips can be queued from a ring with MI_DISPLAY_FLIP and MI_WAIT_FOR_EVENT; current Linux instead flips by writing the
  plane registers from the CPU, which avoids any dependency between the display and the command streamers.
- Frame-buffer compression watches the render and blitter engines for writes to the front buffer; if FBC is used, rendering to the
  scanout needs the tracking described there.
- The clock-gating writes of section 7.3 are the GT half of a longer list that also touches display registers.

## 13. Video and other engines

### 13.1 Video engine (VCS, "BSD", MFX)

The video ring at base 0x12000 drives the multi-format codec engine. Supported in hardware on Sandy Bridge, according to the command
set: decoding of AVC (H.264), VC-1 and MPEG-2 at the bitstream (VLD) level and at the inverse-transform (IT) level; AVC encoding with
the PAK back end (motion estimation and mode decision run as media kernels on the render engine and feed PAK objects).

The command layouts are in the Commands companion (all instructions whose engine attribute is "video"). The shape of a decode batch
on the video ring, as it follows from the layouts and their field names (the sequence itself is unverified: no code in the two
trees emits it):

1. MFX_PIPE_MODE_SELECT: codec (standard select), decode or encode, VLD or IT mode, post-deblocking and pre-deblocking output
   enables, stream-out enable.
2. MFX_SURFACE_STATE: destination surface geometry: width, height, pitch, tiling (Y-tiled NV12: planar 4:2:0 with interleaved
   chroma), Y offset of the chroma plane.
3. MFX_PIPE_BUF_ADDR_STATE: addresses of the pre- and post-deblocking outputs, the row-store scratch buffers (intra, deblocking
   filter), and up to 16 reference pictures.
4. MFX_IND_OBJ_BASE_ADDR_STATE: base and upper bound of the bitstream buffer (and of the MV / coefficient buffers in IT and encode
   modes).
5. MFX_BSP_BUF_BASE_ADDR_STATE: bitstream-parser row-store and MPR row-store scratch buffers.
6. Per-picture state for the codec: MFX_AVC_IMG_STATE, MFX_AVC_QM_STATE, MFX_AVC_DIRECTMODE_STATE (AVC); MFX_VC1_PIC_STATE,
   MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE (VC-1); MFX_MPEG2_PIC_STATE, MFX_MPEG2_QM_STATE (MPEG-2).
7. Per slice: MFX_AVC_SLICE_STATE, MFX_AVC_REF_IDX_STATE, MFX_AVC_WEIGHTOFFSET_STATE, then MFD_AVC_BSD_OBJECT with the offset and
   length of the slice data in the indirect bitstream buffer (MFD_VC1_BSD_OBJECT, MFD_MPEG2_BSD_OBJECT for the other codecs;
   MFD_IT_OBJECT in IT mode).
8. MI_FLUSH_DW, MI_BATCH_BUFFER_END.

The sizes of the scratch buffers, the exact field values per codec and the order constraints between these commands are defined
by the hardware specification and by the media driver (intel-vaapi-driver, not part of the two source trees); they are not
derivable from the layouts alone and are an open gap. Neither Mesa nor the Linux kernel at the given commits contains code that
builds video batches for this generation.

Kernel-side requirements specific to VCS:

- The tail-write wake-up sequence of section 10.3.
- Flush with MI_FLUSH_DW; set the BSD-invalidate bit (bit 7) together with the TLB-invalidate bit when invalidating.
- Do not use MI_STORE_DATA_IMM / MI_STORE_DATA_INDEX on this ring.
- No hardware context: every batch programs the complete MFX state.
- RING_MAX_IDLE (0x12054) is programmed as for the other engines (section 15.1).

### 13.2 Media pipeline on the render engine

PIPELINE_SELECT = 1 (media) switches the render engine to the media pipeline. State: MEDIA_VFE_STATE (maximum threads, URB entry
count and size, scratch space, the thread-scoreboard dependency masks), MEDIA_CURBE_LOAD (constant data), an array of
INTERFACE_DESCRIPTOR_DATA (kernel pointer, sampler and binding table pointers, constant read length) loaded with
MEDIA_INTERFACE_DESCRIPTOR_LOAD, then MEDIA_OBJECT (one thread with inline data), MEDIA_OBJECT_WALKER (a hardware-generated grid of
threads) or MEDIA_OBJECT_PRT (persistent root thread), and MEDIA_STATE_FLUSH. This is what video post-processing (scaling, colour
conversion, deinterlacing) and encode motion estimation use. Switching between the 3D and media pipelines needs the flush pair of
section 11.2 steps 1 and 2 before PIPELINE_SELECT, and a new STATE_BASE_ADDRESS. No source in the two trees drives it on this
generation (open gap).

### 13.3 Blitter engine (BCS)

The blitter ring at base 0x22000 executes 2D commands: solid fills, screen-to-screen copies, monochrome and colour pattern fills,
text. Encodings (header dword; full layouts for the first three in the Commands companion):

| Command | Header | Dwords | Body |
|---------|--------|--------|------|
| XY_COLOR_BLT | 0x54000004 | 6 | BR13 (raster op, colour depth, pitch), top-left (y << 16 or x), bottom-right, destination address, colour |
| XY_SRC_COPY_BLT | 0x54C00006 | 8 | BR13, destination top-left, bottom-right, destination address, source top-left, source pitch, source address |
| XY_SETUP_BLT | 0x40400006 (2D opcode 0x01) | 8 | Clip rectangle, destination, background and foreground colours, pattern address |
| COLOR_BLT | 0x50000003 | 5 | Non-XY form: BR13, (height << 16) or width in bytes, address, colour |
| SRC_COPY_BLT | 0x50C00004 | 6 | Non-XY form |
| XY_MONO_SRC_COPY_IMM_BLT | 0x5C400000 + length | variable | Monochrome source bits inline |

Header bits: bit 21 write alpha, bit 20 write RGB (both needed for 32-bit colour; for 8- and 16-bit colour only bit 20), bit 15
source is tiled, bit 11 destination is tiled. Rules of the XY commands (Mesa `crocus_blt.c`, which uses them on the two previous
generations):

- The pitch fields are signed 16-bit values: in bytes for a linear surface, in dwords (bytes / 4) for a tiled one. The byte pitch
  must be a multiple of 4 (the hardware drops the low bits otherwise), and for a tiled surface a multiple of the tile width. The
  value written must stay below 32768, so the limits are 32 KiB of pitch linear and 128 KiB tiled.
- Base addresses must be aligned to the pixel size. To blit inside a large tiled surface, point the base address at the start of
  the tile that contains the origin and put the remainder in the coordinates.
- A blit covers at most 32768 bytes per scan line and 65536 lines. Coordinates are 16-bit; split larger areas (Mesa uses chunks of
  16384 pixels).
- Pixels wider than 4 bytes are copied as 16- or 32-bit pixels with the X coordinates multiplied accordingly. Block-compressed
  surfaces are copied in units of blocks.
- Give the blitter X-tiled or linear surfaces only: no Y-tiling select for the blitter is defined for this generation in the Linux
  headers, and Mesa never passes it a Y-tiled surface.

BR13 (dword 1): bits 15:0 destination pitch (signed), bits 23:16 raster operation (the Windows ROP3 code: 0xCC = copy source, 0xF0 =
fill with the pattern or solid colour), bits 25:24 colour depth (0 = 8 bpp, 1 = 16 bpp 5-6-5, 2 = 16 bpp 1-5-5-5, 3 = 32 bpp), bit
30 clipping enable.

The second corner is exclusive: a fill or copy of w by h pixels at (x, y) has corners (x, y) and (x + w, y + h). In
XY_SRC_COPY_BLT the source has only a top-left corner. End each blit batch with MI_FLUSH_DW so the data reaches memory before
another engine or the CPU reads it. Opcodes are from Linux `gt/intel_gpu_commands.h`; no code in the two trees uses the blitter on
Sandy Bridge itself for anything but tests and legacy display paths, so the rules above are those of the same commands on the
previous generation and are unverified on this one.

## 14. Interrupts

### 14.1 Registers

Three banks of four registers each, all outside the GT power well. In every bank: ISR = live status (read-only), IMR = mask (1 =
source does not set IIR), IIR = latched identity (write 1 to clear), IER = enable (1 = a set IIR bit raises the CPU interrupt).

| Bank | ISR | IMR | IIR | IER | Sources |
|------|-----|-----|-----|-----|---------|
| Display (DE) | 0x44000 | 0x44004 | 0x44008 | 0x4400C | Pipes, planes, PCH; see [DisplayLegacy.md](DisplayLegacy.md) |
| GT | 0x44010 | 0x44014 | 0x44018 | 0x4401C | The three engines |
| Power management (PM) | 0x44020 | 0x44024 | 0x44028 | 0x4402C | Frequency scaling events |

DEIER bit 31 is the master interrupt enable for all three banks.

GT bank bits (also the bit numbers of each engine's RING_IMR, where the engine's own events appear at the same positions):

| Bit | Source |
|-----|--------|
| 0 | Render: user interrupt (MI_USER_INTERRUPT executed) |
| 1 | Render: debug interrupt |
| 2 | Render: sync status |
| 3 | Render: command-streamer master error (an unmasked bit in EIR) |
| 4 | Render: PIPE_CONTROL notify |
| 8 | Render: context switch |
| 12 | Video: user interrupt |
| 15 | Video: command-streamer error |
| 22 | Blitter: user interrupt |
| 25 | Blitter: command-streamer error |
| 26 | Blitter: MI_FLUSH_DW notify |

(Bit 5, the L3 parity error, exists from Ivy Bridge on only.)

PM bank bits (also the bit numbers of GEN6_PMINTRMSK):

| Bit | Source |
|-----|--------|
| 1 | Down evaluation interval expired |
| 2 | Up evaluation interval expired |
| 4 | Down threshold: load below the down threshold for a whole down interval |
| 5 | Up threshold: load above the up threshold for a whole up interval |
| 6 | Down timeout: the GT was idle for RP_DOWN_TIMEOUT |
| 24 | Thermal event |
| 25 | Power-controller mailbox event |

### 14.2 Two-level masking for engines

An engine event reaches the CPU only if it is unmasked in three places: the engine's RING_IMR, GTIMR, and GTIER. To enable an
engine's user interrupt on demand (when someone starts waiting for a request):

1. RING_IMR = ~(wanted bits | bits that must always stay unmasked). Read back.
2. Clear the bit in GTIMR (update a cached copy, write, read back).

To disable: set the bit in GTIMR, then RING_IMR = ~(always-unmasked bits). The always-unmasked set is empty on Sandy Bridge except
that leaving the error bit unmasked is harmless.

### 14.3 Set-up and teardown

Reset of a bank (at probe, before suspend): IMR = 0xFFFFFFFF, read back; IER = 0; IIR = 0xFFFFFFFF, read back; IIR = 0xFFFFFFFF
again, read back (the IIR can hold a second queued event behind the first).

Enabling after the engines run:

1. GTIIR must read 0 (clear as above if not).
2. GTIMR = 0xFFFFFFFF (everything masked; engines unmask their bit on demand as in 14.2). Linux leaves the render, video and blitter
   user-interrupt bits to this on-demand scheme.
3. GTIER = bit 0 | bit 12 | bit 22 (the three user interrupts).
4. PMIIR must read 0. PMIMR = 0xFFFFFFFF. PMIER = 0. The frequency-scaling code enables its events later (section 15.2).
5. Display bank per [DisplayLegacy.md](DisplayLegacy.md), ending with DEIER including bit 31.

### 14.4 Handler

1. Read DEIER, write it back with bit 31 cleared (master disable); this keeps a new event from re-raising the line while the
   handler runs. (The PCH's south interrupt enable is treated the same way by the display side.)
2. Read GTIIR. If non-zero: write the value back to GTIIR (acknowledge), then dispatch: bits 0 to 11 to the render engine, bits 12
   to 21 (shifted down by 12) to the video engine, bits 22 and up (shifted down by 22) to the blitter. A user interrupt wakes the
   waiters of that engine, which then compare the sequence number in the status page. The command-streamer error bits (3, 15,
   25) are only logged by Linux; recovery comes from hang detection (section 15.6), which captures state and resets.
3. Read DEIIR, acknowledge, handle (display).
4. Read PMIIR. If non-zero: write it back, then pass the frequency-scaling bits to the RPS code (section 15.2), which defers the
   work to a thread.
5. Restore DEIER (re-enable the master bit).

Acknowledge before handling, so that an event arriving during handling latches again.

Error interrupts: a driver may record EIR (0x20B0), the engine's RING_IPEIR/IPEHR/INSTDONE/ACTHD and the fault registers when a
command-streamer error bit arrives; Linux reads them only in its error capture, at hang time, and the recovery is the reset of
section 15.5.

## 15. Power, clocks, thermal, reset

### 15.1 RC6 (render power gating)

With RC6 enabled the hardware powers the GT well down after a period without work and restores the render state from a
hardware-owned power context when work arrives or forcewake is requested. Software does not save anything.

Enable (forcewake held, all engines idle):

1. GEN6_RC_CONTROL = 0 (disable while programming).
2. GEN6_RC1_WAKE_RATE_LIMIT = 1000 << 16.
3. GEN6_RC6_WAKE_RATE_LIMIT = (40 << 16) | 30.
4. GEN6_RC6pp_WAKE_RATE_LIMIT = 30.
5. GEN6_RC_EVALUATION_INTERVAL = 125000 (160 ms).
6. GEN6_RC_IDLE_HYSTERSIS = 25.
7. For each engine: RING_MAX_IDLE (base + 0x54) = 10.
8. GEN6_RC_SLEEP = 0.
9. GEN6_RC1e_THRESHOLD = 1000.
10. GEN6_RC6_THRESHOLD = 50000 (64 ms).
11. GEN6_RC6p_THRESHOLD = 150000.
12. GEN6_RC6pp_THRESHOLD = 64000.
13. The control value to use from now on: bit 18 (RC6) | bit 27 (time-based evaluation) | bit 31 (hardware control). Do not set
    bit 17 (RC6p) or bit 16: the deeper states exist but are unreliable on Sandy Bridge.
14. RC6 voltage check: mailbox command 0x05 (read RC6 voltage IDs). If it succeeds and the RC6 voltage (bits 7:0, `245 + 5 * v`
    mV) is below 450 mV, some firmware programmed it too low: write it back with mailbox command 0x04 with bits 7:0 replaced by
    41 (450 mV) and the other bytes unchanged.
15. GEN6_RC_CONTROL = the control value.

While the driver knows the GT is busy ("unparked", requests outstanding): GEN6_RC_CONTROL = the control value (hardware decides).
When the last request has retired ("parked"): GEN6_RC_CONTROL = bit 18 only, then GEN6_RC_STATE = 4 << 16 (request RC6 at once
instead of waiting for the evaluation interval).

Disable (suspend, driver unload, before reset): GEN6_RC_CONTROL = 0, GEN6_RC_STATE = 0.

Preconditions: RC6 needs a valid power context, which the firmware sets up; if the firmware left RC6 unusable there is no register
to fix it on this generation. Residency: read GEN6_GT_GFX_RC6 (0x138108); multiply by 1.28 microseconds; the counter is 32 bits and
wraps, so sample it at least every 90 minutes.

Source: Linux `gt/intel_rc6.c`.

### 15.2 Frequency scaling (RPS, "turbo")

The GT clock is requested by software in steps of 50 MHz and granted by the power controller. The hardware measures how busy the
GT is over programmable intervals and raises interrupts when thresholds are crossed; software moves the request up or down.

Capabilities, read once:

1. GEN6_RP_STATE_CAP (0x145998): RP0 = bits 7:0 (maximum without overclocking), RP1 = bits 15:8 (most efficient), RPn = bits 23:16
   (minimum).
2. Mailbox command 0x0C: if bit 31 of the answer is set, overclocking is allowed and bits 7:0 are the overclocked maximum; use it
   as the upper limit instead of RP0.
3. Limits: min = RPn, max = RP0 or the overclocked value, efficient = RP1. Start idle at min; the frequency to jump to when work
   arrives is the efficient one.

Time values written to the RP registers are in units of 1.28 microseconds (16 ticks of the 12.5 MHz timestamp clock): `units =
microseconds / 1.28`. On Sandy Bridge round the result up to a multiple of 25.

Enable (forcewake held):

1. GEN6_RP_DOWN_TIMEOUT = 50000. GEN6_RP_IDLE_HYSTERSIS = 10.
2. Choose the events: up threshold (bit 5), down threshold (bit 4), down timeout (bit 6).
3. Program a power mode (below) and a frequency (below).
4. Clear and enable PM interrupts: write the event bits to PMIIR twice; PMIMR &= ~events (keep a cached copy); PMIER |= events.

Power modes. The evaluation parameters depend on where the current frequency sits:

| Mode | Up interval | Down interval |
|------|-------------|---------------|
| LOW | 16000 us | 32000 us |
| BETWEEN | 13000 us | 32000 us |
| HIGH | 10000 us | 32000 us |

The thresholds are the same in every mode: up when the GT was busy for more than 95 % of an up interval, down when it was busy for
less than 85 % of a down interval (the Linux defaults; both are tunable there).

Programming a mode:

1. GEN6_RP_UP_EI = units(up interval). GEN6_RP_UP_THRESHOLD = units(up interval * 95 / 100).
2. GEN6_RP_DOWN_EI = units(down interval). GEN6_RP_DOWN_THRESHOLD = units(down interval * 85 / 100).
3. GEN6_RP_CONTROL = bit 11 (media turbo) | (2 << 9) (hardware-timed mode) | bit 8 (media counts as graphics) | bit 7 (enable) |
   (2 << 3) (up: average busy) | 2 (down: average idle).

Mode choice when moving from the current frequency cur to a new frequency f (efficient = RP1, RP0 as in the capabilities):

- From LOW: to BETWEEN if f > efficient + 1 and f > cur.
- From BETWEEN: to LOW if f <= efficient and f < cur; to HIGH if f >= RP0 and f > cur.
- From HIGH: to BETWEEN if f < (RP1 + RP0) / 2 and f < cur.
- Then, whatever the result: LOW if f <= the minimum limit; HIGH if f >= the maximum limit; HIGH while the display has marked the
  GPU "interactive" (a page flip is pending on it).
- Reprogram the registers only when the mode changes.

Setting a frequency f (min <= f <= max):

1. GEN6_RPNSWREQ = f << 25.
2. GEN6_RP_INTERRUPT_LIMITS = (max << 24) | (f <= min ? min << 16 : 0).
3. GEN6_PMINTRMSK = ~(events wanted at f): the up-interval-expired bit (2) must never be masked on this generation, or a
   never-ending batch can hang the machine hard; unmask down threshold and down timeout (bits 4, 6) when f > min; unmask up
   threshold (bit 5) when f < max. Bits that are not frequency events stay masked except bit 2.

The granted frequency can be read from GEN6_RPSTAT1 bits 14:8.

Reacting to PM interrupts (deferred to a thread; mask the PM events in PMIMR in the handler and unmask when the thread is done):

Keep a signed step `adj` (the last step taken, initially 0) and start from new = current. Take the first case that applies:

1. A client is waiting on a request ("boost") and current < the boost frequency (the maximum): new = boost frequency, adj = 0.
2. Up threshold: `adj = adj > 0 ? adj * 2 : 1`; but adj = 0 if current is already at the maximum.
3. A client is waiting (boost) and current is already at or above the boost frequency: adj = 0.
4. Down timeout: new = efficient frequency if current is above it, else the minimum if current is above that; adj = 0.
5. Down threshold: `adj = adj < 0 ? adj * 2 : -1`; but adj = 0 if current is already at the minimum.
6. Anything else: adj = 0.

Then new = new + adj, clamped to [min, max] (max is the absolute hardware maximum, not the user limit, while a client boosts),
remember adj for next time, reprogram the mode and the frequency, and unmask the PM events again.

Parking (GT idle): mask and disable the PM events, set the frequency to the minimum (idle frequency), and write GEN6_RP_CONTROL
unchanged. Unparking: restore the last frequency (at least the efficient one), re-enable the events.

Disable: GEN6_RP_CONTROL = 0; GEN6_PMINTRMSK = 0xFFFFFFFB (everything masked except bit 2); PMIMR |= events; PMIER &= ~events;
write the event bits to PMIIR twice.

Source: Linux `gt/intel_rps.c`, `gt/intel_gt_pm_irq.c`.

### 15.3 Ring (CPU) frequency table

On LLC machines the power controller keeps a table that maps each GT frequency to the minimum CPU frequency needed for the shared
cache to keep up. Software must fill it after enabling RPS, or the GT will be starved at high frequencies:

1. max_ia = the CPU's maximum frequency in MHz (from the CPU frequency driver; fall back to the TSC frequency).
2. For gpu_freq from the GT maximum down to the GT minimum (50 MHz units):
   1. diff = max_gpu - gpu_freq.
   2. ia_freq = 800 MHz if gpu_freq < 15 (below 750 MHz); otherwise max_ia - diff * 180 / 2 MHz.
   3. ia_freq = ia_freq / 100 rounded to the nearest integer (100 MHz units).
   4. Mailbox command 0x08 with data = (ia_freq << 8) | gpu_freq. (The ring-frequency byte, bits 23:16, is 0 on Sandy Bridge.)

Source: Linux `gt/intel_llc.c`.

### 15.4 Clock gating

Sandy Bridge unit clock gating is on by default; the driver's job is to turn it off for the units with errata (section 7.3 step 1).
No other GT clock, PLL or regulator is under driver control: the GT's clock comes from the CPU package and follows RPS. Thermal
protection is handled by the package.

### 15.5 Reset

Only the full GT reset is used (per-engine reset bits exist in GEN6_GDRST but are not reliable enough to be supported on this
generation).

1. Disable interrupts from the engines, stop submitting.
2. For each engine: stop it as in section 10.7 (retry the ring-register clearing for up to 20 ms if the head does not read back
   zero). This matters: a reset while a ring is still fetching can leave the engine in an unrecoverable state.
3. Take forcewake and hold it until step 5 is over (if the well powers down during the reset the request can be lost and never
   complete). Write GEN6_GDRST (0x941C) = 1 (bit 0, full GT) with a raw write (no FIFO wait).
4. Poll GEN6_GDRST until bit 0 reads 0, spinning up to 2 ms. If it cleared, write GEN6_GDRST = 1 a second time and wait for it to
   clear again (2 ms): the second request serialises with the first, so the engine registers have settled when it completes.
   If either wait times out, the attempt has failed: Linux retries the whole of steps 3 to 5 up to 3 times for a full reset, then
   declares the GPU dead ("wedged").
5. Wait 50 microseconds (the engine state is still changing for a short time after GDRST clears), then release forcewake.
6. Reset forcewake bookkeeping: FORCEWAKE = 0xFFFF0000, clear GTFIFODBG, drop the cached FIFO count.
7. Clear error state: PGTBL_ER (0x2024) = 0; IPEIR (0x2064) = 0; EIR (0x20B0) = 0, then read EIR: if it is still non-zero, set
   those bits in EMR (0x20B4) to mask the stuck sources and write bit 15 (master error) to GEN2_IIR (0x20A4); for each engine clear
   the fault register's valid bit (read-modify-write) and read it back.
8. Rewrite the fence registers and (after S3) the GGTT entries.
9. Redo section 7.3 completely (workarounds, PPGTT enable, engine start), RC6 and RPS.
10. Requests that were executing: the guilty one is skipped (advance the ring head past it or overwrite its batch start with
    MI_NOOPs), the others are replayed by setting RING_HEAD to the start of the first incomplete request in step 9 of section 7.4.
    The render context current at the time of the hang may be corrupt: mark it so that its next use restores from the default
    image (restore inhibit, then reprogram), and remember that CCID is now 0.

The display engine is not affected by a GT reset on this generation.

Source: Linux `gt/intel_reset.c`.

### 15.6 Hang detection

There is no hardware watchdog on this generation. Detect hangs in software: periodically (Linux: every 2.5 s through a
low-priority "heartbeat" request per engine) check that the engine completed what it was given; if a heartbeat does not complete
within the next periods, capture state and reset. Useful registers for the decision and for the error record: RING_ACTHD (must
advance), RING_HEAD/TAIL, RING_CTL bits 10 and 11 (see below), RING_INSTDONE and INSTDONE_1
(which units are still busy), RING_IPEHR (current command), the fault registers and EIR. RING_CTL bit 10 or 11 set means the
streamer is parked in a semaphore or event wait; current Linux only reports this ("waiting") and resets like any other hang
(whether writing the bit back releases the wait is unverified).

### 15.7 Suspend and resume

Suspend:

1. Wait for all requests; switch RCS to a kernel-owned context so user context images are saved.
2. Disable RPS (15.2) and RC6 (15.1). Mask and reset interrupts (14.3).
3. Stop the engines (10.7).
4. Release forcewake.

Resume (S3, S4): all register state is lost, including the GGTT entry table, the fences, RC6/RPS programming, workarounds and ring
registers; context images and buffer contents in system memory are kept (stolen memory is not). Run sections 7.1 step 4 to 6, 7.2
(with the real entries), 7.3 and 14.3 again.

Runtime power management (the device idle with the display off) is the same as "parked": RC6 does the power saving; there is no
separate D3 sequence for the GT beyond PCI power state handling.

## 16. Quirks and workarounds

All apply to every Sandy Bridge device and revision unless a condition is given.

| Area | Workaround | Condition | Source |
|------|------------|-----------|--------|
| Forcewake | After the wake acknowledge, wait for GEN6_GT_THREAD_STATUS bits 2:0 = 0 before using the GT | always | `intel_uncore.c` |
| Register writes | Wait for free GT FIFO entries (keep 20 in reserve) before each write below 0x40000 | always | `intel_uncore.c` |
| Clock gating | Never gate the BLB and CS units (UCGCTL1 bits 5, 7) or the RCPB and RCC units (UCGCTL2 bits 12, 11) | always | `intel_clock_gating.c` |
| MI_MODE | Set bit 14 (async flip performance mode off) and bit 6 (VS timer dispatch) | always | `gt/intel_workarounds.c` |
| GFX_MODE | Set bit 13 (explicit TLB invalidation) | always | same |
| 3D_CHICKEN | Set bit 10 (HiZ plane optimisation off for 4x MSAA) | always | same |
| 3D_CHICKEN3 | Set bits 5 and 1 (SF fast-clip cull off, pipelined attribute fetch off) | always | same |
| GT_MODE | Windower hashing 16x4 (bit 9 set, bit 7 clear) | always | same |
| CACHE_MODE_0 | Clear bit 5 (LRA texture-cache eviction unsupported) and bit 0 (render-cache operational flush off) | always | same |
| INSTPM | Set bit 7 (force ordering) | always, per context | same |
| RC6 | Do not enable RC6p / RC6pp | always | `i915_pci.c`, `gt/intel_rc6.c` |
| RC6 voltage | Raise the RC6 voltage ID to 450 mV if the firmware programmed less | when read-back is below 450 mV | `gt/intel_rc6.c` |
| RPS | Never mask the up-interval-expired event in PMINTRMSK | always | `gt/intel_rps.c` |
| Video ring | Wake sequence around every tail write (PSMI_CTL bit 0, RNCID = 0, wait for sleep indicator) | always | `gt/intel_ring_submission.c` |
| Video ring | Do not use MI_STORE_DATA_IMM / INDEX; post status with MI_FLUSH_DW | always | `gt/intel_engine_cs.c` |
| MI_SET_CONTEXT | Follow with MI_NOOP; never combine force-restore with restore-inhibit | always | `gt/intel_ring_submission.c` |
| MI_LOAD_REGISTER_IMM | Precede with MI_NOOP when it directly follows other commands in the ring (advised by the header) | always | `gt/intel_gpu_commands.h` |
| PPGTT | MI and PIPE_CONTROL write targets from unprivileged batches need a GGTT binding; PIPE_CONTROL address type = GGTT | PPGTT enabled | `gem/i915_gem_execbuffer.c`, Mesa `crocus_state.c` |
| PPGTT | Page directory entries are cached at load; reload PP_DIR_BASE after changing them; never free a page table in use | PPGTT enabled | `gt/gen6_ppgtt.c` |
| GGTT | Unused entries point to a scratch page; flush with GFX_FLSH_CNTL after updates | always | `gt/intel_ggtt.c` |
| Reset | Stop every ring before GDRST; hold forcewake; write GDRST twice; wait 50 us; full reset only | always | `gt/intel_reset.c` |
| PIPE_CONTROL | Two-command preamble before any render-target-flushing or depth-stalling PIPE_CONTROL and before each draw | always | `gt/gen6_engine_cs.c`, Mesa `crocus_pipe_control.c` |
| PIPE_CONTROL | Depth stall not with cache flushes; CS stall needs a companion bit; TLB invalidate needs post-sync; split flush and invalidate | always | Mesa `crocus_state.c` |
| Depth buffer | Depth stall, depth cache flush, depth stall before changing the depth/stencil/HiZ buffers | always | Mesa `crocus_state.c` |
| HiZ | HiZ and separate stencil enabled together or not at all; no LOD addressing: offset the base address per level | always | Mesa `isl_emit_depth_stencil.c`, `blorp_genX_exec_elk.h` |
| HiZ | No depth fast clear for D16_UNORM when the level width is not a multiple of 16 | D16 depth buffer | Mesa `crocus_clear.c` |
| HiZ | Flush sequences before and after every HiZ operation (section 11.7) | always | Mesa `crocus_resolve.c` |
| 3DSTATE_WM | Maximum thread count non-zero even with dispatch disabled | always | Mesa `blorp_genX_exec_elk.h` |
| 3DSTATE_VS | PIPE_CONTROL (depth stall, instruction and state cache invalidate) after VS constants / VS state | always | Mesa `crocus_state.c` |
| 3DSTATE_URB | Full pipeline flush (PIPE_CONTROL flushes, CS stall, then invalidates) after 3DSTATE_URB when the GS allocation goes from non-zero to zero | GS turned off | Mesa `crocus_state.c` |
| 3DSTATE_SF | URB read length from the highest swizzled source attribute | always | Mesa `crocus_state.c` |
| Surface state | Multisampled render target with height % 4 == 1: program height + 1; array pitch 4 rows larger | 4x MSAA | Mesa `isl_surface_state.c`, `isl.c` |
| Sampler | gather4 wrong for integer formats: sample through a UNORM/FLOAT view and convert | integer textures with gather | Mesa `crocus_state.c` |
| Sampler | Cube maps need CUBE or CLAMP address modes on all axes; 1D textures need T = WRAP | always | Mesa `crocus_state.c` |
| Vertex fetch | 10-10-10-2 scaled/normalised/BGRA and 3-component integer formats need shader fix-up | those formats | Mesa `crocus_state.c` |
| Memory latency | MCH_SSKPD WM0 should be 12; warn otherwise | always | `intel_clock_gating.c` |

## 17. Kernel-to-user interface

For reference when designing our own interface: what Linux exposes to user-space 3D drivers on this hardware (DRM ioctls, `include/
uapi/drm/i915_drm.h`). Numbers are the driver-private ioctl indices.

| Ioctl | Index | Purpose |
|-------|-------|---------|
| GETPARAM | 0x06 | Query one integer parameter (below) |
| GEM_CREATE | 0x1B | Allocate a buffer object of a page-aligned size; returns a handle |
| GEM_PREAD / GEM_PWRITE | 0x1C / 0x1D | Copy data out of / into an object |
| GEM_MMAP | 0x1E | Map an object's pages into the process (CPU, optionally write-combining) |
| GEM_MMAP_GTT | 0x24 | Obtain an offset for mapping through the aperture (fenced, detiled) |
| GEM_SET_DOMAIN | 0x1F | Declare the intent to access through CPU or aperture; waits for the GPU and flushes caches as needed |
| GEM_SW_FINISH | 0x20 | End of CPU writes to a scanout object |
| GEM_SET_TILING / GEM_GET_TILING | 0x21 / 0x22 | Record an object's tiling (none 0, X 1, Y 2) and pitch for fencing; reports the swizzle mode |
| GEM_GET_APERTURE | 0x23 | Total and available GGTT aperture size |
| GEM_BUSY | 0x17 | Is the object still in use by the GPU, and by which engine |
| GEM_THROTTLE | 0x18 | Block until the client's older requests have finished |
| GEM_MADVISE | 0x26 | Mark an object's pages as discardable under memory pressure |
| GEM_EXECBUFFER2 | 0x29 | Submit a batch |
| GEM_WAIT | 0x2C | Wait for an object's last request with a timeout |
| GEM_CONTEXT_CREATE / DESTROY | 0x2D / 0x2E | Create or destroy a hardware render context |
| GEM_SET_CACHING | 0x2F | Choose the cache level of an object's GTT mapping: 0 uncached, 1 LLC, 2 display |
| REG_READ | 0x31 | Read a whitelisted register (the render timestamp) |
| GET_RESET_STATS | 0x32 | Per-context counts of resets it caused or was a victim of |
| GEM_USERPTR | 0x33 | Wrap user memory as an object |

Plus the generic DRM calls: GEM close, flink/open, PRIME handle-to-fd and back, sync objects.

GETPARAM values as answered on Sandy Bridge:

| Parameter | Value |
|-----------|-------|
| CHIPSET_ID (4), REVISION (32) | PCI device and revision ID |
| NUM_FENCES_AVAIL (6) | 16 minus those pinned for scanout |
| HAS_BSD, HAS_BLT | 1 |
| HAS_VEBOX, HAS_BSD2 | 0 |
| HAS_LLC | 1 |
| HAS_ALIASING_PPGTT | 1 (aliasing PPGTT; 0 if disabled) |
| HAS_SEMAPHORES | 0 |
| CMD_PARSER_VERSION | 0 (no parser on this generation) |
| HAS_GPU_RESET | 1 (full reset only) |
| CS_TIMESTAMP_FREQUENCY (51) | 12500000 |
| HAS_EXECBUF2, HAS_EXEC_NO_RELOC, HAS_EXEC_HANDLE_LUT (26), HAS_EXEC_BATCH_FIRST, HAS_EXEC_FENCE_ARRAY (49), HAS_EXEC_SOFTPIN, HAS_WAIT_TIMEOUT, HAS_COHERENT_RINGS, HAS_RELAXED_FENCING and the other feature flags | 1 |
| SUBSLICE_TOTAL, EU_TOTAL, SLICE_MASK | error (not known for this generation) |

EXECBUFFER2 as a 3D driver uses it on this generation:

- The argument names an array of objects (handle, relocation list, required alignment, presumed address, flags), the batch offset
  and length, an engine selector in flags bits 5:0 (1 render, 2 video, 3 blitter; 0 = default = render), and the context ID.
- Flags used by Mesa: NO_RELOC (bit 11: the presumed addresses are right unless the kernel moved something), HANDLE_LUT (bit 12),
  BATCH_FIRST (bit 18: the batch is the first object in the list), FENCE_ARRAY (bit 19: sync objects to wait on or signal). SECURE
  (bit 9) requests a privileged batch and is restricted to the DRM master with admin rights.
- Relocations: each entry gives the offset inside the containing object where an address is written, the target object, a delta
  added to the target's address, the address user-space assumed (presumed offset), and read/write domains. The kernel binds every
  object, and for each relocation whose target ended up at a different address than presumed it writes `target address + delta`
  (32 bits) at the offset. With an aliasing PPGTT the address is the same in both address spaces.
- Object flags: NEEDS_FENCE (bit 0: the command uses the object through a fence, only meaningful for blitter and display paths),
  NEEDS_GTT (bit 1: must be bound in the GGTT), WRITE (bit 2), PINNED (bit 4: the given address is mandatory, "softpin").
- A relocation with the INSTRUCTION write domain (0x10) marks a target written by PIPE_CONTROL or MI commands; because of the
  Sandy Bridge PPGTT erratum the kernel then also binds that target in the GGTT.
- The kernel orders the batch after all earlier users of every object it references (reads wait for the last writer, writes for
  all users), on any engine, and records the new request as the object's last user.
- Before the batch it emits the invalidate flush, the address-space and context switch if needed; after it the flush and
  breadcrumb (section 10).

Mesa's memory use on top of that: objects are cached and reused by size bucket; CPU access is through a normal (write-back) mapping
for linear objects, since LLC makes it coherent, and through a write-combining or aperture mapping for scanout; tiled textures
are tiled and detiled by the CPU or accessed through the fenced aperture mapping.

## 18. Implementation checklist

Each step can be tested before the next is started.

1. Probe: match the ID, map BAR0, read GMCH control, BSM and the aperture size. Test: sizes are plausible (GTT 2 MiB entries, 2 GiB
   address space; aperture 256 MiB on most machines).
2. Forcewake and FIFO-checked register access. Test: with forcewake held, RING_CTL and RING_HEAD of each engine read sane values;
   GTFIFODBG stays 0; FORCEWAKE_ACK follows the request.
3. Interrupt reset and handler skeleton. Test: no interrupt storm with everything masked.
4. GGTT: scratch page, entry encode/decode, insert/clear with GFX_FLSH_CNTL. Test: bind a page, write a pattern through the aperture
   (BAR2), read it back through the CPU mapping of the page.
5. Fences. Test: an X-tiled object written through a fenced aperture mapping shows the tile pattern through its page mapping.
6. Full GT reset. Test: GDRST bit clears within 2 ms; registers return to defaults.
7. Workarounds and clock gating (7.3 steps 1 to 4). Test: read back each masked register.
8. One engine start (7.4), blitter first because it needs no context: ring of MI_NOOP + MI_USER_INTERRUPT. Test: head reaches tail,
   the user interrupt arrives in GTIIR bit 22.
9. Status page breadcrumbs with MI_FLUSH_DW on BCS. Test: the sequence number appears at byte 0x100 of the status page.
10. XY_COLOR_BLT into a scanout or test buffer from a batch buffer. Test: the fill is visible; MI_BATCH_BUFFER_START/END work.
11. Render engine start; PIPE_CONTROL preamble, flush and breadcrumb. Test: sequence number written, interrupt bit 0.
12. Video engine start with the PSMI wake sequence. Test: a MI_NOOP ring completes; without the sequence it may not after idling.
13. Aliasing PPGTT: directory slots in the GGTT, enable bits, per-engine PP_DIR load, unprivileged batch start. Test: a batch bound
    only in the PPGTT range executes; a fault register stays clear.
14. Render context: read CXT_SIZE, allocate an image, MI_SET_CONTEXT with restore inhibit, then switch between two contexts.
    Test: state set in one (for example a drawing rectangle read back via rendering) does not leak to the other.
15. Request tracking, waiting on interrupts, cross-engine ordering in software, object busy tracking.
16. First triangle: STATE_BASE_ADDRESS, URB, viewports, a pass-through VS kernel and constant-colour PS kernel, a render target
    surface state, 3DPRIMITIVE. Needs [ExecutionUnitIsa.md](ExecutionUnitIsa.md) for the kernels. Test: pixels in the target.
17. Texturing: surface layout rules (9.8), tiling, sampler and surface states. Test: mipmapped 2D, cube, 3D and array textures
    sample correctly at every level (compare with software).
18. Depth, stencil and HiZ: layouts, the four buffer commands, the flush triple, HiZ clear and resolves. Test: depth test, stencil
    test, rendering to LOD > 0 of a depth texture, sampling a depth texture after a fast clear.
19. 4x multisampling: interleaved layout, 3DSTATE_MULTISAMPLE, resolve. Test: edges are anti-aliased; odd heights (h % 4 == 1) work.
20. Geometry shaders and stream output through SVBI. Test: captured vertices and the SO counters match.
21. Queries: occlusion, timestamp, statistics.
22. Error capture, hang detection and reset recovery with request replay. Test: an endless batch (a batch that jumps to itself) is
    detected, reset, and later batches still run.
23. RC6. Test: GEN6_GT_GFX_RC6 advances while idle, GT_CORE_STATUS shows RC6, rendering is still correct after wake-ups.
24. RPS and the ring-frequency table. Test: RPSTAT1 follows load; a benchmark scales with the requested frequency.
25. Suspend/resume. Test: rendering continues correctly after S3 with contexts intact.
26. Video decode and the media pipeline (needs information outside this document, see Open gaps).

## 19. Open gaps

Not covered:

- Video codec programming (section 13.1): only the command layouts are given. Scratch buffer sizes, per-codec field values, command
  ordering rules and the encode (PAK, VME kernels) flow are not in the two source trees.
- The media pipeline on the render engine (section 13.2): layouts only.
- The shader kernels themselves: the EU instruction set, thread payload layouts for VS, GS, SF/WM dispatch, message formats to
  the sampler, data port and URB (see [ExecutionUnitIsa.md](ExecutionUnitIsa.md)); the driver-supplied GS kernel for stream output
  and the blit, resolve and stencil-swizzle kernels (Mesa `src/intel/compiler/elk/`, `src/intel/blorp/blorp_blit.c`) were not read.
- The content of the render context image (hardware-defined). The default-state batch Linux runs once is reproduced in
  [Gen6SandyBridge.GoldenState.md](Gen6SandyBridge.GoldenState.md) with its commands delimited, but its pixel-shader kernel and
  the field values of its commands are not explained there.
- The display engine: see [DisplayLegacy.md](DisplayLegacy.md).
- Hardware semaphores between engines (MI_SEMAPHORE_MBOX): encodings and the mailbox pairing only; current Linux does not use
  them.
- The legacy overlay, MI_DISPLAY_FLIP / MI_WAIT_FOR_EVENT flipping and frame-buffer compression interplay.
- Performance counters (OA): not available through Linux on this generation.
- Related generations: [Gen4Gen5.md](Gen4Gen5.md) (predecessors, whose command descriptions this generation inherits),
  [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md) (successor), [MemoryAndSubmission.md](MemoryAndSubmission.md) (the memory and
  submission model across generations).

Marked unverified in the text:

- Threads per EU for each tier (section 1); whether PCI ID 0x010A is the server (Xeon E3) part; the range of aperture (BAR2)
  sizes.
- GGTT PTE bit 3 (section 9.1).
- RING_CTL: the automatic head-report encoding for 128 KiB (Linux and Mesa disagree) and whether writing bits 10/11 releases a
  wait (sections 5.1, 15.6).
- RPSTAT1 field layout (Linux 14:8 versus Mesa 14:7 plus a previous-frequency field in 6:0) (section 5.6).
- DCLK on Sandy Bridge (section 5.8; not needed).
- MI_SEMAPHORE_MBOX register select 3 ("use general register select" in Mesa's description).
- How a mailbox is signalled, the comparison MI_SEMAPHORE_MBOX performs in a wait and the layout of its update form (section
  10.6).
- Per-context page directories instead of one aliasing PPGTT (section 9.2): Linux does not do this on Sandy Bridge.
- The exact byte transform of bit-6 swizzling for CPU detiling (section 9.6).
- Which commands the hardware refuses in an unprivileged batch (section 10.3).
- Integer border colours (section 11.4).
- Blitter rules (section 13.3): they come from the Ironlake command description, the Linux opcode list and Mesa's blitter code for
  the two previous generations; no driver in the two trees exercises the blitter on Sandy Bridge. Y-tiled blits are not covered.
- The video decode command sequence (section 13.1).
- Nothing in this document was checked against real Sandy Bridge hardware; the sources are the Linux and Mesa drivers at the
  commits named in section 2.
