# Intel Gen2 and Gen3 graphics (i830 to i865, i915, i945, G33, Q35, Pineview)

## 1. Scope and identification

This document covers the render side of the Intel integrated graphics that precede the i965: the second generation ("Gen2": i830M,
845G, 852/855GM, 865G) and the third generation ("Gen3": 915G/GM, E7221, 945G/GM/GME, G33/Q33/Q35 and the Atom "Pineview" GMA 3150).

- For Gen3 it describes everything needed to render: bus resources, the global GTT, fence registers and tiling, the single command
  ring, the MI and BLT commands, the complete 3D state and primitive packets and the fragment program instruction encoding.
- For Gen2 it describes the kernel side only (GTT, ring, interrupts, quirks). The Gen2 3D pipeline is a fixed-function texture blend
  pipeline with different state packets; neither reference tree contains a driver for it, so it is not documented here (see
  section 19).
- The display engine (pipes, planes, PLLs, LVDS/SDVO/CRT/TV outputs, overlay, hotplug) is in [DisplayLegacy.md](DisplayLegacy.md).
- The generic GEM object model, execbuffer and relocation rules shared with later generations are in
  [MemoryAndSubmission.md](MemoryAndSubmission.md). The next generation is in [Gen4Gen5.md](Gen4Gen5.md).

All devices are PCI vendor 0x8086, class 0x0300 (VGA) at bus 0, device 2, function 0. The host bridge at 0:0.0 carries part of the
configuration (section 4).

| Device ID | Name | Gen | Mobile | Class used below | Notes |
|---|---|---|---|---|---|
| 0x3577 | i830M | 2 | yes | i830 | physical status page, TLB workaround |
| 0x2562 | 845G | 2 | no | i845 | physical status page, TLB workaround |
| 0x3582 | 852GM/855GM | 2 | yes | i85x | |
| 0x358e | 854 | 2 | yes | i85x | |
| 0x2572 | 865G | 2 | no | i865 | |
| 0x2582 | 915G | 3 | no | i915 | 8 fences, 512-byte Y tiles, GGTT not coherent |
| 0x258a | E7221 | 3 | no | i915 | treated as 915G |
| 0x2592 | 915GM | 3 | yes | i915 | 8 fences, 512-byte Y tiles |
| 0x2772 | 945G | 3 | no | i945 | 16 fences |
| 0x27a2 | 945GM | 3 | yes | i945 | 16 fences |
| 0x27ae | 945GME | 3 | yes | i945 | as 945GM |
| 0x29c2 | G33 | 3 | no | g33 | 36-bit GTT entries, GGTT-addressed status page |
| 0x29b2 | Q35 | 3 | no | g33 | as G33 |
| 0x29d2 | Q33 | 3 | no | g33 | as G33 |
| 0xa001 | Pineview G (GMA 3150) | 3 | no | pnv | as G33 plus extra clock-gating bit |
| 0xa011 | Pineview M (GMA 3150) | 3 | yes | pnv | as G33 plus extra clock-gating bit |

Host bridge device IDs seen in the GTT code: E7221 0x2588, 945GME 0x27ac, G33 0x29c0, Q35 0x29b0, Q33 0x29d0, Pineview 0xa000,
Pineview-M 0xa010. The driver binds on the graphics device ID; the bridge ID only confirms the pairing.

Feature summary:

| Feature | Gen2 | 915G/GM | 945G/GM | G33/Q33/Q35 | Pineview |
|---|---|---|---|---|---|
| Engines | render ring only | render ring only | render ring only | render ring only | render ring only |
| Logical contexts | none | none | none | none | none |
| Per-process GTT | none | none | none | none | none |
| Status page address | physical | physical | physical | GGTT | GGTT |
| DMA address width | 32 bit | 32 bit | 32 bit | 36 bit | 36 bit |
| Fence registers | 8 | 8 | 16 | 16 | 16 |
| Y tile width | 128 bytes | 512 bytes | 128 bytes | 128 bytes | 128 bytes |
| GPU reset | none | config-space GDRST | config-space GDRST | config-space GDRST | config-space GDRST |
| Reset also resets display | - | yes | yes | yes | yes |
| "945 class" 3D features (section 11) | - | no | yes | yes | yes |
| Fragment programs | no | yes | yes | yes | yes |
| Hardware vertex processing | no | no | no | no | no |

Capabilities of the Gen3 3D engine as used by the reference user-mode driver: 8 texture units, 2048 x 2048 2D and cube textures (12
mip levels), 256 x 256 x 256 volume textures (9 levels), one colour render target, 32 fragment program constants, 16 temporaries,
at most 4 texture indirection phases, 2x or 4x anisotropic filtering, point size 1 to 255, line width up to 7.5.

## 2. Sources

Mesa (commit 3a97c266, 27.0.0-devel), `src/gallium/drivers/i915/`:

- `i915_reg.h`: every 3D command, state bit and fragment program opcode (the source of [Gen3.Commands.md](Gen3.Commands.md)).
- `i915_state_emit.c`, `i915_state_static.c`, `i915_state_immediate.c`, `i915_state_dynamic.c`, `i915_state_sampler.c`,
  `i915_state_derived.c`, `i915_state.c`, `i915_state_inlines.h`: packet order, field use, value conversions.
- `i915_fpc.h`, `i915_fpc_emit.c`, `i915_fpc_translate.c`, `i915_fpc_optimize.c`, `i915_debug_fp.c`: fragment program encoding,
  restrictions and lowering recipes.
- `i915_prim_vbuf.c`, `i915_prim_emit.c`, `i915_clear.c`, `i915_blit.c`, `i915_surface.c`, `i915_flush.c`: primitives, clears, blits.
- `i915_resource_texture.c`, `i915_resource.h`: mip-map and cube layout in memory.
- `i915_screen.c`, `i915_context.h`, `i915_batch.h`, `i915_winsys.h`, `src/gallium/winsys/i915/drm/*`: limits, formats, batch rules.

Linux (commit 21eda3ea, 7.4-rc7):

- `drivers/gpu/drm/i915/gt/gen2_engine_cs.c`, `gt/intel_ring_submission.c`, `gt/intel_ring.c`, `gt/intel_engine_cs.c`,
  `gt/intel_engine_regs.h`, `gt/intel_gpu_commands.h`: ring, flush, breadcrumb, batch start, MI commands.
- `gt/intel_reset.c`, `gt/intel_gt.c`, `gt/intel_gt_regs.h`: reset, unused rings, error register clearing.
- `gt/intel_ggtt_gmch.c`, `gt/intel_ggtt_fencing.c`, `gem/i915_gem_tiling.c`, `gem/i915_gem_stolen.c`: GTT glue, fences, swizzle.
- `drivers/char/agp/intel-gtt.c`, `drivers/char/agp/intel-agp.h`, `include/drm/intel/intel-gtt.h`: GTT entry formats, sizes, flush.
- `arch/x86/kernel/early-quirks.c`, `include/drm/intel/i915_drm.h`: stolen memory base and size.
- `i915_irq.c`, `include/drm/intel/intel_gmd_interrupt_regs.h`, `include/drm/intel/intel_gmd_misc_regs.h`, `i915_reg.h`:
  interrupts, error registers, arbiter and clock-gating registers.
- `intel_clock_gating.c`, `i915_gmch.c`, `include/drm/intel/pci_config.h`, `include/drm/intel/mchbar_regs.h`: clock gating, MCHBAR.
- `i915_pci.c`, `include/drm/intel/pciids.h`: device table and feature flags.
- `i915_getparam.c`, `include/uapi/drm/i915_drm.h`, `gem/i915_gem_execbuffer.c`: kernel-to-user interface.

## 3. Hardware overview

