# Intel Gen4, Gen4.5, Gen5 (i965, G45/GM45, Ironlake): render engine state and commands

## 1. Scope and identification

This document covers the render engine of the first three generations of Intel's programmable ("i965 architecture") integrated graphics:

- **Gen4**: the 965 desktop chipsets (code name Broadwater: 946GZ, G35, Q965, G965) and the 965 mobile chipsets (Crestline: GM965,
  GME965/GLE965).
- **Gen4.5** ("G4X"): GM45 (Cantiga, mobile) and the 4-series desktop chipsets (Eaglelake: G45, G43, Q45, Q43, G41, B43).
- **Gen5**: Ironlake, the graphics in the first Core i3/i5/i7 processors with a 5-series PCH (Clarkdale desktop, Arrandale mobile).

It covers: identification, the registers of the render ring and its neighbours, bring-up of the ring, the legacy ring-buffer submission
model as far as it is specific to these chips, the full 3D pipeline state (unit state structures, URB, constant buffer, surface and
sampler state, commands), the BLT commands that share the render ring, interrupts, reset, clock gating, the Ironlake frequency control
(DRPS), and all known workarounds.

It does not cover, and links to instead:

| Topic | Document |
|---|---|
| Global GTT, GEM objects, the execbuffer interface, relocations, fences in general | [MemoryAndSubmission.md](MemoryAndSubmission.md) |
| Display pipes, planes, outputs, PLLs, the Ironlake PCH display | [DisplayLegacy.md](DisplayLegacy.md) |
| The instruction set of the execution units (shader kernels) | [ExecutionUnitIsa.md](ExecutionUnitIsa.md) |
| The previous generation (915/945/G33/Pineview fixed-function) | [Gen3.md](Gen3.md) |
| The next generation (Sandy Bridge) | [Gen6SandyBridge.md](Gen6SandyBridge.md) |

Generated companions of this document:

- [Gen4Gen5.Commands.md](Gen4Gen5.Commands.md): every command, state structure and enumeration with its bit layout, per generation.
- [Gen4Gen5.Formats.md](Gen4Gen5.Formats.md): surface format codes and what each generation can do with them.

### PCI identification

All devices are PCI class 0x0300 (VGA) or 0x0380, vendor 0x8086, at bus 0, device 2, function 0. The host bridge at 00:00.0 is needed
too (GTT size, stolen memory, flush page).

| Device ID | Host bridge ID | Name | Generation | Form | Group used in this document |
|---|---|---|---|---|---|
| 0x2972 | 0x2970 | 946GZ | 4 | desktop | 965G |
| 0x2982 | 0x2980 | G35 | 4 | desktop | 965G |
| 0x2992 | 0x2990 | Q965 | 4 | desktop | 965G |
| 0x29A2 | 0x29A0 | G965 | 4 | desktop | 965G |
| 0x2A02 | 0x2A00 | GM965 | 4 | mobile | 965GM |
| 0x2A12 | 0x2A10 | GME965/GLE965 | 4 | mobile | 965GM |
| 0x2A42 | 0x2A40 | GM45 | 4.5 | mobile | GM45 |
| 0x2E02 | 0x2E00 | Eaglelake (4-series integrated) | 4.5 | desktop | G45 |
| 0x2E12 | 0x2E10 | Q45/Q43 | 4.5 | desktop | G45 |
| 0x2E22 | 0x2E20 | G45/G43 | 4.5 | desktop | G45 |
| 0x2E32 | 0x2E30 | G41 | 4.5 | desktop | G45 |
| 0x2E42 | 0x2E40 | B43 | 4.5 | desktop | G45 |
| 0x2E92 | 0x2E90 | B43 | 4.5 | desktop | G45 |
| 0x0042 | 0x0040, 0x0069 | Ironlake desktop (Clarkdale) | 5 | desktop | ILK |
| 0x0046 | 0x0044, 0x0062, 0x006A | Ironlake mobile (Arrandale) | 5 | mobile | ILK |

"G4X" below means GM45 and G45 together; "Gen4" without qualification means 965G and 965GM only. The PCI revision ID is not used to
select any behaviour in the reference drivers.

### Feature table

| Property | 965G | 965GM | G45 | GM45 | ILK desktop | ILK mobile |
|---|---|---|---|---|---|---|
| Command streamers | render | render | render, video (BSD) | render, video | render, video | render, video |
| Execution units x threads each | 8 x 4 | 8 x 4 | 10 x 5 | 10 x 5 | 12 x 6 | 12 x 6 |
| Maximum VS threads | 16 | 16 | 32 | 32 | 72 | 72 |
| Maximum GS threads | 2 | 2 | 2 | 2 | 32 | 32 |
| Maximum WM (pixel) threads | 32 | 32 | 50 | 50 | 72 | 72 |
| URB size (512-bit rows) | 256 | 256 | 384 | 384 | 1024 | 1024 |
| PLN instruction in the EUs | no | no | yes | yes | yes | yes |
| Hardware status page address | physical | physical | GGTT | GGTT | GGTT | GGTT |
| GPU reset disturbs the display | yes | yes | no | no | no | no |
| DMA address width | 36 bits | 36 bits | 36 bits | 36 bits | 36 bits | 36 bits |
| Frequency control | none | none | none | none | none | DRPS (section 15) |
| Hierarchical depth, separate stencil | no | no | no | no | in hardware; unused by the reference driver | same |
| Multisampling | no | no | no | no | no | no |
| Per-process GTT | no | no | no | no | no | no |
| Logical render context (`MI_SET_CONTEXT`) | yes | yes | yes | yes | yes | yes |
| Command timestamp frequency | 12.5 MHz (80 ns per tick) | same | same | same | same | same |

None of these chips has a blitter ring: BLT commands run on the render ring.

## 2. Sources

Linux kernel (commit 21eda3ea, 7.4-rc7), paths relative to the tree root:

| File | Used for |
|---|---|
| `include/drm/intel/pciids.h`, `drivers/gpu/drm/i915/i915_pci.c` | Device IDs, per-platform feature flags |
| `drivers/char/agp/intel-gtt.c`, `drivers/char/agp/intel-agp.h` | GTT location, size, PTE format, stolen memory, chipset flush page, host-bridge IDs |
| `include/drm/intel/i915_drm.h`, `include/drm/intel/pci_config.h` | Host-bridge and device config registers (BSM, GDRST, MCHBAR, DEVEN) |
| `arch/x86/kernel/early-quirks.c` | Stolen memory base and size decoding per device ID |
| `drivers/gpu/drm/i915/gt/intel_ring_submission.c` | Ring bring-up, status page, context switch, request emission |
| `drivers/gpu/drm/i915/gt/intel_engine_cs.c` | Ring stop, context image size, HWSTAM write rules, store-dword capability |
| `drivers/gpu/drm/i915/gt/intel_ggtt_gmch.c`, `drivers/gpu/drm/i915/i915_driver.c` | Ironlake VT-d idle-before-unmap rule, MSI policy |
| `drivers/gpu/drm/i915/gt/intel_gt.c` | Error-register clearing after reset |
| `drivers/gpu/drm/i915/i915_freq.c` | Ironlake bus and memory frequency decoding |
| `drivers/gpu/drm/i915/gt/gen2_engine_cs.c` | Flush sequences, batch start, breadcrumbs, interrupt enable (the Gen4/5 parts) |
| `drivers/gpu/drm/i915/gt/intel_gpu_commands.h` | MI, PIPE_CONTROL and BLT opcodes |
| `drivers/gpu/drm/i915/gt/intel_engine_regs.h`, `gt/intel_gt_regs.h`, `i915_reg.h` | Register offsets and bits |
| `drivers/gpu/drm/i915/gt/intel_reset.c` | Reset sequences |
| `drivers/gpu/drm/i915/gt/intel_workarounds.c` | Register workarounds |
| `drivers/gpu/drm/i915/intel_clock_gating.c` | Clock-gating setup |
| `drivers/gpu/drm/i915/i915_irq.c`, `gt/intel_gt_irq.c` | Interrupt registers and handlers |
| `drivers/gpu/drm/i915/gt/intel_ggtt_fencing.c` | Fence registers, bit-6 swizzle detection |
| `drivers/gpu/drm/i915/gt/intel_rps.c`, `include/drm/intel/mchbar_regs.h` | Ironlake DRPS and energy monitor, MCHBAR mirror registers |
| `drivers/gpu/drm/i915/gem/i915_gem_stolen.c` | Stolen memory reserved range |
| `drivers/gpu/drm/i915/intel_uncore.c` | Ironlake RC6 wake write before MMIO |

Mesa (commit 3a97c266, 27.0.0-devel):

| File | Used for |
|---|---|
| `src/intel/genxml/gen40.xml`, `gen45.xml`, `gen50.xml` | Command and state layouts (source of the Commands companion) |
| `src/intel/dev/intel_device_info.c`, `include/pci_ids/crocus_pci_ids.h` | Thread counts, URB sizes, IDs |
| `src/gallium/drivers/crocus/crocus_state.c` | How every state structure and command is filled, URB and CURBE layout, workarounds |
| `src/gallium/drivers/crocus/crocus_batch.c`, `crocus_batch.h` | Batch and state buffer shape, execbuffer flags |
| `src/gallium/drivers/crocus/crocus_blt.c`, `crocus_blit.c` | BLT engine use |
| `src/gallium/drivers/crocus/crocus_query.c`, `crocus_pipe_control.c` | Queries, flushes |
| `src/gallium/drivers/crocus/crocus_draw.c`, `crocus_clear.c`, `crocus_resource.c`, `crocus_formats.c`, `crocus_screen.c` | Draw-time quirks, limits |
| `src/gallium/drivers/crocus/gen4_blorp_exec.h` | The state used for driver-internal blits on Gen4/5 |
| `src/intel/isl/isl.c`, `isl_gfx4.c`, `isl_surface_state.c`, `isl_emit_depth_stencil.c`, `isl_format.c` | Surface layout, tiling rules, surface state, depth buffer, formats |
| `src/intel/compiler/elk/elk_compile_sf.c`, `elk_compile_clip.c`, `elk_clip_*.c`, `elk_compile_ff_gs.c`, `elk_vue_map.c`, `elk_compiler.h` | The strips-and-fans, clip and fixed-function GS kernels, vertex entry layout, WM kernel-slot selection |
| `src/intel/compiler/elk/elk_vec4_visitor.cpp`, `elk_fs.cpp`, `elk_compiler.c` | VUE header contents written by the VS, pixel dispatch widths per generation, the 965 negative-W erratum |
| `src/intel/common/intel_guardband.h` | Clip guard band computation |
| `src/gallium/drivers/crocus/crocus_defines.h`, `crocus_pipe_control.c` | Timestamp width, flush emission |

Intel programmer's reference manuals (PRMs), public, from x.org/docs/intel. Facts taken from them are marked "(PRM)" or name the
volume beside them. They describe the hardware as designed and sometimes disagree with mainline; where they do, both are given.

| Document | Sections used | Used for |
|---|---|---|
| "965/G35 Express Chipset Family PRM, Volume 1: Graphics Core" (`965_VOL_1_graphics_core.pdf`) | 6.19 context data, 7.2.11 GTTMMADR, 8.10.2 CACHE_MODE_0, 8.12.5 ECOSKPD | BAR 0 size, context layout, register fields |
| "G45: Volume 1a Graphics Core" (`G45_Vol_1a_G45_core_updated.pdf`) | 6.19 logical context data (tables 6-25 to 6-27, [DevCTG-B]/[DevEL] layout), 7.2.11 GTTMMADR, 7.2.12 GMADR, 7.2.29 MSAC, 8.5 RING_BUFFER_CONTROL, 8.6 IPEIR/INSTPS, 8.9.2 PWRCTXA, 8.12.1 INSTPM, 8.12.2 CACHE_MODE_0, 8.12.6 BB_STATE, 8.13.2-3 CXT_SIZE, 8.14.2 MI_ARB_STATE, 8.14.4 MI_MODE, 8.14.5 ECOSKPD, 8.16.10-11 TIMESTAMP, register map (0x2084 reserved) | Register fields, BARs, aperture sizes, context and power context ([Gen4Gen5.Context.md](Gen4Gen5.Context.md)) |
| "G45: Volume 1b Graphics Core" | 5.3.7.2 wait commands | `MI_WAIT_FOR_EVENT` cancel (10.6) |
| "G45: Volume 2 3D/Media" | 5.4.2 GS thread payload, 6.7.2 CLIP thread payload, 6.8.1 retained handles, 7.5.2 SF thread payload | Fixed-function kernel payloads (11.7 to 11.9) |
| "Intel HD Graphics (Ironlake) PRM", Vol. 1 Part 2 (5.8 contexts, 7.7 GTT), Vol. 1 Part 3 (1.1.8.4 CXT_SIZE), Vol. 1 Part 4 (ring buffer registers) | as listed | Ring CTL bits, context rules |
| Same, Vol. 2 Part 1 (2.7.4 `PIPE_CONTROL`, 8.4.4 hierarchical depth, 8.4.5 separate stencil, 8.4.6 depth/stencil/HiZ/clear-params commands, vertex buffer and element state) | as listed | `PIPE_CONTROL` on ILK, HiZ and separate stencil (11.14), vertex fetch limits |
| Same, Vol. 2 Part 2 (chapter 1 media pipeline, chapter 2 AVC BSD) | all | [Gen4Gen5.Media.md](Gen4Gen5.Media.md) |

Other trees under the reference directory (each fact names its file where it is used):

| Repository | Files | Used for |
|---|---|---|
| mesa-amber (classic i965 driver) | `src/mesa/drivers/dri/i965/brw_urb.c`, `brw_queryobj.c`, `brw_screen.c`, `brw_batch.h`, `brw_context.h`, `brw_defines.h` | `URB_FENCE` padding in dwords (11.3), timestamp width and probing (11.16) |
| igt-gpu-tools | `lib/instdone.c`, `lib/intel_reg.h` | INSTDONE/INSTDONE1 bit meanings (5.1.1), extra register offsets |
| intel-vaapi-driver | `src/i965_media*.c`, `i965_avc_*.c`, `i965_defines.h`, `i965_device_info.c` | Media pipeline and decode ([Gen4Gen5.Media.md](Gen4Gen5.Media.md)) |
| xf86-video-intel | `src/legacy/i810/i810_reg.h` | PWRCTXA annotation |

Mainline Linux files used beyond the table above: `gt/intel_gt_clock_utils.c` (timestamp frequency per chip, 11.16),
`gt/intel_gt_pm_debugfs.c` (RSTDBYCTL decoding, 15.2), `drivers/char/agp/intel-gtt.c` `i9xx_setup` (GTT offset in BAR 0).

## 3. Hardware overview

The graphics device lives in the GMCH (965, 4-series) or in the processor (Ironlake). It has no memory of its own: it uses system RAM
through a single **global GTT** (a one-level page table of 32-bit entries, maintained by the driver), plus a BIOS-reserved "stolen"
range of RAM.

```
 CPU --MMIO--> ring registers            +--> VF  (vertex fetch)
               ring buffer (in GGTT) ----+--> VS  (EU threads, vertex shader kernel)
                 MI_BATCH_BUFFER_START --+--> GS  (EU threads, optional kernel)
                   batch (in GGTT)       +--> CLIP (fixed function + EU clip kernel)
                                         +--> SF  (fixed function + EU setup kernel)
                                         +--> WM  (windower, EU pixel kernels)
                                         +--> CC  (colour calculator: depth, stencil, alpha, blend)
                                         +--> BLT (2D engine, same ring)
```

Blocks:

- **Command streamer (render, "RCS")** at MMIO 0x2000: parses the ring and batches, executes MI commands itself and passes the rest to
  the 3D pipeline or the BLT engine.
- **Video command streamer ("BSD"/VCS)** at MMIO 0x4000, G4X and ILK only. Its ring works like the render ring; its command set (H.264
  entropy decode by the BSD unit, finished by kernels on the media pipeline of the render ring) is in
  [Gen4Gen5.Media.md](Gen4Gen5.Media.md).
- **Execution units (EUs)**: a pool of small SIMD processors. Every programmable stage dispatches threads onto them. Their instruction
  set is described in [ExecutionUnitIsa.md](ExecutionUnitIsa.md).
- **URB (unified return buffer)**: on-chip memory in which stages hand data to the next stage (vertices from VS to GS/CLIP, setup
  coefficients from SF to WM, constants from the constant buffer to all threads). The driver partitions it (section 11).
- **Sampler** and **data port**: shared functions the EU kernels call with `send` to sample textures and to read and write render
  targets and constant buffers. They find surfaces through a binding table.
- **Fixed functions**: VF, CLIP, SF, WM and CC each have a state structure in memory ("unit state"). One command,
  `3DSTATE_PIPELINED_POINTERS`, points at all of them.

What differs from Gen6 and later, and is easy to get wrong:

1. State is **indirect**: most pipeline state is in memory structures referenced by pointers, not in command payloads.
2. **CLIP and SF need kernels supplied by the driver.** The hardware does the trivial accept/reject test and the viewport transform, but
   real clipping, and the computation of the interpolation coefficients (attribute setup), are EU programs the driver must provide.
   Quads, quad strips, polygons with flat shading and line loops need a driver-supplied GS kernel to be decomposed.
3. There is one constant buffer ("CURBE") shared by all stages, loaded into the URB by `CONSTANT_BUFFER`.
4. Blend enable and channel write masks are in the render target's surface state, the blend function is in the colour calculator state.
5. The flush command is `MI_FLUSH`; `PIPE_CONTROL` exists but with few bits.

## 4. Bus resources

### PCI BARs of the graphics device

| BAR | Config offset | Name | Content |
|---|---|---|---|
| 0 | 0x10 (64-bit) | GTTMMADR | Registers and, in the upper part, the GTT entries |
| 2 | 0x18 (64-bit) | GMADR | The graphics aperture: CPU window onto GGTT addresses, to be mapped write-combining |
| 4 | 0x20 | IOBAR | I/O ports (VGA-style index/data access to MMIO; not needed) |

Layout inside BAR 0:

| Chips | Register range | GTT entries start at | BAR 0 size |
|---|---|---|---|
| 965G, 965GM | first 512 KiB | BAR 0 + 512 KiB | 1 MiB |
| G4X, ILK | first 2 MiB | BAR 0 + 2 MiB | 4 MiB (inferred; see below) |

965: the PRM (965 Vol. 1 and G45 Vol. 1a, 7.2.11 GTTMMADR) gives a 1 MiB allocation split evenly, registers in the lower 512 KiB and
the GTT entries (512 KiB = 128 Ki entries = 512 MiB of graphics address space) in the upper; BAR bits 19:4 are hardwired to 0 and bit
20 is writable, so the BAR decodes 1 MiB. The G45 PRM copies the same table ("All: 1 MB") for the 4-series, but G4X and Ironlake have
GTTs of up to 2 MiB (7.2) and mainline Linux (`intel-gtt.c`, `i9xx_setup`) finds their GTT at BAR 0 + 2 MiB, which needs a 4 MiB BAR;
mainline follows the 2 MiB offset. Size the BAR by the usual PCI probe (write all ones, read back) and trust that; the expected result
on G4X/ILK is 4 MiB (hardware test, section 19).

The size of the aperture (BAR 2, GMADR) is the size the firmware configured; read it from the BAR. G45 PRM 7.2.12 and 7.2.29: GMADR
bits 26:4 are hardwired (at least 128 MiB), bits 28:27 are address or mask depending on MSAC (device 2 config offset 0x62, bits 2:1:
0 = 128 MiB, 1 = 256 MiB (default), 3 = 512 MiB, 2 illegal; written by firmware only, locked in a trusted environment); the aperture
is prefetchable. The GGTT can be larger than the aperture: addresses above the aperture are usable by the GPU but not through the CPU
window. The GTT size is 128, 256 or 512 KiB on 965 (PGTBL_CTL, 5.1) mapping 128, 256 or 512 MiB, and 1, 1.5 or 2 MiB on G4X/ILK
(GMCH_CTRL below) mapping 1, 1.5 or 2 GiB; the per-process GTT, unused here, can also be 64 KiB.

MMIO 0x10000 to 0x13FFF mirrors the host bridge's MCHBAR registers (memory controller, Ironlake power registers); this document uses the
mirror, so the MCHBAR itself need not be mapped.

### Host bridge (00:00.0) configuration registers

| Offset | Width | Name | Fields |
|---|---|---|---|
| 0x48 | 64 | MCHBAR (965 and later) | Base of the memory-controller registers; bit 0 enable. Not needed when the mirror is used |
| 0x52 | 16 | GMCH_CTRL (GGC) | Bits 7:4 stolen memory size; bits 11:8 GTT size (G4X, ILK) |
| 0x54 | 32 | DEVEN | Device enables. Bit 28 is the MCHBAR enable on chips before the 965; on these chips use bit 0 of 0x48 |
| 0x70 | 64 | IFPADDR | Chipset flush page: bit 0 enable, bits 35:12 address of one page of bus address space |

GMCH_CTRL stolen-size field (bits 7:4):

| Value | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 0xA | 0xB | 0xC | 0xD |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Size (MiB) | 1 | 4 | 8 | 16 | 32 | 48 | 64 | 128 | 256 | 96 | 160 | 224 | 352 |

GMCH_CTRL GTT-size field (bits 11:8), G4X and ILK:

| Value | GTT size | Note |
|---|---|---|
| 1 | 1 MiB | |
| 3 | 2 MiB | |
| 9 | 1 MiB | VT-d mode |
| 0xA | 1.5 MiB | VT-d mode |
| 0xB | 2 MiB | VT-d mode |

On 965G/965GM the GTT size comes from PGTBL_CTL instead (section 5). The number of GGTT pages is the GTT size divided by 4 (each entry
is 4 bytes), so 512 KiB of entries map 512 MiB.

### Graphics device configuration registers

| Offset | Width | Name | Fields |
|---|---|---|---|
| 0x5C | 32 | BSM | Base of stolen memory: bits 31:20 |
| 0xC0 | 8 | GDRST | Graphics reset (965, G4X); see section 15 |

### Interrupt

One legacy PCI interrupt line. Use MSI only on Ironlake: on 965GM and G4X MSI interrupts are lost or delayed (a chipset erratum), so
the reference driver uses the legacy INTx line on every chip before Gen5.

## 5. Register reference

All offsets are from BAR 0, 32 bits wide and read/write unless noted. "Masked" means the register has a write mask in bits 31:16: a
write changes bit *n* only if bit *n*+16 is also set, so set bit 3 with `(1<<19)|(1<<3)` and clear it with `(1<<19)`.

### 5.1 Ring registers

Each command streamer has the same block at its base: render 0x2000, video 0x4000 (G4X, ILK).

| Offset | Name | Fields |
|---|---|---|
| base+0x30 | TAIL | Bits 20:3: byte offset of the next free qword in the ring. Written by the driver to submit |
| base+0x34 | HEAD | Bits 20:2: byte offset the streamer has reached; bits 31:21: wrap counter |
| base+0x38 | START | Bits 31:12: GGTT address of the ring buffer (page aligned) |
| base+0x3C | CTL | Bits 20:12: ring length in pages minus 1 (that is, `bytes - 4096`; 4 KiB to 2 MiB); bit 11: RING_WAIT (set while the streamer waits in `MI_WAIT_FOR_EVENT`; writing 1 clears it, ends the wait and returns the ring to arbitration; writing 0 has no effect); bit 8: disable register access (the ring may not write MMIO); bits 2:1: automatic head report to the status page: 0 off, 1 every 64 KiB, 2 every 4 KiB, 3 every 128 KiB (the ILK PRM lists all four; the G45 PRM, 8.5, marks 2 reserved except in per-process mode, so use 0, 1 or 3); bit 0: ring valid. Bits 10 and 9 exist only in saved images (arbitration off, in time slice; G45 Vol. 1a 6.19). The ILK PRM's video-ring copy of this register also names bit 10 "semaphore wait", which mainline defines only from Gen6. (PRM: ILK Vol. 1 Part 4 1.1.5 ring buffer registers; G45 Vol. 1a 8.5 RING_BUFFER_CONTROL) |
| base+0x64 | IPEIR | Instruction parser error identity (see the `_I965` variants below for the render ring) |
| base+0x68 | IPEHR | Header of the command in error |
| base+0x6C | INSTDONE | One bit per pipeline unit that is idle; all ones (except reserved) when idle. For the render ring use INSTDONE_I965 (0x206C), bits in 5.1.1 |
| base+0x70 | INSTPS | Instruction parser state, read only, reset value undefined. The encoding is implementation specific (PRM: it identifies the active ring or batch and the batch type); record it in hang dumps, do not decode it |
| base+0x74 | ACTHD | Active head: GGTT address of the command being executed, inside the ring or the batch |
| base+0x78 | DMA_FADD | Address of the last DMA fetch |
| base+0x80 | HWS_PGA | Hardware status page address, bits 31:12. On 965G/965GM a **physical** address, with physical bits 35:32 in bits 7:4. On G4X/ILK a GGTT address |
| base+0x94 | NOPID | Identifier of the last `MI_NOOP` with the identification bit |
| base+0x98 | HWSTAM | Hardware status mask: a set bit stops that interrupt source from also writing the status page. Only the render ring's is written |
| base+0x9C | MI_MODE | Masked. Bit 9 MODE_IDLE (read only: ring is idle); bit 8 STOP_RING; bit 6 VS_TIMER_DISPATCH. All bits in 5.1.1 |
| base+0xA8 | IMR | Per-ring interrupt mask; on these chips this is the device-wide IMR (5.3) for the render ring |
| base+0xC0 | INSTPM | Masked instruction parser mode, saved with the context; bits in 5.1.1 |
| base+0x110 | BBSTATE | Batch buffer state, saved with the context. Bit 5: the current batch is non-secure (runs through the per-process GTT, no privileged commands); other bits reserved. Software must not write it; `MI_BATCH_BUFFER_START` sets it (PRM G45 Vol. 1a 8.12.6) |
| base+0x140 | BBADDR | Address of the batch command being executed |
| base+0x180 | CCID | Current context ID: GGTT address of the active logical context image plus flag bits |
| base+0x1D0 | ECOSKPD | Masked. Bit 4: disable save/restore of the constant buffer with the context |

Render-ring registers at fixed addresses:

| Offset | Name | Fields |
|---|---|---|
| 0x2020 | PGTBL_CTL | Bit 0: GTT enable (965G/GM only; G4X/ILK have no enable to set); bits 3:1: GTT size (all chips; on G4X/ILK the driver copies it from GMCH_CTRL, 7.2): 0 = 512 KiB, 1 = 256 KiB, 2 = 128 KiB, 3 = 1 MiB, 4 = 2 MiB, 5 = 1.5 MiB; bits 31:12 and 7:4 (965G/965GM): physical address bits 31:12 and 35:32 of the GTT page table itself (set by firmware; the table may lie inside stolen memory, 7.2) |
| 0x2024 | PGTBL_ER | Page table error bits; write 0 to clear after an error |
| 0x2064 | IPEIR_I965 | Error identity on 965 and later |
| 0x2068 | IPEHR_I965 | Error command header on 965 and later |
| 0x206C | INSTDONE_I965 | Idle bits, first word (5.1.1) |
| 0x207C | INSTDONE1 | Idle bits, second word (5.1.1) |
| 0x2084 | _3D_CHICKEN | Reserved on these chips: the register maps of the 965 PRM (Vol. 1) and G45 PRM (Vol. 1a) list 0x2084 as reserved, and mainline's only named bit (10) is a Sandy Bridge HiZ fix. Never written; a driver does not need it |
| 0x2088 | PWRCTXA | Bit 0: power context enable; bits 4:1: size in pages (read only, 0 = 4 KiB); bits 31:12: GGTT address of the power context. 965GM only per the PRMs ([Gen4Gen5.Context.md](Gen4Gen5.Context.md) section 4); leave 0 |
| 0x208C | _3D_CHICKEN2 | Masked. Bit 14: WM read pipelined, i.e. disables pipelining of read flushes past the SF-to-windower interface (7.5) |
| 0x2090 | _3D_CHICKEN3 | Masked. Bits named by mainline (`intel_gt_regs.h`), none written for Gen4/5: 12 SF provoking-vertex fix, 10 SF disable object-end cull, 5 AA line quality fix / SF disable fast-clip cull; bit 1 is Gen6. The G45 PRM register map shows 0x208D-0x2093 as reserved, so these names may apply only to later chips. Leave at reset value |
| 0x20C4 | PGTBL_CTL2 | Bit 0: per-process GTT enable; must be 0 |
| 0x20E4 | MI_ARB_STATE | Masked, reset value 0x40. Bit 2: display trickle feed disable; other fields in 5.1.1, left at reset values |
| 0x2120 | CACHE_MODE_0 | Masked. Bit 8: pipelined render flush disable; bit 6: IZ optimisation disable; bit 5: ZR optimisation disable; bit 4: depth-cache eviction disable; bit 3: colour-cache eviction disable; bit 1: depth write disable; bit 0: render-cache operational flush enable (mainline names). The PRMs disagree, see 5.1.1 |
| 0x2124 | CACHE_MODE_1 | Masked. Saved with the context. Bit 12 toggles the vertex cache in the 965 media-switch erratum ([Gen4Gen5.Media.md](Gen4Gen5.Media.md) 2.2) |
| 0x2170 | GFX_FLSH_CNTL | Write 0 to flush the GTT TLBs after changing PGTBL_CTL |
| 0x21A0 | CXT_SIZE | Size of the logical context image including extended state in 64-byte units minus 1 (bits 4:0; reset value 0x13 = 1280 bytes): bytes = `(value + 1) * 64`, rounded up to 4 KiB |
| 0x21A4 | CXT_SIZE_NOEXT | Same without the extended state (reset value 0xF = 1024 bytes) |
| 0x2358 | TIMESTAMP | 64-bit free-running counter, low dword at 0x2358, high at 0x235C (11.16) |