The graphics device is part of the memory controller hub (GMCH). It has no memory of its own: all buffers are pages of system RAM
mapped through one global graphics translation table (GTT), plus a block of RAM the firmware removes from the memory map ("stolen
memory") that holds the firmware framebuffer and, on older chips, the GTT itself.

Blocks relevant to rendering:

- **Command streamer.** One ring buffer (the primary ring, "PRB0", register base 0x2000) feeds a single parser that executes memory
  interface (MI) commands itself and routes 2D commands to the blitter and 3D commands to the render pipeline. Gen2 has additional
  secondary rings and Gen3 two more primary rings; they are unused and must be kept idle. There is no hardware context save and no
  scheduler: all clients share the one ring and the one set of 3D state, so a driver must re-emit all state it depends on whenever
  another client may have used the engine.
- **Blitter.** Rectangular fills and copies with a raster operation, addressed by GTT offset. It honours fence registers for tiled
  surfaces.
- **3D pipeline (Gen3).** Input is post-transform vertices in window coordinates (there is no vertex shader, transform, lighting or
  clipping in hardware; software must do them). Stages: primitive assembly and setup (culling, provoking vertex, depth offset),
  rasterisation (zone renderer on 945 class), a programmable per-pixel stage (the fragment program: up to 64 arithmetic and 32
  texture instructions over 8 samplers), then alpha test, stencil, depth, blend or logic op, dither and write to one colour and one
  depth/stencil buffer.
- **Fence registers.** A small set of registers, each describing one tiled region of the GTT aperture. Both CPU access through the
  aperture and the GPU itself (blitter, and render when asked) use them to detile.
- **Hardware status page.** One 4 KiB page the command streamer writes to on request (`MI_STORE_DWORD_INDEX`), used for request
  completion numbers.

Life of a frame: user mode builds a batch buffer of state and primitive commands with relocations; the kernel binds every referenced
buffer into the GTT (with a fence where needed), patches the relocations, writes a flush, a batch-start command, a breadcrumb store
and a user interrupt into the ring, and advances the ring tail. The streamer executes the batch, writes the sequence number to the
status page and raises the user interrupt. The finished colour buffer is shown by programming a display plane to its GTT address
(see [DisplayLegacy.md](DisplayLegacy.md)).

## 4. Bus resources

### 4.1 Graphics device BARs (0:2.0)

| Chips | BAR0 | BAR1 | BAR2 | BAR3 |
|---|---|---|---|---|
| Gen2 | GMADR: graphics aperture (prefetchable memory) | MMADR: registers; the GTT is in the same BAR at +0x10000 | I/O ports (85x/865) | - |
| Gen3 | MMADR: registers (map 512 KiB) | I/O ports | GMADR: graphics aperture | GTTADR: the GTT entries |

- Gen2 needs 64 KiB of registers mapped; the GTT entries start at offset 0x10000 of the same BAR.
- The aperture size is the size of GMADR on Gen3. On Gen2 it comes from bit 0 of the bridge register `GMCH_CTRL` (section 4.2 note
  under the table: set means 64 MiB, clear means 128 MiB).
- The GTT BAR should be mapped write-combined on Gen3. The aperture is mapped write-combined for CPU access to buffers.
- Interrupt: legacy INTx, level triggered. No MSI is used on these chips (unverified for G33/Pineview, which the reference handles
  with the same code path).

### 4.2 Host bridge configuration registers (0:0.0)

| Offset | Width | Name | Chips | Contents |
|---|---|---|---|---|
| 0x44 | 32 | MCHBAR | all (read by the reference on Gen2 too) | Base of the 16 KiB memory controller register window. On all chips except 915G/GM bit 0 is the enable |
| 0x52 | 16 | GMCH_CTRL | all | Stolen size field, VGA disable (bit 1), Gen2 GMCH enable (0x4), Gen2 aperture size (bit 0) |
| 0x54 | 32 | DEVEN | 915G/GM | Bit 28 enables the MCHBAR window |
| 0x60 | 32 | IFPADDR | 915/945 | Intel flush page address; bit 0 = enabled |
| 0x70 | 64 | IFPADDR | G33, Pineview | Flush page address (low dword at 0x70, high at 0x74); bit 0 = enabled |
| 0x63 | 8 | DRB3 | i830, 845G | Top of RAM in 32 MiB units |
| 0x91 | 8 | ESMRAMC | i830 | TSEG: bit 0 enable, bit 1 set = 1 MiB else 512 KiB |
| 0x9e | 8 | ESMRAMC | 845G, 865G | TSEG: bit 0 enable, bits 2:1 = 2 for 512 KiB, 3 for 1 MiB |
| 0xc4 | 16 | TOUD | 865G | Top of usable DRAM in 64 KiB units |
| 0xc0 | 16 | HPLLCC | 85x | Clock configuration (display side) |
| 0xc8 | 16 | CLOCK_GATE | i830 | Bit 2: L2 cache clock gate disable |
| 0xf0 | 16 | GCFGC | 915 and later | Core and display clock selection (section 15) |

On 85x the DRAM registers are in function 1 of the bridge (0:0.1): DRB3 at 0x43 (32 MiB units) and ESMRAMC at 0x61 (bit 0 enables a
1 MiB TSEG).

When an i830 or 845G reports "local memory" (field value 1), the graphics memory is a separate device, not part of system RAM. Its
size comes from the byte MMIO register at 0x3010 (RDRAM channel type): size = (bit 5 + 1) * {0, 16, 32, 64}[bits 4:3] MiB. The
early boot code reserves nothing in that case. 0 in the field (any chip) means no pre-allocated graphics memory.

`GMCH_CTRL` stolen-memory size field:

| Chips | Field | Encoding |
|---|---|---|
| i830, 845G | bits 6:4 | 0 = none, 1 = dedicated local memory (no stolen RAM), 2 = 512 KiB, 3 = 1 MiB, 4 = 8 MiB |
| 85x, 865G, all Gen3 | bits 7:4 | 1 = 1 MiB, 2 = 4, 3 = 8, 4 = 16, 5 = 32, 6 = 48, 7 = 64, 8 = 128, 9 = 256, 0xa = 96, 0xb = 160, 0xc = 224, 0xd = 352 MiB |

### 4.3 Graphics device configuration registers (0:2.0)

| Offset | Width | Name | Chips | Contents |
|---|---|---|---|---|
| 0x5c | 32 | BSM | Gen3 | Base of stolen memory; bits 31:20 are the address |
| 0xc0 | 8 | GDRST | Gen3 | Reset control (section 15.2) |
| 0xcc | 16 | GCDGMBUS | 915 and later | GMBUS clock (display side) |
| 0xda | 16 | GCFGC2 | | Clock configuration 2 (not used by render code) |
| 0xe4 | 32 | ASLE | | OpRegion software interrupt (display side) |
| 0xe8 | 16 | SWSCI | | Software SCI (display side) |
| 0xf4 | 8 | LBPC | | Legacy backlight (display side) |
| 0xfc | 32 | ASLS | | OpRegion base (display side) |

### 4.4 MCHBAR registers used by the render side

The memory controller registers needed for swizzle detection (section 9.5) are read through a mirror of the MCHBAR window inside
the graphics MMIO BAR: MCHBAR offset X is MMIO offset 0x10000 + X. The reference driver still makes sure the MCHBAR window itself
is enabled before it reads the mirror (whether the mirror works with the window disabled is unverified):

1. On 915G/GM read DEVEN (bridge 0x54); the window is on when bit 28 is set. On every other chip read the 32-bit bridge register
   0x44; the window is on when bit 0 is set. If it is on, stop.
2. If register 0x44 holds no address (or the address is not reserved by the firmware's ACPI/PnP resources), allocate 16 KiB of free
   bus address space aligned to 16 KiB and write its address to 0x44.
3. Turn the window on: 915G/GM set DEVEN bit 28; other chips set bit 0 of 0x44 (read-modify-write).
4. Remember that the driver enabled it; on unload clear the same bit again and release the address range.

| MCHBAR offset | MMIO mirror | Width | Name | Chips | Contents |
|---|---|---|---|---|---|
| 0x200 | 0x10200 | 32 | DCC | 915, 945, Pineview | Bits 1:0 addressing mode (0 single channel, 1 dual asymmetric, 2 dual interleaved); bit 9 "XOR bit 17" select; bit 10 channel XOR disable. A read of 0xffffffff means the window is not reachable |
| 0x206 | 0x10206 | 16 | C0DRB3 | G33 | Channel 0 rank 3 boundary |
| 0x606 | 0x10606 | 16 | C1DRB3 | G33 | Channel 1 rank 3 boundary |
| 0x1a8 | 0x101a8 | 32 | CSHRDDR3CTL | Pineview | Bit 2 set: DDR3 memory (display watermark code only) |

## 5. Register reference

All MMIO registers are 32 bits wide unless noted, little-endian, at the given offset inside MMADR. The ring register offsets and
their field masks are also listed in section 3 of [Gen3.Commands.md](Gen3.Commands.md).

"Masked" registers use their upper 16 bits as a write-enable mask for the lower 16: to set bit n write `(1 << (n + 16)) | (1 << n)`,
to clear it write `(1 << (n + 16))`. Bits whose mask bit is 0 keep their value, so no read-modify-write is needed.

### 5.1 Fence registers

| Offset | Name | Chips |
|---|---|---|
| 0x2000 + 4*i, i = 0..7 | FENCE 0 to 7 | all |
| 0x3000 + 4*(i-8), i = 8..15 | FENCE 8 to 15 | 945G/GM/GME, G33, Pineview |

Gen3 layout:

| Bits | Field |
|---|---|
| 27:20 | Start address of the region in the aperture, in MiB (mask 0x0ff00000) |
| 12 | Tiling: 0 = X, 1 = Y |
| 11:8 | Size: log2(size / 1 MiB) |
| 6:4 | Pitch: log2(pitch / tile width); tile width is 512 bytes, or 128 bytes for Y tiling on every chip except 915G/GM. Maximum value 4 |
| 0 | Valid |

Gen2 layout:

| Bits | Field |
|---|---|
| 26:19 | Start address in units of 512 KiB (mask 0x07f80000) |
| 12 | Tiling: 0 = X, 1 = Y |
| 11:8 | Size: log2(size / 512 KiB); the largest value allowed in the register is 0x100 (128 MiB) |
| 6:4 | Pitch: log2(pitch / 128). Maximum value 6 |
| 0 | Valid |

Writing 0 disables a fence. Follow every write with a read of the same register.

### 5.2 GTT control and errors

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x2020 | PGTBL_CTL | RW | Bit 0 enable (Gen2, 915, 945; the reference never sets it on G33/Pineview). Bits 31:12 physical address of the GTT (Gen2, 915, 945). G33/Pineview: bits 3:1 GTT size (0 = 512 KiB, 1 = 256 KiB, 2 = 128 KiB; the encodings 3 = 1 MiB, 4 = 2 MiB, 5 = 1.5 MiB belong to later chips and do not occur on G33) |
| 0x2024 | PGTBL_ER | RW | Page table error flags, one per client. Individual bits cannot be masked. Write 0 to clear (Gen3; not present on Gen2) |
| 0x2170 | GFX_FLSH_CNTL | W | Write 0 to flush the GTT write path (Gen3) |
| 0x0070 | HIC (i830 class) | RW | Gen2: setting bit 31 starts a chipset write flush; the bit clears when done |

### 5.3 Ring registers (render ring base 0x2000)

| Offset | Name | Fields |
|---|---|---|
| 0x2030 | RING_TAIL | Bits 20:3: offset of the next dword the driver will write (always a multiple of 8) |
| 0x2034 | RING_HEAD | Bits 20:2: offset of the next dword the streamer reads. Bits 31:21 wrap counter. Gen2: bit 0 = streamer is waiting |
| 0x2038 | RING_START | GTT address of the ring buffer, page aligned |
| 0x203c | RING_CTL | Bits 20:12: ring length in bytes minus 4096. Bits 2:1 automatic head report (1 = every 64 KiB, 2 = every 128 KiB). Bit 0 valid (ring enabled). Gen3: bit 11 = streamer is in a wait |
| 0x2080 | HWS_PGA | Bits 31:12: address of the status page: physical on Gen2, 915, 945; GGTT offset on G33 and Pineview |
| 0x2088 | IPEIR | Error identity of the faulting instruction. Write 0 to clear |
| 0x208c | IPEHR | Header dword of the faulting or last executed instruction |
| 0x2090 | INSTDONE | One "done" bit per pipeline unit; used only for hang diagnosis |
| 0x2094 | NOPID | Identifier from the last `MI_NOOP` that carried one |
| 0x2098 | HWSTAM | Status page write mask: a 1 stops the corresponding interrupt status bit from being written to the status page. 32 bits on Gen3, 16 bits on Gen2 |
| 0x209c | MI_MODE (Gen3) | Masked. Bit 8 stop ring; bit 9 (read) ring is idle |
| 0x209c | SCPD0 | Masked; same offset as MI_MODE. Bit 6 FBC ignores 3D activity, bit 5 disable render clock gating in C states. The header marks it "915 and later", but the reference writes bit 6 on 85x and 865G (section 15.1) |
| 0x20c0 | INSTPM | Masked. Bit 11 AGPBUSY interrupt enable (Gen3), bit 12 "self enable" (915GM only, meaning unverified), bit 9 TLB invalidate, bit 5 sync flush |
| 0x20c8 | ACTHD | Address of the instruction being executed (inside a batch: the batch address) |
| 0x20d0 | DMA_FADD | i830 class: DMA fetch address |
| 0x2140 | BBADDR | Address of the next batch-buffer dword (Gen3; unverified on Gen2) |
| 0x21d0 | ECOSKPD | Masked. Bit 0 flip-done semantics for the flip-pending interrupt bits, bit 3 clock gating only in C states (Pineview) |

The other, unused rings have the same four registers at these bases (TAIL = base + 0x30 and so on):

| Ring | Base | Chips |
|---|---|---|
| PRB0 (render) | 0x2000 | all |
| PRB1 | 0x2010 | i830, Gen3 |
| PRB2 | 0x2020 | Gen3 |
| SRB0 | 0x20d0 | Gen2 |
| SRB1 | 0x20e0 | Gen2 |
| SRB2 | 0x20f0 | i830 |
| SRB3 | 0x2100 | i830 |

### 5.4 Interrupt and error registers

| Offset | Name | Access | Purpose |
|---|---|---|---|
| 0x20a0 | IER | RW | Interrupt enable: a 1 lets the IIR bit raise the interrupt line |
| 0x20a4 | IIR | RW1C | Interrupt identity: latched events; write 1 to clear. Can hold a second queued event per bit |
| 0x20a8 | IMR | RW | Interrupt mask: a 1 stops the ISR bit from being latched into IIR |
| 0x20ac | ISR | RO | Live interrupt status |
| 0x20b0 | EIR | RW1C | Error identity |
| 0x20b4 | EMR | RW | Error mask: a 1 stops the error from raising the master error interrupt |
| 0x20b8 | ESR | RO | Live error status |

IIR/IMR/IER/ISR bits on Gen2 and Gen3 (only the low 16 bits exist on Gen2, unverified):

| Bit | Meaning |
|---|---|
| 15 | Master error (any unmasked EIR bit) |
| 14 | Display pipe B horizontal blank |
| 13 | Display pipe A horizontal blank |
| 12 | Sync status |
| 11 | Display plane A flip pending |
| 10 | Display plane B flip pending |
| 9 | Overlay plane flip pending |
| 7 | Display pipe A vertical blank |
| 6 | Display pipe A event (details in the pipe status register) |
| 5 | Display pipe B vertical blank |
| 4 | Display pipe B event |
| 2 | Debug |
| 1 | User interrupt (`MI_USER_INTERRUPT` executed) |
| 0 | ASLE (OpRegion) |

EIR/EMR/ESR bits:

| Bit | Meaning |
|---|---|
| 4 | Page table error (details in PGTBL_ER) |
| 1 | Memory refresh timer error |
| 0 | Instruction error (invalid command; IPEIR/IPEHR hold the details) |

### 5.5 Memory arbiter, power and clock gating

| Offset | Name | Chips | Fields |
|---|---|---|---|
| 0x20cc | MEM_MODE | Gen2 | Masked. Bit 2: display A trickle feed disable (i830/845G) or display trickle feed disable (85x). Bit 3: display B trickle feed disable (i830) |
| 0x20e4 | MI_STATE | Gen2 | Masked. Bit 1 AGPBUSY interrupt enable (85x), bit 0 AGPBUSY i830 mode (85x) |
| 0x20e4 | MI_ARB_STATE | Gen3 | Masked. See below |
| 0x2120 | CACHE_MODE_0 | Gen3 | Masked. Bit 8 pipelined render flush disable, bit 6 IZ optimisation disable, bit 5 ZR optimisation disable, bit 4 depth evict disable, bit 3 colour evict disable, bit 1 depth write disable, bit 0 render cache operational flush disable. Not written by the reference drivers on Gen3 |
| 0x6070 | DEBUG_RESET | i830 | Bit 7 full, bit 8 render, bit 9 display reset. Not used by the reference driver |
| 0x6104 | D_STATE | Gen3 | Bit 3 PLL off in D3, bit 1 graphics clock gating, bit 0 dot clock gating; bit 6 graphics reset (i830) |
| 0x6204 | RENCLK_GATE_D1 | all | Per-unit render clock gate disables (table below) |

MI_ARB_STATE bits (Gen3):

| Bits | Field |
|---|---|
| 15 | Render and texture TLB fetches at low priority |
| 14 | Isochronous requests wait for GTT update (test mode) |
| 13:12 | Isochronous block grant count: 0 = 8 (three planes), 1 = 4 (two planes), 2 = 2 (one plane), 3 = do not use |
| 11 | Allow render writes to complete in C2/C3/C4 |
| 10 | Acknowledge asynchronous flips immediately |
| 9 | Dual data phase disable |
| 8 | Disable bus snooping of cacheable writes from the render stream |
| 7:5 | Time slice for non-isochronous streams: 0 = 1, 1 = 2, 2 = 4, 3 = 6, 4 = 8, 5 = 10, 6 = 14, 7 = 16 |
| 4 | Low-priority grace period: 0 = 4 KiB, 1 = 8 KiB |
| 2 | Display A/B trickle feed disable |
| 0 | Display priority: 0 = A over B, 1 = B over A |

RENCLK_GATE_D1 gate-disable bits:

| Bit | Gen2 unit | Bit | Gen3 unit |
|---|---|---|---|
| 13 | blitter (945GM only) | 16 | MPEG |
| 12 | MPEG (945GM only) | 15 | VLD/IP/PR |
| 11 | PC front end | 14 | motion compensation |
| 10 | PC back end | 13 | BD/BF |
| 9 | windower | 12 | SF/SE (setup) |
| 8 | interpolator | 11 | WM (windower) |
| 7 | colour calculator | 10 | IZ |
| 6 | motion compensation | 9 | PI |
| 5 | MAG | 8 | DI |
| 4 | MECI (must be 0 on 855/865) | 7 | SH/SV |
| 3 | DCMP | 6 | PL/DG/QC/FT |
| 2 | MEC | 5 | SC |
| 1 | MECO | 4 | FL |
| 0 | SV (must be 1 on 855/865) | 3 | DM |
| | | 2 | PS |
| | | 1 | CC |
| | | 0 | BY |

## 6. Access patterns

- **Plain MMIO.** Every render-side register is a directly addressed 32-bit MMIO register. There is no forcewake, no index/data pair
  and no sideband on these chips.
- **Posting reads.** After a write that must take effect before the next step (ring control, fences, interrupt masks, status page
  address), read a register back (normally the same one) to flush the write through the bridge.
- **Masked registers.** MI_MODE, INSTPM, MI_ARB_STATE, MI_STATE, MEM_MODE, SCPD0, ECOSKPD, CACHE_MODE_0: see section 5.
- **Write-1-to-clear with a second latch.** IIR and EIR may hold a second pending event behind the visible one. To clear them fully
  at setup write all ones twice, with a read after each write.
- **Configuration-space access.** Reset (GDRST), stolen memory and the flush page are reached through PCI configuration registers of
  devices 0:2.0 and 0:0.0, not through MMIO.
- **GTT entries.** 32-bit entries written through GTTADR (Gen3) or MMADR + 0x10000 (Gen2). After a run of writes, read back the last
  entry written, then do the chipset flush (section 9.2).
- **Ring writes.** Commands are written to the ring through a normal CPU mapping of its pages; a full memory barrier precedes the
  TAIL register write that hands them to the hardware.

## 7. Initialization

Cold start to an idle, usable render engine. Steps marked (G2) apply to Gen2 only, (G3) to Gen3 only.

1. Find the host bridge at 0:0.0 and the graphics device at 0:2.0; pick the chip class from the device ID table in section 1.
2. Map the BARs (section 4.1). Set the DMA address limit to 36 bits on G33 and Pineview, 32 bits otherwise.
3. Enable the MCHBAR window if needed (section 4.4).
4. Find stolen memory (section 9.1) and reserve it. If the firmware left a framebuffer active, keep its pages.
5. Size the GTT and the aperture (section 9.2). Allocate one zeroed scratch page and point every GTT entry that the firmware did
   not populate at it.
6. Enable the GTT:
   1. (G2) Set bit 2 (value 0x4, GMCH enabled) in bridge word `GMCH_CTRL` and read it back; fail if it did not stick.
   2. (G3) Write 0 to `GFX_FLSH_CNTL` (0x2170).
   3. Write `PGTBL_CTL` with the value the firmware left there (read once at first probe and kept for resume), with bit 0
      cleared. On Gen2, 915 and 945 set bit 0 in that value before writing, then verify by reading back that bit 0 is set;
      fail if not. On G33 and Pineview write it with bit 0 clear and do not check.
   4. (G3) Write 0 to `GFX_FLSH_CNTL` again.
7. Set up the chipset flush page (section 9.2) on Gen3.
8. Detect the bit-6/bit-17 swizzle mode (section 9.5).
9. Clear all fence registers to 0 (8 or 16 of them).
10. Disable and clear interrupts (section 14.1).
11. Clear error state: (G3) write 0 to PGTBL_ER; write 0 to IPEIR; write 0 to EIR, read it back; if bits remain set, set them in EMR
    and write the master error bit (bit 15) to IIR. (Linux runs this sequence after capturing the error state of a hang, not at
    probe on these chips; running it at probe is harmless.)
12. Idle the unused rings: for each ring listed in section 5.3 other than PRB0 that the chip has, write 0 to CTL, HEAD, TAIL and
    START in that order. (An i830 can leave them active after resume, which blocks deep C states.)
13. Apply clock gating and arbiter settings (section 15.1).
14. Allocate the status page (a physically contiguous DMA page on chips with a physical status page, otherwise a page bound in the
    GGTT), zero it, and allocate and bind the ring buffer (16 KiB) and, on i830 and 845G, the 256 KiB scratch area of section 16.
15. Start the ring (section 10.2).
16. Install the interrupt handler and unmask interrupts (section 14.1).
17. Emit the first request. Because there are no contexts, the first batch of every client must carry complete state (section 11.2).

Resume from suspend repeats steps 6 and 9 to 16 and rewrites every GTT entry and every fence register that was in use.

## 8. Firmware

None. These devices load no firmware and have no microcontroller. The only firmware interaction is with the system BIOS: it chooses
the stolen memory size, programs the GTT location and leaves a video BIOS table and an ACPI OpRegion for the display side (see
[DisplayLegacy.md](DisplayLegacy.md)).

## 9. Memory management

### 9.1 Stolen memory

Size comes from `GMCH_CTRL` (section 4.2). Base:

| Chips | Base of stolen memory |
|---|---|
| i830 | DRB3 * 32 MiB - TSEG size - stolen size (DRB3 and ESMRAMC of 0:0.0 at 0x63 and 0x91) |
| 845G | DRB3 * 32 MiB - TSEG size - stolen size (ESMRAMC at 0x9e) |
| 85x | DRB3 * 32 MiB - TSEG size - stolen size (DRB3 at 0x43 and ESMRAMC at 0x61 of 0:0.1) |
| 865G | TOUD * 64 KiB + TSEG size (TOUD at 0xc4, ESMRAMC at 0x9e) |
| Gen3 | BSM (config 0x5c of 0:2.0) masked to bits 31:20 |

On Gen2, 915 and 945 the GTT itself may lie inside stolen memory: read its physical address from PGTBL_CTL bits 31:12, compute its
length as (number of entries * 4), and if that range overlaps the stolen range keep only the larger of the two pieces on either
side. On Gen3 the firmware sometimes places PCI bridge windows over the stolen range; a failed reservation of the range is tolerated
there. (Linux first retries the reservation as [base + 1, end - 1] to get past firmware off-by-one errors, and on chips other
than Gen3 fails the stolen-memory setup if that also fails.) Stolen memory is ordinary RAM reachable through its physical address
and can be bound into the GTT like any other page. The reference does not use stolen memory at all when an IOMMU (VT-d) is
translating the graphics device's DMA.

### 9.2 The global GTT

One flat table of 32-bit entries, one per 4 KiB page of graphics address space.

| Chips | Entry layout |
|---|---|
| Gen2, 915, 945 | Bits 31:12 physical page address; bit 0 valid; bits 2:1 = 3 (value 0x6) marks cacheable system memory, 0 = uncached; bit 1 alone = local memory (i810-style, not used here) |
| G33, Pineview | As above, plus bits 7:4 = physical address bits 35:32 (computed as `(address >> 28) & 0xf0`) |

Number of entries:

| Chips | Mappable (aperture) entries | Total entries |
|---|---|---|
| Gen2 | 64 MiB or 128 MiB / 4 KiB, from GMCH_CTRL bit 0 | same as mappable |
| 915, 945 | size of GMADR / 4 KiB | same as mappable |
| G33, Pineview | size of GMADR / 4 KiB | GTT size from PGTBL_CTL bits 3:1, divided by 4 |

The address space is (total entries * 4 KiB); only the first (mappable entries * 4 KiB) can be reached by the CPU through the
aperture at bus address GMADR. Everything is in one address space shared by all clients; there is no per-process table.

Rules:

- An unused entry points at the scratch page (valid, uncached) so that stray accesses are harmless. The scratch page is one zeroed
  page below 4 GiB, mapped uncached on the CPU side.
- The CPU writes the entries through an uncached or write-combined mapping of the table (GTTADR on Gen3, MMADR + 0x10000 on Gen2;
  the table is (total entries * 4) bytes).
- Use the cacheable type for normal buffers and the uncached type for the scratch page.
- After changing entries: read back the last one written, then perform the chipset flush.
- The hardware caches translations. A buffer must be idle (no unfinished command references it) before its entries are changed.
  The i830 and 845G have an additional defect described in section 16.

Chipset flush (makes CPU writes to RAM visible to the GPU, needed because the GMCH has a write buffer of its own):

- Gen3: a dedicated "flush page" of bus address space; any write to it flushes the buffer. Setup: read the flush page register
  (bridge 0x60 on 915/945; bridge 0x70/0x74 as a 64-bit value on G33/Pineview). If bit 0 is clear, allocate one page of unused bus
  address space and write its address with bit 0 set. Map that page. To flush: memory barrier, then write the value 1 to the first
  dword of the page.
- Gen2: flush the CPU caches on every CPU (`wbinvd`), then set bit 31 of MMIO register 0x70 and poll until it reads back clear
  (50 microsecond steps, 1 second limit).

Ordering of CPU writes made through the aperture (the "GTT domain"): before the GPU or the CPU's own RAM mapping relies on them,
issue a store fence; then, on the chips the reference marks "GGTT not coherent" (all Gen2 and the 915G), also perform the chipset
flush above and an uncached MMIO read (the reference reads RING_TAIL at 0x2030) to give the writes time to land. On 915GM, 945,
G33 and Pineview the fence alone is enough.

### 9.3 Tiling

A tiled surface stores pixels in 4 KiB tiles so that vertically adjacent pixels share a page.

| Tiling | Tile width | Tile height | Chips |
|---|---|---|---|
| X | 512 bytes | 8 rows | Gen3 |
| X | 128 bytes | 32 rows (unverified) | Gen2 |
| Y | 128 bytes | 32 rows | all except 915G/GM |
| Y | 512 bytes | 8 rows (unverified) | 915G/GM |

Constraints for a tiled buffer on these chips:

- The pitch is a power of two, a multiple of the tile width, and at most 8192 bytes.
- Detiling is done only through a fence register, both for CPU access through the aperture and for the blitter. The 3D engine can
  be told the tiling in the buffer packets (section 11.4) or told to use the fence.
- The fenced region must be a power-of-two size, at least 1 MiB on Gen3 and 512 KiB on Gen2, and its GTT offset must be aligned to
  its own size. The buffer is bound with that much address space ("fence size"), larger than the object if necessary.
- On Gen2, 915 and 945 ("unfenced access needs alignment") a tiled buffer must be bound in the CPU-mappable part of the GTT with
  this fence size and alignment whenever the GPU uses it, even when no fence register is requested for it (the 3D engine is
  told the tiling in its packets). On G33 and Pineview that applies only when a fence is requested.
- The reference also requests a fence for every batch buffer on Gen2/Gen3 (so a batch buffer is placed in the mappable part), and
  places batch buffers that carry relocations at GTT offset 256 KiB or above.

### 9.4 Fence management

Fences are a scarce resource (8 or 16). Algorithm:

1. A buffer that is tiled and is about to be used through the aperture, by the blitter, or by a 3D packet with the "use fence" bit
   needs a fence covering its whole binding.
2. Take a free fence register, or steal the least recently used one that is not pinned. Before stealing, wait until the previous
   owner is idle on the GPU, because the GPU reads the fence registers while executing, and remove any CPU mappings of the previous
   owner through the aperture.
3. Compute and write the value (section 5.1): start address, tiling bit, size bits, pitch bits, valid. Read the register back.
4. On release write 0.

### 9.5 Bit-6 and bit-17 swizzling

On some memory configurations the chipset folds physical address bits into bit 6 of the address inside a tile, so the CPU view of a
tiled page through its normal RAM mapping differs from the view through a fence. The mode is detected once:

| Chips | Test (registers read through the MMIO mirror, section 4.4) | X mode | Y mode |
|---|---|---|---|
| Gen2 | none | none | none |
| G33 | 16-bit C0DRB3 (MMIO 0x10206) equals C1DRB3 (MMIO 0x10606) | bits 9 and 10 | bit 9 |
| G33 | otherwise (swizzling varies with page placement) | unknown | unknown |
| 915, 945, Pineview | DCC (MMIO 0x10200) bits 1:0 are 0 or 1 (single channel or asymmetric) | none | none |
| 915, 945, Pineview | interleaved (2), bit 10 set | 9, 10 | 9 |
| 915, 945, Pineview | interleaved, bit 10 clear, bit 9 clear | 9, 10, 11 | 9, 11 |
| 915, 945, Pineview | interleaved, bit 10 clear, bit 9 set | 9, 10, 17 | 9, 17 |
| 915, 945, Pineview | DCC reads 0xffffffff (window unreachable; overrides the rows above) | unknown | unknown |

The tiling interface reports the mode with these codes: 0 none, 1 bit 9, 2 bits 9 and 10, 3 bits 9 and 11, 4 bits 9, 10 and 11,
5 unknown, 6 bits 9 and 17, 7 bits 9, 10 and 17.

The named bits of the byte address are XORed together and the result is XORed into bit 6. Access through a fence hides this from
software, so only direct CPU access to the pages of a tiled object is affected. In the "17" modes the result depends on bit 17 of
the page's physical address, which changes when a page is swapped out and comes back elsewhere: record bit 17 of every page when a
tiled object's pages are released, and when they are next acquired swap the two 64-byte halves of every 128-byte span of each page
whose bit 17 differs from the record. In the "unknown" case the reference keeps the pages of tiled objects pinned in memory so
they never move, and reports "none" (0) to user mode for the swizzle of the tiling (the "physical" swizzle query returns 5).

### 9.6 Address requirements

| Buffer | Requirement |
|---|---|
| Ring buffer, status page (G33/Pineview) | Bound in the GGTT; ring start page aligned |
| Status page (Gen2, 915, 945) | Physical address of a DMA page below 4 GiB |
| Batch buffer | Any GGTT address; on i830/845G see section 16 |
| Blit source and destination | GGTT address, with a fence when tiled |
| Render target, depth buffer, texture, vertex buffer | GGTT address, dword aligned (the low two bits of the address field carry flags) |
| Scanout buffers | Inside the mappable part; see [DisplayLegacy.md](DisplayLegacy.md) |

## 10. Command submission

### 10.1 Command format

Every command starts with a header dword. Bits 31:29 select the client:

| Client | Value | Opcode field | Length field |
|---|---|---|---|
| MI (memory interface) | 0 | bits 28:23 | bits 5:0 (or more) = total dwords - 2; single-dword commands have none |
| 2D (blitter) | 2 | bits 28:22 | bits 7:0 = total dwords - 2 |
| 3D | 3 | bits 28:24, then a sub-opcode in bits 23:16 (group 0x1d) or 23:19 (group 0x1c) | group 0x1d: bits 15:0 = total dwords - 2; other groups are single dwords, except 3DPRIMITIVE |

A header of 0 is `MI_NOOP`. The complete constant list is in [Gen3.Commands.md](Gen3.Commands.md).

MI commands valid on these chips:

| Command | Header | Dwords | Operands and flags |
|---|---|---|---|
| MI_NOOP | 0x00000000 | 1 | |
| MI_USER_INTERRUPT | 0x01000000 | 1 | Raises IIR bit 1 |
| MI_WAIT_FOR_EVENT | 0x01800000 | 1 | Bit 16 overlay flip, bit 6 plane B flip, bit 2 plane A flip, bit 1 plane A scan-line window |
| MI_FLUSH | 0x02000000 | 1 | Bit 0 invalidate the texture (read/map) cache, bit 1 "exe" flush, bit 2 do not flush the render cache, bit 3 scene count, bit 4 end scene, bit 5 invalidate indirect state pointers |
| MI_REPORT_HEAD | 0x03800000 | 1 | Writes the head pointer to the status page |
| MI_ARB_ON_OFF | 0x04000000 | 1 | Bit 0: 1 enable, 0 disable arbitration |
| MI_BATCH_BUFFER_END | 0x05000000 | 1 | Ends a batch; execution returns to the ring |
| MI_OVERLAY_FLIP | 0x08800000 | 2 | Bits 22:21: 0 continue, 1 on, 2 off; dword 1 = overlay register block address (display side) |
| MI_LOAD_SCAN_LINES_INCL | 0x09000000 | 2 | Scan-line window for a later wait (display side) |
| MI_DISPLAY_FLIP | 0x0a000001 (Gen3) | 3 | Plane in bits 21:20; then base address, pitch (display side). Gen2 uses length 2 |
| MI_STORE_DWORD_IMM | 0x10000001 | 3 | Dword 1 = address, dword 2 = value. Bit 22 = the address is a GGTT address (945, G33, Pineview; the reference's Gen3 tests always set it). The 4-dword form with a leading 0 dword is the i965 variant |
| MI_STORE_DWORD_INDEX | 0x10800001 | 3 | Dword 1 = byte offset inside the status page, dword 2 = value |
| MI_LOAD_REGISTER_IMM | 0x11000000 + (2n - 1) | 2n + 1 | n pairs of register offset and value |
| MI_BATCH_BUFFER | 0x18000001 | 3 | Start address, end address (i830 class "bounded" batch) |
| MI_BATCH_BUFFER_START | 0x18800000 | 2 | Bits 7:6 = 2 selects GTT addressing; dword 1 = batch address, with bit 0 set for a non-privileged batch |

`MI_SET_CONTEXT` (0x0c000000) exists in the encoding but there is no usable logical context on these chips; do not emit it.

### 10.2 The ring

The ring is a power-of-two buffer of whole pages (16 KiB in the reference driver, any size up to 2 MiB that the CTL field can hold)
bound in the GGTT.

Bookkeeping:

- `tail` is the software write offset, `head` the last hardware read offset sampled from RING_HEAD bits 20:2.
- Free space = `(head - tail - 64) & (size - 1)`: the tail must never come within one cache line of the head.
- On i830 and 845G treat the ring as 128 bytes shorter than it is: the tail must not point into the last two cache lines.
- Commands are emitted in an even number of dwords so that the tail stays a multiple of 8. Pad with `MI_NOOP`.
- If a command sequence does not fit before the end of the buffer, fill the rest with zeros (`MI_NOOP`) and start at offset 0.
- To submit: memory barrier, then write the new tail to RING_TAIL.

Start (also used after reset and resume):

1. Stop the ring: write the current RING_TAIL value to RING_HEAD and read it back; write 0 to RING_CTL and read it back; write 0 to
   RING_HEAD and RING_TAIL. Check that RING_HEAD bits 20:2 read 0. If not, repeat for up to 20 ms; fail if it never becomes 0.
2. Program the status page. Chips with a physical status page: write the physical address of the page to HWS_PGA. Others: write
   its GGTT offset to HWS_PGA and read it back.
3. Write HWSTAM = 0xfffffffd on the render ring (everything masked except the user interrupt bit, which must stay unmasked on
   these chips).
4. Read RING_HEAD once (some chips need the read before START is accepted). Write the ring's GGTT offset to RING_START.
5. Write the software head to RING_HEAD and read it back; repeat until the readback matches, for up to 50 ms. Write the same value
   to RING_TAIL. Fail if HEAD and TAIL differ afterwards. (After a clean start both are 0.)
6. Write RING_CTL = `(size - 4096) | 1`. Wait up to 5 ms for bit 0 to read back set.
7. (Gen3) Clear the stop bit: write `1 << 24` (mask bit 8 set, value 0) to MI_MODE and read it back.
8. If requests are already queued in the ring, write the real tail to RING_TAIL now.

Stop before reset or suspend (Gen3; Gen2 has no stop bit):

1. Write `(1 << 24) | (1 << 8)` to MI_MODE.
2. Poll MI_MODE bit 9 (idle) for about 1 ms busy-waiting, then up to a stop timeout (100 ms in the reference).
3. Read MI_MODE back. If the idle bit never came but HEAD equals TAIL, treat the ring as stopped.

Idle test: RING_HEAD bits 20:2 equal RING_TAIL bits 20:3 (as byte offsets), and on Gen3 MI_MODE bit 9 is set.

### 10.3 A request

There is one ring for all clients, and no hardware context, so a request is just a span of the ring:

1. **Flush with invalidate** before the batch, because the previous user may have left data in the render cache and the batch may
   sample buffers that were just written. Sequence in the ring:
   1. `MI_FLUSH | bit 0` (plain `MI_FLUSH` when no invalidation is needed).
   2. Twelve times: `MI_STORE_DWORD_INDEX`, byte offset 0x200 (the scratch slot, dword index 0x80, of the status page), 0, and
      `MI_FLUSH | bit 2`. These stores do nothing useful; they delay the streamer until the flush has really completed.
   3. The command of step 1 again.
2. (i830/845G only) the TLB workaround of section 16.
3. **Batch start**: `MI_BATCH_BUFFER_START | (2 << 6)`, then the batch's GGTT address, OR 1 unless the batch is privileged.
   Privileged batches may execute commands that write registers; never mark a user batch privileged.
4. **Breadcrumb**:
   1. `MI_FLUSH`.
   2. Sixteen times: `MI_STORE_DWORD_INDEX`, 0x200, sequence number (again a delay so the flush lands before the completion mark).
   3. Eight times: `MI_STORE_DWORD_INDEX`, 0x100 (the sequence number slot, dword index 0x40), sequence number.
   4. `MI_USER_INTERRUPT`.
   The total is an even number of dwords.
5. Advance the tail.

Completion: the request is complete when the dword at byte offset 0x100 of the status page has reached its sequence number (compare
with wrap-safe signed difference). The user interrupt tells the driver to look. The reference keeps about 200 bytes of ring space
in reserve so that the breadcrumb of a started request can always be written.

A batch buffer is a GGTT-bound buffer of commands ending in `MI_BATCH_BUFFER_END`, padded with one `MI_NOOP` if needed so that its
length is an even number of dwords. The reference user-mode driver uses 4096-byte batches. Batches cannot chain to other batches
on these chips in the reference drivers (unverified whether the hardware allows it).

### 10.4 Blitter commands

BR13 (dword 1 of every blit) holds: bits 15:0 destination pitch in bytes, bits 23:16 raster operation, bits 25:24 colour depth
(0 = 8 bpp, 1 = 16 bpp 565, 2 = 16 bpp 1555, 3 = 32 bpp), bit 30 clipping enable. For 32 bpp set header bits 21 (write alpha) and 20
(write RGB). The header has no tiling bits before the i965: a tiled source or destination must be covered by a fence register, and
its pitch stays in bytes.

| Command | Header | Dwords | Layout after the header |
|---|---|---|---|
| COLOR_BLT | 0x50000003 | 5 | BR13; (height << 16) or width in bytes; destination address; colour |
| SRC_COPY_BLT | 0x50c00004 | 6 | BR13; (height << 16) or width in bytes; destination address; source pitch; source address |
| XY_COLOR_BLT | 0x54000004 | 6 | BR13; (y1 << 16) or x1; (y2 << 16) or x2 (exclusive); destination address; colour |
| XY_SRC_COPY_BLT | 0x54c00006 | 8 | BR13; (y1 << 16) or x1; (y2 << 16) or x2; destination address; (source y << 16) or source x; source pitch; source address |

Raster operations used: 0xf0 (pattern/colour copy) for fills, 0xcc (source copy) for copies. XY coordinates are 16-bit; the
destination address is the address of the surface origin. For 16 bpp fills the colour is in the low 16 bits.

## 11. Rendering state (Gen3 3D pipeline)

All packets below are 3D-client commands. Constants and masks by name are in [Gen3.Commands.md](Gen3.Commands.md); this section
gives every layout. "Class 945" means every Gen3 chip except 915G/GM.

### 11.1 Packet summary

Single-dword packets (opcode in bits 28:24):

| Opcode | Header base | Packet |
|---|---|---|
| 0x06 | 0x66000000 | Anti-aliasing line widths |
| 0x07 | 0x67000000 | Raster rules |
| 0x08 | 0x68000000 | Back-face stencil operations |
| 0x09 | 0x69000000 | Back-face stencil masks |
| 0x0b | 0x6b000000 | Independent alpha blend |
| 0x0c | 0x6c000000 | Modes 5 (cache flushes) |
| 0x0d | 0x6d000000 | Modes 4 (logic op, stencil masks) |
| 0x15 | 0x75000000 | Fog colour |
| 0x16 | 0x76000000 | Texture coordinate set bindings |
| 0x1c, sub 0x10 | 0x7c800000 | Scissor enable |
| 0x1c, sub 0x11 | 0x7c880000 | Depth sub-rectangle disable |

Multi-dword packets (opcode 0x1d, sub-opcode in bits 23:16, low 16 bits = total dwords - 2):

| Sub-opcode | Header base | Packet | Total dwords |
|---|---|---|---|
| 0x00 | 0x7d000000 | Map (texture) state | 2 + 3 per map |
| 0x01 | 0x7d010000 | Sampler state | 2 + 3 per sampler |
| 0x04 | 0x7d040000 | Load state immediate 1 (S0 to S7) | 1 + number of words |
| 0x05 | 0x7d050000 | Pixel shader program | 1 + 3 per instruction |
| 0x06 | 0x7d060000 | Pixel shader constants | 2 + 4 per constant |
| 0x07 | 0x7d070000 | Load indirect state | 1 + 2 per block (1 for the dynamic block) |
| 0x80 | 0x7d800003 | Drawing rectangle | 5 |
| 0x81 | 0x7d810001 | Scissor rectangle | 3 |
| 0x83 | 0x7d830000 | Stipple pattern | 2 |
| 0x85 | 0x7d850000 | Destination buffer variables | 2 |
| 0x88 | 0x7d880000 | Constant blend colour | 2 |
| 0x89 | 0x7d890002 | Fog mode | 4 |
| 0x8e | 0x7d8e0001 | Buffer info (colour or depth buffer) | 3 |
| 0x8f | 0x7d8f0000 | Map palette load (32-bit entries) | 2 + entries (unverified) |
| 0x97 | 0x7d970000 | Depth offset scale | 2 |
| 0x98 | 0x7d980000 | Default Z | 2 |
| 0x99 | 0x7d990000 | Default diffuse | 2 |
| 0x9a | 0x7d9a0000 | Default specular | 2 |
| 0x9c | 0x7d9c0005 | Clear parameters | 7 |

Primitive packet: opcode 0x1f, header base 0x7f000000 (section 11.11).

### 11.2 Order of emission and required flushes

The hardware keeps whatever state was last sent, by any client. A client that cannot prove it was the last user of the engine
sends everything, in this order (the order the reference uses; every packet is independent, but the drawing rectangle is sent last
because sending it also commits buffer changes):

1. `MI_FLUSH` if required (see below).
2. The invariant block: anti-aliasing widths, default diffuse 0, default specular 0, default Z 0, coordinate set bindings,
   raster rules, depth sub-rectangle disable, load-indirect with no blocks.
3. Load state immediate 1 with S0 to S6.
4. Dynamic state: modes 4, depth offset scale, independent alpha blend, constant blend colour, back-face stencil ops, back-face
   stencil masks, stipple, scissor enable, scissor rectangle.
5. Static state: buffer info (colour), buffer info (depth), destination buffer variables.
6. Map state, sampler state.
7. Pixel shader constants, pixel shader program.
8. Drawing rectangle.
9. Primitives.

Flush rules:

- Changing the colour or depth buffer (address, pitch, format): precede with `MI_FLUSH | bit 0` (flush the render cache and
  invalidate the map cache), because the old target may be used as a texture next.
- Changing only the drawing rectangle offset, or toggling early depth test: precede with `MI_FLUSH | bit 2` (a pipeline flush that
  leaves the render cache alone).
- Before reading a render target on the CPU or presenting it: a plain `MI_FLUSH` (the kernel's request flush provides this).

### 11.3 Invariant state

| Packet | Value | Meaning |
|---|---|---|
| Anti-aliasing (0x06) | header or bit 16, bits 15:14 = 1; bit 8, bits 7:6 = 1 | End-cap AA region width 1.0 and AA region width 1.0. Width codes: 0 = 0.5, 1 = 1.0, 2 = 2.0, 3 = 4.0; bits 16 and 8 are the modify enables |
| Default diffuse, specular, Z | header, then one dword 0 | Values used when the vertex has no such component (colours as ARGB8888, Z as float) |
| Coordinate set bindings (0x16) | 3 bits per texture unit n at bit 3n = n | Unit n uses vertex coordinate set n |
| Raster rules (0x07) | see below | |
| Depth sub-rectangle disable | 0x7c880002 | Turns the legacy depth sub-rectangle off |
| Load indirect (0x07) | 0x7d070000, then 0 | No indirect state blocks; all state comes inline |

Raster rules bits: bit 15 point rule modify enable, bit 13 point rasterisation rule (1 = OpenGL), bit 10 texkill 3D/4D modify
enable, bit 9 texkill tests 4 components (0 = 3), bit 8 line strip provoking vertex modify enable with value in bits 7:6, bit 5
triangle fan provoking vertex modify enable with value in bits 4:3. The reference sends: point rule enable with the OpenGL rule,
line strip provoking vertex 1, triangle fan provoking vertex 2, texkill 4D.

Load indirect, when used: header bits 13:8 select the blocks present, in this order: static 0x01, dynamic 0x02, sampler 0x04, map
0x08, program 0x10, constants 0x20 (so header bit = block bit << 8). Each block except dynamic is two dwords: address (low two bits:
bit 1 force load, bit 0 valid) and length in dwords minus 1 in bits 7:0 (unverified minus-one). The dynamic block is one dword:
address, bit 1 reset, bit 0 valid. The reference never uses indirect state.

### 11.4 Buffers

**Buffer info** (3 dwords), one packet per buffer:

| Dword | Bits | Field |
|---|---|---|
| 1 | 28 | Auxiliary buffer id |
| 1 | 27:24 | Buffer id: 3 = back (colour) buffer, 7 = depth buffer |
| 1 | 23 | Use fence register for tiling information |
| 1 | 22 | Tiled surface |
| 1 | 21 | Tile walk: 0 = X, 1 = Y |
| 1 | 13:2 | Pitch in dwords (so bits 13:0 are the pitch in bytes, a multiple of 4) |
| 2 | 31:2 | GGTT address of the buffer origin (relocation, written by the render engine) |

**Destination buffer variables** (2 dwords), dword 1:

| Bits | Field |
|---|---|
| 31 | Classic early depth test (class 945 only) |
| 30 | Texture default colour convention: 0 = OpenGL, 1 = Direct3D |
| 29 | Zone-renderer early depth test |
| 28 | LOD pre-clamp: 1 = OpenGL behaviour |
| 27:26 | Dither pattern select |
| 25 | Blend in linear gamma space |
| 24 | Disable enhanced dithering (debug) |
| 23:20 | Destination origin horizontal bias, in 1/16 pixel (8 = 0.5) |
| 19:16 | Destination origin vertical bias, in 1/16 pixel (8 = 0.5) |
| 14:12 | Channel write select for 4:2:2 targets |
| 11:8 | Colour buffer format |
| 3:2 | Depth buffer format: 0 = 16-bit fixed, 1 = 16-bit float, 2 = 24-bit fixed with 8 bits of stencil (or unused) |
| 1 | Vertical line stride (render every other line) |
| 0 | Vertical line stride offset |

Colour buffer formats: 0 = 8-bit, 1 = RGB555, 2 = RGB565, 3 = ARGB8888, 4 = YCrCb swap Y, 5 = YCrCb normal, 6 = YCrCb swap UV,
7 = YCrCb swap UV and Y, 8 = ARGB4444, 9 = ARGB1555, 10 = ARGB2101010.

The reference sends: both biases 8, LOD pre-clamp OpenGL, OpenGL default colour, the two formats, and classic early depth only when
all of these hold: class 945 chip, the depth buffer is tiled, and the fragment program does not write depth. Toggling early depth
needs a pipeline flush.

Render-target format rules:

- The hardware writes pixels in B, G, R, A byte order (ARGB little-endian words). To render to an RGBA-ordered buffer the
  fragment program must swap red and blue in its output (section 11.10), the per-channel write-disable bits and the constant blend
  colour must be permuted the same way, and blend factors need care (below).
- 8-bit targets store the green channel of the pipeline output. For an alpha-only target the program copies alpha to all channels,
  and "destination alpha" blend factors must be replaced by "destination colour" factors.
- Targets without alpha (X8 formats): replace destination-alpha factors by ONE and inverse-destination-alpha by ZERO.
- Depth 24-bit with or without stencil uses format 2; 16-bit depth uses format 0.

**Drawing rectangle** (5 dwords):

| Dword | Field |
|---|---|
| 1 | Bit 30 disable the depth buffer origin offset; bits 27:26 dither offset X; bits 25:24 dither offset Y |
| 2 | Clip minimum: (ymin << 16) or xmin, in buffer coordinates |
| 3 | Clip maximum, inclusive: (ymax << 16) or xmax |
| 4 | Drawing origin: (y << 16) or x. Vertex window coordinates are relative to this origin |

To render to a mip level or cube face stored inside a larger buffer, set origin and clip minimum to the image position (x, y) and
the maximum to (x + width - 1, y + height - 1). Coordinates are limited to the 2048 range: if y + height reaches 2048, move the
buffer address forward instead: subtract a multiple of 8 rows from y (so tiles stay aligned) and add (rows * pitch) to the buffer
info address.

**Scissor**: enable packet `0x7c800000 | 0x3` (bit 1 = modify, bit 0 = enable) or `0x7c800000 | 0x2` to disable. Rectangle packet
(3 dwords): (ymin << 16) or xmin; (ymax << 16) or xmax, both inclusive, in drawing-rectangle-relative coordinates.

**Depth offset scale** (2 dwords): one float, the slope scale factor. The constant term is S7.

### 11.5 Load state immediate 1 (S0 to S7)

Header `0x7d040000 | mask | (count - 1)`, where mask bit (4 + n) says word Sn is present and the words follow in ascending order.

**S0** vertex buffer: bits 27:2 GGTT address of vertex 0 for indirect primitives (relocation); bit 0 disables automatic vertex
cache invalidation. Send 0 when drawing only inline primitives.

**S1**: bits 29:24 vertex width in dwords; bits 21:16 vertex pitch (distance between vertices) in dwords; bits 15:0 highest valid
vertex index (0 in the reference). Width and pitch are normally equal.

**S2** texture coordinate formats, 4 bits per coordinate set n at bit 4n: 0 = 2 floats, 1 = 3 floats, 2 = 4 floats, 3 = 1 float,
4 = 2 half-floats (16-bit), 5 = 4 half-floats, 0xf = not present.

**S3**: per coordinate set, perspective-disable and wrap-shortest flags (4 bits per set, set 0 in bits 31:28; unverified layout).
The reference sends 0.

**S4**:

| Bits | Field |
|---|---|
| 31:23 | Point width in pixels (1 to 255 used) |
| 22:19 | Line width in half pixels (2 = one pixel; range 1 to 15) |
| 18 | Flat shade alpha |
| 17 | Flat shade fog |
| 16 | Flat shade specular |
| 15 | Flat shade colour |
| 14:13 | Cull mode: 0 = both, 1 = none, 2 = cull clockwise, 3 = cull counter-clockwise |
| 12 | Vertex has point width |
| 11 | Vertex has specular colour and fog factor |
| 10 | Vertex has diffuse colour |
| 9 | Vertex has depth offset |
| 8:6 | Position format: 1 = XYZ, 2 = XYZW, 3 = XY, 4 = XYW |
| 5 | Force default diffuse |
| 4 | Force default specular |
| 3 | Local (per-vertex) depth offset enable |
| 2 | Vertex has fog parameter |
| 1 | Sprite point enable |
| 0 | Line anti-aliasing enable |

**S5**:

| Bits | Field |
|---|---|
| 31 | Write disable alpha |
| 30 | Write disable red |
| 29 | Write disable green |
| 28 | Write disable blue |
| 27 | Force the default point size (ignore the vertex point width) |
| 26 | Draw the last pixel of lines |
| 25 | Global depth offset enable |
| 24 | Fog enable |
| 23:16 | Stencil reference value |
| 15:13 | Stencil test function |
| 12:10 | Stencil fail operation |
| 9:7 | Stencil pass, depth fail operation |
| 6:4 | Stencil pass, depth pass operation |
| 3 | Stencil write enable |
| 2 | Stencil test enable |
| 1 | Colour dither enable |
| 0 | Logic op enable |

**S6**:

| Bits | Field |
|---|---|
| 31 | Alpha test enable |
| 30:28 | Alpha test function |
| 27:20 | Alpha reference value |
| 19 | Depth test enable |
| 18:16 | Depth test function |
| 15 | Colour blend enable |
| 14:12 | Blend function |
| 11:8 | Source blend factor |
| 7:4 | Destination blend factor |
| 3 | Depth write enable |
| 2 | Colour write enable |
| 1:0 | Provoking vertex for triangle lists and strips (0 = first, 2 = last) |

**S7**: global depth offset constant, a float.

Enumerations:

| Value | Compare function | Stencil operation | Blend function |
|---|---|---|---|
| 0 | always | keep | add |
| 1 | never | zero | subtract |
| 2 | less | replace | reverse subtract |
| 3 | equal | increment, saturate | min |
| 4 | less or equal | decrement, saturate | max |
| 5 | greater | increment, wrap | |
| 6 | not equal | decrement, wrap | |
| 7 | greater or equal | invert | |

Blend factors: 1 = zero, 2 = one, 3 = source colour, 4 = inverse source colour, 5 = source alpha, 6 = inverse source alpha,
7 = destination alpha, 8 = inverse destination alpha, 9 = destination colour, 0xa = inverse destination colour, 0xb = source alpha
saturate, 0xc = constant colour, 0xd = inverse constant colour, 0xe = constant alpha, 0xf = inverse constant alpha.

Logic operations (modes 4): 0 = clear, 1 = nor, 2 = and inverted, 3 = copy inverted, 4 = and reverse, 5 = invert, 6 = xor, 7 = nand,
8 = and, 9 = equivalent, 0xa = no-op, 0xb = or inverted, 0xc = copy, 0xd = or reverse, 0xe = or, 0xf = set.

Value conversions:

- Line width field = clamp(trunc(width * 2), 1, 15). Point width field = clamp(round(size), 1, 255).
- Flat shading sets bits 18, 16 and 15 together.
- The hardware culls by winding in window coordinates (y down). Map "cull back faces" to clockwise or counter-clockwise from the
  API's front-face convention.
- The two-sided stencil state has no winding switch: the front set (S5 and modes 4) applies to one fixed winding and the back
  set (packets 0x08 and 0x09) to the other, so swap the two sets when the API's front face is counter-clockwise.

### 11.6 Other per-draw packets

**Modes 4** (0x0d): bit 23 logic op function modify enable with function in bits 21:18; bit 17 stencil test mask modify enable with
mask in bits 15:8; bit 16 stencil write mask modify enable with mask in bits 7:0. These are the front-face stencil masks.

**Independent alpha blend** (0x0b): bit 23 modify enable; bit 22 enable (separate alpha blending on); bit 21 modify function with
function in bits 18:16; bit 11 modify source factor with factor in bits 9:6; bit 5 modify destination factor with factor in bits
3:0. When off, alpha uses the S6 function and factors.

**Constant blend colour** (0x88): one dword ARGB8888.

**Back-face stencil ops** (0x08): bit 23 reference modify enable with reference in bits 22:15; bit 14 function modify enable with
test function in bits 13:11, fail op in 10:8, depth-fail op in 7:5, pass op in 4:2; bit 1 two-sided modify enable; bit 0 two-sided
stencil enable. To turn two-sided stencil off send the header with only bit 1 set.

**Back-face stencil masks** (0x09): bit 17 test mask modify enable with mask in bits 15:8; bit 16 write mask modify enable with
mask in bits 7:0.

**Stipple** (0x83): dword 1 bit 16 enable, bits 15:0 a 4 x 4 pattern. A 32 x 32 API pattern is reduced by taking the low 4 bits of
rows 0, 4, 8 and 12; row 0 goes to bits 15:12, row 4 to 11:8, row 8 to 7:4, row 12 to 3:0.

**Fog colour** (0x15): red in bits 23:16, green 15:8, blue 7:0.

**Fog mode** (0x89, 4 dwords): dword 1 bit 31 function modify enable with function in bits 29:28 (0 = per-vertex, 1 = pixel
exponential, 2 = pixel exponential squared, 3 = pixel linear); bit 27 index modify enable with fog index source in bits 26:25
(0 = Z, 1 = W); bit 24 C1/C2 modify enable; bit 23 density modify enable; C1 as fixed point in bits 19:4 (1.0 = 1 << 13). Dword 2:
C2, fixed point with 1.0 = 1 << 16. Dword 3: density, fixed point with 1.0 = 1 << 16. The reference does not use hardware fog; it
passes a fog coordinate to the fragment program instead.

**Modes 5** (0x0c): bit 18 flush the render cache, bit 16 flush the texture cache.

### 11.7 Vertex format

Vertices are arrays of dwords. Components appear in this fixed order, each present only if enabled in S4 and S2:

| Order | Component | Size | Enabled by |
|---|---|---|---|
| 1 | Position: X, Y, Z (and W = 1/w for perspective) in window coordinates, floats | 2 to 4 dwords | S4 bits 8:6 |
| 2 | Point width, float | 1 | S4 bit 12 |
| 3 | Diffuse colour, bytes B, G, R, A in memory (ARGB8888 word) | 1 | S4 bit 10 |
| 4 | Specular colour in B, G, R with the fog factor in the A byte | 1 | S4 bit 11 |
| 5 | Fog parameter, float | 1 | S4 bit 2 |
| 6 | Texture coordinate sets 0 to 7 | per S2 | S2 nibble not 0xf |

The vertex size in dwords goes to both fields of S1. Position XYZW is required whenever texture coordinates must be interpolated
with perspective correction. All transformation, lighting, clipping to the view volume and the viewport transform happen in
software before vertices reach the hardware; the hardware clips only to the drawing rectangle and scissor (guard-band behaviour
beyond the 2048 range is unverified).

### 11.8 Map (texture) state

Header `0x7d000000 | (3 * n)`, then one dword with a bit set for each of the 16 map slots being loaded (bit i = slot i), then three
dwords per loaded map in ascending slot order.

| Dword | Bits | Field |
|---|---|---|
| MS2 | 31:2 | GGTT address of the texture image origin (relocation, read by the sampler; dword aligned) |
| MS2 | 31 | The header also names bit 31 "untrusted surface", overlapping the address; the reference never sets it (meaning unverified) |
| MS2 | 1 | Vertical line stride (sample every other line); the header gives the vertical line stride offset the same bit 1, so where the offset bit lives is unverified. The reference writes 0 to bits 1:0 |
| MS3 | 31:21 | Height - 1 |
| MS3 | 20:10 | Width - 1 |
| MS3 | 9:7 | Surface format class |
| MS3 | 6:3 | Texel format inside the class |
| MS3 | 2 | Use fence register for tiling |
| MS3 | 1 | Tiled surface |
| MS3 | 0 | Tile walk: 0 = X, 1 = Y |
| MS4 | 31:21 | Pitch in dwords - 1 |
| MS4 | 20:15 | Cube face enables: bit 20 -X, 19 +X, 18 -Y, 17 +Y, 16 -Z, 15 +Z |
| MS4 | 14:9 | Maximum LOD, unsigned 4.2 fixed point (quarter levels) |
| MS4 | 8 | Mip layout select. The header names 0 "legacy" and "below, left of pitch" and 1 "right, left of pitch". The reference writes 0 on every chip, for both the 915 and the 945 layouts of section 11.13 (the chip decides which of the two it reads); what 1 selects is unverified |
| MS4 | 7:0 | Volume depth - 1 |

Bit 9 of MS3 doubles as the palette select for indexed formats (it overlaps the top bit of the format class as the header defines
it; unverified which reading the hardware uses for non-indexed formats).

Format classes and texel formats:

| Class (bits 9:7) | Texel format values (bits 6:3) |
|---|---|
| 1: 8-bit | 0 = I8, 1 = L8, 2 = A4P4, 3 = P4A4, 4 = A8, 5 = MONO8 |
| 2: 16-bit | 0 = RGB565, 1 = ARGB1555, 2 = ARGB4444, 3 = AY88 (luminance and alpha), 5 = 88DVDU, 6 = bump 655 LDVDU, 7 = I16, 8 = L16, 9 = A16 |
| 3: 32-bit | 0 = ARGB8888, 1 = ABGR8888, 2 = XRGB8888, 3 = XBGR8888, 4 = QWVU8888, 5 = AXVU8888, 6 = LXVU8888, 7 = XLVU8888, 8 = ARGB2101010, 9 = ABGR2101010, 0xa = AWVU2101010, 0xb = GR1616, 0xc = VU1616, 0xd = x8 I24, 0xe = x8 L24, 0xf = x8 A24 |
| 5: 4:2:2 | 0 = swap Y (UYVY), 1 = normal (YUYV), 2 = swap UV, 3 = swap UV and Y |
| 6: compressed | 0 = DXT1 (with 1-bit alpha), 1 = DXT2/3, 2 = DXT4/5, 3 = FXT1, 4 = DXT1 RGB |
| 7: 4-bit indexed | palette formats |

Sampling a depth texture: 16-bit depth as L16; 24-bit depth as x8 L24, x8 I24 or x8 A24 depending on how the result should be
replicated into channels. The reference sets all six cube face enables for every map, points MS2 at the start of the texture
buffer (relocation delta 0; the first level used is chosen through the LOD fields, not the address), takes MS3 width and height
from level 0 of the texture (not from the first level the view uses), sets MS3 bit 1 for X and Y tiling and bit 0 for Y tiling,
and never sets bit 2.

Maximum LOD in MS4 (quarter levels; `first` and `last` are the first and last levels of the view, `maxlod16` the API maximum LOD
in 1/16 units after the clamping of section 11.9):

- No mip filter: max = first * 4.
- Otherwise: max = min(maxlod16 / 4 + first * 4, last * 4).
- If the result is 0, write 1 (a quarter level), so that the hardware still chooses between the min and mag filters on a texture
  with one level.

### 11.9 Sampler state

Header `0x7d010000 | (3 * n)`, then a 16-bit mask of sampler slots, then three dwords per sampler.

| Dword | Bits | Field |
|---|---|---|
| SS2 | 31 | Reverse gamma (sRGB decode) |
| SS2 | 30 | Packed to planar conversion |
| SS2 | 29 | YUV to RGB colour space conversion |
| SS2 | 28:27 | Chroma key index |
| SS2 | 26:22 | Base mip level |
| SS2 | 21:20 | Mip filter: 0 = none, 1 = nearest, 3 = linear |
| SS2 | 19:17 | Magnification filter |
| SS2 | 16:14 | Minification filter |
| SS2 | 13:5 | LOD bias, signed 4.4 fixed point (1.0 = 0x10) |
| SS2 | 4 | Shadow compare enable |
| SS2 | 3 | Maximum anisotropy: 0 = 2, 1 = 4 |
| SS2 | 2:0 | Shadow compare function |
| SS3 | 31:24 | Minimum LOD, unsigned 4.4 fixed point |
| SS3 | 17 | Kill pixel on chroma key match |
| SS3 | 16 | Keyed texture filter |
| SS3 | 15 | Chroma key enable |
| SS3 | 14:12 | Address mode for U |
| SS3 | 11:9 | Address mode for V |
| SS3 | 8:6 | Address mode for W |
| SS3 | 5 | Coordinates are normalised (0 = texel units, for rectangle textures) |
| SS3 | 4:1 | Index of the map this sampler reads |
| SS3 | 0 | De-interlacer enable |
| SS4 | 31:0 | Border colour, ARGB8888 |

Filters (min and mag): 0 = nearest, 1 = linear, 2 = anisotropic, 3 = 4x4 kernel 1, 4 = 4x4 kernel 2, 5 = 4x4 flat, 6 = 6x5 mono.
Address modes: 0 = wrap, 1 = mirror, 2 = clamp to edge, 3 = cube, 4 = clamp to border, 5 = mirror once.

Conversions and rules:

- Anisotropy above 1 selects the anisotropic filter for both min and mag; above 2 also sets bit 3.
- LOD bias field = clamp(trunc(bias * 16), -256, 255).
- API minimum and maximum LOD are converted to 1/16 units (trunc(lod * 16)), each clamped to [0, 176] (level 11), and the
  maximum is raised to the minimum if it is smaller.
- SS3 minimum LOD (1/16 units): no mip filter: first * 16; otherwise min(minlod16 + first * 16, last * 16), where `first` and
  `last` are the view's level range. The maximum goes into MS4 (section 11.8).
- The SS3 map index field is set to the sampler's own unit number (sampler i reads map i).
- Shadow comparison requires the 4x4 flat filter for both min and mag, and the hardware compares in the opposite sense to OpenGL:
  program the function from this table (API function to hardware function): never to always, less to less-or-equal, less-or-equal
  to less, greater to greater-or-equal, greater-or-equal to greater, equal to not-equal, not-equal to equal, always to never.
- There is no "clamp" (half-border) mode; use clamp to edge.
- Cube maps: clamp to edge on all three axes (the reference does not use mode 3).
- One-dimensional textures are 2D textures of height 1 with the V address mode field 0.
- 4:2:2 textures set bit 29; sRGB textures set bit 31.

### 11.10 Fragment programs

**Packets.** Constants: header `0x7d060000 | (4 * n)`, a mask dword with bit i set for each constant register present (the reference
sends registers 0 to n-1, mask `(1 << n) - 1`), then four floats (x, y, z, w) per register. Program: header `0x7d050000 | (3 * k - 1)`
where k is the number of instructions including declarations, then three dwords per instruction. Declarations come first, then
code. A program with no instructions is rejected by the hardware.

**Registers.**

| Type code | Name | Count | Use |
|---|---|---|---|
| 0 | R | 16 | Temporaries, preserved across phases |
| 1 | T | 11 | Interpolated inputs: 0 to 7 texture coordinate sets, 8 diffuse, 9 specular, 10 fog and W |
| 2 | CONST | 32 | Constants from the constants packet |
| 3 | S | 16 | Samplers (only in declarations and as the sampler operand of texture instructions) |
| 4 | OC | 1 | Output colour |
| 5 | OD | 1 | Output depth (in the W channel) |
| 6 | U | 3 | Scratch temporaries, not preserved across phases |

**Limits.** 64 arithmetic instructions, 32 texture instructions, 27 declarations, 4 phases of texture indirection.

**Opcodes** (bits 28:24 of the first dword):

| Code | Name | Operation (per enabled destination channel unless noted) |
|---|---|---|
| 0x00 | NOP | |
| 0x01 | ADD | src0 + src1 |
| 0x02 | MOV | src0 |
| 0x03 | MUL | src0 * src1 |
| 0x04 | MAD | src0 * src1 + src2 |
| 0x05 | DP2ADD | src0.x*src1.x + src0.y*src1.y + src2.x, replicated |
| 0x06 | DP3 | 3-component dot product, replicated |
| 0x07 | DP4 | 4-component dot product, replicated |
| 0x08 | FRC | src0 - floor(src0) |
| 0x09 | RCP | 1 / src0.x, replicated |
| 0x0a | RSQ | 1 / sqrt(abs(src0.x)), replicated |
| 0x0b | EXP | 2 ^ src0.x, replicated |
| 0x0c | LOG | log2(abs(src0.x)), replicated |
| 0x0d | CMP | src0 >= 0 ? src1 : src2 |
| 0x0e | MIN | min(src0, src1) |
| 0x0f | MAX | max(src0, src1) |
| 0x10 | FLR | floor(src0) |
| 0x11 | MOD | The header describes it as src0 fmod 1.0 (one source); the reference never emits it, so the exact behaviour (sign handling, use of src1) is unverified. Use FRC for the fractional part |
| 0x12 | TRC | truncate toward zero |
| 0x13 | SGE | src0 >= src1 ? 1.0 : 0.0 |
| 0x14 | SLT | src0 < src1 ? 1.0 : 0.0 |
| 0x15 | TEXLD | Sample: dest = texture(sampler, coordinate) |
| 0x16 | TEXLDP | Projective sample: coordinate divided by its 4th component |
| 0x17 | TEXLDB | Sample with LOD bias taken from the 4th coordinate component |
| 0x18 | TEXKILL | Discard the pixel if any of the first 3 (or 4, per raster rules) coordinate components is negative |
| 0x19 | DCL | Declaration |

**Arithmetic instruction** (three dwords A0, A1, A2):

| Dword | Bits | Field |
|---|---|---|
| A0 | 28:24 | Opcode |
| A0 | 22 | Saturate the result to [0, 1] |
| A0 | 21:19 | Destination register type |
| A0 | 17:14 | Destination register number |
| A0 | 13:10 | Destination write mask: bit 10 X, 11 Y, 12 Z, 13 W |
| A0 | 9:7 | Source 0 register type |
| A0 | 6:2 | Source 0 register number |
| A1 | 31, 30:28 | Source 0 X: negate, channel select |
| A1 | 27, 26:24 | Source 0 Y: negate, channel select |
| A1 | 23, 22:20 | Source 0 Z: negate, channel select |
| A1 | 19, 18:16 | Source 0 W: negate, channel select |
| A1 | 15:13 | Source 1 register type |
| A1 | 12:8 | Source 1 register number |
| A1 | 7, 6:4 | Source 1 X: negate, channel select |
| A1 | 3, 2:0 | Source 1 Y: negate, channel select |
| A2 | 31, 30:28 | Source 1 Z: negate, channel select |
| A2 | 27, 26:24 | Source 1 W: negate, channel select |
| A2 | 23:21 | Source 2 register type |
| A2 | 20:16 | Source 2 register number |
| A2 | 15, 14:12 | Source 2 X: negate, channel select |
| A2 | 11, 10:8 | Source 2 Y: negate, channel select |
| A2 | 7, 6:4 | Source 2 Z: negate, channel select |
| A2 | 3, 2:0 | Source 2 W: negate, channel select |

Channel select values: 0 = X, 1 = Y, 2 = Z, 3 = W, 4 = constant 0.0, 5 = constant 1.0. Selects 4 and 5 work on any register, so the
literals 0, 1 and -1 never need a constant register. Unused sources are encoded as zero bits.

**Texture instruction** (T0, T1, T2):

| Dword | Bits | Field |
|---|---|---|
| T0 | 28:24 | Opcode (0x15 to 0x18) |
| T0 | 21:19 | Destination register type |
| T0 | 17:14 | Destination register number |
| T0 | 3:0 | Sampler number |
| T1 | 26:24 | Coordinate register type |
| T1 | 20:17 | Coordinate register number |
| T2 | | 0 |

A texture instruction writes all four channels of its destination and reads its coordinate register as it is: no swizzle, no
negation, no write mask. TEXKILL has no meaningful destination or sampler.

**Declaration** (D0, D1 = 0, D2 = 0):

| Bits of D0 | Field |
|---|---|
| 28:24 | 0x19 |
| 23:22 | Sampler type, for S registers: 0 = 2D, 1 = cube, 2 = volume |
| 21:19 | Register type (T or S) |
| 17:14 | Register number |
| 13:10 | Channel mask of the components used, for T registers (bit 10 X, 11 Y, 12 Z, 13 W); must be 0 for S registers |

Every T and S register a program uses must be declared once. T numbers run 0 to 10 and S numbers 0 to 15.

**Restrictions.**

- An instruction may read at most one distinct CONST register. If it needs two, first copy one to a U (or R) temporary.
- Phases: the program is split into phases at texture indirections. Start counting at 1, and remember for each R register the
  phase in which it was last written (by any instruction, arithmetic or texture). A texture instruction adds one to the count when
  its destination is OC or OD, and adds one (again) when its coordinate is an R register last written in the current phase. At
  most 4 phases. U registers lose their contents at a phase boundary.
- Allowed channel masks in T declarations: X, XY, XYZ, W alone, or XYZW. For the diffuse and specular registers the masks XZ, XW
  and XZW must not be used. The reference declares diffuse as XYZW and specular as XYZ.
- A texture coordinate that is swizzled, negated or a CONST register is first copied with a full-mask MOV into an R temporary (a U
  temporary will not do, since the copy may cross a phase boundary). A texture instruction with a partial destination mask
  samples into a U temporary with all channels and then MOVs the wanted channels to the destination.
- The reference compiler hands out only three U temporaries (U0 to U2) and releases them after each source instruction.

**Input mapping used by the reference.** Generic varyings, texture coordinates, window position and point coordinates use T0 to T7
(declared XYZW) and the matching vertex coordinate set. Colour 0 is T8 (XYZW). Colour 1 is T9 (XYZ), with W read as constant 1.
The fog coordinate is the W channel of T10 (declared W). Face orientation is passed as a one-float coordinate set, declared X.

**Lowering recipes** for operations the hardware lacks:

| Operation | Sequence |
|---|---|
| abs(x) | MAX x, -x |
| ceil(x) | FLR of -x, then negate |
| dot2(a, b) | DP3 with Z of one operand selected as constant 0 |
| exp2, log2, 1/x, 1/sqrt(x) | The scalar opcode on the X channel (use a swizzle to pick the channel), result replicated |
| lerp(t, a, b) | tmp = MAD(-t, b, b); result = MAD(t, a, tmp) |
| pow(a, b) | LOG a; MUL by b; EXP |
| x == y, x != y | Combine SGE and SLT results (for example SGE(x, y) * SGE(y, x) for equality, 1 minus that for inequality) |
| x <= y, x > y | SGE or SLT with the operands swapped |
| sign(x) | SLT(0, x) - SLT(x, 0) |
| conditional select on c < 0 | CMP with operands ordered (c, value if c >= 0, value if c < 0) |
| discard if any component negative | TEXKILL on a register holding the test values |
| unconditional discard | TEXKILL on a register whose channels all select constant 1, negated |
| screen-space derivatives | Not available |

**Outputs.** Colour is written to OC. To output depth, compute it into OD and end with a MOV that copies the Z value into OD's W
channel, which is where the hardware reads depth. For RGBA-ordered or 8-bit render targets append one extra instruction
`MOV OC, OC` with a swizzle: Z, Y, X, W for RGBA and RGBX targets; X, X, X, W for luminance and intensity; W, W, W, W for alpha.
The reference encodes the source of that MOV as type OC with register number 8 (whether the hardware looks at the number is
unverified; using 8 is safe).

**Minimal program** (constant colour): header `0x7d050002`; then MOV to OC with all channels written from any register using
channel selects 5, 4, 4, 5 gives opaque red; third dword 0.

### 11.11 Primitives

Header `0x7f000000 | (type << 18)` plus one of three forms.

Primitive types: 0 = triangle list, 1 = triangle strip, 2 = reversed triangle strip, 3 = triangle fan, 4 = polygon, 5 = line list,
6 = line strip, 7 = rectangle list, 8 = point list, 9 = DIB, 0xa = clear rectangle, 0xd = zone init. Line loops, quads and quad
strips do not exist: convert them to lists or strips with an index buffer.

| Form | Header bits | Following dwords |
|---|---|---|
| Inline | bit 23 = 0; bits 17:0 = total dwords - 2 | The vertex data itself, a whole number of vertices of the S1 width |
| Indirect sequential | bit 23 = 1, bit 17 = 0; bits 16:0 = vertex count | One dword: index of the first vertex, relative to the S0 address with the S1 pitch |
| Indirect indexed | bit 23 = 1, bit 17 = 1; bits 16:0 = index count | 16-bit indices, two per dword with the first in the low half; an odd final index occupies a dword by itself. Total dwords = 1 + (count + 1) / 2 |

For the indexed form a count of 0 means "variable length": indices follow until the value 0xffff. Indices are 16 bits, and the
reference keeps the start vertex of a sequential primitive below 0x1ffff; for large vertex buffers re-send S0 with the address of
a later vertex and count from there.

A rectangle list draws axis-aligned rectangles from three vertices each: (x2, y2), (x1, y2), (x1, y1), the fourth corner being
implied. It is the cheapest way to draw screen-aligned quads.

### 11.12 Clears

A clear is a special rectangle primitive that bypasses the fragment program and per-pixel tests:

1. Scissor disable (`0x7c800002`), unless the clear is meant to be scissored.
2. Clear parameters packet (7 dwords): dword 1 flags (bit 16 = 1 for a clear rectangle primitive, 0 for zone init; bit 2 write
   colour, bit 1 write depth, bit 0 write stencil). Dwords 2 and 3 are read by the zone-init primitive: dword 2 colour in the
   colour buffer's own pixel format (a 16-bit value repeated in both halves), dword 3 depth in the depth buffer's format (the
   24-bit value in bits 23:0, or a 16-bit value repeated in both halves). Dwords 4 to 6 are read by the clear-rectangle
   primitive: dword 4 colour as a packed 8888 value in B, G, R, A byte order from bit 0 up (ARGB8888), except that when the
   output swizzle fix-up of section 11.10 is active the colour is packed in the render target's own channel order; dword 5 depth
   as a float; dword 6 stencil value in the low byte. The reference fills all six dwords for either primitive.
3. Primitive `0x7f000000 | (0xa << 18) | 5` followed by three vertices of two floats each (x, y only, regardless of S4):
   (x2, y2), (x1, y2), (x1, y1).

Rules: the drawing rectangle and buffer packets must be current (emit pending state first). The scissor setting is not restored
by the clear; the next state emission must re-send it. If the colour and depth buffers differ in bits per pixel (16 against 32),
clear them with two separate sequences (the first with only the colour bit, the second with the depth and stencil bits). For a
32-bit depth buffer, set the stencil write bit when depth is cleared, unless the format is depth 24 with a real stencil plane
whose contents must be kept: writing the whole 32-bit word avoids a read-modify-write. A stencil-only clear sets only bit 0.

### 11.13 Texture memory layout

Each texture is one buffer containing all levels, faces and slices. Offsets below are (x, y) in blocks (pixels for uncompressed
formats, 4 x 4 blocks for DXT and FXT formats); the byte offset of an image is `y * pitch + x * bytes per block`. The sampler
computes the same positions from MS3/MS4 and the pitch, so the layout is mandatory. Level 0 has width w, height h and depth z;
"minify" halves with a floor and a minimum of 1. `align(v, a)` rounds v up to a multiple of a. The 915 rules apply to 915G and
915GM; the 945 rules to 945G/GM/GME, G33, Q33, Q35 and Pineview. MS4 bit 8 is 0 for both (section 11.8). The pitch computed here
is a minimum: the buffer allocator may enlarge it to satisfy the tiling rules of section 9.3, and the enlarged pitch is the one
programmed into MS4 and BUF_INFO.

**915 layout, 1D/2D/rectangle**: pitch = align(row bytes of level 0, 4). Levels are stacked vertically at x = 0, starting at
y = 0; each level occupies align(rows of the level, 2) block rows (align 1 for compressed formats).

**915 layout, volume**: pitch = align(row bytes of level 0, 4). At least 9 levels (0 to max(8, last level)) are laid out even if
fewer exist. Slice 0 of each level is stacked as in 2D, each level taking max(2, align(rows, 2)) rows; call the sum of those
heights S (the stack height). Slice i of level L is at (0, y0(L) + i * S), where y0(L) is the position of slice 0 of level L; the
slice count of each level is the level-0 depth minified L times. Total height = S * z.

**Cube layout** (915 for all formats; 945 for uncompressed formats): faces are square. Let n = the number of blocks across
next_power_of_two(w). Pitch = align(2 * n * bytes per block, 4); total height = 4 * n rows. Face order and level-0 positions,
in units of n: +X (0, 0), +Y (1, 0), +Z (1, 1), -X (0, 2), -Y (1, 2), -Z (1, 3). For the following levels, with d starting
at n: halve d, then add (sx * d, sy * d) to the position, where (sx, sy) is +X (0, 2), +Y (-1, 2), +Z (-1, 1), -X (0, 2),
-Y (-1, 2), -Z (-1, 1). Repeat for each further level.

**945 layout, 1D/2D/rectangle**: pitch = align(align(row bytes of level 0, 4), 64). Each level's footprint is its width rounded up
to 4 blocks and its height rounded up to 2 rows (both 1 for compressed formats). Level 0 at (0, 0); level 1 directly below it
(0, footprint height of level 0); level 2 to the right of level 1 (x = footprint width of level 1, same y); each further level
directly below the one before it (same x). Total height = the largest y + footprint height reached by any level.

**945 layout, volume**: alignments ax = 4, ay = 2 (1 and 1 for compressed formats). Pitch = align(row bytes of level 0, ax) (no
64-byte rounding). Start with slot width = pitch / bytes per block, slots per row = 1, slot height = max(rows of level 0, 2),
running height H = 0, current width W = w. For each level, with its slice count:

1. Place the slices left to right, slots-per-row of them to a row. After each slice x += slot width, then x = align(x, ax).
2. At the end of each row: if x > W, set the pitch to the row bytes of x blocks and W = x. Then x = 0, y += slot height,
   y = align(y, ay).
3. Slice positions are (x, H + y). After the level, H += y.
4. If slot width > 4: halve it and double slots per row. If slot height > 2: halve it. Halve the slice count (minify).

Total height = H.

**945 compressed cube** (DXT/FXT cube maps on 945 class). Work in pixels and convert each final position to blocks (divide x and y
by 4). Let dim = next_power_of_two(w) and n = dim / 4 (blocks across a face). Pitch = 2 * n * bytes per block when dim >= 64,
otherwise 28 * bytes per block. Total height = 4 * n + 1 block rows when dim >= 4, otherwise 1 row; T = total height in pixels
(total rows * 4). Face indices f: +X = 0, -X = 1, +Y = 2, -Y = 3, +Z = 4, -Z = 5. Bottom-row offsets (pixels) by face: +X 16,
+Y 24, +Z 32, -X 40, -Y 48, -Z 56.

Start position of face f: (cx * dim, cy * dim) with (cx, cy) from the cube layout table above, except:

- dim = 4 and f is +Z or -Z: x = (f - 4) * 8, y = T - 4.
- dim < 4 and f is not +X: x = f * 8, y = T - 4.

Then for each level: record the position; d = d / 2 (d starts at dim); then

- d = 4: +X and -X add (sx * 4, sy * 4) from the step table; +Y and -Y: y += 12, x -= 8; +Z and -Z: y = T - 4,
  x = (f - 4) * 8.
- d = 2: y = T - 4, x = the face's bottom-row offset.
- d = 1: x += 48.
- otherwise: add (sx * d, sy * d) from the step table.

**Special 2D layouts** (both chip families, single-level textures with 4-byte texels only):

- Scanout buffers at least 240 pixels wide, and buffers shared with other processes or the display server at least 240 pixels
  wide: pitch = align(row bytes, 64), height = align(h, 8), X tiling.
- A 64 x 64 scanout buffer (a cursor image): pitch = next_power_of_two(row bytes), height = align(64, 8), tiling as chosen
  below.
- Everything else uses the normal layout.

Tiling choice in the reference: none for 1D textures, for streaming buffers, and when tiling is turned off by a debug option; X for
compressed formats, or for everything when the "use blitter" debug option is set; otherwise Y. The special layouts above force X
where stated.

## 12. Display

Not covered here: see [DisplayLegacy.md](DisplayLegacy.md) for pipes, planes, cursors, PLLs, outputs, the video BIOS table, FBC and
the display interrupts that share IIR with the render engine. Points where the render side touches display:

- A GPU reset on Gen3 also resets the display engine, so all display state must be saved or re-programmed around it (section 15.2).
- Page flips can be queued through the ring with `MI_DISPLAY_FLIP` and synchronised with `MI_WAIT_FOR_EVENT`; the flip-pending
  bits in IIR (11, 10, 9) report them. ECOSKPD bit 0 chooses what those bits mean; the reference clears it during setup.
- Scanout buffers must lie in the CPU-mappable part of the GGTT and, when tiled, are X tiled with a fence.
- FBC on 85x, 865G, 915GM and 945GM raises spurious page-table errors; see section 14.2.

## 13. Video and other engines

There is no separate video engine or ring. Motion compensation and the overlay are functions of the same device:

- The video overlay (one YUV plane with scaling) is driven by a register block in memory and the `MI_OVERLAY_FLIP` command; it is
  described with the display in [DisplayLegacy.md](DisplayLegacy.md).
- MPEG-2 motion compensation packets exist in the 3D client on these chips, but neither reference tree contains code that uses
  them, so they are not documented (section 19).
- The sampler can convert packed 4:2:2 YUV textures to RGB (section 11.9), which is enough to implement video playback as textured
  rectangles.

## 14. Interrupts

### 14.1 Setup

Disable and clear (before installing the handler, and on shutdown):

1. Display side: mask and clear pipe status and hotplug (see [DisplayLegacy.md](DisplayLegacy.md)).
2. EMR = 0xffffffff, read back. EIR = 0xffffffff, read back; repeat the EIR write and read once more.
3. IMR = 0xffffffff, read back. IER = 0. IIR = 0xffffffff, read back; repeat the IIR write and read once more.

Enable (after the handler is installed):

1. EIR = 0xffffffff, read back, twice. EMR = complement of the errors to report, read back. Report (leave unmasked) the memory
   refresh error (bit 1) always and the page table error (bit 4) only on chips without FBC; on 85x, 865G, 915GM and 945GM keep the
   page table error masked. The instruction error stays masked in the reference (EMR bit 0 = 1).
2. Choose the always-unmasked set: the display bits the display code wants (normally the pipe A and B event bits 6 and 4, and
   ASLE bit 0 where an OpRegion exists; the exact set is defined in the display document) plus master error (bit 15).
3. Check that IIR reads 0 (if not, clear it twice as above). IER = that set plus the user interrupt (bit 1). IMR = complement of
   the always-unmasked set, so the user interrupt starts masked. Read IMR back.
4. Unmask the user interrupt in IMR (clear bit 1, then read back) only while something waits for a request; mask it again (set
   bit 1) when nobody waits. Keep a software copy of IMR, because display code changes other bits of the same register.

### 14.2 Handler

The interrupt line is level triggered and may be shared.

1. Read IIR. If 0, the interrupt is not ours.
2. Acknowledge the display sources first: read and write back the pipe status registers (and hotplug status) for the pipe event
   bits, because those IIR bits re-assert while their source is still pending.
3. If master error (bit 15) is set: read EIR, write the value back to EIR, read EIR again. Bits still set are "stuck" (they
   cannot be cleared without removing the cause or resetting): to get a new edge later, read EMR, write EMR = 0xffffffff, then
   write EMR = old value OR stuck bits. Read PGTBL_ER for the report.
4. Write the IIR value read in step 1 back to IIR.
5. If the user interrupt (bit 1) is set: read the sequence number from the status page and complete requests (section 10.3).
6. Handle the display events gathered in step 2.

Error meanings: an instruction error means the streamer met an invalid command and stopped; IPEIR and IPEHR identify it and a
reset (or ring restart) is needed. A page table error means an engine or a display plane used a GTT entry without the valid bit;
PGTBL_ER says which client.

### 14.3 Hang detection

There is no watchdog in the hardware. A hang is detected in software: a request has not completed within a timeout while ACTHD
and RING_HEAD have stopped moving. Useful state to record before recovery: RING_HEAD, RING_TAIL, RING_START, RING_CTL, ACTHD,
IPEIR, IPEHR, INSTDONE (0x2090), INSTPM, EIR, PGTBL_ER, BBADDR, the fence registers and the status page.

## 15. Power, clocks, thermal and reset

### 15.1 Clock gating and arbiter setup

Apply after every power-up, resume and reset.

Gen3:

1. D_STATE (0x6104): read, set bits 3, 1 and 0 (PLL off in D3, graphics clock gating, dot clock gating), write.
2. Pineview only: ECOSKPD: set bit 3 (write `(1 << 19) | (1 << 3)`).
3. ECOSKPD: clear bit 0 (write `1 << 16`), which makes the IIR flip-pending bits behave as the display code expects.
4. INSTPM: set bit 11 (write `(1 << 27) | (1 << 11)`) so that pending interrupts wake the CPU from C3.
5. MI_ARB_STATE: set bit 11 (write `(1 << 27) | (1 << 11)`): render writes may complete in low-power C states. Without this the
   GPU can stall while the CPU idles.
6. MI_ARB_STATE: set bit 2 (write `(1 << 18) | (1 << 2)`): display trickle feed off.

85x and 865G:

1. RENCLK_GATE_D1 (0x6204) = 0x00000001 (the SV gate-disable bit must be set, MECI bit 4 must be clear).
2. MI_STATE (0x20e4): set bit 1, clear bit 0 (write `(3 << 16) | (1 << 1)`).
3. MEM_MODE (0x20cc): set bit 2 (write `(1 << 18) | (1 << 2)`).
4. SCPD0 (0x209c): set bit 6 (write `(1 << 22) | (1 << 6)`) so frame buffer compression ignores 3D activity.

i830 and 845G: MEM_MODE: set bits 2 and 3 (write `(0xc << 16) | 0xc`).

### 15.2 Reset

Gen2 has no usable reset; a hung engine can only be recovered by restarting the ring (section 10.2) and hoping the streamer
resumes. Gen3 resets through the GDRST byte at configuration offset 0xc0 of 0:2.0:

| Bits | Field |
|---|---|
| 3:2 | Domain: 0 = full, 1 = render, 3 = media |
| 1 | Status (915/945: reads 1 while the device is held in reset) |
| 0 | Enable (start reset) |

915 and 945:

1. Stop the ring (section 10.2) and disable interrupts. Save display state: the reset clears it.
2. Write 0x01 to GDRST. Wait 50 microseconds.
3. Poll until bit 1 reads 1, for up to 50 ms.
4. Write 0x00 to GDRST. Wait 50 microseconds.
5. Poll until bit 1 reads 0, for up to 50 ms. A timeout in step 3 or 5 is a failed reset.

G33 and Pineview:

1. As step 1 above.
2. Write 0x01 to GDRST.
3. Poll until bit 0 reads 0 (the bit clears itself), for up to 50 ms.

After any reset: clear error registers (section 7 step 11), rewrite all fence registers, re-apply section 15.1, restore the
display, restart the ring with HEAD = TAIL at the request after the guilty one, and re-enable interrupts. GTT entries and
PGTBL_CTL survive the reset (unverified; the reference re-enables the GTT only on resume).

### 15.3 Clocks

GCFGC (bridge config word 0xf0) reports the clocks the firmware selected; the render driver only reads it.

| Bits | Field | Values |
|---|---|---|
| 7 | Low frequency mode enable | |
| 6:4 | Display core clock | Chip specific; Pineview: 0 = 267, 1 = 333, 2 = 444, 5 = 200, 6 = 133, 7 = 167 MHz |
| 2:0 | Render clock | 915: 0 = 166, 1 = 200, 4 = 333 MHz. 945: 0 = 166, 1 = 200, 3 = 250, 5 = 400 MHz |

There is no render frequency scaling, no RC6 and no thermal sensor interface on these chips that the reference drivers use.
Runtime power management consists of the clock gating above and of keeping every ring idle so the platform can enter C3.

### 15.4 Suspend and resume

Suspend: wait for the ring to drain, stop it, mask interrupts. Resume: PCI state restore, then section 7 from step 6 (GTT enable),
rewriting every GTT entry in use (the table may live in memory that lost its contents) and every fence.

## 16. Quirks and workarounds

| Chips | Problem | Remedy |
|---|---|---|
| i830, 845G | The command streamer's TLB can keep stale translations for batch pages, so a batch at a recycled GTT address may execute old contents | Keep a permanently bound scratch area (256 KiB). Before each batch emit a small blit into it to evict the TLB: `COLOR_BLT` header 0x50300003, BR13 = 0x03f01000 (32 bpp, ROP 0xf0, pitch 4096), size dword (2 << 16) or 4, scratch address, colour 0xdeadbeef, then `MI_NOOP`. Batches that are not pinned at a fixed address (at most 256 KiB) are copied into the scratch area with `SRC_COPY_BLT` (header 0x50f00004, BR13 = 0x03cc1000, size (pages << 16) or 4096, scratch address, source pitch 4096, batch address), followed by `MI_FLUSH` and `MI_NOOP`, and executed from the scratch address |
| i830, 845G | The streamer misbehaves when the tail points into the last two cache lines of the ring | Treat the ring as 128 bytes shorter |
| i830 | Unused rings can be left active by the firmware after resume, blocking C3 | Zero CTL, HEAD, TAIL, START of every unused ring (section 7 step 12) |
| all | `MI_FLUSH` returns before the flush has completed | Follow it with dummy status page stores (section 10.3) before relying on the result |
| all | HEAD may not accept a write at once after START changes | Write and read back in a loop for up to 50 ms (section 10.2) |
| all | No hardware contexts | Re-emit all 3D state at the start of a batch unless the driver knows it was the last user |
| all | The GPU reads fence registers while executing | Never change a fence while a command that depends on it may still run |
| Gen2, 915G | CPU writes through the aperture are not coherent with GPU reads | Chipset flush before submission (section 9.2) |
| Gen2, 915, 945 | Status page must be addressed physically | Allocate it as a DMA page below 4 GiB |
| 85x, 865G, 915GM, 945GM | FBC produces spurious page table errors, and on 945 class the display plane A error bit is not valid | Keep the page table error masked in EMR (section 14.1) |
| Gen3 | Firmware may place bridge windows over stolen memory | Tolerate a failed reservation of the stolen range |
| 915, 945 | Tiled pages change their bit-6 swizzle when their physical bit 17 changes | Section 9.5 |
| 855, 865 | Wrong clock-gate bits hang the engine | SV gate disable set, MECI gate disable clear (section 15.1) |
| Gen3 | Render writes stall in CPU low-power states | MI_ARB_STATE bit 11 (section 15.1) |
| Gen3 | Coordinates beyond 2047 cannot be used in the drawing rectangle | Move the buffer base address instead (section 11.4) |
| Gen3 | Render targets are BGRA only; 8-bit targets take green | Swizzle in the fragment program and adjust write masks and blend factors (sections 11.4, 11.10) |
| Gen3 | Shadow compare is inverted and needs the 4x4 flat filter | Section 11.9 |
| Gen3 | Diffuse and specular declarations with partial channel masks misbehave | Declare XYZW and XYZ (section 11.10) |
| Gen3 | An empty fragment program is rejected | Send the minimal program |
| 915G/GM | No early depth test, legacy mip layout only, 512-byte Y tiles, 8 fences | Select by chip class |

The values 0x50300003 and 0x50f00004 above are the kernel's base headers (0x50000003 and 0x50c00000) with the write-alpha and
write-RGB bits (0x00300000) and, for the copy, the length 4.

## 17. Kernel-to-user interface

The reference stack splits the driver: the kernel owns the GTT, fences, the ring, interrupts and reset; user mode builds batch
buffers. The Linux interface is the i915 GEM ioctl set, described in general in [MemoryAndSubmission.md](MemoryAndSubmission.md).
What a Gen3 user-mode driver needs from it:

| Service | Linux ioctl (DRM command number) | Gen2/Gen3 notes |
|---|---|---|
| Chip identification | GETPARAM (0x06): CHIPSET_ID (4), NUM_FENCES_AVAIL (6) | The device ID selects the 915 or 945 feature set |
| Aperture size | GEM_GET_APERTURE (0x23) | |
| Create buffer | GEM_CREATE (0x1b) | |
| CPU access | GEM_MMAP (0x1e), GEM_MMAP_GTT (0x24), GEM_PREAD/PWRITE (0x1c/0x1d), GEM_SET_DOMAIN (0x1f), GEM_SW_FINISH (0x20) | A GTT mapping of a tiled buffer goes through a fence, so user mode sees linear pixels |
| Tiling | GEM_SET_TILING (0x21), GEM_GET_TILING (0x22) | Modes: 0 none, 1 X, 2 Y; pitch rules of section 9.3; also returns the swizzle mode |
| Submit | GEM_EXECBUFFER2 (0x29) | Ring selector RENDER (1). One list of buffers, each with relocations |
| Wait and status | GEM_BUSY (0x17), GEM_WAIT (0x2c), GEM_THROTTLE (0x18) | Throttle is called once per frame |
| Purge hints | GEM_MADVISE (0x26) | |

Relocations: each entry names a target buffer, an offset in the batch, a delta, and read/write domains. The kernel writes
(target GGTT offset + delta) at the batch offset; low flag bits that share the dword (for example in MS2 or a buffer info address)
are part of the delta. Domains used: render target and blit destination read RENDER (0x2) and write RENDER; blit source reads
RENDER; textures read SAMPLER (0x4); vertex buffers read VERTEX (0x20). Per-buffer flag NEEDS_FENCE (bit 0) asks the kernel to
give a tiled buffer a fence for the duration of the batch: required for every tiled buffer used by blits, and for 3D buffers
whose packets set the "use fence" bit instead of explicit tiling bits. The reference user-mode driver requests it only for blit
source and destination relocations; its 3D relocations (colour, depth, textures, vertices) give the tiling in the packets and do
not request a fence. On Gen2, 915 and 945 the kernel still places tiled buffers as if fenced (section 9.6), and on all of
Gen2/Gen3 it treats the batch buffer itself as needing a fence.

Batch size: the reference allocates 4 KiB batch buffers and submits the used length (a multiple of 8 bytes, ending with
MI_BATCH_BUFFER_END and padded with MI_NOOP).

Because addresses are patched by the kernel and the engine has one address space, a batch is only valid for one submission; the
user-mode driver must not assume any state survives between batches unless it tracks that nothing else ran (the reference simply
marks all hardware state dirty at the start of each batch).

For a kernel that also contains the 3D driver (the TheoryCraftOS model), the same division is still the natural internal
interface: a batch builder that records relocations, and a submission layer that pins buffers, assigns fences, patches addresses
and emits the request of section 10.3.

## 18. Implementation checklist

Each step can be tested on its own, in this order.

1. PCI probe: recognise the device IDs, classify the chip (i830, i845, i85x, i865, i915, i945, g33, pnv), map BARs per generation.
2. Read stolen memory size and base; report them. Check against the firmware memory map.
3. GTT: compute entry counts, map the table, enable it, allocate the scratch page, implement insert and clear with the correct
   entry format per chip, and the chipset flush. Test: bind a page, write through the aperture, read through RAM.
4. Interrupt reset and install; handler that acknowledges IIR and EIR correctly.
5. Clock gating and arbiter setup; idle the unused rings.
6. Status page and ring start. Test: emit `MI_STORE_DWORD_INDEX` plus `MI_USER_INTERRUPT`; see the value and the interrupt.
7. Request flow: flush, batch start, breadcrumb, completion by sequence number, ring wrap, ring-full waiting.
8. Blitter: `XY_COLOR_BLT` and `XY_SRC_COPY_BLT` on an untiled buffer shown on screen.
9. Fences and tiling: fence allocation and stealing, swizzle detection, bit-17 fix-up. Test: X-tiled scanout with CPU drawing
   through the aperture and blits.
10. Reset and hang detection (Gen3), including display restore.
11. i830/845G TLB workaround, if those chips are supported.
12. 3D bring-up: invariant state, buffer packets, drawing rectangle, clear rectangle. Test: clear colour and depth.
13. Minimal fragment program and inline triangle list with XYZ plus diffuse vertices. Test: a shaded triangle.
14. Software vertex pipeline (transform, clip, viewport) feeding the vertex layout of section 11.7; indirect primitives through
    S0/S1.
15. Map and sampler state with the 915 and 945 mip layouts; all texture formats; cube and volume textures.
16. Fragment program compiler: declarations, constants, phase accounting, the lowering recipes, depth output, output swizzle.
17. Depth, stencil (two-sided), blending, logic op, scissor, stipple, polygon offset, point and line state.
18. Render-to-texture with drawing rectangle offsets and the required flushes.
19. Suspend and resume.

## 19. Open gaps

- The Gen2 (i830 to i865) 3D pipeline state and commands are not covered: neither reference tree has a driver for it. Only the
  kernel side of Gen2 is described.
- Register bit layouts not present in the sources and therefore not given: PGTBL_ER bit assignments, INSTDONE unit bits for
  Gen2/Gen3, IPEIR fields, the pipe status registers (display document), the Gen2 X-tile and 915G/GM Y-tile row counts, whether
  the upper 16 IIR bits exist on Gen2, the meaning of INSTPM bit 12 on 915GM.
- S3 of load state immediate 1 (per-coordinate-set perspective and wrap-shortest flags) is not defined in the Mesa header; the
  layout given is unverified and the reference always sends 0. S7 is defined but never sent by the reference.
- Load indirect state block lengths, the map palette load packet, hardware fog (fog mode packet fixed-point details), chroma key,
  the 4x4 and 6x5 filters, vertical line stride, 4:2:2 render targets, bump-map formats, the DIB and zone-init primitives and
  `MI_FLUSH` scene bits are defined as constants only; their exact behaviour is unverified.
- The exact definition of the MOD opcode (the header says src0 fmod 1.0; never emitted by the reference) and the precision and
  rounding of EXP, LOG, RCP and RSQ are unverified.
- Map state: the Mesa header gives both the MS2 vertical line stride and the vertical line stride offset as bit 1, so the position
  of the offset bit is unverified; the meaning of MS2 bit 31 ("untrusted surface") and of MS4 bit 8 = 1 (the reference always
  writes 0) is unverified, as is whether MS3 bit 9 acts as palette select or as part of the format class for non-indexed formats.
- The output swizzle fix-up MOV encodes its OC source with register number 8; whether the hardware uses that number is unverified.
- Whether the MCHBAR mirror at MMIO 0x10000 works while the MCHBAR window itself is disabled is unverified (the reference enables
  the window first).
- Operand layouts of `MI_OVERLAY_FLIP`, `MI_LOAD_SCAN_LINES_INCL` and `MI_DISPLAY_FLIP` on Gen2/Gen3 are taken from header lengths
  only (unverified); the display document is authoritative for them.
- The pitch that the user-mode buffer allocator (libdrm, not in the reference trees) picks for tiled textures is not derived here;
  section 11.13 gives the minimum pitch and the kernel's acceptance rules are in section 9.3.
- Whether batch buffers may chain or nest on Gen2/Gen3, and BBADDR on Gen2, are unverified.
- Whether GTT contents and PGTBL_CTL survive a GDRST reset is unverified.
- MSI support on G33 and Pineview is unverified; the reference code path is shared with chips that use legacy interrupts.
- Guard-band and clipping behaviour for vertices outside the 2048 coordinate range is unverified.
- MPEG-2 motion compensation packets and the Gen3 binner/zone-renderer ("scene") commands are not in the sources.
- CACHE_MODE_0, DEBUG_RESET (i830) and the i830 D_STATE reset bit are listed from register definitions; no sequence in the
  sources uses them on these chips.
- Nothing in this document has been run on hardware; all facts are derived from the two reference trees at the commits named in
  section 2.