Pipeline statistics counters (64-bit, low dword at the offset, high dword at +4, read-only; they count only while the matching
statistics-enable bit of the stage's unit state is set):

| Offset | Counter | Offset | Counter |
|---|---|---|---|
| 0x2310 | IA vertices | 0x2338 | Clipper invocations |
| 0x2318 | IA primitives | 0x2340 | Clipper primitives out |
| 0x2320 | VS invocations | 0x2348 | PS invocations |
| 0x2328 | GS invocations | 0x2350 | PS depth count (samples passing depth test) |
| 0x2330 | GS primitives | | |

The reference driver does not read these on Gen4/5 with `MI_STORE_REGISTER_MEM`; occlusion queries use `PIPE_CONTROL` (section 11).
GM45 adds the stream-output counters SO_PRIM_STORAGE_NEEDED (0x2280) and SO_NUM_PRIMS_WRITTEN (0x2288), 64 bits each, saved with the
context (G45 PRM 8.16.13-14).

### 5.1.1 Status and mode register fields

**INSTDONE_I965 (0x206C)**, a set bit means the unit is idle (igt-gpu-tools `lib/instdone.c`):

| Bits | 965G, 965GM, G4X | Ironlake |
|---|---|---|
| 31:28 | Row 0 EU 0..3 (bit 31 = EU 0, bit 28 = EU 3) | Row 0 EU 0..3 (same order) |
| 27:24 | Row 1 EU 0..3 | Row 1 EU 0..3 |
| 23:20 | 23 SF, 22 SE, 21 WM, 20 reserved | Row 2 EU 0..3 |
| 19 | - | VCP |
| 18:16 | 18 dispatcher, 17 projection and LOD, 16 DG | Row 0..2 math unit (18 row 0) |
| 15 | Quad cache | VC1 |
| 14:12 | 14 texture fetch, 13 texture decompress, 12 sampler cache | Row 0..2 message arbiter (14 row 0) |
| 11:9 | 11 filter, 10 bypass FIFO, 9 PS | Row 0..2 instruction cache (11 row 0) |
| 8 | CC | VFE |
| 7 | Map filter | TD |
| 6 | Map L2 idle | SVTS |
| 5 | Message arbiter row 0 | TS |
| 4 | Message arbiter row 1 | GW |
| 3 | Instruction cache row 0 | AI |
| 2 | Instruction cache row 1 | AC |
| 1 | CP | AM |
| 0 | Ring 0 enable | - |

**INSTDONE1 (0x207C)**, idle bits (igt-gpu-tools `lib/instdone.c`):

| Bit | 965G, 965GM | G4X, Ironlake |
|---|---|---|
| 31 | - | BCS (blitter) |
| 30 | - | CS |
| 29 | - | MASF |
| 28 | - | SVDW |
| 27 | - | SVDR |
| 26 | - | SVRW |
| 25 | - | SVRR |
| 24 | - | ISC |
| 23 | - | MT |
| 22 | - | RC |
| 21 | - | DAP |
| 20 | - | MAWB |
| 19 | GW CS CR | MT idle |
| 18 | SVSM | GBLT busy (inverted sense; igt skips it) |
| 17 | SVDW | SVSM |
| 16 | SVDR | MASM |
| 15 | SVRW | QC |
| 14 | SVRR | FL |
| 13 | SVTW | SC |
| 12 | MASM | DM |
| 11 | MASF | FT |
| 10 | MAW | DG |
| 9 | EM1 | SI |
| 8 | EM0 (CR) | SO |
| 7 | UC1 | PL |
| 6 | UC0 | WIZ |
| 5 | URB | URB |
| 4 | ISC | SF |
| 3 | CL | CL |
| 2 | GS | GS |
| 1 | VS0 | VS0 |
| 0 | VF | VF |

A hang report lists the units whose bits are 0; the first busy unit in pipeline order (VF, VS, GS, CL, SF, WM, PS, CC, sampler,
data port) is usually the one that stopped.

**INSTPM (base + 0xC0)**, masked (bits 31:16 are write enables for 15:0, read as 0), saved with the context (G45 PRM 8.12.1):

| Bit | Meaning |
|---|---|
| 10 | Forward progress disable (GM45+, per-process mode only): allow preemption without forward progress |
| 8 | Memory sync enable (Sandy Bridge; reserved here) |
| 7 | `CONSTANT_BUFFER` address is an offset from the surface state base, with bounds checking |
| 6 | `CONSTANT_BUFFER` address offset disable: 0 = offset from the general state base (checked), 1 = graphics address (unchecked) |
| 5 | Sync flush enable: request a sync flush; cleared by hardware when done. Stop the rings first (MI_MODE bit 8, wait for bit 9), set this bit, wait for it to clear, then clear STOP_RING. Must not be used while a media scoreboard kernel runs (erratum) |
| 4 | Global debug enable (the debug counters count) |
| 3 | BLT instruction disable: parse and check BLT commands but do not execute them |
| 2 | 3D rendering instruction disable (must be set whenever bit 1 is) |
| 1 | 3D state instruction disable |
| 0 | Texture palette load disable |

Reset value 0; the drivers of this document leave it there (constant buffer address as a general-state offset, as 11.4 assumes).

**MI_MODE (base + 0x9C)**, masked (G45 PRM 8.14.4; mainline names in parentheses):

| Bit | Meaning |
|---|---|
| 15 | Suspend flush: 0 delay flushes for sync flush or VT-d, 1 do not delay (GM45); also set by `MI_SUSPEND_FLUSH` on later parts |
| 14 | Async flip performance mode: 0 the flip stall is in the windower, 1 in the command streamer (GM45) (`ASYNC_FLIP_PERF_DISABLE`) |
| 13 | Flush performance mode (965GM, GM45): 1 = slow legacy restore with a non-pipelined state flush |
| 11 | Invalidate UHPTR enable: clear the valid bit of UHPTR (0x2134 bit 0) when the head reaches it |
| 10 | Power-of-two fences enable (a performance hint that all fence pitches are powers of two) |
| 9 | Rings idle (read only) |
| 8 | Stop rings: parser and ring arbitration off; wait for bit 9 before relying on it; clear to resume |
| 7 | Vertex shader cache mode: 0 normal (reference counted), 1 LRA (validation only) |
| 6 | VS timer dispatch enable: dispatch a single vertex after a timeout instead of waiting for a pair. Must be set for normal operation to avoid a hardware deadlock (PRM) |
| 5 | FBC2 modification enable: frame buffer compression watches writes to the front buffer |
| 3 | Physical batch buffers over 4 KiB allowed (test mode) |
| 2 | GM45 B-step: depth of `PIPE_CONTROL` queue, 0 = 8, 1 = 4 |
| 1 | Dummy read disable: skip the dummy memory read that completes a flush |
| 0 | Mask-IIR disable: show interrupts while an interrupt acknowledge is pending |

Mainline also names bit 12 `MI_FLUSH_ENABLE`, a Sandy Bridge bit; it is reserved here.

**MI_ARB_STATE (0x20E4)**, masked, reset value 0x40, saved with the context (dwords 06-07 of the image, [Gen4Gen5.Context.md](Gen4Gen5.Context.md)).
The G45 PRM (Vol. 1a 8.14.2) and mainline (`i915_reg.h`) disagree on bits 14:9: mainline names them, but its names come from the
915/945 generation; the G45 PRM marks 14:9 reserved (read/write, software must keep their value). Mainline never writes them on these
chips; leave them as read.

| Bits | G45 PRM 8.14.2 | Mainline name (pre-965 meaning) |
|---|---|---|
| 15 | TLB request priority: 0 TLB fetches above their data requests (normal), 1 TLBs lowest (above FBC), sampler TLB above render TLB | Render TLB low priority |
| 14 | Reserved | Isochronous requests wait for GTT fetch (test mode) |
| 13:12 | Reserved | Block grant count for display planes: 0 = 8, 1 = 4, 2 = 2, 3 = 0 (do not use) |
| 11 | Reserved | Render writes may complete in C2/C3/C4 (blocked there otherwise) |
| 10 | Reserved | Acknowledge async flips immediately |
| 9 | Reserved | Dual data-phase disable |
| 8 | Cacheable writes from the render command streamer are not snooped on the FSB (1) or are snooped (0); erratum: undefined on 965G A-step | Cache snoop disable |
| 7:5 | Page-hit grace period before a low-priority stream is switched away, in 64-byte requests: 0..7 = 1 (no grace period), 2, 4, 6, 8, 10, 14, 16; reset value 2 (4 requests). Not applied to isochronous streams | Time slice, same encoding |
| 4 | Grace-period page size: 0 = 4 KiB (default), 1 = 8 KiB | Same |
| 3 | Reserved | - |
| 2 | Display A/B trickle feed disable. The PRM requires it set on 965G and 965GM | Same |
| 1 | Reserved | - |
| 0 | High-priority stream order: 0 display A first, 1 display B first (set for whichever plane is primary) | Same |

**IPEIR_I965 (0x2064)**: bit 3 the faulting command came from a batch buffer (0 = from the ring); bits 2:0 ring ID (0 render). The
faulting command's first dword is in IPEHR_I965 (0x2068).

**ECOSKPD (0x21D0)**, masked, reset value 0x307 although the PRM marks bits 2:0 reserved (965 PRM 8.12.5, G45 PRM Vol. 1a 8.14.5):
bit 14 VS enhanced dual-dispatch fix disable (965G E-step; 1 = dispatch single vertices when the tracking FIFO fills), 13 clipper
performance fix disable (965G E-step), 12 clipper DX10 software-workaround mode (965G E-step, combined with bit 9: 0/0 no workaround,
1/0 (bit 12 set, bit 9 clear) DX10 workaround, 1/1 no ECO, DX9 workaround needed; bit 9 set alone is invalid), 11 PL unit fix
disable, 10 RCC unit fix disable, 9 clipper "bad vertex" definition (965GM, 965G E-step: 0 such a vertex is trivially rejected, 1 it
is clipped), 8 RCC clock-gating cell (965GM: 1 = gating enabled), 7 MAWB clock gating (965GM: 1 = enabled), 5 VFE flush-between-
commands fix (GM45), 4 constant buffer save/restore disable (965G C1 and later; 7.5), 3 WIZ scratch-space fix (965G C-step and later:
when set the largest per-thread scratch size code means 256 KiB and a 256 KiB scratch base must be 8 MiB aligned; when clear the
largest is 12 KiB). Only bit 4 is written by the reference drivers.

**CACHE_MODE_0 (0x2120)**: the PRMs and mainline disagree. 965 PRM 8.10.2 and G45 PRM 8.12.2: bit 15 sampler L2 disable; 14:13 sampler
L2 page-gathering FIFO mode (0 none, 1 by page size, 2 interleaved by tile type and address, 3 both); 12:10 page gather limit; 9 sampler
L2 TLB prefetch enable; 7:6 sampler L2 request arbitration (0 round robin, 1 fetches first, 2 constants first); 5 (965G/965GM, per
G45 PRM) "MT constant read bug-fix disable", a chicken bit that resets to 1: while set the fix is off and constant reads must go
through the render cache, clearing it lets constant reads use the texture cache (the 965 PRM instead calls bit 5 reserved and says it
must be 0 although it resets to 1); 1 pixel-backend clock gating disable (GM45); 0 render-cache operational flush enable (1 needed
only when rendering to the front buffer; must stay 0 on 965G A/B steps); bits 8, 4:2 reserved; reset value 0x6820. The Ironlake PRM (Vol. 2 Part 1 8.4.4.1) names bit 2 "depth buffer fast clear
optimisation enable". Mainline instead names bits 1 to 8 as in the table above and sets bit 8 on G4X/ILK (7.5), which the PRMs list as
reserved; mainline's write is what the shipping drivers do, so follow it. Nobody clears bit 5 on the 965; leave it as found.

### 5.2 Fence registers

Sixteen 64-bit fences at 0x3000 + 8*i (i = 0..15). A fence makes a tiled GGTT range look linear to the CPU through the aperture. On
these chips the GPU itself does not need fences: the render engine takes tiling from the surface state and the BLT engine from the
tiling bits of its commands (on Gen3 and earlier the BLT engine did need them).

| Bits | Field |
|---|---|
| 63:44 | End: page number of the last page of the range (`start + size - 4096`, upper 20 bits) |
| 31:12 | Start: page number of the first page |
| 11:2 | Pitch: `stride / 128 - 1` (stride in bytes, a multiple of 128; the field value is at most 0x3FF) |
| 1 | Tiling: 0 = X, 1 = Y |
| 0 | Valid |

Write order when changing a fence: write 0 to the low dword and read it back (this disables the fence before the range changes), write
the high dword, write the low dword, read the low dword back. To clear, write 0 to the low dword and read it back.

### 5.3 Interrupt registers, 965 and G4X

| Offset | Name | Meaning |
|---|---|---|
| 0x20A0 | IER | Enable: a source raises the interrupt line only if enabled here |
| 0x20A4 | IIR | Identity: latched, write 1 to clear; holds a second event while the first is pending, so clear in a loop |
| 0x20A8 | IMR | Mask: 1 masks the source from IIR |
| 0x20AC | ISR | Live status |
| 0x20B0 | EIR | Error identity, write 1 to clear |
| 0x20B4 | EMR | Error mask |
| 0x20B8 | ESR | Error status |

Render-related bits of IER/IIR/IMR/ISR (display bits are in [DisplayLegacy.md](DisplayLegacy.md)):

| Bit | Source |
|---|---|
| 25 | Video ring user interrupt (G4X) |
| 18 | `PIPE_CONTROL` notify |
| 15 | Master error (EIR is nonzero) |
| 12 | Sync status |
| 2 | Debug |
| 1 | Render ring user interrupt (`MI_USER_INTERRUPT`) |

EIR/EMR/ESR bits:

| Bit | 965G/965GM | G4X |
|---|---|---|
| 5 | - | Page table error |
| 4 | Page table error | Memory privilege violation |
| 3 | - | Command privilege violation |
| 1 | Memory refresh timer | Memory refresh timer |
| 0 | Instruction error | Instruction error |

### 5.4 Interrupt registers, Ironlake

| Offset | Name | Offset | Name |
|---|---|---|---|
| 0x44000 | DEISR | 0x44010 | GTISR |
| 0x44004 | DEIMR | 0x44014 | GTIMR |
| 0x44008 | DEIIR | 0x44018 | GTIIR |
| 0x4400C | DEIER | 0x4401C | GTIER |

DEIER bit 31 is the master interrupt enable for the whole device. DE bit 25 is the PCU event (DRPS, section 15) and bit 18 the GSE
(backlight/opregion) event; the other DE bits are display.

GT bits (GTISR/GTIMR/GTIIR/GTIER):

| Bit | Source |
|---|---|
| 5 | Video ring user interrupt |
| 4 | `PIPE_CONTROL` notify |
| 3 | Master error |
| 2 | Sync status |
| 1 | Debug |
| 0 | Render ring user interrupt |

EIR/EMR/ESR (0x20B0..0x20B8) exist on Ironlake too.

### 5.5 Clock gating

| Offset | Width | Name | Bits used |
|---|---|---|---|
| 0x6104 | 32 | D_STATE | Display power state control |
| 0x6200 | 32 | DSPCLK_GATE_D | Display clock gating (see DisplayLegacy.md) |
| 0x6204 | 32 | RENCLK_GATE_D1 | Render unit clock-gating **disable** bits, below |
| 0x6208 | 32 | RENCLK_GATE_D2 | Bit 9 VF, bit 7 GS, bit 6 CL (clipper) clock-gating disable |
| 0x620C | 32 | VDECCLK_GATE_D | Bit 4: VCP unit clock-gating disable (G4X) |
| 0x6210 | 32 | RAMCLK_GATE_D | RAM clock gating |
| 0x6214 | 16 | DEUC | Mobile 965 display/EU control |
| 0x46020 | 32 | PCH_3DCGDIS0 (ILK) | Bit 18 MARI unit, bit 1 SVSM unit clock-gating disable |
| 0x46024 | 32 | PCH_3DCGDIS1 (ILK) | Bit 11 VFM unit clock-gating disable |

RENCLK_GATE_D1 bits (965): 30 RCZ, 29 RCC, 28 RCPB, 27 DAP, 26 ROC, 25 GW, 24 TD, 23 ISC, 22 IC, 21 EU, 20 IF, 19 TC, 17 SO, 16 FBC,
15 MARI, 14 MASF, 13 MAWB, 12 EM, 11 UC, 6 SI, 5 MT, 4 PL, 3 DG, 2 QC, 1 FT, 0 DM. Each set bit keeps that unit's clock running.

### 5.6 Memory-controller mirror and reset

| Offset | Width | Name | Fields |
|---|---|---|---|
| 0x10034 | 32 | CTG_STOLEN_RESERVED (GM45) | Bit 0 enable; bits 15:4 "address 2"; bits 31:16 "address 1" |
| 0x10048 | 32 | ELK_STOLEN_RESERVED (G45; also read on ILK) | Same layout |
| 0x10200 | 32 | DCC (mobile) | Bits 1:0 channel addressing mode: 0 single, 1 dual asymmetric, 2 dual interleaved; bit 10 channel XOR disable; bit 9 XOR on bit 17 |
| 0x10204 | 32 | DCC2 (965GM, GM45) | Bit 20: modified enhanced addressing disable |
| 0x10206 | 16 | C0DRB3 (desktop) | Channel 0 rank boundary |
| 0x10606 | 16 | C1DRB3 (desktop) | Channel 1 rank boundary |
| 0x12CA4 | 32 | ILK_GDSR | Ironlake graphics reset: bit 0 reset in progress/start, bits 2:1 domain (0x1 render, 0x3 media) |

The stolen "reserved" registers describe a firmware-owned hole at the top of stolen memory, which the driver must not use. When bit 0
is set and the "address 2" field is nonzero, the hole starts at `(register & 0xFFF0) << 16` and runs to the end of stolen memory. The
"address 1" field is expected to be at or above that base; its exact meaning is not given by the source
(`drivers/gpu/drm/i915/gem/i915_gem_stolen.c`). Whether Ironlake really uses the 0x10048 register is not known; it is expected to read
as disabled there.

The Ironlake power registers (0x11000 to 0x116FF, 0x12C10, 0x12C20) are listed in section 15.

## 6. Access patterns

- **Posting reads.** After a write that must take effect before the next step (ring control, fence, interrupt acknowledgement), read a
  register of the same block back.
- **Masked registers** (MI_MODE, INSTPM, CACHE_MODE_0, _3D_CHICKEN*, MI_ARB_STATE, ECOSKPD): never read-modify-write; write the mask and
  the value in one dword.
- **Ironlake render standby wake.** On Ironlake every MMIO read or write is preceded by a write of 0 to MI_MODE (0x209C). Because the
  register is masked, the write changes nothing, but it wakes the device from RC6 so that the following access is not lost.
- **16-bit registers** (DEUC, C0DRB3/C1DRB3, MEMSWCTL, PMMISC and other Ironlake power registers marked 16-bit in section 15) must be
  accessed with 16-bit cycles; TSC1 (0x11001) and VIDSTART (0x111CC) are 8-bit registers.
- **GTT entries** are written with 32-bit MMIO writes into the upper part of BAR 0. After a batch of updates: read back the last entry
  written, then flush (below).
- **Chipset flush.** The GMCH buffers CPU writes to graphics memory. After the CPU has written pages that the GPU will read (and after
  GTT updates), write any value to the *flush page* and precede it with a store fence. The flush page is one page of bus address space
  whose address is in host-bridge IFPADDR (0x70): if bit 0 is clear, allocate a free page-sized bus range below 4 GiB (64-bit capable on
  965 and later), write `address | 1` (low dword at 0x70, high dword at 0x74), and map it uncached.
- **Fences**: see the write order in 5.2.
- **IIR** registers are two-deep: acknowledge by writing the read value back, and treat a set bit after the write as a new event.

## 7. Initialization

### 7.1 Order

1. Map BAR 0. Find the host bridge, read GMCH_CTRL and BSM.
2. Size and enable the GTT (7.2). Record the scratch page.
3. Set up the chipset flush page (section 6).
4. Detect the bit-6 swizzle (9.4) before allowing tiled CPU access.
5. Reset the interrupt registers (section 14).
6. Apply clock gating (7.4).
7. Sanitise the device state with a reset if the state left by firmware is not trusted (section 15). On 965G/965GM a reset also
   disturbs the display, so do it before the display is programmed or save and restore the display around it.
8. Bring up the render ring (7.3) and, on G4X/ILK, the video ring.
9. Apply register workarounds (7.5). They must be re-applied after every reset.
10. Enable interrupts (section 14). On mobile Ironlake, enable DRPS (section 15).
11. Submit a first request that loads a default logical context if contexts are used (section 10).

### 7.2 GTT

1. On G4X/ILK: read GMCH_CTRL bits 11:8. For the values in the table of section 4 (1 and 9: 1 MiB; 0xA: 1.5 MiB; 3 and 0xB: 2 MiB),
   first clear bit 0 of PGTBL_CTL2 (0x20C4) so that the per-process GTT is off, then replace bits 3:1 of PGTBL_CTL with the matching
   size code (any other GMCH_CTRL value: leave PGTBL_CTL alone). Then, on every chip of this document, read the size back from
   PGTBL_CTL bits 3:1; an undefined code is treated as 512 KiB. Keep the PGTBL_CTL value (with bit 0 forced to 1 on 965G/965GM, 0
   elsewhere) for resume.
2. Number of entries = GTT bytes / 4. Mappable entries = aperture size / 4096.
3. Allocate a scratch page and point every entry at it (so that stray accesses hit harmless memory).
4. Enable: write 0 to GFX_FLSH_CNTL (0x2170); write PGTBL_CTL with the value read at start, with bit 0 set on 965G/965GM (G4X and
   Ironlake have no enable bit to set, the table is always on); read it back and check bit 0 on 965; write 0 to GFX_FLSH_CNTL again.

Entry format (32 bits):

| Bits | Field |
|---|---|
| 31:12 | Physical page address bits 31:12 |
| 7:4 | Physical page address bits 35:32 |
| 2:1 | Cache type: 0 = default, 3 = "system cached" (0x6 in the entry), for pages the GPU accesses with snooping (cache coherent) |
| 0 | Valid |

A normal entry is `(phys & 0xFFFFF000) | ((phys >> 28) & 0xF0) | 1`. There is no "invalid" state in use: unused entries point at the
scratch page with the valid bit set.

Stolen memory starts at BSM (graphics device config 0x5C, bits 31:20) and has the size from GMCH_CTRL bits 7:4 (the same table on all
chips of this document); the firmware framebuffer lives there. It is not mapped in the GTT by default except where the firmware mapped
it; the driver may map it for a framebuffer or the context image. Two parts of it are not the driver's:

- **965G/965GM**: the GTT page table may itself lie inside stolen memory. Its range is the address in PGTBL_CTL (bits 31:12, plus bits
  7:4 as address bits 35:32) with length = GTT size. If it overlaps, split stolen memory at the table and keep the larger of the part
  below and the part above it.
- **G4X and ILK**: a firmware-reserved hole at the top, described by CTG_STOLEN_RESERVED (GM45) or ELK_STOLEN_RESERVED (G45 and
  Ironlake), see 5.6. Usable stolen memory ends where the hole starts.

With VT-d active on Ironlake (desktop or mobile): do not map the GTT entries write-combining (reports of corruption). On mobile
Ironlake with VT-d active, additionally wait for the GPU to be idle before removing GTT entries that it may be using (section 16).

### 7.3 Render ring bring-up

The ring buffer is a GGTT-mapped object of a power-of-two page count (the reference uses 16 KiB; the size field allows up to 2 MiB).
The hardware status page (HWSP) is one page.

1. Stop the ring: write HEAD = current TAIL and read HEAD back; write CTL = 0 and read it back; write HEAD = 0; write TAIL = 0. Read
   HEAD and check that the address bits (20:2) are 0. If not, the bring-up fails (the reference gives up here). In the reset path
   (before a GPU reset) the same clearing is retried for up to 20 ms, because G45 often fails to clear HEAD at the first attempt.
2. Program the status page. 965G/965GM: the page must be physically contiguous DMA memory below 64 GiB; write
   `phys_low_32 | ((phys >> 28) & 0xF0)` to HWS_PGA (0x2080). G4X/ILK: write the page's GGTT address to base+0x80 and read it back.
3. Render ring only (the video ring has no HWSTAM on these chips): write HWSTAM (0x2098) = all ones except the render user-interrupt
   bit (bit 1), i.e. 0xFFFFFFFD, so that only that event is also written to the status page.
4. Read HEAD once (posting).
5. Write START = GGTT address of the ring.
6. Write HEAD = the offset to resume from (0 on a fresh ring). Read it back; on some chips the write does not stick while the ring is
   stopped, so repeat the write for up to 50 ms until it reads back equal.
7. Write TAIL = the same offset. If HEAD != TAIL now, the bring-up fails.
8. Write CTL = `(ring_bytes - 4096) | 1`. Poll CTL until bit 0 (valid) reads 1, for up to 5 ms; on timeout the bring-up fails
   (dump CTL, HEAD, TAIL and START for diagnosis).
9. Write MI_MODE with the masked clear of STOP_RING (`0x01000000`), posting read.
10. If commands were already queued (resume after a reset), write TAIL = the real tail now. From here on writing TAIL starts
    execution.

To stop a running ring: write MI_MODE with masked set of STOP_RING (`0x01000100`), poll MI_MODE bit 9 (MODE_IDLE) for about 1 ms
(busy) and then up to 100 ms more, and read MI_MODE once more so that outstanding GPU writes land. A timeout is not an error if HEAD
(bits 20:2) equals TAIL (bits 20:3), because the idle bit sometimes stays clear on an empty ring; otherwise proceed anyway (a hung ring
never idles), then run step 1.

### 7.4 Clock gating

| Chips | Writes |
|---|---|
| 965G | RENCLK_GATE_D1 = RCZ, RCC, RCPB, ISC, FBC disable bits (0x70810000); RENCLK_GATE_D2 = 0; MI_ARB_STATE masked-set bit 2 |
| 965GM | RENCLK_GATE_D1 = RCC disable (0x20000000); RENCLK_GATE_D2 = 0; RAMCLK_GATE_D = 0; DEUC (16-bit) = 0; MI_ARB_STATE masked-set bit 2 |
| G45, GM45 | RENCLK_GATE_D1 = 0; RENCLK_GATE_D2 = VF, GS, CL disable (0x2C0); RAMCLK_GATE_D = 0; plus display gating in DSPCLK_GATE_D (see DisplayLegacy.md) |
| ILK | PCH_3DCGDIS0 = MARI and SVSM disable (0x00040002); PCH_3DCGDIS1 = VFM disable (0x00000800); plus display and PCH gating (DisplayLegacy.md) |

### 7.5 Register workarounds

Applied to the render ring after every reset and ring bring-up:

| Chips | Write | Reason |
|---|---|---|
| all (965G, 965GM, G4X, ILK) | CACHE_MODE_0: masked clear of bit 0 | Render-cache operational flush must be off; the driver flushes explicitly |
| G4X, ILK | CACHE_MODE_0: masked set of bit 8 | Disable pipelined render-cache flush (rendering corruption otherwise) |
| ILK | _3D_CHICKEN2: masked set of bit 14 | Disables pipelining of read flushes past the SF-to-windower interface. Mainline's comment says the B-Spec requires it on every Ironlake stepping and does not name the failure; no PRM lists the register |
| all | MI_MODE: masked set of bit 6 | VS timer dispatch: without it the VS waits for a second vertex before dispatching, and the G45 PRM (8.14.4) requires the bit for normal operation to avoid a hardware deadlock. The bit does not read back as set on 965G; do not verify it there |
| 965G, 965GM, G45, GM45 (not ILK) | ECOSKPD (0x21D0): masked set of bit 4 | Stop the context restore from reloading `CONSTANT_BUFFER`: when it is restored it is also executed, and the stored address may no longer be valid, which hangs the GPU. Every batch must therefore emit its own `CONSTANT_BUFFER`. The bit does not stick on 965G; the reference never reads it back on any of these chips |

### 7.6 Suspend and resume

The GPU loses its register state in system suspend; memory contents (including stolen memory and the GTT page table when it lives in
system RAM) survive only as far as the platform keeps RAM powered. Before suspend: wait for or cancel outstanding requests, disable
DRPS on mobile Ironlake (15.3), stop the rings (7.3) and disable interrupts. On resume, in this order:

1. Re-enable the GTT: write 0 to GFX_FLSH_CNTL, write PGTBL_CTL with the value kept by 7.2 step 1 (with bit 0 set on 965G/965GM), on
   965G/965GM check that bit 0 reads back as 1 (the resume fails otherwise), then write 0 to GFX_FLSH_CNTL again.
2. Clear faults left in the error registers (15.1), rewrite every GTT entry from the driver's own record (unused entries to the
   scratch page), flush (section 6) and restore the fence registers (5.2).
3. Re-apply clock gating (7.4) and, on Ironlake, the DISP_ARB_CTL swizzle bit (9.4).
4. Reset the interrupt registers, bring the rings up again (7.3) with the workarounds (7.5), then enable interrupts (section 14).
5. The hardware holds no context image any more: the next request's `MI_SET_CONTEXT` (10.5) loads one. Context images in memory
   survive suspend if their memory does.
6. Mobile Ironlake: enable DRPS again (15.3).

## 8. Firmware

None. These devices load no firmware for rendering, video or display. The only firmware interaction is the state the system BIOS leaves
behind (GTT size, stolen memory, a framebuffer, the Ironlake energy-monitor and DRPS parameters read in section 15).

## 9. Memory management

The general model (objects, binding into the GGTT, eviction, CPU access through the aperture) is in
[MemoryAndSubmission.md](MemoryAndSubmission.md). Device-specific facts:

### 9.1 Address spaces

There is exactly one address space, the global GTT; every context and every client shares it. A batch therefore contains real GGTT
addresses, patched by relocation at submission time. Addresses are 32 bits. Physical addresses are limited to 36 bits; the status page
on 965G/965GM must additionally be a single DMA-able page.

GPU reads of memory the CPU wrote need the chipset flush of section 6. Snooped ("system cached") GTT entries let the GPU read cacheable
pages coherently without a `clflush`; G4X and Ironlake support them, 965G/965GM do not.

### 9.2 Tiling

| Tiling | Tile | Geometry | Pitch rule |
|---|---|---|---|
| Linear | - | rows of `pitch` bytes | any |
| X | 4 KiB | 512 bytes wide, 8 rows; tiles in row-major order | multiple of 512 |
| Y | 4 KiB | 128 bytes wide, 32 rows, stored as 16-byte-wide columns ("OWords") top to bottom, left to right | multiple of 128 |

Rules on these chips:

- The depth buffer must be Y-tiled (linear depth does not work on 965; the reference uses Y for all of Gen4/5).
- Scan-out buffers must be linear or X-tiled.
- Render targets of 128 bits per pixel may not be Y-tiled.
- The reference driver uses only linear or X for colour render targets and textures on Gen4/5, because its BLT paths were written for X.
- A fence pitch is a multiple of 128 bytes with a maximum field value of 0x3FF + 1 units, i.e. 128 KiB.

### 9.3 Mipmap and array layout

Texel alignment of each mip level: width to a multiple of 4, height to a multiple of 2 (compressed formats: one compression block). It
is not programmable.

**2D layout (1D, 2D, arrays, and cube maps on Ironlake).** Within one array slice, with `w(l)`, `h(l)` the aligned size of
level *l*:

- Level 0 at (0, 0).
- Level 1 at (0, h(0)).
- Level 2 at (w(1), h(0)); level 3 below level 2, and so on: every level from 2 on is stacked under the previous one at the same x.
- Slice width = max(w(0), w(1) + w(2)); slice height = max(h(0) + h(1), h(0) + sum of h(l) for l >= 2).

Array slices are stacked vertically at a fixed row distance ("QPitch") that the hardware derives itself and the driver must match:
`QPitch = h(0) + h(1) + 11 * 2` rows (11 times the vertical alignment), rounded up to the format's block height. For a surface with one
slice the distance is irrelevant.

**3D layout (volume textures on all chips, and cube maps on 965G/965GM and G4X).** Each level *l* stores its slices (depth
`max(D >> l, 1)` for volumes; always 6 for cubes) in a grid that is `min(slices, 2^l)` slices wide; rows of the grid are `h(l)` high,
and the levels follow one another vertically:

- y of level *l* = sum over k < l of `h(k) * ceil(slices(k) / 2^k)`.
- Slice *z* of level *l* is at x = `w(l) * (z mod 2^l)`, y = y(l) + `h(l) * (z div 2^l)`.
- Total width = max over l of `w(l) * min(slices(l), 2^l)`.

Cube maps on Ironlake use the 2D array layout with 6 slices; on 965 and G4X they use the 3D-style layout above with 6 slices at every
level.

Limits: 2D surfaces up to 8192 x 8192, 14 mip levels (LOD 0..13); 3D up to 2048 per side; up to 512 array layers in the reference
driver; buffers up to 2^27 elements (`src/intel/isl/isl.c`).

### 9.4 Bit-6 swizzle

With some memory configurations the GPU's view of a tiled surface has address bit 6 replaced by bit 6 XOR the listed address bits
(for example "9, 10": bit 6 ^ bit 9 ^ bit 10). CPU access through a fenced aperture mapping sees the same view and needs nothing; CPU
access to the pages directly (or through an unfenced mapping) must apply the same XOR to each byte offset. Bits 9 to 11 are offsets
within the page, so the swizzle can be undone from the offset alone. Bit 17 is a physical-address bit: for the "17" variants the
pattern depends on where the page sits in RAM, and if a page's physical bit 17 changes (it was swapped out and back in) every
128-byte block of the page must have its two 64-byte halves exchanged.

| Chips | Rule |
|---|---|
| ILK | X: bits 9 and 10; Y: bit 9. Always |
| 965G group (946GZ, G35, Q965, G965), G45 group (desktop 4-series) | If C0DRB3 == C1DRB3 (16-bit reads; both channels populated identically): X: 9, 10; Y: 9. Otherwise unknown |
| 965GM, GM45 (mobile) | DCC addressing mode single or dual asymmetric: none. Dual interleaved: if DCC bit 10 set: X 9,10 / Y 9; else if DCC bit 9 clear: X 9,10,11 / Y 9,11; else X 9,10,17 / Y 9,17 |
| 965GM and GM45 additionally | If DCC2 bit 20 (modified enhanced addressing disable) is clear ("L-shaped" memory): unknown, whatever DCC said |
| 965GM, GM45 | DCC reads 0xFFFFFFFF (MCHBAR not readable): unknown |

"Unknown" means: treat as no swizzle, but pin the pages of tiled objects in memory so that they are never swapped out and brought back
at a different physical address (bit 17 variants depend on the physical address). On Ironlake (where the swizzle is always on) set the
tile-surface-swizzling bit of the display arbitration register DISP_ARB_CTL (see DisplayLegacy.md) at init and after every reset or
resume; Gen4 has no such register to program.

### 9.5 Driver-side buffers

The reference user-mode driver keeps, per context: a command buffer (20 KiB to start, growing to 256 KiB), a separate **state buffer**
(16 KiB to start, up to 64 KiB) holding all indirect state for that batch, and a program cache buffer holding EU kernels. Dynamic state
is written into the state buffer at increasing offsets with these alignments: unit states 32 bytes, `COLOR_CALC_STATE` 64 bytes,
surface states 32 bytes, binding tables 32 bytes, sampler states 32 bytes, border colour 32 bytes, constant buffer 64 bytes, viewport
structures 32 bytes.

## 10. Command submission

The execbuffer interface, relocation processing and request tracking are described in
[MemoryAndSubmission.md](MemoryAndSubmission.md). This section gives what the hardware requires on these chips.

### 10.1 Command format

Every command starts with a header dword; bits 31:29 select the client:

| Bits 31:29 | Client | Rest of the header |
|---|---|---|
| 0 | MI (memory interface, executed by the command streamer) | Bits 28:23 opcode; low bits: flags or length |
| 2 | 2D (BLT engine) | Bits 28:22 opcode; bits 7:0 length minus 2 |
| 3 | Render | Bits 28:27 subtype; bits 26:24 opcode; bits 23:16 sub-opcode; bits 7:0 (or 15:0) length minus 2 |

Lengths are in dwords; the field holds the total length minus 2 (single-dword commands have no length field). All commands, their
headers and fields are in [Gen4Gen5.Commands.md](Gen4Gen5.Commands.md).

Header changes between generations: `PIPELINE_SELECT` is 0x61040000 on 965G/965GM and 0x69040000 on G4X/ILK; `3DSTATE_VF_STATISTICS` is
0x780B0000 on 965G/965GM and 0x680B0000 on G4X/ILK; `3DSTATE_DEPTH_BUFFER` is 5 dwords on 965G/965GM and 6 on G4X/ILK;
`STATE_BASE_ADDRESS` is 6 dwords on Gen4/G4X and 8 on ILK.

### 10.2 MI commands used

| Command | Header | Dwords | Use |
|---|---|---|---|
| `MI_NOOP` | 0x00000000 | 1 | Padding. Bit 22 with an ID in bits 21:0 updates NOPID |
| `MI_USER_INTERRUPT` | 0x01000000 | 1 | Raises the ring's user interrupt |
| `MI_WAIT_FOR_EVENT` | 0x01800000 + event bits | 1 | Stalls the ring until a display event (scan line, flip, vblank) |
| `MI_FLUSH` | 0x02000000 + flags | 1 | Flushes the pipeline and (unless inhibited) the render cache. Bit 1: also invalidate the state/instruction cache; bit 2: inhibit the render-cache flush; bit 3: reset the global snapshot count; bit 5: invalidate indirect state pointers (G4X, ILK). Bit 0 ("read flush") is used only by the pre-965 path and is not defined in the Gen4 command database: leave it 0 |
| `MI_REPORT_HEAD` | 0x03800000 | 1 | Writes the head pointer to the status page |
| `MI_ARB_ON_OFF` | 0x04000000 + bit 0 | 1 | Arbitration (preemption point) enable/disable; not needed |
| `MI_BATCH_BUFFER_END` | 0x05000000 | 1 | Ends a batch |
| `MI_SUSPEND_FLUSH` | 0x05800000 + bit 0 | 1 | Bit 0 = 1 suspends automatic flushes, 0 resumes (ILK, around `MI_SET_CONTEXT`) |
| `MI_DISPLAY_FLIP` | 0x0A000002 + plane/flags | 3 | Queues a page flip (see DisplayLegacy.md) |
| `MI_SET_CONTEXT` | 0x0C000000 | 2 | Dword 1: GGTT address of the context image (page aligned) plus flags: bit 8 address is in the GTT (must be set); bit 3 save extended state; bit 2 restore extended state; bit 1 force restore (not used: see 10.5); bit 0 restore inhibit |
| `MI_STORE_DWORD_IMM` | 0x10000002 + bit 22 (address is a GGTT/virtual address) | 4 | Dwords: header, 0, address, value. The Gen4 command database also describes a 5-dword form (header length 3) with a 64-bit value. The reference never uses it on 965G (whether it works there is not known); use the status-page index form instead |
| `MI_STORE_DWORD_INDEX` | 0x10800001 | 3 | Dwords: header, byte offset into the status page, value |
| `MI_LOAD_REGISTER_IMM` | 0x11000001 | 3 | Dwords: header, register offset, value |
| `MI_STORE_REGISTER_MEM` | 0x12000001 + bit 22 for a GGTT address | 3 | Dwords: header, register offset, address |
| `MI_BATCH_BUFFER_START` | 0x18800000 + flags | 2 | Dword 1: GGTT address of the batch. Bits 7:6 = 2 (address in the GTT, 0x80); bit 8 = non-privileged batch. A normal user batch uses 0x18800180, a privileged one 0x18800080 |

`PIPE_CONTROL` (render client, header 0x7A000002, 4 dwords: header, address, immediate low, immediate high) carries these flag bits in
its header:

| Bit | Meaning | Chips |
|---|---|---|
| 15:14 | Post-sync operation: 0 none, 1 write the 64-bit immediate, 2 write PS depth count, 3 write the timestamp | all |
| 13 | Depth stall | all |
| 12 | Write (render target) cache flush | all |
| 11 | Instruction/state cache invalidate (after the flush). Must be 0 on ILK: the Ironlake PRM (Vol. 2 Part 1, 2.7.4) says so in the field itself, agreeing with the kernel header; the Gen5 XML still lists the field. Invalidate the state cache on ILK with `MI_FLUSH` bit 1 instead | 965G, 965GM, G4X |
| 10 | Texture cache flush/invalidate | G4X, ILK |
| 9 | Indirect state pointers disable | G4X, ILK |
| 8 | Notify interrupt | all |

Dword 1 holds the address in bits 31:3 and bit 2 = address is in the global GTT, which must be set for every post-sync write. On ILK
dword 1 also has bit 1 = stall at pixel scoreboard (keep 0 for read fences, depth-count and timestamp writes) and bit 0 = depth cache
flush inhibit (do not flush the HiZ, stencil and depth caches with the write flush); an Ironlake erratum says bit 0 must stay 0 (PRM).

What a `PIPE_CONTROL` flushes (Ironlake PRM Vol. 2 Part 1, table 2-5):

- Before G4X: the sampler and constant read caches are invalidated unless depth stall is set; the render cache is flushed only with
  bit 12 and without depth stall; the instruction/state cache with bit 11; both vertex caches are invalidated by every `PIPE_CONTROL`.
- G4X: with bits 10, 11 and 12 all 0 nothing is flushed or invalidated. Any one of them invalidates the sampler/constant caches and
  both vertex caches; bit 11 also invalidates the instruction/state cache; bit 12 also writes back the render and depth caches. With
  depth stall set only the vertex caches are invalidated and later primitives stall at the depth test.
- ILK: as G4X. In addition, with no flush bit set and dword 1 bit 1 set the command only holds later primitives at thread dispatch;
  with bit 12 and dword 1 bit 0 set the render cache is written back but the depth caches are not.
- The command streamer accepts only a limited number of outstanding `PIPE_CONTROL`s (4 before GM45; GM45 B-step 8 or 4 by MI_MODE
  bit 2); further ones stall parsing. A depth stall may not be combined with a
render-target or depth-cache flush; a post-sync depth-count or timestamp write may not be combined with a render-target flush.

### 10.3 Ring rules

- The ring is a circular buffer of dwords. Commands may not wrap: when a command does not fit before the end, fill the rest with
  `MI_NOOP` and continue at offset 0.
- TAIL must always be qword aligned: pad with one `MI_NOOP` when an odd number of dwords was written.
- Never let TAIL reach HEAD: the hardware treats HEAD == TAIL as empty. The reference also keeps TAIL at least one cache line (64 bytes)
  behind HEAD, because a tail in the same cache line as the head can stall the streamer.
- Free space = `(HEAD - TAIL - 64) mod ring_size`, using the driver's own record of the head (from completed requests) and reading the
  HEAD register only when that is not enough.
- Writing TAIL starts execution. HEAD's upper bits (31:21) count wraps and are masked off when comparing.

### 10.4 A request on the render ring

Emit into the ring, in this order:

1. **Invalidating flush** (texture/state caches may hold stale data from another client), always, at the start of every request:
   - `MI_FLUSH` with bit 1 (invalidate) and, on G4X/ILK, bit 5 (invalidate indirect state pointers), i.e. 0x02000002 or 0x02000022;
   - `PIPE_CONTROL` (0x7A004002: post-sync "write immediate") with dword 1 = scratch address | 4 (global GTT), immediates 0, 0;
   - twelve plain `MI_FLUSH` commands (0x02000000; only a delay, so that the invalidate has taken effect before the batch runs);
   - the same `PIPE_CONTROL` again;
   - `MI_FLUSH` with the same flags as the first.
   The scratch address is a dedicated 4 KiB GGTT buffer that nobody reads (the reference writes to its offset 0).
2. **Context switch** (see 10.5), render ring only, for every request whose context has an image. The reference emits it on every
   such request, even when the same context ran last, rather than tracking which image the hardware holds.
3. **Batch start**: `MI_BATCH_BUFFER_START` (0x18800180), batch GGTT address.
4. **Breadcrumb**:
   - `MI_FLUSH`, so that everything the batch rendered reaches memory;
   - N times `MI_STORE_DWORD_INDEX`, offset 0x200 (status page dword 0x80, a scratch slot), value = sequence number; N = 16 on
     965G/965GM/G4X, 8 on ILK. These dummy stores give the flush time to complete before the real one;
   - 8 times `MI_STORE_DWORD_INDEX`, offset 0x100 (status page dword 0x40), value = sequence number;
   - `MI_USER_INTERRUPT`.
   The repetition makes sure the CPU sees the sequence number in the status page before, not after, the interrupt arrives (a missed
   wake-up race seen on these chips).
5. Pad to a qword and write TAIL.

Completion is detected by reading status page dword 0x40 and comparing with the request's sequence number (wrap-safe signed compare).

On the video ring (G4X/ILK) the flush is `MI_FLUSH`, `MI_NOOP` and the rest is the same.

A batch ends with `MI_BATCH_BUFFER_END`; pad the batch with `MI_NOOP` to a multiple of 8 bytes. Batches nest one level through
`MI_BATCH_BUFFER_START` inside a batch (chaining to a continuation buffer).

### 10.5 Logical contexts

The hardware can save and restore the render state (all pipelined state pointers, URB allocation, base addresses, the binding table
pointers, drawing rectangle and so on) in a context image. Its size is `(CXT_SIZE + 1) * 64` bytes, rounded up to a page; the image is
an ordinary GGTT-bound object. The driver never reads or writes inside it, but the PRM documents its layout for the 965 and 4-series:
it is a command stream (`MI_LOAD_REGISTER_IMM` of the mode registers and statistics counters, then the non-pipelined and pipelined
state commands, all 17 vertex buffers and 18 vertex elements) that the hardware executes on restore. The full layout, the values for a
new context and the power context are in [Gen4Gen5.Context.md](Gen4Gen5.Context.md); no layout is published for Ironlake. If the size reads as zero, or the driver chooses not to use contexts, every
batch must emit all state it depends on.

Switch sequence:

1. On ILK: `MI_SUSPEND_FLUSH` with bit 0 set (0x05800001).
2. `MI_NOOP`, `MI_SET_CONTEXT`, `image_address | flags`, `MI_NOOP`, where `flags` = 0x100 (GTT address) | 0x8 (save extended state)
   | either 0x4 (restore extended state) when the image already holds valid state, or 0x1 (restore inhibit) the first time an image is
   used. Never both 0x4 and 0x1. With restore inhibit the state current at that moment becomes the new context's state and is saved
   into it at the next switch away.
3. On ILK: `MI_SUSPEND_FLUSH` with bit 0 clear (0x05800000).

After a reset (or resume) the driver marks the image of every context whose state may be damaged as invalid, so that its next switch
uses restore inhibit: the context starts from the current hardware state and its user-mode driver must re-emit all state (it learns
of this through the reset notification of section 17).

The switch path also supports a forced restore of an image the hardware believes is already loaded: before the real switch, in the
same sequence, `MI_SET_CONTEXT` to the driver's own default context image with flags 0x100 | 0x1 and an `MI_NOOP`, then the normal
`MI_SET_CONTEXT` and its `MI_NOOP`; the ILK suspend-flush brackets enclose both. The current reference has this path but no caller
uses it, because it switches on every request anyway (10.4).

Not saved in the context on any Gen4 chip (965G, 965GM, G45, GM45; with the ECOSKPD workaround of 7.5): the constant buffer. The
reference user-mode driver re-emits `CONSTANT_BUFFER` at the start of each batch that draws on every chip of this document, and treats
all state as lost at each new batch unless the kernel reports context support.

### 10.6 Hang detection and recovery

A ring is hung when ACTHD stops changing while requests are outstanding. Before reset, capture IPEIR_I965, IPEHR_I965, INSTDONE_I965,
INSTDONE1, INSTPS, ACTHD, BBADDR, EIR, PGTBL_ER and the ring's HEAD/TAIL/CTL for diagnosis. If CTL bit 11 (RING_WAIT) is set the ring
is stuck in `MI_WAIT_FOR_EVENT` for an event that will not come; write CTL back with bit 11 set: the PRM defines a write of 1 as
clearing the bit, ending the wait and returning the ring to arbitration, so the ring continues without a reset (Ironlake PRM Vol. 1
Part 4 1.1.5; G45 PRM Vol. 1a 8.5 RING_BUFFER_CONTROL says the same). The G45 PRM Vol. 1b 5.3.7.2 and the 965 PRM describe the same
cancel as clearing the bit while also setting an RB-wait write-enable bit, which no register table defines; writing
the CTL value read back (bit 11 = 1, all other fields unchanged) satisfies the register tables' rule. The current mainline only reports the bit, so this
recovery is documented but not exercised by any reference driver (hardware test, section 19). Otherwise reset
(section 15), then run 7.3 and 7.5 again, set HEAD past the guilty request, and mark the guilty context's image invalid (10.5).

## 11. Rendering and compute state

There is no compute pipeline. This section describes the 3D pipeline; every structure and command named here has its bit layout in
[Gen4Gen5.Commands.md](Gen4Gen5.Commands.md).

### 11.1 Pointers and base addresses

`STATE_BASE_ADDRESS` sets bases that later pointers are relative to. Each base has a "modify enable" bit (bit 0 of its dword); a dword
without it leaves the base unchanged.

| Base | Used by | Reference setting |
|---|---|---|
| General state | Unit state pointers in `3DSTATE_PIPELINED_POINTERS`, pointers inside unit states (viewport, sampler, scratch), `CONSTANT_BUFFER` address when its valid bit says relative | 0 (so those pointers are absolute GGTT addresses) |
| Surface state | Binding table pointers and the surface state offsets inside binding tables | Start of the batch's state buffer |
| Indirect object | Media objects | 0 |
| Instruction (ILK only) | Kernel start pointers in unit states | Start of the program cache buffer |
| General state upper bound | Access check | 0xFFFFF000 with modify enable |
| Indirect object upper bound, instruction upper bound (ILK) | Access check | 0 with modify enable (no bound) |

On 965G/965GM and G4X there is no instruction base: kernel start pointers are relative to general state base, i.e. absolute GGTT
addresses with the reference setting. On ILK they are offsets from the instruction base. Kernel pointers are 64-byte aligned; the low
bits of the dword hold other fields (GRF register count).

After `STATE_BASE_ADDRESS`, re-emit `3DSTATE_PIPELINED_POINTERS`, `3DSTATE_BINDING_TABLE_POINTERS` and `CONSTANT_BUFFER`: the hardware
latches the resolved addresses, not the offsets. No flush is needed before `STATE_BASE_ADDRESS` on these generations.

`3DSTATE_PIPELINED_POINTERS` (7 dwords): pointers to VS_STATE, GS_STATE (bit 0 = GS enable), CLIP_STATE (bit 0 = clip enable),
SF_STATE, WM_STATE, COLOR_CALC_STATE, all 32-byte aligned. On ILK emit an `MI_FLUSH` immediately before it (the hardware mishandles a
change of the clip unit's maximum thread count otherwise).

`3DSTATE_BINDING_TABLE_POINTERS` (6 dwords): binding table offsets for VS, GS, CLIP, SF, PS. Only the VS and PS tables are used; the
others are 0.

### 11.2 Start of a batch

Once per batch, before any drawing state:

1. `MI_FLUSH`.
2. `PIPELINE_SELECT` with pipeline = 3D (0).
3. `STATE_SIP` with 0 (system instruction pointer; no exception handler).
4. On G4X/ILK: `3DSTATE_AA_LINE_PARAMETERS` with all fields 0.
5. `3DSTATE_POLY_STIPPLE_OFFSET` with 0, 0.
6. `STATE_BASE_ADDRESS` (11.1).
7. `3DSTATE_VF_STATISTICS` with the enable bit set if statistics counters are wanted.

### 11.3 Vertex entries and the URB

A vertex in the URB (a "VUE") is a sequence of 128-bit slots (four 32-bit components each):

| Slot | Content |
|---|---|
| 0 | Header (4 dwords), written entirely by the VS kernel. Dwords 0 to 2: 0. Dword 3: bits 18:8 point size as unsigned fixed point 8.3 (size * 8, i.e. the float size * 2048 masked to bits 18:8; 0 when the VS writes no point size); bits 3:0 the "outside" flags of user clip planes 0 to 3 and bits 7:4 those of planes 4 to 7 (flag set when that clip distance is negative); bit 6 also serves the 965G/965GM negative-W erratum below |
| 1 | Position in normalised device coordinates (x/w, y/w, z/w, 1/w), written by the VS kernel |
| 2 | Clip-space position (x, y, z, w) |
| 3.. | Other varyings: first the front colour 0, back colour 0, front colour 1, back colour 1 (those present), then the other fixed varyings (fog, texture coordinates, ...) and the generic ones, in the order the kernels agree on |

Negative-W erratum (965G/965GM only, not G4X/ILK): the clipper mishandles vertices whose 1/w is negative. The VS kernel therefore sets
header dword 3 bit 6 and writes 0 to all four NDC components when the NDC w component is negative, and `CLIP_STATE` enables bit 6 of
the user-clip flags (11.8), so the clip kernel treats such vertices as outside a plane and clips them itself.

Ironlake's native header is longer (20 dwords), but it accepts this layout, which the reference uses on all three generations. The VS
kernel must compute and store the NDC position itself (the hardware does not do the perspective divide before the clipper).

The URB is addressed in rows of 512 bits (64 bytes). Entry sizes are in rows; four VUE slots fit in one row. Read offsets and lengths
in unit states are in units of 256 bits (two slots).

The driver divides the URB among five users, in this fixed order of increasing address: VS entries, GS entries, CLIP entries, SF
entries, CS (constant) entries.

| Section | Entry size | Min entries | Preferred entries | Min size (rows) | Max size (rows) |
|---|---|---|---|---|---|
| VS | `vsize` | 16 | 32 (64 on G4X, 128 on ILK) | 1 | 5 |
| GS | `vsize` | 4 | 8 | 1 | 5 |
| CLIP | `vsize` | 5 | 10 | 1 | 5 |
| SF | `sfsize` | 1 | 8 (48 on ILK) | 1 | 12 |
| CS | `csize` | 1 | 4 | 1 | 32 |

`vsize` = rows needed for the VS output VUE (slots / 4, rounded up), at least 1; `sfsize` = rows of the SF kernel's output (attribute
setup coefficients), at least 1; `csize` = rows of the constant buffer (11.4).

Algorithm:

1. Try the preferred (larger) counts for the chip. Compute:
   `gs_start = nr_vs * vsize`, `clip_start = gs_start + nr_gs * vsize`, `sf_start = clip_start + nr_clip * vsize`,
   `cs_start = sf_start + nr_sf * sfsize`. The layout fits if `cs_start + nr_cs * csize <= urb_size`.
2. If it does not fit, use the table's preferred counts; if that does not fit either, the minimum counts. If even that fails the state
   cannot be drawn.
3. Emit `URB_FENCE` (3 dwords) with all six reallocate bits set (VS, GS, CLIP, SF, VFE, CS; both crocus and mesa-amber set the
   VFE one too, leaving the VFE fence 0) and: VS fence = `gs_start`, GS fence = `clip_start`, CLIP fence =
   `sf_start`, SF fence = `cs_start`, CS fence = `urb_size`. Each fence is the end (exclusive) of its section.
4. Emit `CS_URB_STATE`: number of entries = `nr_cs`, entry allocation size = `csize - 1`.
5. Re-emit `CONSTANT_BUFFER`.

**Erratum:** the three dwords of `URB_FENCE` must not cross a 64-byte boundary of the batch. With `d` = the command's dword offset in
the batch modulo 16: if `d > 13` the command would cross, so pad with `MI_NOOP` to the next multiple of 16 dwords first. The original
Mesa driver (mesa-amber `src/mesa/drivers/dri/i965/brw_urb.c`) pads for `d > 12`, one dword early, and its count is in dwords: its
`USED_BATCH` (`brw_batch.h`) is the difference of two `uint32_t` pointers (declared in `brw_context.h`). The current reference code applies the same test to
the batch's *byte* count (`src/gallium/drivers/crocus/crocus_state.c`, `crocus_batch_bytes_used`), where it can only fire at a few
byte offsets and does not implement the rule; implement it in dwords, with the older driver's `> 12` for margin. No PRM text for the
erratum was found in the 965, G45 or Ironlake volumes; the hardware test is in section 19.

The URB allocation depends on the pipelined pointers: emit `3DSTATE_PIPELINED_POINTERS` first, then `URB_FENCE`, `CS_URB_STATE`,
`CONSTANT_BUFFER`. Every unit state repeats its own entry count and entry size, and these must agree with the fences.

### 11.4 Constant buffer (CURBE)

One buffer holds the push constants of all stages. It is built from 512-bit units (16 floats), at most 32 units in total, in this
order:

1. WM (pixel kernel) constants: `ceil(n_fs_floats / 16)` units.
2. Clip planes: present when user clip planes are enabled. Six fixed planes followed by the user planes, each 4 floats:
   (0, 0, -1, 1), (0, 0, 1, 1), (0, -1, 0, 1), (0, 1, 0, 1), (-1, 0, 0, 1), (1, 0, 0, 1). Size `ceil((6 + n_user) * 4 / 16)` units.
3. VS constants: `ceil(n_vs_floats / 16)` units, **at least 1** even if the kernel uses none: the VS stage hangs on these chips when it
   has no constant read.

`csize` is the total. Upload the data to a 64-byte aligned location and emit `CONSTANT_BUFFER` (2 dwords): valid bit set, buffer
length = total units - 1 in the low bits of dword 1, address in the upper bits. If no buffer was uploaded, emit it with the valid bit
clear and the other fields 0.

Each unit state then declares which part it wants delivered to its threads: "Constant URB entry read offset" = start unit * 2 and
"read length" = units * 2 (both in 256-bit units). The constants appear in the thread's registers after the fixed payload, starting at
the "dispatch GRF start register for URB data".

Workaround (965G/965GM only): after `CONSTANT_BUFFER`, if the pixel kernel reads the source depth, emit one non-pipelined state command
(the reference uses `3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP` with a clamp of 0, not the current value; the real value is re-emitted with the
next state change that needs it); otherwise the GPU can hang.

### 11.5 Vertex fetch

`3DSTATE_VERTEX_BUFFERS`: header then 4 dwords per buffer (`VERTEX_BUFFER_STATE`): buffer index, access type (0 per vertex, 1 per
instance), pitch in bytes; start address; end address = address of the **last valid byte** (the hardware bounds-checks against it);
instance step rate. The hardware has 17 vertex buffers (index 0..16) and 18 vertex elements: the Ironlake PRM (Vol. 2 Part 1, vertex
fetch) gives the index range [0,16] and "up to 18 vertex elements", and the G45 PRM context layout saves exactly 17 buffers and 18
elements ([Gen4Gen5.Context.md](Gen4Gen5.Context.md)). The reference uses at most 16 application buffers plus two internal ones. On
Ironlake an index outside [0, max index] and an element that reaches past the buffer's end address read as 0 (PRM).

`3DSTATE_VERTEX_ELEMENTS`: header then 2 dwords per element (`VERTEX_ELEMENT_STATE`): buffer index, valid bit, source format (codes in
[Gen4Gen5.Formats.md](Gen4Gen5.Formats.md), column VB), source offset; then four component controls and the destination offset in the
VUE in dwords (element *i* goes to offset 4*i). Component controls: 0 no store, 1 store source, 2 store 0, 3 store 1.0 (float), 4 store
1 (integer), 5 store vertex ID, 6 store instance ID (`3D_Vertex_Component_Control` in the companion). Rules used by the reference:

- Missing components are filled with 0, 0, 0, 1 (float 1.0, or integer 1 for integer formats).
- With no attributes at all, emit one element with format R32G32B32A32_FLOAT and controls 0, 0, 0, 1.0.
- Formats the fetcher cannot convert (10-10-10-2 scaled/normalised/integer variants, three-component 8- and 16-bit integer formats) are
  fetched as the nearest raw integer format and fixed up by the VS kernel.
- Vertex ID and instance ID are delivered by an extra element whose components 2 and 3 use controls 5 and 6; base vertex and base
  instance come from a small driver-made vertex buffer.
- The edge flag, when used, must be the **last** element, with control "store source" on component 0 and 0 on the others; the element's
  edge-flag-enable bit is set.

`3DSTATE_INDEX_BUFFER` (3 dwords): cut-index enable, index format (0 byte, 1 word, 2 dword, i.e. index size / 2), start address, end
address = last valid byte.

`3DPRIMITIVE` (6 dwords): topology and access type (sequential or random = indexed) in the header; vertex count per instance; start
vertex (or first index); instance count (at least 1); start instance; base vertex. Topology codes are in the companion
(`3D_Prim_Topo_Type`). The hardware rasterises points, lines, triangles and rectangle lists natively; for quads, quad strips and
polygons, and for line loops, either convert on the CPU or enable the GS stage with a decomposing kernel (11.7). Shortcuts the reference
takes when fill mode is solid and shading is smooth: a quad strip is drawn as a triangle strip, a single quad as a triangle fan. When
converting, drop dangling vertices first (count not a multiple of 4, or odd count in a strip).

### 11.6 VS stage

`VS_STATE` fields to fill:

| Field | Value |
|---|---|
| Kernel start pointer, GRF register count | Kernel address; count = `ceil(total_grf / 16) - 1` |
| Floating point mode | Alternate (non-IEEE) |
| Single program flow | Set on ILK (the reference forces it); per kernel otherwise |
| Binding table entry count, sampler count, sampler state pointer | Pointer for kernels that sample. The counts only drive prefetching and may be 0 (the reference leaves the sampler count 0) |
| Dispatch GRF start register for URB data | First register of the pushed constants (1 for vec4 kernels) |
| Vertex URB entry read offset / length | 0 / attribute slots, in 256-bit units |
| Constant URB entry read offset / length | From 11.4 |
| Number of URB entries | `nr_vs`; on ILK the field is in units of 4 entries: `nr_vs >> 2` |
| URB entry allocation size | `vsize - 1` |
| Maximum number of threads | `clamp(nr_vs / 2, 1, chip max) - 1` |
| Statistics enable, vertex cache disable, function enable | As needed; function enable set |

The thread count must not exceed half the URB entries: each thread holds an input and an output handle.

### 11.7 GS stage

Optional. The reference enables it only for a driver-made kernel that turns quads, quad strips and (with flat shading or unfilled
polygons) polygons and line loops into triangles or lines with the right provoking vertex and edge flags. `GS_STATE`: kernel pointer,
single program flow, dispatch GRF start 1, vertex URB read length = VUE slots / 2, `nr_gs` entries of `vsize - 1`, maximum threads 2 if
`nr_gs >= 8` else 1 (field holds the count minus 1), alternate floating point mode, rendering enabled, maximum viewport index 0. The
enable is bit 0 of the GS pointer in `3DSTATE_PIPELINED_POINTERS`.

GS thread payload (G45 PRM Vol. 2 5.4.2; the same R0 layout serves the clip kernel, 11.8):

| Register | Bits | Content |
|---|---|---|
| R0.0 | 22:16 | Handle ID (links the thread to its FF-unit entry; pass back unchanged) |
| R0.0 | 8:0 | URB return handle: the first output VUE handle pre-allocated for the thread |
| R0.2 | 9 | Edge indicator 1: for POLYGON objects, edge V2 to V0 is an outside edge (last or only triangle of the polygon) |
| R0.2 | 8 | Edge indicator 0: for POLYGON objects, edge V0 to V1 is an outside edge (first or only triangle) |
| R0.2 | 4:0 | Primitive topology of the object; the GS unit may report TRISTRIP_REV for odd triangles of a strip |
| R0.3 | 31:5 | Sampler state pointer (general-state offset) |
| R0.3 | 3:0 | Per-thread scratch size code (informational) |
| R0.4 | 31:5 | Binding table pointer (surface-state offset) |
| R0.5 | 31:10 | Scratch space pointer (general-state offset, 1 KiB aligned) |
| R0.5 | 0 | FFTID (mainline Mesa reads bits 7:0 of R0.5 for it, `elk_compile_ff_gs.c`) |
| R0.6 | 23:0 | Thread ID (debug) |
| R0.7 | 31 | Snapshot flag (debug) |
| R1.. | | Constants, if the GS state asks for any (constant read length) |
| then | | Vertex data of up to 6 vertices, each `vertex URB read length` registers, back to back from vertex 0 |

The kernel allocates further output VUEs with URB write messages that carry "allocate", and marks primitive start/end and the output
topology in the URB write header dword 2 (encoding in [ExecutionUnitIsa.md](ExecutionUnitIsa.md) 11.11.4). A GS or clip thread may
hold at most `min(16, nr_entries)` un-completed handles in single-thread mode, `nr_entries / 2` in dual-thread mode (G45 PRM 6.8.1).
On ILK the kernel must first obtain its output handle with an FF_SYNC message (also in ExecutionUnitIsa.md 11.11.4). Kernel details:
`src/intel/compiler/elk/elk_compile_ff_gs.c`.

### 11.8 Clip stage

The fixed function computes clip flags per vertex (from the clip-space position against the view volume, guard band and user planes),
trivially accepts or rejects, and passes everything else to the **clip kernel**.

`CLIP_STATE` fields:

| Field | Value |
|---|---|
| Kernel start pointer, GRF count | Clip kernel |
| Floating point mode, single program flow | Alternate, set |
| Dispatch GRF start | 1 |
| Vertex URB read offset / length | 0 / VUE size in 256-bit units |
| Constant URB read offset / length | The clip-plane part of the CURBE (11.4) |
| Number of URB entries, allocation size | `nr_clip`, `vsize - 1` |
| Maximum threads | If `nr_clip >= 10`: 16 on ILK (of which only 2 can write output vertices at a time), 2 otherwise; else 1 (and `nr_clip` must then be at least 5). The entry count must be even when more than one thread is used (each thread gets half). Field holds the count minus 1 |
| Clip mode | 0 normal, 1 clip all, 2 clip non-rejected, 3 reject all, 4 accept all, 5 kernel clip. The reference takes it from the clip-kernel compile: "reject all" for rasteriser discard; "clip non-rejected"/"kernel clip" when the kernel must see every primitive (unfilled polygons, user planes, flat shading fix-ups) |
| User clip distance flags | G4X/ILK: bit mask of the enabled user planes. 965G/965GM: `(enabled planes & 0x3F) | 0x40`: only six user planes, and bit 6 is the negative-W erratum flag of 11.3. "User clip flags must-clip" set on all |
| Negative W clip test enable | Set on G45/GM45 (the field exists only there) |
| Guard band clip test, viewport XY clip test | Both enabled |
| Viewport Z clip test | Enabled when near or far depth clipping is on (off for depth clamp) |
| API mode | OpenGL (z from -w to w) or Direct3D (z from 0 to w) |
| Vertex position space | NDC |
| Screen-space viewport extents | X: -1 to 1, Y: -1 to 1 (four floats) |
| Clipper viewport state pointer | Address of a `CLIP_VIEWPORT` (guard band: xmin, xmax, ymin, ymax in NDC units) |

Guard band (`src/intel/common/intel_guardband.h`): the rasteriser handles a 16384-pixel-wide screen-space square. With the viewport
scale `m00`, `m11` and translation `m30`, `m31` and the framebuffer rectangle (0..W, 0..H):

1. `x0 = min(0, m30 + m00, m30 - m00)`, `x1 = max(W, m30 + m00, m30 - m00)`; the same for y with `m31`, `m11`, `H`.
2. Centre `cx = (x0 + x1) / 2`, `cy = (y0 + y1) / 2`.
3. `xmin = (cx - 8192 - m30) / m00`, `xmax = (cx + 8192 - m30) / m00`; for y compute `(cy - 8192 - m31) / m11` and
   `(cy + 8192 - m31) / m11` and take the smaller as ymin and the larger as ymax (the y scale is negative for a flipped viewport).

If `m00` or `m11` is 0 (degenerate viewport), all four guard-band values are 0. 8192 is half the 16384-pixel limit that applies to all
generations up to Gen6.

The clip kernel's payload (G45 PRM Vol. 2 6.7.2): R0 as for the GS (11.7: handle ID and return handle in R0.0, binding table, scratch,
FFTID, thread ID; R0.3 has only the scratch size, no sampler pointer), except R0.2, which carries the object's outcodes, each the OR
over its vertices:

| R0.2 bit | Meaning |
|---|---|
| 31, 30, 29, 28, 27, 26 | Viewport X min, X max, Y min, Y max, Z min, Z max |
| 25, 24, 23, 22 | Guard band X min, X max, Y min, Y max |
| 21 to 14 | User clip planes 7 down to 0 (bit 14 = plane 0). Erratum (965G before E0, 965GM B): bit 21 is instead the OR of the negative-W outcodes |
| 13 | BAD (a vertex is invalid; the viewport and guard-band outcodes are then undefined) |
| 12 | Negative W (GM45 and later; reserved before) |
| 9, 8 | Edge indicators as in the GS payload |
| 4:0 | Primitive topology, adjacency removed; TRISTRIP may be reported as TRISTRIP_REV |

Erratum (965G before E0, 965GM A): all viewport and guard-band outcodes are undefined when any vertex has a negative 1/W. Then come
the constants (the CURBE clip planes, if the state reads any), then the VUE data of up to 3 vertices, `vertex URB read length`
registers each, back to back. It clips against the planes whose flags are set, interpolates all varyings (perspective-correct or not as each
requires), re-computes NDC position, and emits the result as a fan or line with URB writes. It also performs the flat-shading colour
copy, two-sided polygon mode decomposition (unfilled triangles into lines or points, with edge flags) and polygon offset selection for
unfilled modes. Source: `elk_compile_clip.c`, `elk_clip_tri.c`, `elk_clip_line.c`, `elk_clip_point.c`, `elk_clip_unfilled.c`.

### 11.9 Strips-and-fans (SF) stage

The fixed function assembles the object, culls, applies the viewport transform and scissor, and computes the determinant and edge
deltas. A **setup kernel** must turn the per-vertex varyings into plane equations for the windower.

`SF_STATE` fields:

| Field | Value |
|---|---|
| Kernel start pointer, GRF count, floating point mode | Setup kernel, alternate |
| Dispatch GRF start | 3 |
| Vertex URB entry read offset | 1 (skips the header and NDC slots: reading starts at the clip-space position slot) |
| Vertex URB entry read length | Slots after that, in 256-bit units |
| Number of URB entries, allocation size | `nr_sf`, `sfsize - 1` |
| Maximum threads | `min(nr_sf, 48 on ILK / 24 otherwise) - 1` |
| SF viewport state pointer | Address of an `SF_VIEWPORT` |
| Viewport transform enable | Set |
| Front winding, cull mode | Cull mode codes: 0 both, 1 none, 2 front, 3 back |
| Scissor rectangle enable | Set; the rectangle is in the `SF_VIEWPORT` |
| Destination origin bias | 0.5, 0.5 (pixel centres at half integers) |
| Point rasterisation rule | Upper right |
| Line width | Pixels, unsigned fixed point 3.1. Non-smooth lines: round the width to an integer. Smooth lines narrower than 1.5: use 1.5 (a 1-pixel anti-aliased line comes out as garbage) |
| Anti-aliasing enable, end-cap AA region width, last pixel enable | AA = smooth lines; end-cap region 1.0 pixel for smooth lines, else 0.5 pixel; last pixel from the API state |
| AA line distance mode | G4X/ILK: "true" distance (the field does not exist on 965G/GM) |
| Point width, point width source | Unsigned fixed point 8.3; source 0 = VUE header (per-vertex point size), 1 = state |
| Provoking vertex selects | Last-vertex convention: triangle list/strip 2, fan 2, line 1. First-vertex convention: triangle list/strip 0, fan 1, line 0 |
| Sprite point enable | For point sprites |

`SF_VIEWPORT`: the viewport matrix elements m00 (x scale), m11 (y scale), m22 (z scale), m30 (x translate), m31 (y translate), m32
(z translate), followed by the scissor rectangle (inclusive min and max x and y, 16 bits each; layout `SCISSOR_RECT` in the companion).

Setup kernel payload (cross-checked between the compiler, `elk_compile_sf.c`, and the G45 PRM Vol. 2 section 7.5.2): R0 header; R1.0
bit 17 back-facing, bit 16 sprite-point enable (copied from `SF_STATE`), bits 15:0 the topology's primitive type; R1.1 the provoking
vertex (0..2, after reordering); R1.2 the determinant; R1.3 dX0 = X1 - X0; R1.4 dX2 = X2 - X0; R1.5 dY0 = Y1 - Y0; R1.6 dY2 = Y2 - Y0;
R1.7 reserved; R2.0 to R2.5: z0, 1/w0, z1, 1/w1, z2, 1/w2; from R3 the CURBE constants if the SF state asks for any, then the vertex
data, `read_length` registers per vertex (V1 absent for points, V2 only for triangles and rectangles). For each pair of varying slots the kernel computes, per component, with
`inv_det = 1 / det`, `a10 = a1 - a0`, `a20 = a2 - a0`:

- for perspective-correct varyings, first multiply each vertex's value by its 1/w;
- `dA/dx = (a10 * dy2 - a20 * dy0) * inv_det`;
- `dA/dy = (a20 * dx0 - a10 * dx2) * inv_det`;
- start value `A0 = a0`;
- flat-shaded varyings copy the provoking vertex's value to the others first; constant ones give zero gradients.

It writes them with a URB write message of four registers (header, Cx, Cy, C0) per slot pair at URB offset `4 * i`, with the
"transpose" swizzle (2), setting end-of-thread and complete on the last write. Lines and points use the same output layout with the
appropriate gradients (points: zero gradients, or sprite coordinate gradients). Source: `elk_compile_sf.c`.

### 11.10 Windower (WM) and pixel kernels

`WM_STATE` fields:

| Field | Value |
|---|---|
| Kernel start pointer 0, GRF count 0 | The pixel kernel. 965/G4X: one kernel slot (slot 0). The hardware would accept one program for several widths with a jump table at its start; the reference never does that and compiles exactly one width, the widest that succeeded (SIMD32, else SIMD16, else SIMD8), so exactly one dispatch enable is set. ILK: three slots, each with its own start pointer and GRF count, filled by the rule below |
| 8 / 16 / 32 pixel dispatch enable | Which kernel variants exist |
| Dispatch GRF start for constant/setup data | First register of the pushed constants. Only one field (slot 0) on these chips: when there is no SIMD8 kernel it holds the SIMD16 (or SIMD32) kernel's value |
| Constant URB read offset / length | The WM part of the CURBE |
| Setup URB entry read offset / length | 0 / `number_of_varying_slots * 2` |
| Binding table entry count, sampler count, sampler state pointer | As for the VS; the entry count is the binding table size in bytes / 4 |
| Maximum threads | Chip maximum minus 1 (32, 50, 72) |
| Thread dispatch enable | Set when the kernel has any effect: a writeable render target, depth write, discard, or computed depth |
| Early depth test enable | Set |
| Pixel shader kills pixel | Kernel discards or alpha test/alpha-to-coverage is on |
| Pixel shader computed depth, uses source depth, uses source W | Per kernel |
| Depth coefficient URB read offset | 1 |
| Global depth offset enable, constant, scale | Polygon offset: constant = `units * 2`, scale = factor |
| Line stipple enable, polygon stipple enable | From state |
| Line anti-aliasing region width, end-cap region width | Always 0.5 pixel and 1.0 pixel respectively (Gen6 later swaps them) |
| Statistics enable | Set only while an occlusion query runs and statistics are enabled: the PS depth counter only counts with it |
| Per-thread scratch space, scratch base pointer | Size code = `log2(bytes) - 10` (1 KiB = 0) for power-of-two sizes; pointer to scratch memory of `size * max_threads` |
| Floating point mode | Alternate only if the kernel was compiled for it; IEEE otherwise |

ILK kernel slots (the hardware's "variable pixel dispatch" mapping): slot 0 = the SIMD8 kernel if enabled, else the SIMD16 kernel if
SIMD16 is the only one, else the SIMD32 kernel if that is the only one; slot 1 = the SIMD32 kernel when SIMD32 and at least one other
width are enabled; slot 2 = the SIMD16 kernel when SIMD16 and at least one other width are enabled. A slot that the rule leaves empty
is 0. Each start pointer is the program base plus the offset of that width's code.

Statistics must be toggled together with a `COLOR_CALC_STATE` re-emit when an occlusion query starts or stops.

Related commands:

- `3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP` (2 dwords): float clamp for polygon offset.
- `3DSTATE_POLY_STIPPLE_PATTERN` (33 dwords): 32 rows of 32 bits; `3DSTATE_POLY_STIPPLE_OFFSET`: x, y offsets.
- `3DSTATE_LINE_STIPPLE` (3 dwords): 16-bit pattern, repeat count (9 bits), and the inverse repeat count `1 / repeat` as unsigned
  fixed point 1.13. With stippling off the reference emits it with all fields 0.
- `3DSTATE_DRAWING_RECTANGLE` (4 dwords): min x/y = 0, max x/y = framebuffer size - 1, origin 0.
- `3DSTATE_AA_LINE_PARAMETERS` (G4X/ILK): slope and bias for line coverage; zeros give the default.

### 11.11 Colour calculator

`COLOR_CALC_STATE` (64-byte aligned) holds: stencil enable, functions, operations, masks and reference values for front and back
faces, double-sided stencil enable, stencil write enable; depth test enable, function and write enable; alpha test enable, function and
reference (the reference always uses the FLOAT32 reference format); logic op enable and function; dither enable; the blend equation and
factors for colour and alpha, and "independent alpha blend" enable; the pointer to a `CC_VIEWPORT` (minimum and maximum depth, two
floats); statistics enable.

Facts:

- There is **one** blend function for all render targets. Per-target blend *enable* and the per-channel write-disable bits are in each
  render target's `RENDER_SURFACE_STATE` (11.12). The independent-alpha flag is needed in both places.
- Stencil write enable should be set only if a write mask is nonzero for an enabled face.
- Alpha test applies to render target 0's alpha; with more than one colour buffer the reference does the test in the kernel instead.
- Logic ops work only on normalised (UNORM) targets.
- `3DSTATE_CONSTANT_COLOR` (5 dwords) sets the blend constant colour as four floats.
- Dual-source blending (G4X and ILK only): the kernel sends two colours. If such a kernel is bound while blending is disabled, the
  hardware misbehaves: enable blending on target 0 with function ADD and factors ONE, ZERO instead.
- Compare function codes: 0 always, 1 never, 2 less, 3 equal, 4 less-or-equal, 5 greater, 6 not-equal, 7 greater-or-equal. Sampler
  shadow functions use the inverted sense table (`3D_Prefilter_Operation`).

### 11.12 Surfaces and binding tables

A binding table is an array of 32-bit entries, each the offset of a `RENDER_SURFACE_STATE` from the surface state base. Kernels name
surfaces by binding table index in their sampler and data-port messages. The pixel table's layout is the driver's choice; the reference
puts render targets first (index = draw buffer number; a null surface when there are none), then textures, then constant and other
buffers. Up to 8 render targets.

`RENDER_SURFACE_STATE` is 5 dwords on 965G/965GM and 6 on G4X/ILK (the sixth adds X and Y offsets into the surface: X in multiples of
4 pixels, Y in multiples of 2). Fields:

| Field | Value |
|---|---|
| Surface type | 0 1D, 1 2D, 2 3D, 3 cube, 4 buffer, 7 null |
| Surface format | Code from [Gen4Gen5.Formats.md](Gen4Gen5.Formats.md) |
| Width, height | Size of level 0 minus 1 |
| Depth | 3D: depth - 1. 1D/2D arrays: layers - 1. Cube: `layers / 6 - 1` |
| Minimum array element, render target view extent | First layer and layer count - 1 for render targets |
| MIP count / LOD | Render target: the level to render to. Texture: number of levels - 1 |
| Surface minimum LOD | Texture: base level |
| Pitch | Bytes per row minus 1 |
| Tiled surface, tile walk | Tiled bit; walk 0 = X-major (X tiling), 1 = Y-major (Y tiling) |
| Base address | GGTT address of the surface (page aligned for tiled surfaces) |
| Cube face enables | All six set for cube textures |
| Colour blend enable | Per-target blend enable |
| Channel write disables | Alpha, red, green, blue write-disable bits (set = channel not written) |
| Colour buffer blend "independent alpha" | Mirrors the colour calculator flag |
| Vertical line stride, offset | For interlaced media; 0 |
| Data return format, mip layout mode | Float32 legacy / mip layout below (0) |

Rules:

- **Cube maps on 965/G4X and single slices of 3D textures** (for rendering, and for sampling a cube on these chips through the
  reference's path) are presented as a plain 2D surface that covers just one image: compute the image's x, y offset inside the texture
  (9.3), move the base address to the containing tile, and put the remaining intra-tile offset in the X/Y offset fields (G4X, ILK;
  X in units of 4 pixels, 7 bits; Y in units of 2 rows, 4 bits).
- **965G/965GM cannot render to an image that does not start on a tile boundary** (they have no offset fields). When the wanted level
  or layer has a nonzero intra-tile offset, render to a temporary single-level 2D surface and copy to and from the real texture around
  the draw. The same applies to the depth buffer.
- **Null surface**: type 7, format R32_UINT (0x0D7), tiled bit set, width, height and depth of the framebuffer (minus 1). Used for
  render target slots without a buffer and for unbound textures.
- **Buffer surfaces** (constant buffers read by the data port, texture buffers): type 4; the element count minus 1 is split over the
  width field (bits 6:0), height field (bits 19:7) and depth field (bits 26:20); pitch = element size - 1.
- 1D textures need the sampler's T address mode set to wrap.

Texture format restrictions on 965G, 965GM, G45 and GM45 (all Gen4; Ironlake lifts them): the 32-bit-per-channel float formats
(R32G32B32A32_FLOAT, R32G32B32_FLOAT, R32G32_FLOAT, R32_FLOAT, L32A32_FLOAT, L32_FLOAT, I32_FLOAT, A32_FLOAT) and the depth formats
R24_UNORM_X8_TYPELESS and R32_FLOAT_X8X24_TYPELESS can be sampled but not filtered: use nearest filtering or convert. Integer formats
are never filtered. The full per-format matrix (column "Filter") is in [Gen4Gen5.Formats.md](Gen4Gen5.Formats.md).

### 11.13 Samplers

Sampler state is an array of `SAMPLER_STATE` (4 dwords each), pointed to by the VS and WM unit states, 32-byte aligned. Fields: min and
mag filter (0 nearest, 1 linear, 2 anisotropic), mip filter (0 none, 1 nearest, 3 linear), LOD bias (signed fixed point 4.6, clamp to
-16..15), min and max LOD (unsigned 4.6, clamp to 0..13), LOD pre-clamp enable (set), shadow function, address modes for U, V, W
(0 wrap, 1 mirror, 2 clamp to edge, 3 cube, 4 clamp to border, 5 mirror once), maximum anisotropy (0 = 2:1 ... 7 = 16:1:
`min((ratio - 2) / 2, 7)`), per-axis address rounding enables (set the min enables when the min filter is not nearest, the mag enables
when the mag filter is not nearest), and the border colour pointer (32-byte aligned, relative to general state base).

- Cube maps: set all three address modes to "cube" for seamless filtering, or to clamp otherwise.
- The legacy GL clamp mode is clamp-to-border when filtering, clamp-to-edge when either filter is nearest.
- If the mip filter is "none" and the minimum LOD is above 0, use minimum LOD 0 and the min filter as the mag filter.

`SAMPLER_BORDER_COLOR_STATE`: on 965/G4X, four floats (red, green, blue, alpha) in the first 4 dwords of a 12-dword structure. On ILK
the structure holds the colour in every representation the sampler may need, and all must be filled: 8-bit UNORM, IEEE float, half
float, 16-bit UNORM, 16-bit SNORM, 8-bit SNORM (the 16-bit SNORM value shifted right by 8). For alpha-only textures zero the RGB of the
border colour; for luminance-alpha textures replicate red into green and blue.

### 11.14 Depth and stencil buffer

`3DSTATE_DEPTH_BUFFER`:

| Field | Value |
|---|---|
| Surface type | 1D/2D/3D as for surfaces; 7 (null) when there is no depth buffer |
| Surface format | 0 D32_FLOAT_S8X24_UINT, 1 D32_FLOAT, 2 D24_UNORM_S8_UINT, 3 D24_UNORM_X8_UINT, 5 D16_UNORM. With no buffer: D32_FLOAT |
| Tiled surface, tile walk | Must be tiled, Y-major |
| Pitch | Bytes per row - 1 |
| Base address | GGTT address |
| Width, height, LOD | Level-0 size - 1, level rendered to |
| Depth, minimum array element, render target view extent | Layers - 1 / first layer / layers - 1 (3D: depth - 1) |
| MIP map layout mode | Below (0) |
| Depth coordinate offset X/Y (G4X, ILK: the sixth dword) | Signed 16-bit pixel offsets added to depth coordinates; 0 in the reference. 965 and G4X also have a "coordinate offset disable" bit in dword 1 |
| Hierarchical depth enable, separate stencil enable (ILK) | Both 0 in the reference; if either is set both must be set and the buffer must be tiled |

Stencil is part of the depth buffer (D24_UNORM_S8_UINT or D32_FLOAT_S8X24_UINT): there is no separate stencil buffer in use on these
chips. When the depth mip level being rendered is not expressible (same limits as for colour), the reference renders to an aligned
temporary and copies.

There is no fast depth clear in use: the reference clears depth and stencil by drawing a rectangle.

**Ironlake hierarchical depth (HiZ), separate stencil and fast depth clear.** The reference driver never enables them before Gen6; a
driver may leave both enable bits 0 and skip this. What the Ironlake PRM (Vol. 2 Part 1, 8.4.4 to 8.4.6) specifies, in short:

1. Buffers. The HiZ buffer and the separate stencil buffer must be Y-tiled, uncached main memory, base address tile aligned, pitch a
   multiple of 128 bytes in [128 B, 128 KiB]. Both inherit surface type, size, array range and coordinate offsets from
   `3DSTATE_DEPTH_BUFFER`. HiZ size (with the depth buffer's width, height and depth fields each plus one): width in bytes
   `ceil(W / 16) * 16`; height in rows `2 * D` for 1D, `ceil(H / 8) * 4 * D` for 2D and 3D, `ceil(H / 8) * 24 * D` for cube; the
   content is private to the hardware. The separate stencil buffer is S8_UINT, has no LOD field (one buffer per mip level, re-sent with
   each depth buffer change of LOD), is stored with two rows interleaved so its pitch field is twice the width-based pitch, and a 2D
   array needs twice the normal per-slice height (erratum).
2. Enable. `3DSTATE_DEPTH_BUFFER` dword 1 bit 22 (HiZ) and bit 21 (separate stencil), then `3DSTATE_HIER_DEPTH_BUFFER` (dword 1 pitch -
   1 in bits 16:0, dword 2 address) and `3DSTATE_STENCIL_BUFFER` (same layout). The reference's rule "set both or neither" matches
   the fast-clear restrictions below. HiZ must be off with D16_UNORM, and off for software tiled rendering.
3. Clear value. When HiZ is enabled, `3DSTATE_CLEAR_PARAMS` (dword 0 bit 15 "valid", dword 1 the clear depth: IEEE float for the
   float formats, 24-bit UNORM in bits 23:0 for D24 formats, 16-bit UNORM in 15:0 for D16) must follow every `3DSTATE_DEPTH_BUFFER`,
   and a valid clear value must exist before any context switch (send the command with valid = 1, or do a depth clear first);
   otherwise the context save stores an undefined clear value and the restore loads it.
4. Fast depth clear: `WM_STATE` dword 5 bit 7 (Depth Buffer Clear). Before it, if anything was rendered, a `PIPE_CONTROL` with write
   cache flush and depth-cache flush inhibit 0. Then draw one rectangle over the area with depth test off, depth write on, pixel
   shader dispatch, alpha test, kill-pixel and computed depth off. Stencil can be cleared in the same pass (stencil write on, stencil
   test off, pass-op REPLACE). The fast-clear optimisation (CACHE_MODE_0 bit 2) must be off for D32_FLOAT_S8X24_UINT,
   D24_UNORM_S8_UINT and D16_UNORM, when separate stencil is off, and when separate stencil is cleared to 0. A partial clear with a new
   value needs a depth resolve first. After the clear rectangle, flush before the next draw.
5. Depth resolve (`WM_STATE` dword 5 bit 8), before the depth buffer is sampled, read by the CPU or used as a blit source: draw a
   rectangle of the same size as the last clear, without changing depth state since that clear, with depth test on and function
   NEVER, depth write on, stencil test and write off, and the shader-related enables off as in step 4.
6. HiZ resolve (`WM_STATE` dword 5 bit 9), after the depth buffer was written other than by 3D rendering: one full render-target
   rectangle with depth test off, depth write on, stencil off, shader enables off. Bits 7, 8 and 9 are mutually exclusive.
7. Errata: with alpha test or kill-pixel and a GREATER/GEQUAL/LESS/LEQUAL depth function, HiZ must be disabled for that rendering and
   a HiZ resolve done before it is enabled again; separate stencil must be disabled whenever the application uses alpha test or
   kill-pixel.

### 11.15 Flushes and cache coherency

- Before sampling from a surface that was rendered to in the same batch, flush the render cache. The reference's user-mode driver
  does this on these chips with a `PIPE_CONTROL` whose only flush bit is "write cache flush" (Gen4 dword 0 bit 12); `PIPE_CONTROL` has
  no separate texture-cache invalidate before G4X (G4X/ILK have "texture cache flush enable", which the reference sets for an
  invalidate request). `MI_FLUSH` (render cache flush unless bit 2) is required before `PIPELINE_SELECT` and, on ILK, before
  `3DSTATE_PIPELINED_POINTERS` (11.1).
- BLT commands and 3D commands may be mixed in one batch on the render ring; emit `MI_FLUSH` between 3D rendering to a surface and a
  BLT that reads or writes it, and the reverse.

### 11.16 Queries

- **Occlusion**: set the WM statistics enable (11.10), then at the start and end of the query emit `PIPE_CONTROL` with post-sync "write
  PS depth count" and depth stall, address = a 64-bit slot in a GGTT buffer (bit 2 of the address dword set). Result = end - start.
- **Timestamp / elapsed time** (the reference exposes elapsed time on ILK only): `PIPE_CONTROL` with post-sync "write timestamp"
  writes the 64-bit TIMESTAMP register (0x2358). It is not reset by a graphics reset or restored with a context; writing 0 resets it
  (on GM45 a write of any value to either dword resets it), and software must not write other values. The sources disagree on its
  rate and width:

  | Chip | PRM (G45 Vol. 1a 8.16.10-11) | Mainline Linux (`gt/intel_gt_clock_utils.c`) | Reference user-mode driver |
  |---|---|---|---|
  | 965G, 965GM | 64-bit count, increments every 16 hclk (hclk = FSB clock, from the MCHBAR CLKCFG register) | Counts at FSB frequency / 4 (its comment reports that a hardware test found no division by 16) | 12.5 MHz, 36 bits |
  | G4X | GM45 section: bits 63:32 count 1.024 us units, bits 31:20 count 1/4 ns, bits 19:0 are 0 | Bits 63:32 tick every 1024 ns | 12.5 MHz, 36 bits |
  | ILK | (no Ironlake text) | Bits 63:32 tick every 1000 ns; bits 31:0 read 0 | 12.5 MHz, 36 bits |

  The reference user-mode driver (crocus, `TIMESTAMP_BITS` = 36; mesa-amber `brw_queryobj.c` assumes the same width and calls it a best guess) masks
  the value to 36 bits and adds 2^36 to a difference whose end is below its start, with 80 ns per tick. mesa-amber
  `brw_screen.c` also probes how the kernel's register read returns the counter: if reading `TIMESTAMP | 1` works it gets the full
  value; otherwise, if the upper dword of a plain read changes between a few reads, the low 32 bits of the counter are in the upper
  dword (the kernel shifted it); if only the lower dword changes it is unshifted; if nothing changes there is no timestamp. For a new
  driver: take the rate from mainline (it is what `CS_TIMESTAMP` frequency reports to user space), use the upper dword on G4X and
  ILK, and treat the width as unknown above 36 bits until the hardware test of section 19 is run.
- Availability is known when the batch containing the end snapshot has completed.

### 11.17 BLT commands

The 2D engine shares the render ring. The reference uses it on these generations for same-size copies and for alpha fix-up fills.

| Command | Header | Dwords |
|---|---|---|
| `XY_SETUP_BLT` | 0x40400006 | 8 |
| `XY_TEXT_IMMEDIATE_BLT` | 0x4C400001 + data length | variable |
| `XY_COLOR_BLT` | 0x54000004 | 6 |
| `XY_SRC_COPY_BLT` | 0x54C00006 | 8 |
| `COLOR_BLT` | 0x50000003 (client 2, opcode 0x40) | 5 |
| `SRC_COPY_BLT` | 0x50C00004 (client 2, opcode 0x43) | 6 |

All BLT headers have client 2 in bits 31:29 and the opcode in bits 28:22; the low bits hold the length (dwords - 2). The non-XY forms
(`COLOR_BLT`, `SRC_COPY_BLT`) take a width in bytes and a height instead of corner coordinates; the kernel itself uses `SRC_COPY_BLT`
only on the older i830 family.

Header bits for the XY commands: bit 21 write alpha, bit 20 write RGB (both set for 32 bpp), bit 15 source is tiled, bit 11 destination
is tiled. Dword 1: bits 25:24 colour depth (0 = 8 bit, 1 = 565, 2 = 1555, 3 = 32 bit), bits 23:16 raster operation (0xCC copy, 0xF0
pattern/fill), bits 15:0 destination pitch. Then destination top-left (y << 16 | x), bottom-right (exclusive), destination address;
for a copy: source top-left, source pitch, source address; for a fill: the colour.

Rules:

- Pitch is in bytes for linear surfaces and in **dwords** (bytes / 4) for tiled surfaces.
- Coordinates are signed 16-bit: keep every coordinate below 32768. For large surfaces split the work into chunks of at most 16384 in
  each direction, and address each chunk through the tile-aligned base address plus intra-tile x, y.
- Y-tiled surfaces cannot be given to the BLT engine on these chips with these commands (there is no Y-tile select bit; later
  generations add a register for it). Use X-tiled or linear surfaces.
- Linear pitch must be a multiple of 4 bytes, and each surface's offset must be a multiple of its pixel size; otherwise fall back to
  a 3D or CPU copy.
- The colour depth field knows only 1-, 2- and 4-byte pixels. Copy larger pixels as smaller units by multiplying the x coordinates
  by the ratio: 6-byte pixels as three 16-bit units, 8-, 12- and 16-byte pixels as 32-bit units. Tiled pitches must be a multiple of
  the tile width.
- To force alpha to 1 after copying from an X8 to an A8 format: `XY_COLOR_BLT` with raster operation 0xF0, colour 0xFFFFFFFF and only
  the write-alpha bit set (byte mask value 2).

## 12. Display

See [DisplayLegacy.md](DisplayLegacy.md). Render-side dependencies only:

- Scan-out surfaces must be linear or X-tiled; the plane's tiling bit must match.
- A GPU reset on 965G/965GM also resets display registers: the display must be shut down or saved before and re-programmed after.
- `MI_DISPLAY_FLIP` and `MI_WAIT_FOR_EVENT` on the render ring tie submission to display events; a ring waiting on a disabled pipe
  hangs (see 10.6).
- Ironlake display interrupts share the DE registers of 5.4; the master enable bit gates the GT interrupts too.

## 13. Video and other engines

G4X and Ironlake have a second ring at 0x4000 for video bitstream decoding. It is brought up and fed exactly like the render ring
(7.3, 10.3, 10.4 with the two-command flush), has its own user interrupt bit (section 14), no logical contexts, and no HWSTAM write.
On G4X a media reset needs the VCP clock-gating workaround of section 15. Its command set (the AVC BSD commands, error registers
0x4400/0x4404) is in [Gen4Gen5.Media.md](Gen4Gen5.Media.md) section 4.

On all chips the render ring can also run the media pipeline (`PIPELINE_SELECT` = 1, media state and object commands) on the EUs:
generic kernels, MPEG-2 in VLD mode (965GM, G4X, ILK) or IS mode, and on G4X/ILK the AVC-IT/AVC-MC/VC1-IT modes that the H.264 path
uses together with the video ring. All of it is in [Gen4Gen5.Media.md](Gen4Gen5.Media.md). Always return to the 3D pipeline with
`MI_FLUSH` and `PIPELINE_SELECT` before 3D commands, and re-emit the URB fences and pipelined pointers after switching.

## 14. Interrupts

### 14.1 965 and G4X

Reset (at start-up and before enabling):

1. Write HWSTAM (0x2098) = 0xFFFFFFFF.
2. IMR = 0xFFFFFFFF, read back; IER = 0; IIR = 0xFFFFFFFF, read back, twice.
3. EMR = 0xFFFFFFFF; EIR = 0xFFFFFFFF, twice.

Enable:

1. EMR = complement of the errors to report. G4X: report bits 5, 4, 3 and 1 (page table, memory privilege, command privilege, memory
   refresh), so EMR = `~0x3A`. 965G/965GM: report bits 4 and 1 (page table, memory refresh), so EMR = `~0x12`. Bit 0 (instruction
   error) stays masked.
2. Check IIR is 0; IER = enabled sources: bit 1 (render user), bit 25 (video user, G4X only), bit 15 (master error) and the display
   bits; IMR = complement of (display bits | bit 15), so the user-interrupt bits start masked; posting read.
3. HWSTAM is written by the render ring bring-up (7.3 step 3): only the render user interrupt bit clear.

The reference keeps the user interrupts masked in IMR and unmasks a ring's bit only while someone waits for one of its requests
(14.3), masking it again when the last waiter leaves.

Handler:

1. Read IIR. If 0, the interrupt is not ours.
2. If bit 15 is set: read EIR and write it back; read EIR again. Bits still set are "stuck" (level errors): because IIR bit 15 is
   edge-triggered from the OR of unmasked EIR bits, toggle them through the mask so a later error produces a new edge: write EMR =
   0xFFFFFFFF, then EMR = previous EMR OR the stuck bits. Record PGTBL_ER if the page-table bit was set.
3. Read the display status registers that IIR points to (DisplayLegacy.md).
4. Write IIR back to acknowledge.
5. Dispatch: bit 1: check the render ring's sequence number and wake waiters; bit 25: the same for the video ring; errors: start error
   capture and reset.

### 14.2 Ironlake

Reset: DEIMR = GTIMR = 0xFFFFFFFF; DEIER = GTIER = 0; DEIIR and GTIIR = 0xFFFFFFFF twice, with posting reads. HWSTAM = 0xFFFFFFFF.

Enable: GTIMR = 0xFFFFFFFF (each ring's user bit is unmasked only while a waiter exists, as in 14.1); GTIER = bits 0 and 5 (and bit 4
for `PIPE_CONTROL` notify if used); DEIMR/DEIER for display plus, on mobile, DE bit 25 (PCU event) for DRPS; finally DEIER bit 31
(master enable). The GT has no HWSTAM of its own for the video ring on this generation; the render ring's HWSTAM (0x2098) is written
by 7.3. MSI is used on Ironlake (it is the first generation where the reference enables it).

Handler:

1. Save DEIER, write DEIER with bit 31 cleared (this blocks further interrupts while handling). Do the same for the south display
   enable register if the PCH is handled here.
2. Read GTIIR; if nonzero write it back, then dispatch: bit 0 render ring, bit 5 video ring. (The reference does not enable or
   handle a GT error interrupt on Ironlake; hangs are found by the ACTHD check of 10.6.)
3. Read DEIIR; if nonzero write it back and handle display events; DE bit 25: run the DRPS handler (section 15).
4. Restore DEIER (and the south enable).

### 14.3 Waiting for a request

Compare the status page sequence number first; if not complete, unmask the ring's user interrupt, compare again (to close the race),
then sleep.

## 15. Power, clocks, thermal, reset

### 15.1 Reset

All of these chips reset the whole GPU (both rings) at once. Before a reset stop the rings (7.3, stop sequence) and mask interrupts;
afterwards clear errors, re-run 7.3 and 7.5, and invalidate damaged context images (10.5).

**965G/965GM** (PCI config byte 0xC0 of the graphics device; the display is reset too):

1. Write 0x01.
2. Wait 50 microseconds, then poll until bit 1 reads 1 (reset asserted), up to 50 ms.
3. Write 0x00.
4. Wait 50 microseconds, then poll until bit 1 reads 0, up to 50 ms.

**G4X** (same config byte; display is preserved):

1. Set bit 4 (VCP clock-gating disable) in VDECCLK_GATE_D (0x620C), posting read.
2. Write `(3 << 2) | 1` = 0x0D (media domain); poll until bit 0 reads 0, up to 50 ms.
3. Write `(1 << 2) | 1` = 0x05 (render domain); poll until bit 0 reads 0, up to 50 ms.
4. Write 0x00.
5. Clear bit 4 of VDECCLK_GATE_D, posting read.

**Ironlake** (ILK_GDSR, MMIO 0x12CA4):

1. Write `(1 << 1) | 1` = 0x3 (render); wait until bit 0 reads 0, up to 5 ms.
2. Write `(3 << 1) | 1` = 0x7 (media); wait until bit 0 reads 0, up to 5 ms.
3. Write 0, posting read.

Retry a failed reset up to 3 times. Afterwards clear the error state: write PGTBL_ER = 0, IPEIR_I965 = 0 and EIR = 0, then read EIR.
If any EIR bits still read as set they are stuck: OR them into EMR (so they no longer raise interrupts) and write IIR = bit 15 to
acknowledge the master-error interrupt.

### 15.2 Render standby

Which chips have render standby:

- **965GM**: the 965 and G45 PRMs define PWRCTXA ([DevCL] only) and a power-context image so that the render voltage can be removed
  when idle; the register and the image layout are in [Gen4Gen5.Context.md](Gen4Gen5.Context.md) section 4. The sequence that
  enters and leaves the state is in a non-public document (the PRM refers to the chipset EDS).
- **GM45, G45**: the G45 PRM lists PWRCTXA as 965GM only and documents no other render-standby control; mainline's annotation of
  PWRCTXA ("965GM+") is the only hint that later chips have it.
- **Ironlake**: render standby is controlled from the MCHBAR mirror register RSTDBYCTL (0x111B8), which mainline decodes for its
  debug output (`gt/intel_gt_pm_debugfs.c`, field names in `gt/intel_gt_regs.h`): bit 31 RS1 enable, 30 RS2 enable, 29 RS3 enable,
  28 display D3 implies RS3, 27 ignore RSx promotion timers, 26 reset-warn from the PCH wakes, 25 fast voltage ramp, 24 trunk-gating
  hysteresis, 23 software exit (leave RSx and prevent re-entry; render standby is "enabled" while this is 0), 22:20 current state
  (0 on, 1 RC1, 2 RC1E, 3 RS1, 4 RS2 = RC6, 6 RS3; RS3 and deep RC6 are not supported on Ironlake), 19 wake-counter limit prevents
  RSx, 18 RS requests control on RS1/RS2, 17 RSx coupled to CPU C-states, 16 RS2 allowed in CPU C0, 15:14 RS1 context save (0 none,
  2 save, 3 save and restore), 13:12 normal sleep-exit latency selection. CRSTANDVID (0x11100, 16 bit): bits 5:0 RS1 VID, bits 13:8
  RS2 VID. The Ironlake PRM volumes read do not describe it, and Ironlake has no PWRCTXA in its PRM.

No reference driver enables render standby on any chip of this document, and the enabling sequence is not in any source found:
leave PWRCTXA bit 0 at 0 and RSTDBYCTL as firmware left it. On Ironlake firmware may still enter render standby, which is why every
MMIO access is preceded by the wake write of section 6; read RSTDBYCTL bits 22:20 to see the current state.

### 15.3 Ironlake dynamic render frequency (DRPS), mobile only

The GPU clock has a small number of frequency points. The interface is through MCHBAR-mirror registers:

| Offset | Width | Name | Fields |
|---|---|---|---|
| 0x11001 | 8 | TSC1 | Bit 0: thermal sensor enable |
| 0x11006 | 16 | TR1 | Thermal sensor reading |
| 0x11020 | 32 | TSFS | Thermal sensor calibration: bits 15:8 slope, bits 7:0 intercept |
| 0x11110 + 4*i | 32 | PXVFREQ(i), i = 0..15 | Bits 30:24 VID for frequency point i; bits 21:16 divider, bits 13:12 post divider, bits 2:0 pre divider |
| 0x11170 | 16 | MEMSWCTL | Bits 15:13 command (0 RCLK off, 1 RCLK on, 2 change frequency, 3 change VID, 4 VMM off, 5 VMM on); bit 12 status/start (write 1 to start, reads 1 while busy); bits 11:8 frequency point; bit 7 SFCAVM; bits 6:0 VID |
| 0x1117C | 32 | MEMIHYST | Hysteresis |
| 0x11180 | 16 | MEMINTREN | Interrupt enables: bit 8 RS exit, 7 Cx supervisor, 6 continuous busy, 5 average busy, 4 evaluation change, 3 monitor idle, 2 up evaluation, 1 down evaluation, 0 software command |
| 0x11184 | 16 | MEMINTRSTS | Status, write 1 to clear. **Numbered differently from the enables** (no Cx supervisor bit): bit 7 RS exit, 6 continuous busy, 5 average busy, 4 evaluation change, 3 monitor idle, 2 up evaluation, 1 down evaluation, 0 software command |
| 0x11190 | 32 | MEMMODECTL | Bit 31 boost enable; 27:24 boost frequency; 17:16 idle mode; 15 hardware idle; 14 software mode enable; 13 RCLK gate; 12 hardware update; 11:8 start point (fstart); 7:4 fmax field; 3:0 fmin field |
| 0x1119C | 32 | RCBMAXAVG | Busy threshold for stepping up |
| 0x111A0 | 32 | RCBMINAVG | Busy threshold for stepping down |
| 0x111B0 | 32 | RCUPEI | Up evaluation interval |
| 0x111B4 | 32 | RCDNEI | Down evaluation interval |
| 0x111B8 | 32 | RSTDBYCTL | Render standby control |
| 0x111CC | 8 | VIDSTART | Starting VID |
| 0x111F8 | 16 | MEMSTAT | Bits 14:8 current VID; bits 7:3 current frequency point |
| 0x11214 | 16 | PMMISC | Bit 0: MCP power-control enable |
| 0x113B8 | 32 | RCPREVBSYTUPAVG | Measured busy average for the up decision |
| 0x113BC | 32 | RCPREVBSYTDNAVG | Measured busy average for the down decision |

Frequency points are numbered so that a **smaller number is a faster clock**. Read MEMMODECTL: the "fmax" field (bits 7:4) holds the
numerically smallest point, i.e. the fastest; the "fmin" field (bits 3:0) the slowest; fstart (bits 11:8) the starting point.

The reference keeps its own level `v` running the other way (larger = faster): `v` ranges from the fmax field value (slowest level)
to the fmin field value (fastest level), and the hardware point written for level `v` is `fmax + fmin - v`. Its start level is fstart,
so the first point programmed is `fmax + fmin - fstart` (equal to fstart only when fstart is midway; this is how the reference
behaves, kept as found). Its idle level is the slowest, i.e. hardware point = fmin field.

Enable:

1. PMMISC (16-bit read-modify-write): set bit 0.
2. TSC1 (16-bit read-modify-write): set bit 0.
3. RCUPEI = 100000; RCDNEI = 100000 (100 ms evaluation intervals).
4. RCBMAXAVG = 90000; RCBMINAVG = 80000 (busy above 90% steps up, below 80% steps down).
5. MEMIHYST = 1.
6. Read fmax, fmin, fstart from MEMMODECTL.
7. MEMINTREN = bit 7 | bit 4 (Cx supervisor and evaluation-change interrupts).
8. Write VIDSTART = bits 30:24 of PXVFREQ(fstart); posting read. Then MEMMODECTL: set bit 14 (software mode).
9. Wait up to 10 ms for MEMSWCTL bit 12 to read 0 (on timeout log it and continue). Wait 1 ms.
10. Set the starting frequency point (below).
11. Take the first energy-counter samples for 15.4 (sum of DMIEC, DDREC, CSIEC with a millisecond time stamp; GFXEC with a nanosecond
    time stamp).
12. Unmask DE interrupt bit 25.

Set frequency point `p` (between the fastest and slowest point numbers):

1. Read MEMSWCTL (16-bit). If bit 12 is set, a change is in progress: give up and retry later.
2. Write MEMSWCTL = `(2 << 13) | (p << 8) | (1 << 7)`; posting read.
3. Write the same value with bit 12 set.

Interrupt (DE bit 25):

1. Write MEMINTRSTS back to itself (16-bit) to acknowledge, then write bit 4 (evaluation change) to it once more.
2. Read RCPREVBSYTUPAVG, RCPREVBSYTDNAVG, RCBMAXAVG, RCBMINAVG.
3. If busy-up > max threshold: step one level faster. Else if busy-down < min threshold: one level slower. Clamp to the software
   limits (by default the full fastest..slowest range).
4. Set the new point if it changed; remember it as current only if the set was accepted (MEMSWCTL was not busy).

Disable: mask DE bit 25; read MEMSWCTL (16-bit) and keep it; clear bit 4 of MEMINTREN; write MEMINTRSTS bit 4; set the slowest point
(the reference's idle level); wait 1 ms; write the kept MEMSWCTL value with bit 12 set; wait 1 ms.

The DRPS enable runs after the GT is initialised and is undone before suspend; on resume it is enabled again from step 1.

### 15.4 Ironlake energy monitor (optional)

Used only to estimate chipset and graphics power for a platform thermal driver; rendering does not depend on it. Registers (32-bit
unless noted): CSIEC 0x112E0, DMIEC 0x112E4, DDREC 0x112E8, GFXEC 0x112F4 (energy counters); SDEW 0x1124C; CSIEW0..2 0x11250, 0x11254,
0x11258; PEW(i) 0x1125C + 4*i (i = 0..4); DEW(i) 0x11270 + 4*i (i = 0..2); ECR 0x11600; OGW0 0x11608; OGW1 0x1160C; EG0..EG7
0x11610 + 4*i; PXW(i) 0x11664 + 4*i (i = 0..3); PXWL(i) 0x11680 + 8*i (i = 0..7); LCFUSE02 0x116C0 (low 8 bits: a fuse-programmed
correction factor); CSIPLL0 0x12C10; DDRMPLL1 0x12C20.

Initialisation:

1. Disable: ECR = 0, posting read.
2. SDEW = 0x15040D00; CSIEW0 = 0x007F0000; CSIEW1 = 0x1E220004; CSIEW2 = 0x04000004.
3. PEW(0..4) = 0; DEW(0..2) = 0.
4. For each frequency point i = 0..15: read PXVFREQ(i); `freq = divider * 133333 / (pre << post)` kHz; `vid` = bits 30:24;
   weight = `vid * vid * (freq / 1000) * 255 / (127 * 127 * 900)` clamped to 0xFF. Points 14 and 15 get weight 0. Pack four weights per
   dword, point 4k in the top byte, and write PXW(k) for k = 0..3.
5. OGW0 = 0; OGW1 = 0; EG0 = 0x00007F00; EG1 = 0x0000000E; EG2 = 0x000E0000; EG3 = 0x68000300; EG4 = 0x42000000; EG5 = 0x00140031;
   EG6 = 0; EG7 = 0.
6. PXWL(0..7) = 0.
7. ECR |= 0x80000019 (enable).
8. Read the correction factor from LCFUSE02.

Chipset power estimate inputs: front-side bus speed from CSIPLL0 bits 9:0 (0x00C: 3200, 0x00E: 3733, 0x010: 4267, 0x012: 4800,
0x014: 5333, 0x016: 5867, 0x018: 6400, in MHz of CSI link rate) and memory frequency from DDRMPLL1 bits 7:0 (0x0C: 800, 0x10: 1066,
0x14: 1333, 0x18: 1600 MHz). The model coefficients `(c_m, t, m, c)` are selected by `c_m` (0 if the bus value is at most 3200, 1 if at
most 4800, else 2) and memory frequency `t`: (1, 1333, 301, 28664), (1, 1067, 294, 24460), (1, 800, 294, 25192), (0, 1333, 276, 27605),
(0, 1067, 276, 27605), (0, 800, 231, 23784). The reference keeps the bus value in kHz (3200 MHz is 3200000) and matches `t` against the
memory frequency in MHz rounded to the nearest integer (1066 becomes 1067 because it is stored as 1066667 kHz); no match leaves `m`
and `c` at 0. CSIPLL0 and DDRMPLL1 are read as 16-bit registers.

Estimates (all integer arithmetic; `dt` in milliseconds):

- **Chipset power (mW)**: if less than or equal to 10 ms passed since the last sample, return the previous value. Otherwise
  `total = DMIEC + DDREC + CSIEC`, `delta = total - previous total`, power = `((m * delta / dt) + c) / 10`. Counter wrap is not
  handled by the reference, and the counters' width is unknown (section 19): until it is measured, discard a sample whose total is
  below the previous one.
- **Graphics dynamic power (mW)**: sampled at most every 10 ms: `GFXEC delta * 1181 / (dt * 10)`.
- **MCH temperature (degrees C)**: `slope * TR1 / 127 - intercept`, with TR1 read as 8 bits and slope and intercept from TSFS.
- **Graphics static power**: take the VID of the current frequency point (PXVFREQ bits 30:24) and convert it to a voltage code `vd`:
  0 stays 0, values 8 to 30 are raised to 31, then `vd = (vid + 2) * 125`; on mobile parts use `max(vd - 1125, 0)`. Call that
  `state1`. With temperature `t`: `corr = t * 2349 + 135940` if `t > 80`, `t * 964 + 29317` if `t >= 50`, else `t * 301 + 1004`;
  then `corr = corr * 150142 * state1 / 10000 - 78642`; `corr2 = (corr / 100000) * fuse` (fuse = the LCFUSE02 factor);
  static power = `corr2 * state1 / 10000 / 100` mW.
- **Graphics power** = dynamic + static.

### 15.5 Thermal

There is no thermal throttling interface for the render engine on these chips beyond the Ironlake sensor enable above.

## 16. Quirks and workarounds

| # | Chips | Condition | Action |
|---|---|---|---|
| 1 | all | Always | CACHE_MODE_0 bit 0 cleared (7.5) |
| 2 | G4X, ILK | Always | CACHE_MODE_0 bit 8 set (7.5) |
| 3 | ILK | Always | _3D_CHICKEN2 bit 14 set (7.5) |
| 4 | all | Always | MI_MODE bit 6 set; does not read back on 965G (7.5) |
| 5 | 965G, 965GM, G45, GM45 | Always | ECOSKPD bit 4 set; constant buffer must be re-emitted per batch (7.5, 10.5) |
| 6 | 965G | Always | Clock gating disabled for RCZ, RCC, RCPB, ISC, FBC units (7.4) |
| 7 | 965GM | Always | Clock gating disabled for the RCC unit; DEUC and RAMCLK_GATE_D zeroed (7.4) |
| 8 | G4X | Always | Clock gating disabled for VF, GS, CL units (7.4) |
| 9 | ILK | Always | Clock gating disabled for MARI, SVSM and VFM units (7.4) |
| 10 | 965G, 965GM | Always | MI_ARB_STATE bit 2 set (display trickle feed disable) |
| 11 | ILK | Every MMIO access | Write 0 to MI_MODE first to leave render standby (section 6) |
| 12 | 965G, 965GM | Status page | Must be a physical address in HWS_PGA, with high address bits in bits 7:4 (7.3) |
| 13 | 965G | `MI_STORE_DWORD_IMM` to GGTT addresses | Unreliable: use `MI_STORE_DWORD_INDEX` into the status page |
| 14 | G45 | Ring stop before a reset | HEAD may not clear at once: retry for up to 20 ms (7.3) |
| 15 | all | Ring start | HEAD write may not stick while stopped: retry for up to 50 ms (7.3) |
| 16 | all | Request completion | Repeated sequence-number stores before `MI_USER_INTERRUPT` (16 dummy on Gen4/G4X, 8 on ILK, then 8 real) (10.4) |
| 17 | all | Invalidating flush | Twelve `MI_FLUSH` between two scratch `PIPE_CONTROL` writes (10.4) |
| 18 | ILK | `MI_SET_CONTEXT` | Bracket with `MI_SUSPEND_FLUSH` (10.5) |
| 19 | G4X | Media reset | VCP clock gating disabled during the reset (15.1) |
| 20 | 965G, 965GM | Reset | Display state is lost (15.1) |
| 21 | 965GM, G4X | MSI | Not used: interrupts are lost (section 4) |
| 22 | ILK with VT-d | GTT mapping | Do not map the GTT write-combining |
| 23 | ILK mobile with VT-d | Removing GTT entries | Wait for the GPU to idle first, or the IOMMU reports faults/hangs |
| 24 | all | `URB_FENCE` | Must not cross a 64-byte boundary in the batch (11.3) |
| 25 | all | VS constants | VS must read at least one CURBE unit (11.4) |
| 26 | 965G, 965GM | `CONSTANT_BUFFER` with a pixel kernel that reads source depth | Follow with a non-pipelined state command (11.4) |
| 27 | ILK | `3DSTATE_PIPELINED_POINTERS` | Precede with `MI_FLUSH` (11.1) |
| 28 | ILK | VS_STATE | Entry count field in units of 4; sampler count 0; single program flow (11.6) |
| 29 | all | CLIP_STATE threads | More than one thread only with an even entry count of at least 10 (11.8) |
| 30 | all | Smooth lines narrower than 1.5 | Program width 1.5 (11.9) |
| 31 | all | Dual-source kernel with blending off | Enable a pass-through blend (11.11) |
| 32 | all | Depth buffer | Must be Y-tiled (9.2) |
| 33 | all | 128-bit render targets | Not Y-tiled (9.2) |
| 34 | 965G, 965GM, G45, GM45 | Texture filtering of 32-bit float and depth formats | Not supported: nearest only (11.12) |
| 35 | 965, G4X | Cube maps | 3D-style memory layout (9.3) |
| 36 | all | Tiled pages with unknown bit-6 swizzle | Pin pages while tiled (9.4) |
| 37 | all | BLT | Coordinates below 32768; tiled pitch in dwords; no Y tiling (11.17) |
| 38 | all | Quads, quad strips, polygons, line loops | Need a GS kernel or CPU conversion (11.5, 11.7) |
| 39 | all | `PIPE_CONTROL` post-sync writes | Address needs the global-GTT bit (10.2) |
| 40 | ILK | `PIPE_CONTROL` | Instruction-cache invalidate bit must be 0 (10.2; Ironlake PRM) |
| 41 | 965G, 965GM | Vertices with negative W | VS sets VUE header bit 6 and zeroes NDC; clip state enables flag 6 (11.3, 11.8) |
| 42 | ILK | Tiled surfaces | Set the DISP_ARB_CTL swizzle bit at init, after reset and on resume (9.4) |
| 43 | G45, GM45 | Stolen memory | Exclude the reserved hole at the top (7.2) |
| 44 | 965G, 965GM | Stolen memory | The GTT page table may lie inside it; exclude it (7.2) |
| 45 | ILK | `PIPE_CONTROL` | Dword 1 bit 0 (depth cache flush inhibit) must be 0 (10.2; Ironlake PRM erratum) |
| 46 | ILK | HiZ enabled | Send a valid `3DSTATE_CLEAR_PARAMS` after every depth buffer change and before any context switch (11.14; Ironlake PRM) |
| 47 | ILK | HiZ / separate stencil with alpha test or kill-pixel | Disable separate stencil; disable HiZ for ordered depth functions and resolve before re-enabling (11.14) |
| 48 | 965G B/C, 965GM | 3D to media switch | Vertex-cache toggle through CACHE_MODE_1, empty 3D URB fences (Media companion 2.2) |
| 49 | 965G | VLD mode | Not available (erratum); use IS mode or CPU decode (Media companion 1) |

## 17. Kernel-to-user interface

What a user-mode 3D driver needs from the kernel on these chips (the Linux interface is used as the reference; a native interface must
offer the same capabilities):

| Capability | Linux form | Notes for these chips |
|---|---|---|
| Identify the chip | Device ID and revision parameters | The user-mode driver derives every limit of section 1 from the ID |
| Create, map, and free buffers | GEM create, mmap (CPU), mmap through the aperture, set-domain, set/get tiling, set-caching, madvise, busy, wait, userptr | Aperture maps of tiled buffers need a fence and the swizzle handling of 9.4; set-caching (snooped) is available on G4X/ILK |
| Aperture size | Get-aperture | All buffers of one submission must fit in the GGTT together |
| Submit a batch | Execbuffer2 on the render ring with an object list and relocations | There is one address space, so relocations are mandatory: no softpin. The reference passes the batch as the first object, uses the handle lookup table, declares that presumed offsets are filled in so unchanged objects skip relocation processing, and submits a length rounded up to 8 bytes. Relocation targets are 32-bit. Privileged batches are not needed |
| Fence objects | Execbuffer per-object flag | Not needed by the GPU on these chips (5.2) |
| Synchronisation | Sync objects / fence arrays on execbuffer | Software-only: built from request completion |
| Logical contexts | Context create/destroy | Backed by `MI_SET_CONTEXT` (10.5). Without them the driver must assume all state is lost between batches; the reference re-emits everything at batch start regardless and treats a context only as isolation from other clients |
| Reset notification | Reset-statistics query per context | So that a guilty or innocent context learns that its state was lost |
| Timestamp frequency | Parameter | Mainline reports FSB/4 on 965, 976.5625 kHz (one tick per 1024 ns) on G4X, 1 MHz on ILK; the reference user-mode driver ignores it and assumes 12.5 MHz (11.16) |

Sizes used by the reference: command buffer 20 KiB, grown up to 256 KiB by chaining with `MI_BATCH_BUFFER_START`; 16 bytes kept in
reserve at the end for `MI_BATCH_BUFFER_END` and padding; state buffer 16 KiB up to 64 KiB (all offsets relative to surface state base
must stay within it).

The kernel must also flush CPU caches and the chipset write buffer (section 6) for every object written by the CPU before the GPU uses
it, and must emit the invalidating flush of 10.4 between clients.

## 18. Implementation checklist

1. PCI probe by ID (section 1); find the host bridge; map BAR 0; note BAR 2.
2. Read GMCH_CTRL and BSM; size the GTT; allocate the scratch page; fill and enable the GTT (7.2).
3. Set up the chipset flush page; implement "flush" = store fence + write to it.
4. Implement GTT bind/unbind with read-back and flush; aperture mapping (write-combining).
5. Detect the bit-6 swizzle; implement fences (5.2) for tiled CPU access.
6. Interrupt reset; install the handler (section 14). Legacy INTx on Gen4/G4X, MSI on Ironlake.
7. Implement the Ironlake wake write in the MMIO accessors.
8. Clock gating (7.4).
9. Reset (15.1) and error clearing; use it at start-up to reach a known state.
10. Ring bring-up for the render ring (7.3); workarounds (7.5). Video ring on G4X/ILK if wanted.
11. Ring emission helpers honouring 10.3; the request sequence of 10.4; completion through the status page and user interrupt.
12. Logical contexts (10.5) or the decision to go without.
13. Hang check on ACTHD; recovery (10.6).
14. Ironlake mobile: DRPS (15.3).
15. User-mode side: batch and state buffers, relocations; batch prologue (11.2).
16. EU kernels: VS, pixel, plus the driver's own SF setup kernel, clip kernel and GS decomposition kernel
    ([ExecutionUnitIsa.md](ExecutionUnitIsa.md)).
17. CURBE and URB allocation (11.3, 11.4) with the cache-line rule for `URB_FENCE`.
18. Unit states and `3DSTATE_PIPELINED_POINTERS` (11.6 to 11.11); viewports; binding tables and surface states (11.12); samplers
    (11.13); depth buffer (11.14).
19. Vertex buffers, elements, index buffer, `3DPRIMITIVE` (11.5).
20. Flush rules (11.15), queries (11.16), BLT paths (11.17).
21. Test each workaround of section 16 that applies to the chip at hand.
22. Optional: video decode. Media pipeline and MPEG-2 VLD on the render ring, then the video ring with the AVC BSD and the H.264
    render pass on ILK ([Gen4Gen5.Media.md](Gen4Gen5.Media.md)).

## 19. Open gaps

Searched for every entry: mainline Linux and Mesa, mesa-amber, igt-gpu-tools, intel-vaapi-driver, xf86-video-intel, libdrm, and the
public PRMs listed in section 2 (965 Vol. 1, 2, 4; G45 Vol. 1a, 1b, 2, 3, 4; Ironlake Vol. 1 Parts 1-5, Vol. 2 Parts 1-2, Vol. 4
Parts 1-2). The 965 Vol. 3 and Ironlake Vol. 3 (display registers) were not read.

### No public source answers these

- **G4X/ILK stolen-reserved "address 1"** (CTG_STOLEN_RESERVED 0x10034, ELK_STOLEN_RESERVED 0x10048, bits 31:16): only mainline
  defines the registers; no PRM volume read lists them (they are MCHBAR registers, documented in the non-public chipset EDS), and a web
  search found only the mainline patches. Unknown: what "address 1" bounds, and whether Ironlake ever sets ELK_STOLEN_RESERVED bit 0.
  The driver needs only the hole's base ("address 2", 5.6). Experiment: on a GM45 and a G45 whose BIOS reserves stolen memory for a
  feature (for example a large DVMT setting), read both registers and BSM; if bits 31:16 << 16 equal BSM + stolen size - reserved
  size the field is the hole's base; on an Ironlake machine log 0x10048 and confirm bit 0 is 0.
- **Ironlake DRPS start point** (15.3): the first point mainline programs is `fmax + fmin - fstart`, not fstart. No PRM covers the
  MCHBAR DRPS registers. Mainline's formula is documented and works; the experiment settles the meaning: on an Ironlake mobile part,
  enable DRPS, write MEMSWCTL with point = fstart instead, read MEMSTAT bits 7:3 and PXVFREQ(fstart) and compare the current VID
  (MEMSTAT 14:8) with the VID in PXVFREQ(fstart) bits 30:24 and with VIDSTART.
- **Ironlake energy-counter width** (15.4): mainline adds DMIEC, DDREC and CSIEC (each read as 32 bits) into one 64-bit sum and notes
  that per-counter overflow is not handled; no source gives the counters' width. Experiment: sample each counter every 100 ms under
  load for several hours and record the largest value before it drops; a drop from near 2^32 means 32-bit counters, so compute deltas
  per counter modulo 2^32 before adding.
- **Render standby enabling** (15.2): the 965GM power-context entry sequence (the PRM points to the chipset EDS) and the Ironlake
  RSTDBYCTL enabling sequence are in no source read. Only the register fields are documented. Render standby is a power saving, not a
  function: leave both off (PWRCTXA bit 0 = 0, RSTDBYCTL as firmware left it), which is what every reference driver does.
- **Ironlake logical context layout**: the Ironlake PRM declares it device dependent and publishes none (5.8.1); only the 965/G4X
  layout is known ([Gen4Gen5.Context.md](Gen4Gen5.Context.md)). A driver never reads or writes inside the image (10.5), so this only
  limits hang-dump decoding on Ironlake.

### Not needed by a driver

- **INSTPS encoding**: the PRM calls the register implementation specific and no source decodes it. A driver only records it in hang
  dumps (5.1).
- **_3D_CHICKEN (0x2084)**: the 965 and G45 PRM register maps list the offset as reserved and nothing writes it on these chips (5.1).
- **GM45 per-process context layout, dwords 300-314**: the PRM table exists ([Gen4Gen5.Context.md](Gen4Gen5.Context.md) section 3)
  but was not transcribed; that mode (per-process GTT with run lists) is never used by a driver of this document.
- **VC-1 decode** (VC1-IT mode) and the per-macroblock inline/indirect data of the AVC-IT, AVC-MC and VC1-IT modes and their thread
  payloads: specified in the Ironlake PRM Vol. 2 Part 2 sections 1.7.3.1 to 1.7.3.6 and 1.8.1.4 to 1.8.1.7 but not transcribed into
  [Gen4Gen5.Media.md](Gen4Gen5.Media.md). Video decode is optional; the MPEG-2 and H.264 paths in the companion are complete for a
  driver that ships existing kernels, and these layouts matter only to someone writing new decode kernels. No open driver implements
  VC-1 on these chips, and the BSD's VC-1 counterpart is not described in the volumes read.
- **GRF block field of the media interface descriptor** contradicts itself in the PRM ([Gen4Gen5.Media.md](Gen4Gen5.Media.md) 2.6);
  15 (all registers) is the value the working driver uses and is always valid.

### Covered by a sibling document

- **VS and pixel-kernel thread payloads, the URB write header, FF_SYNC and the shared-function messages** (sampler, render target
  write, data port): [ExecutionUnitIsa.md](ExecutionUnitIsa.md) 11.11 (messages, including the Gen4/5 sampler payload rules, the
  Gen4/5 render target write and the fixed-function URB write header and FF_SYNC in 11.11.4) and 11.12.8-11.12.9 (Gen4/5 vertex and
  pixel payloads). The GS, clip and SF payloads, which that document leaves open, are now in 11.7 to 11.9 here.

### Needs a hardware test

Documented behaviour is given in the section named; the test settles what the sources do not.

- **BAR 0 size on G4X/ILK** (section 4): expected 4 MiB (GTT at +2 MiB, mainline); the G45 PRM table says 1 MiB. Test: PCI BAR
  sizing probe of BAR 0 on a GM45, a G45 and an Ironlake; 4 MiB confirms mainline.
- **RING_WAIT release** (10.6): the PRM says writing 1 to CTL bit 11 ends `MI_WAIT_FOR_EVENT`. Test: on any chip, submit
  `MI_WAIT_FOR_EVENT` for vblank of a disabled pipe, confirm CTL bit 11 reads 1 and ACTHD is stuck, write CTL with bit 11 set, and
  check that ACTHD advances and a following `MI_STORE_DWORD_INDEX` lands without a reset.
- **Timestamp width and rate** (11.16): sources disagree (PRM: every 16 hclk on 965, 1.024 us in bits 63:32 on GM45; mainline: FSB/4
  on 965, 1024 ns on G4X, 1000 ns on ILK; user-mode driver: 12.5 MHz, 36 bits). Test: read TIMESTAMP (0x2358 low, 0x235C high) twice,
  one second apart by the CPU clock, on each chip: the delta gives the rate and which dword counts. Then leave the machine running more
  than 92 minutes (2^36 ticks at 12.5 MHz) and check whether any bit above the 36th becomes set; if it does, the counter is wider than
  the reference assumes.
- **`URB_FENCE` cache-line erratum** (11.3): no PRM text found. Test: on a 965G, emit `URB_FENCE` at each dword offset 0..15 within a
  64-byte line in a loop of draws with changing fences; a hang or corrupt output only at offsets 14 and 15 confirms the rule.
- **PWRCTXA on GM45 and Ironlake** (15.2): PRMs say 965GM only, mainline says "965GM+". Test: write 0xFFFFF000 to 0x2088 with bit 0
  clear on a GM45 and an Ironlake and read back; a register that keeps the bits exists. Restore 0 afterwards.
- **CACHE_MODE_0** (5.1.1): mainline's bit 8 write on G4X/ILK hits a bit the PRMs call reserved, and the 965 PRM requires bit 5 = 0
  where it resets to 1. Test: read the register after reset on each chip; then run the reference workaround set with and without
  clearing bit 5 on a 965G and compare rendering of a texture-heavy test.
- **Everything else**: nothing in this document or its companions has been tested on hardware.
