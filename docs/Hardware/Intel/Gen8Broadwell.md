# Intel Gen8 graphics (Broadwell, Cherry Trail/Braswell): execlists, 48-bit PPGTT, render state

## 1. Scope and identification

This document covers the eighth generation of Intel integrated graphics ("Gen8"): the Broadwell processors (BDW, HD Graphics
5300/5500/5600/6000, Iris 6100, Iris Pro 6200/P6300) and the Atom x5/x7 "Cherry Trail" and Celeron/Pentium "Braswell" systems-on-chip,
which share one graphics core that the sources call Cherryview (CHV).

Gen8 is where the render side changes most between Haswell and Skylake:

- Work is submitted as *execlists*: the driver hands the hardware a pair of *logical ring contexts* through one port register (ELSP),
  and the hardware saves and restores each context's registers itself. The legacy ring registers still exist but are owned by the
  context image.
- Every context has its own per-process GTT (PPGTT) with 64-bit entries: four levels and 48 bits of address on Broadwell, three levels
  and 32 bits on Cherryview.
- All addresses in commands are 64 bits wide, so most commands are one or more dwords longer than their Gen7 form.
- Interrupts move to a master register with four GT banks.

What is here: identification, bus resources, the registers of the GT (render/media) part, forcewake, bring-up, the global GTT and
PPGTT, execlist submission and the context image, the 3D/compute state that differs from Gen7, GT interrupts, RC6, frequency scaling,
reset, and the workarounds. What is elsewhere:

- Full command, structure and enumeration tables: [Gen8Broadwell.Commands.md](Gen8Broadwell.Commands.md),
  [Gen8Broadwell.MediaCommands.md](Gen8Broadwell.MediaCommands.md), [Gen8Broadwell.Structures.md](Gen8Broadwell.Structures.md).
- The golden render state batch, decoded: [Gen8Broadwell.GoldenState.md](Gen8Broadwell.GoldenState.md).
- Every GT register offset and named bit, generated from the kernel headers: [Gen8Broadwell.Registers.md](Gen8Broadwell.Registers.md).
- The surface format table with what each format can be used for: [Gen8Broadwell.Formats.md](Gen8Broadwell.Formats.md).
- The GEM object model, execbuffer, relocations and the parts of submission that are the same on every generation:
  [MemoryAndSubmission.md](MemoryAndSubmission.md).
- The display engine. Broadwell uses the Haswell-style DDI display with an LPT/WPT PCH; Cherryview uses the Valleyview-style display
  with DPIO PHYs: [DisplayLegacy.md](DisplayLegacy.md).
- The execution unit instruction set (shader machine code): [ExecutionUnitIsa.md](ExecutionUnitIsa.md).
- The previous and next generations: [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md), [Gen9Skylake.md](Gen9Skylake.md).
- GuC/HuC firmware is not used on Gen8 (section 8); it is described in [GuCHuC.md](GuCHuC.md) for Gen9 and later.

All devices are PCI vendor 0x8086, class 0x0300 (or 0x0380 when not the boot display), at bus 0, device 2, function 0.

### 1.1 Broadwell device IDs

The low nibble of the device ID gives the form factor, bits 5:4 the GT level (0 = GT1, 1 = GT2, 2 = GT3, 3 = "reserved" parts).

| Device IDs | GT | Slices x subslices x EUs | Second video engine | Marketing names known to Mesa |
|---|---|---|---|---|
| 0x1602, 0x1606, 0x160a, 0x160b, 0x160d, 0x160e | GT1 | 1 x 2 x 6 (12 EUs) | no | HD Graphics |
| 0x1612, 0x1616, 0x161a, 0x161b, 0x161d, 0x161e | GT2 | 1 x 3 x 8 (24 EUs) | no | 0x1612 HD 5600, 0x1616 HD 5500, 0x161a HD P5700, 0x161e HD 5300 |
| 0x1622, 0x1626, 0x162a, 0x162b, 0x162d, 0x162e | GT3 | 2 x 3 x 8 (48 EUs) | yes (VCS1) | 0x1622 Iris Pro 6200, 0x1626 HD 6000, 0x162a Iris Pro P6300, 0x162b Iris 6100 |
| 0x1632, 0x1636, 0x163a, 0x163b, 0x163d, 0x163e | reserved | as GT3 (kernel) | no | none |

The kernel's ID lists label the low nibble as follows: 0x2 halo or ULT (the comments say ULT for GT1, GT3 and the reserved IDs and
Halo for GT2; none of the 0x2 IDs is in the kernel's ULT or ULX sub-lists), 0x6 ULT, 0xb ULT ("Iris"), 0xe ULX, 0xa server, 0xd
workstation. The ULT and ULX groups matter only to the display and PCH code. The reserved IDs are accepted by the kernel with GT
level 3 but with the four-engine list of GT1/GT2. Whether a part has embedded DRAM (eDRAM, "eLLC", on the Iris Pro parts) is not taken
from the device ID: it is read from the capability register in section 5.9. eDRAM only shows up as an extra cache level.

### 1.2 Cherryview device IDs

| Device IDs | Name | Slices x subslices x EUs |
|---|---|---|
| 0x22b0, 0x22b1, 0x22b2, 0x22b3 | Cherry Trail / Braswell HD Graphics | 1 x 2 x 8 at most (16 EUs); fused down to 12 on some parts (section 5.9) |

### 1.3 Feature differences at a glance

| Property | Broadwell | Cherryview |
|---|---|---|
| Engines | RCS, VCS0, BCS, VECS (+ VCS1 on GT3) | RCS, VCS0, BCS, VECS |
| PPGTT | 4-level, 48-bit | 3-level, 32-bit (4 GiB) |
| Last-level cache shared with CPU (LLC) | yes | no; uses snooping instead |
| Global GTT writes coherent without extra care | yes | no (section 9.2) |
| Physical address width for DMA | 39 bits | 39 bits |
| Forcewake domains | one (render) with thread-status check | two (render, media), no thread-status check |
| Frequency control | RPNSWREQ register, 50 MHz units | Punit over the IOSF sideband |
| Interrupt top level | GEN8 master register | GEN8 master register plus the Valleyview display IIR |
| GPU page sizes used | 4 KiB | 4 KiB |
| Read-only PPGTT pages | yes | yes |
| Per-engine reset | advertised by the kernel (inherited from the Gen7 feature set) | advertised by the kernel |
| EU threads per EU | 7 | 7 |
| Timestamp tick | 80 ns (12.5 MHz) | 80 ns (12.5 MHz) |
| Mesa simulator/platform id | 11 | 13 |

Limits Mesa programs into state (maximum thread counts and URB entries):

| Limit | BDW GT1 | BDW GT2 | BDW GT3 | CHV |
|---|---|---|---|---|
| L3 banks | 2 | 4 | 8 | 2 |
| Max VS / HS / DS / GS threads | 504 | 504 | 504 | 80 |
| Max pixel shader threads (whole device) | 384 | 384 | 384 | 128 |
| Max threads per pixel shader dispatcher | 64 | 64 | 64 | 64 |
| Max compute threads (per subslice) | 42 | 56 | 56 | 42 (Mesa assumes 6 EUs per subslice) |
| Min URB entries VS / HS / DS / GS | 64 / 0 / 34 / 8 | same | same | 34 / 1 / 34 / 2 |
| Max URB entries VS / HS / DS / GS | 2560 / 504 / 1536 / 690 | 2560 / 504 / 1536 / 960 | 2560 / 504 / 1536 / 960 | 640 / 80 / 384 / 256 |
| Max push-constant URB space | 32 KiB | 32 KiB | 32 KiB | 32 KiB |

The values written into the thread-count fields are not always "maximum minus one" on Gen8: see section 11.5.

## 2. Sources

Linux (`drivers/gpu/drm/i915/` unless another directory is given):

| File | Used for |
|---|---|
| `include/drm/intel/pciids.h`, `i915_pci.c`, `intel_device_info.c` | device IDs, per-platform feature flags |
| `gt/intel_engine_regs.h`, `gt/intel_gt_regs.h`, `i915_reg.h`, `include/drm/intel/intel_gmd_misc_regs.h`, `include/drm/intel/intel_gmd_interrupt_regs.h` | register offsets and bit fields |
| `gt/intel_lrc.c`, `gt/intel_lrc_reg.h`, `gt/intel_context_types.h` | logical ring context image, indirect context batch |
| `gt/intel_execlists_submission.c`, `gt/intel_engine_cs.c`, `gt/intel_engine_types.h`, `gt/intel_engine.h` | ELSP, context status buffer, engine setup, status page layout |
| `gvt/execlist.h` | bit layouts of the context descriptor, the execlist status register and the status events (the mediated pass-through code models Broadwell hardware) |
| `gt/gen8_engine_cs.c`, `gt/intel_gpu_commands.h` | command sequences emitted around each batch, MI opcodes |
| `gt/gen8_ppgtt.c`, `gt/intel_gtt.c`, `gt/intel_gtt.h`, `gt/intel_ppgtt.c` | PPGTT layout, PTE encoding, PAT |
| `gt/intel_ggtt.c`, `gt/intel_ggtt_gmch.c`, `arch/x86/kernel/early-quirks.c`, `gem/i915_gem_stolen.c` | global GTT, stolen memory |
| `intel_uncore.c`, `intel_uncore.h` | forcewake domains and ranges, shadowed registers |
| `gt/intel_gt_irq.c`, `i915_irq.c`, `gt/intel_gt_pm_irq.c` | interrupt registers and handling order |
| `gt/intel_reset.c`, `gt/intel_gt.c`, `gt/intel_tlb.c` | reset, fault registers, TLB invalidation |
| `gt/intel_rc6.c`, `gt/intel_rps.c`, `gt/intel_gt_clock_utils.c`, `intel_pcode.c`, `vlv_iosf_sb.c`, `display/vlv_clock.c`, `include/drm/intel/vlv_iosf_sb_regs.h`, `include/drm/intel/intel_pcode_regs.h` | RC6, frequency scaling, pcode mailbox, IOSF sideband |
| `gt/intel_sseu.c` | slice/subslice/EU fuses |
| `gt/intel_workarounds.c`, `intel_clock_gating.c` | workarounds and clock gating setup |
| `gt/intel_renderstate.c`, `gt/gen8_renderstate.c` | golden render state |
| `include/uapi/drm/i915_drm.h` | user interface |

Mesa (`src/intel/` unless another directory is given):

| File | Used for |
|---|---|
| `genxml/gen80.xml` (and the files it imports) | every command, structure and register table in the companions |
| `dev/intel_device_info.c`, `include/pci_ids/iris_pci_ids.h`, `include/pci_ids/crocus_pci_ids.h` | device limits, names |
| `common/intel_l3_config.c`, `common/intel_urb_config.c`, `common/intel_sample_positions.c` | L3 partitioning, URB allocation, sample positions |
| `isl/isl.c`, `isl/isl_gfx8.c`, `isl/isl_surface_state.c`, `isl/isl_format.c`, `isl/isl_format_layout.csv` | MOCS values, surface alignment and layout, format capabilities |
| `src/gallium/drivers/iris/iris_state.c`, `iris_pipe_control.c`, `iris_query.c`, `iris_resource.c` | context setup, PIPE_CONTROL rules, Gen8-only workarounds |
| `vulkan_hasvk/genX_state.c`, `vulkan_hasvk/genX_cmd_buffer.c`, `vulkan_hasvk/gfx8_cmd_buffer.c` | cross-check of the same rules |

The iris driver handles Broadwell; the crocus driver handles Cherryview with the same Gen8 state packets; hasvk is the Vulkan driver
for both.

## 3. Hardware overview

```
                 PCI 0:2.0  BAR0 (MMIO + GGTT entries)   BAR2 (aperture into the GGTT)
                                  |
   +------------------------------+--------------------------------------------+
   |  Uncore: forcewake, interrupts master, pcode mailbox / IOSF sideband      |
   +-----+----------------+----------------+----------------+------------------+
         |                |                |                |
   Render CS (RCS)   Video CS (VCS0,   Blitter CS (BCS)  Video enhance CS   Display engine
   0x2000            VCS1) 0x12000,    0x22000           (VECS) 0x1a000     (other document)
   3D + GPGPU +      0x1c000           2D copy/fill      scaler/denoise
   media pipelines   MFX codec
         |                |                |                |
   +-----+----------------+----------------+----------------+------------------+
   |  GAM: graphics address manager. Global GTT (one), PPGTT walker (per       |
   |  context), private PAT, TLBs per engine, fault registers                  |
   +----------------------------------------------------------------------------+
         |
   Slices -> subslices -> execution units (EUs), samplers, L3 cache, (LLC, eDRAM)
```

- **Command streamers.** Each engine has a command streamer that parses commands from a ring buffer, and from batch buffers the ring
  chains to. On Gen8 each streamer is driven in execlist mode: it runs one logical context at a time and is given up to two contexts
  to run in order.
- **Logical ring context.** A memory image, pinned in the global GTT, holding the ring registers (start, head, tail, control), the
  PPGTT root pointers, and the engine's whole state. The hardware loads it when the context is scheduled in and saves it when the
  context is switched out.
- **GAM.** Translates graphics addresses. The global GTT (GGTT) is a single-level table of 64-bit entries stored in BAR0. PPGTTs are
  x86-64 style multi-level tables in ordinary memory, whose root address comes from the context image.
- **Render engine.** Three pipelines selected by PIPELINE_SELECT: 3D (vertex fetch, VS, HS, TE, DS, GS, stream out, clip, setup,
  windower with HiZ, PS, output merger), GPGPU (compute walker over EU threads) and media (media objects on EU threads).
- **EU array.** Broadwell has one or two slices of three subslices (two on GT1) with up to eight EUs each. Cherryview has one slice of
  two subslices with up to eight EUs each. Each subslice has its own sampler and data port.
- **Caches.** An L3 cache inside the GPU, partitioned between URB, read-only, data-cluster and "all" clients (section 11.3). On
  Broadwell the CPU's last-level cache is shared and, on Iris Pro, an eDRAM level sits behind it. Cherryview shares no cache with the
  CPU cores: memory written by the CPU must either be flushed from CPU caches or be mapped with the snoop attribute.
- **Power.** The GT sleeps in RC6 when idle. Registers are only accessible after a forcewake request has been acknowledged. Frequency
  is requested from the power controller: directly by register on Broadwell, through the Punit on Cherryview.

## 4. Bus resources

### 4.1 PCI configuration

| Offset | Width | Name | Use |
|---|---|---|---|
| 0x10 | 64 | BAR0 (GTTMMADR) | 16 MiB, memory, non-prefetchable. Lower 8 MiB: registers. Upper 8 MiB (offset 0x800000): GGTT entries |
| 0x18 | 64 | BAR2 (GMADR) | graphics aperture, prefetchable; maps the low part of the GGTT address space for CPU access |
| 0x20 | 32 | BAR4 | I/O ports (legacy VGA indirection); not needed |
| 0x50 | 16 | GMCH control (GGC) | GGTT size and stolen memory size (below) |
| 0x5c | 32 | Base of stolen memory (BDSM) | bits 31:20 = physical base of stolen memory |

GMCH control decoding:

| Field | Broadwell | Cherryview |
|---|---|---|
| GGTT size (GGMS) | bits 7:6. 0 = no GGTT; otherwise entries occupy (1 << GGMS) MiB (2, 4 or 8 MiB) | bits 9:8. 0 = no GGTT; otherwise entries occupy 1 << (20 + GGMS) bytes |
| Stolen size (GMS) | bits 15:8, size = GMS x 32 MiB | bits 7:3: below 0x11, GMS x 32 MiB; 0x11 to 0x16, (GMS - 0x11) x 4 MiB + 8 MiB; 0x17 and above, (GMS - 0x17) x 4 MiB + 36 MiB |

The GGTT address space is (bytes of entries / 8) x 4096 bytes: 2 MiB of entries gives 1 GiB, 8 MiB gives 4 GiB. The mappable part
is the size of BAR2.

Stolen memory is RAM the firmware reserved below the top of low memory. The driver may use it for the framebuffer handed over by
firmware and, on Cherryview, for the power context (section 15.1). Part of it is reserved for the hardware:

| Register | Offset | Fields |
|---|---|---|
| GEN6_STOLEN_RESERVED | 0x1082c0 | bit 0 enable; bits 8:7 size (0 = 1 MiB, 1 = 2 MiB, 2 = 4 MiB, 3 = 8 MiB); bits 31:20 base address of the reserved block |

When the enable bit is clear nothing is reserved. The two platforms decode the rest differently (`gem/i915_gem_stolen.c`):

- **Cherryview**: base = register value with bits 31:20 kept; size from bits 8:7 as in the table. The block is [base, base + size).
- **Broadwell**: the size field is not used. If bits 31:20 are zero nothing is reserved; otherwise the block runs from base to the
  end of stolen memory (size = stolen top - base).

The reserved block lies at the top of stolen memory and must not be used by the driver. Bit 1 of GMCH control (0x50) is the VGA
disable bit.

### 4.2 Interrupt

One interrupt, legacy INTx or MSI (Linux enables MSI and falls back to INTx). All sources funnel through the master register of section 14.

### 4.3 Clocks and power domains

The GT has no driver-visible clock tree. The command streamer timestamp counts at 12.5 MHz (80 ns) on both platforms; values the
frequency-scaling registers take as "evaluation intervals" count in units of 16 timestamp ticks (1.28 us). GT power is managed with
forcewake (section 6.2) and RC6 (section 15.1). On Cherryview, the GPU PLL reference frequency needed to convert frequency codes to MHz
comes from the clock control unit over the sideband (section 15.2).

## 5. Register reference

All registers are 32 bits wide and little-endian, at the given offset in BAR0, unless a row says otherwise. Access: RW read/write, RO
read-only, WO write-only, W1C write 1 to clear. "FW" names the forcewake domain needed on Cherryview (R render, M media); on Broadwell
every GT register below 0x40000 needs the single render domain (section 6.2).

**Masked registers.** Many control registers use the upper 16 bits as a write mask for the lower 16: a bit in the low half is only
changed when the same bit plus 16 is set in the value written. To set bit n write `(1 << (n + 16)) | (1 << n)`; to clear it write
`1 << (n + 16)`. Such registers are marked "masked" below. They never need a read-modify-write.

Registers that user-mode drivers load from batches (CACHE_MODE, INSTPM, L3CNTLREG, counters) are also listed field by field in
[Gen8Broadwell.Structures.md](Gen8Broadwell.Structures.md). The complete list of GT register offsets and named bits, generated from
the kernel headers, is in [Gen8Broadwell.Registers.md](Gen8Broadwell.Registers.md); the tables below describe the ones a driver
programs.

### 5.1 Engine register blocks

| Engine | Class | MMIO base | Reset domain bit in GDRST | Interrupt bank / shift | CHV FW |
|---|---|---|---|---|---|
| RCS (render) | render | 0x02000 | 1 | 0 / 0 | R |
| VCS0 (video decode/encode) | video | 0x12000 | 2 | 1 / 0 | M |
| VCS1 (BDW GT3 only) | video | 0x1c000 | 7 | 1 / 16 | - |
| BCS (blitter) | copy | 0x22000 | 3 | 0 / 16 | R |
| VECS (video enhancement) | video enhance | 0x1a000 | 4 | 3 / 0 | M |

Per-engine registers, at engine base plus the offset:

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x028 | EXCC | RW masked | Execlist/context control chicken. Part of the non-render context image |
| 0x030 | RING_TAIL | RW | Tail offset in the ring, bits 20:3. Owned by the context image in execlist mode. Writes do not need forcewake (shadowed) |
| 0x034 | RING_HEAD | RW | Bits 20:2 head offset; bits 31:21 wrap count |
| 0x038 | RING_START | RW | Graphics address of the ring buffer, page aligned (GGTT) |
| 0x03c | RING_CTL | RW | Bit 0 ring valid/enable; bits 20:12 ring size in pages minus one (program `size_in_bytes - 4096`); bit 10 waiting on semaphore; bit 11 waiting on event (RO status); bits 2:1 automatic head report (0 = off) |
| 0x050 | PSMI_CTL | RW masked | Bit 12 GEN8_RC_SEMA_IDLE_MSG_DISABLE; bit 10 fixed-function DOP clock gate disable |
| 0x054 | MAX_IDLE (PWRCTX_MAXCNT) | RW | Idle count before the engine may power down (RC6 setup) |
| 0x05c | ACTHD_UDW | RO | Upper 32 bits of the active head address |
| 0x060 | DMA_FADD_UDW | RO | Upper 32 bits of the fetch address |
| 0x064 | IPEIR | RO | Instruction parser error identity |
| 0x068 | IPEHR | RO | Header of the command being parsed (hang diagnosis) |
| 0x06c | INSTDONE | RO | Per-unit "done" bits (hang diagnosis) |
| 0x070 | INSTPS | RO | Instruction parser state |
| 0x074 | ACTHD | RO | Lower 32 bits of the address of the command being executed (ring or batch) |
| 0x078 | DMA_FADD | RO | Lower 32 bits of the fetch address |
| 0x080 | HWS_PGA | RW | GGTT address of the engine's global hardware status page (4 KiB) |
| 0x094 | NOPID | RO | Identifier of the last MI_NOOP with its ID bit set |
| 0x098 | HWSTAM | RW | Hardware status mask: a 1 stops the interrupt source from being written into the status page. Program 0xffffffff |
| 0x09c | MI_MODE | RW masked | Bit 8 STOP_RING; bit 9 MODE_IDLE (RO, ring idle); bit 14 ASYNC_FLIP_PERF_DISABLE |
| 0x0a8 | IMR | RW | Engine interrupt mask (1 = masked). Linux writes the event bits at the same positions the engine has in its GT bank, including the 16-bit shift of BCS and VCS1 (section 14.3) |
| 0x0b0 | EIR | RW W1C | Error identity. Bit 0 instruction error |
| 0x0b4 | EMR | RW | Error mask (1 = masked) |
| 0x0b8 | ESR | RO | Error status (live) |
| 0x0c0 | INSTPM | RW masked | Bit 6 CONSTANT_BUFFER address offset disable (RCS, see section 11.2); bit 7 force ordering |
| 0x0c8 | R_PWR_CLK_STATE | RW | RCS only. Slice/subslice/EU power request (section 5.9). Part of the context image |
| 0x0d0 | RESET_CTL | RW masked | Bit 0 request reset; bit 1 ready for reset (RO); bit 2 catastrophic error |
| 0x110 | BB_STATE | RW | Batch buffer state. Bit 5: batch runs in PPGTT address space |
| 0x114 | SBB_ADDR | RW | Second-level batch address, low |
| 0x118 | SBB_STATE | RW | Second-level batch state |
| 0x11c | SBB_ADDR_UDW | RW | Second-level batch address, high |
| 0x140 | BB_ADDR | RW | Batch address, low. Bit 0 valid |
| 0x158 | BB_OFFSET | RW | RCS. Offset into the batch at which execution resumes |
| 0x168 | BB_ADDR_UDW | RW | Batch address, high |
| 0x180 | CCID | RO | Current context ID (legacy) |
| 0x1c0 | BB_PER_CTX_PTR | RW | RCS. Per-context workaround batch: bits 31:12 GGTT address, bit 0 valid |
| 0x1c4 | INDIRECT_CTX | RW | RCS. Indirect-context workaround batch: bits 31:6 GGTT address (64-byte aligned), bits 5:0 size in 64-byte units |
| 0x1c8 | INDIRECT_CTX_OFFSET | RW | RCS. Bits 15:6: dword offset in the context restore at which the indirect batch runs. Gen8 value 0x17 |
| 0x1d0 | ECOSKPD | RW masked | Chicken register (no Gen8 use in the sources) |
| 0x200 | (XCS) | RW | In the non-render context image (register at engine base + 0x200; no name in the sources) |
| 0x220 | PP_DIR_DCLV | RW | Legacy PPGTT directory valid mask (not used in execlist mode) |
| 0x228 | PP_DIR_BASE | RW | Legacy PPGTT directory base (not used in execlist mode) |
| 0x230 | ELSP | WO | Execlist submit port (section 10.3). Four writes submit two contexts |
| 0x234 | EXECLIST_STATUS_LO | RO | Execlist status (below) |
| 0x238 | EXECLIST_STATUS_HI | RO | Context ID of the running context |
| 0x244 | CONTEXT_CONTROL | RW masked | Bit 0 engine context restore inhibit; bit 1 resource streamer context enable; bit 2 context save inhibit; bit 3 inhibit synchronous context switch |
| 0x24c | SEMA_WAIT_POLL | RW | Poll interval for MI_SEMAPHORE_WAIT in poll mode |
| 0x270 + 8n | PDP n LDW (n = 0..3) | RW | Low 32 bits of page-directory pointer n. PDP0 holds the PML4 address in 48-bit mode |
| 0x274 + 8n | PDP n UDW | RW | High 32 bits |
| 0x29c | GFX_MODE | RW masked | Bit 15 run-list (execlist) enable; bit 14 interrupt steering; bit 13 explicit TLB invalidate; bit 12 surface fault enable; bit 11 replay mode; bit 10 PSMI granularity; bit 9 PPGTT enable (legacy mode); bit 7 48-bit PPGTT (legacy mode); bits 6:5 forward vblank |
| 0x358 | TIMESTAMP | RO | Free-running engine timestamp, 12.5 MHz; upper half at 0x35c |
| 0x370 + 8n | CONTEXT_STATUS_BUF n (n = 0..5) | RO | Context status buffer entry: low dword event bits, high dword context ID (section 10.4) |
| 0x3a0 | CONTEXT_STATUS_PTR | RW masked | Bits 2:0 write pointer (hardware); bits 10:8 read pointer (driver) |
| 0x3a8 | CTX_TIMESTAMP | RW | Time the current context has run, 12.5 MHz ticks; saved in the image |
| 0x3bc | MI_PREDICATE_RESULT_2 | RW | Predicate result for MI_SET_PREDICATE |
| 0x400 | MI_PREDICATE_SRC0 | RW | 64-bit (0x400, 0x404) |
| 0x408 | MI_PREDICATE_SRC1 | RW | 64-bit |
| 0x410 | MI_PREDICATE_DATA | RW | 64-bit |
| 0x418 | MI_PREDICATE_RESULT | RW | Bit 0 |
| 0x41c | MI_PREDICATE_RESULT_1 | RW | |
| 0x4d0 + 4i | FORCE_TO_NONPRIV i (i = 0..11) | RW | Whitelist slots for user-writable registers. The kernel has no Gen8 whitelist |
| 0x600 + 8n | CS_GPR n (n = 0..15) | RW | 64-bit general-purpose registers for MI_MATH |

EXECLIST_STATUS_LO fields:

| Bits | Name | Meaning |
|---|---|---|
| 0 | current execlist pointer | Which of the two internal execlist slots is running |
| 1 | execlist write pointer | Which slot the next ELSP submission is written to |
| 2 | queue full | A second ELSP submission is pending and has not been taken yet |
| 3 | execlist 1 valid | |
| 4 | execlist 0 valid | |
| 13:5 | last context switch reason | Same bit meanings as the low bits of a status event (section 10.4) |
| 15:14 | current active element status | Non-zero while an element of the running list is executing; Linux tests this field to see whether the engine is busy |
| 16 | arbitration enable | State of MI_ARB_ON_OFF |
| 17 | execlist 1 active | |
| 18 | execlist 0 active | |

The layout is from the kernel's Broadwell virtualisation code (`gvt/execlist.h`); the submission code itself only uses bits 15:14 and
the context ID in EXECLIST_STATUS_HI.

Statistics counters readable from the render engine block (64-bit each; all are saved in the render context): see the register table
in the Structures companion (IA_VERTICES_COUNT 0x2310, IA_PRIMITIVES_COUNT 0x2318, VS/HS/DS/GS/CL/PS invocation counts,
SO_NUM_PRIMS_WRITTEN n at 0x5200 + 8n, SO_PRIM_STORAGE_NEEDED n at 0x5240 + 8n, SO_WRITE_OFFSET n at 0x5280 + 4n).

### 5.2 Address manager, GTT and fault registers

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x04024 | HSW_GTT_CACHE_EN | RW | Page-walk cache enables. Program 0xf0007fff (all on) |
| 0x04034, 0x04038 | GFX_PEND_TLB0/1 | RO | Pending TLB cycles (diagnostic) |
| 0x04080 | GEN8_GAMW_ECO_DEV_RW_IA | RW | Bits 3:0 enable 64 KiB page hints per engine; not used on Gen8 |
| 0x04090 | GAM_ECOCHK | RW | Bit 6: arbitration priority for sampler/output (set on BDW) |
| 0x04094 | RING_FAULT (all engines) | RW | Bit 0 fault valid (write 0 to re-arm); bits 2:1 fault type; bits 10:3 source ID; bits 16:12 engine ID |
| 0x040a0 | ERROR_GEN6 (GFX_ARB_ERROR_RPT) | RW | GAM error report |
| 0x040b0 | DONE_REG | RO | GAM done bits (diagnostic) |
| 0x040e0, 0x040e4 | PRIVATE_PAT low, high | RW | Eight 8-bit PAT entries used by PPGTT PTEs (section 9.4) |
| 0x04260 | RTCR | RW | Render TLB invalidate: write bit 0, wait for it to clear |
| 0x04264 | M1TCR | RW | VCS0 TLB invalidate: bit 0 |
| 0x04268 | M2TCR | RW | VCS1 TLB invalidate: bit 0 |
| 0x0426c | BTCR | RW | Blitter TLB invalidate: bit 0 |
| 0x04270 | VTCR | RW | VECS TLB invalidate: bit 0 |
| 0x04a08 | GAMTARBMODE | RW masked | Bit 1 enable bit-6 swizzling for tiled surfaces (only on systems that need it; never on Gen8 in practice) |
| 0x04b10 | FAULT_TLB_DATA0 | RO | Bits 43:12 of the faulting address |
| 0x04b14 | FAULT_TLB_DATA1 | RO | Bits 3:0 = address bits 47:44; bit 4 = 1 if the fault was in the GGTT, 0 if in a PPGTT |
| 0x04dd4 | GEN8_L3_LRA_1_GPGPU | RW | L3 LRA (replacement policy) for GPGPU. Program 0x67f1427f on BDW, 0x5ff101ff on CHV |
| 0x101008 | GFX_FLSH_CNTL | WO | Write 1 after changing GGTT entries to flush the chipset's write buffer and invalidate GGTT TLBs |
| 0x101000 | TILECTL | RW | Bit 0 swizzle control (as GAMTARBMODE) |
| 0x800000.. | GGTT entries | RW | 64-bit entries, one per 4 KiB of GGTT address space (section 9.2) |

### 5.3 Interrupt registers

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x44200 | GEN8_MASTER_IRQ | RW | Bit 31 master enable (RW); other bits RO summaries (section 14.1) |
| 0x44300 + 0x10n | GT_ISR(n), n = 0..3 | RO | Live status of GT bank n |
| 0x44304 + 0x10n | GT_IMR(n) | RW | Mask, 1 = masked |
| 0x44308 + 0x10n | GT_IIR(n) | RW W1C | Latched identity, two-deep |
| 0x4430c + 0x10n | GT_IER(n) | RW | Enable |
| 0x44400 + 0x10p | DE_PIPE ISR/IMR/IIR/IER, p = pipe 0..2 | | Display, BDW ([DisplayLegacy.md](DisplayLegacy.md)) |
| 0x44440 | DE_PORT ISR/IMR/IIR/IER | | Display, BDW |
| 0x44460 | DE_MISC ISR/IMR/IIR/IER | | Display, BDW |
| 0x444e0 | PCU ISR (IMR 0x444e4, IIR 0x444e8, IER 0x444ec) | | Power controller events |
| 0x0a168 | GEN6_PMINTRMSK | RW | Mask of frequency-scaling events delivered to GT bank 2 (1 = masked). Bit 31 must stay 0 on Gen8 (it would redirect the events to the GuC) |
| 0x1820a0 | VLV_IER | RW | CHV display interrupt enable |
| 0x1820a4 | VLV_IIR | RW W1C | CHV display interrupt identity |

### 5.4 Forcewake and uncore

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x0a188 | FORCEWAKE_MT | WO masked | BDW forcewake request. Bit 0 is the kernel driver's bit; other bits belong to firmware and other agents |
| 0x130044 | FORCEWAKE_ACK_HSW | RO | BDW acknowledge, same bit positions |
| 0x13805c | GT_THREAD_STATUS | RO | BDW: bits 2:0 must read 0 before registers are used after a wake |
| 0x1300b0 | FORCEWAKE_VLV (render) | WO masked | CHV render-well request |
| 0x1300b4 | FORCEWAKE_ACK_VLV | RO | CHV render-well acknowledge |
| 0x1300b8 | FORCEWAKE_MEDIA_VLV | WO masked | CHV media-well request |
| 0x1300bc | FORCEWAKE_ACK_MEDIA_VLV | RO | CHV media-well acknowledge |
| 0x120000 | GTFIFODBG | RW W1C | FIFO/shadow error flags; clear by writing back what was read |
| 0x120008 | GTFIFOCTL | RW | CHV: set bits 12 and 11 at start-up (section 16.4) |

### 5.5 Reset

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x0941c | GDRST | RW | Graphics domain reset. Write 1 to request, hardware clears when done. Bit 0 full GT; bit 1 render; bit 2 media (VCS0); bit 3 blitter; bit 4 VECS; bit 7 media 2 (VCS1) |
| base + 0x0d0 | RESET_CTL | RW masked | Per-engine handshake before GDRST (section 15.4) |

### 5.6 RC6 and frequency scaling

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x0a008 | RPNSWREQ | RW | BDW frequency request: bits 31:24 frequency in 50 MHz units. Shadowed (no forcewake needed to write) |
| 0x0a00c | RC_VIDEO_FREQ | RW | BDW: bits 31:24 frequency used for video workloads. Shadowed |
| 0x0a010 | RP_DOWN_TIMEOUT | RW | Time without activity before a down-timeout event, in 1.28 us units |
| 0x0a014 | RP_INTERRUPT_LIMITS | RW | Bits 31:24 upper limit; bits 23:16 lower limit: no up event at or above the upper, no down event at or below the lower |
| 0x0a01c | RPSTAT1 | RO | Bits 13:7 current actual frequency (CAGF), 50 MHz units (BDW) |
| 0x0a024 | RP_CONTROL | RW | Bit 11 media turbo; bits 10:9 mode (2 = hardware normal); bit 8 "is graphics"; bit 7 enable; bits 5:3 up mode (2 = busy average); bits 2:0 down mode (2 = idle average) |
| 0x0a02c | RP_UP_THRESHOLD | RW | Busy time within an up interval above which an up event fires |
| 0x0a030 | RP_DOWN_THRESHOLD | RW | Idle time within a down interval above which a down event fires |
| 0x0a050 to 0x0a064 | RP_CUR_UP_EI, RP_CUR_UP, RP_PREV_UP, RP_CUR_DOWN_EI, RP_CUR_DOWN, RP_PREV_DOWN | RO | Live and previous interval counters (low 24 bits) |
| 0x0a068 | RP_UP_EI | RW | Up evaluation interval |
| 0x0a06c | RP_DOWN_EI | RW | Down evaluation interval |
| 0x0a070 | RP_IDLE_HYSTERSIS | RW | Program 10 |
| 0x0a090 | RC_CONTROL | RW | Bit 31 hardware RC enable; bit 28 timeout mode (0 = evaluation-interval mode); bit 18 RC6 enable |
| 0x0a094 | RC_STATE | RW | Software-requested RC state; bits 18:16 target (4 = RC6) |
| 0x0a09c | RC6_WAKE_RATE_LIMIT | RW | Program 40 << 16 |
| 0x0a0a8 | RC_EVALUATION_INTERVAL | RW | Program 125000 (1.28 us units) |
| 0x0a0ac | RC_IDLE_HYSTERSIS | RW | Program 25 |
| 0x0a0b0 | RC_SLEEP | RW | Program 0 |
| 0x0a0b8 | RC6_THRESHOLD | RW | BDW 625; CHV 0x186 |
| 0x138104 | VLV_COUNTER_CONTROL | RW masked | CHV: bits 15, 1, 0 enable the residency counters |
| 0x138108 | GT_GFX_RC6 | RO | Render RC6 residency counter |
| 0x13810c | (CHV) media RC6 residency | RO | |
| 0x138124 | PCODE_MAILBOX | RW | BDW power-controller mailbox (section 6.4) |
| 0x138128, 0x13812c | PCODE_DATA, PCODE_DATA1 | RW | Mailbox data |
| 0x145998 | RP_STATE_CAP | RO | BDW: bits 7:0 RP0 (maximum non-overclocked), 15:8 RP1 (efficient), 23:16 RPn (minimum), 50 MHz units |
| 0x182100 | IOSF_DOORBELL_REQ | RW | CHV sideband (section 6.5) |
| 0x182104 | IOSF_DATA | RW | |
| 0x182108 | IOSF_ADDR | RW | |
| 0x182120 | PCBR | RW | CHV: bits 31:12 physical address of the power context save area |

### 5.7 Clock gating and chicken registers

Global (not saved in contexts); written once at initialisation and after every reset (section 7, step 7):

| Offset | Name | Fields used |
|---|---|---|
| 0x09400 | UCGCTL1 | bit 16 EU TC unit clock gate disable (BDW); bit 7 CS unit clock gate disable (CHV) |
| 0x09424 | MISCCPCTL | bit 0 DOP clock gate enable |
| 0x09430 | UCGCTL6 | bit 14 SDE unit clock gate disable |
| 0x020a0 | FF_THREAD_MODE | bit 19 DS reference count FFME; bit 15 VS reference count FFME (both cleared) |
| 0x0b100 | L3SQCREG1 | bits 23:19 general priority credits / 2; bits 18:14 high priority credits / 2 |
| 0x0b118 | L3SQCREG4 | bit 21 flush coherent lines (used in the BDW indirect-context batch) |
| 0x09008 | HSW_IDICR | bits 21:16 IDI hash mask; set to 0xf on parts with eDRAM |

Render-context registers (saved and restored with the render context, so they are loaded with MI_LOAD_REGISTER_IMM inside each new
context; section 16.1):

| Offset | Name | Fields used |
|---|---|---|
| 0x07000 | CACHE_MODE_0 | masked. Bit 2 HiZ raw stall optimisation disable |
| 0x07004 | CACHE_MODE_1 | masked. Bit 6 4x4 stencil optimisation disable; bit 11 non-promoted PMA fix enable; bit 13 non-promoted early-Z-fails disable (section 16.3) |
| 0x07008 | GT_MODE | masked. Bits 9 and 7: windower hashing mode (bit 9 alone = 16x4) |
| 0x07018 | HIZ_CHICKEN | masked. Bit 15 CHV: 8x8 HiZ mode in 1x |
| 0x07034 | L3CNTLREG | L3 partitioning (section 11.3) |
| 0x07300 | HDC_CHICKEN0 | masked. Bit 4 force non-coherent; bit 5 force context save/restore non-coherent; bit 11 do not fetch memory when masked; bit 14 fence destination to SLM disable |
| 0x0e184 | HALF_SLICE_CHICKEN3 | masked. Bit 1 sampler power bypass disable |
| 0x0e4f0 | ROW_CHICKEN | masked. Bit 8 partial instruction shootdown disable; bit 5 stall DOP gating disable |
| 0x0e4f4 | ROW_CHICKEN2 | masked. Bit 0 DOP clock gating disable |
| 0x020c0 | INSTPM (RCS) | masked. Bit 7 force ordering; bit 6 CONSTANT_BUFFER address offset disable |
| 0x0209c | MI_MODE (RCS) | masked. Bit 14 async flip performance mode disable |

The CACHE_MODE_1 bit numbers for the PMA fix are those of the genxml fields `NP PMA Fix Enable` and `NP Early Z Fails Disable`.

### 5.8 Diagnostics

| Offset | Name | Description |
|---|---|---|
| 0x07100 | SC_INSTDONE | Slice-common done bits |
| 0x0e160 | SAMPLER_INSTDONE | Sampler done bits of the subslice selected by MCR_SELECTOR |
| 0x0e164 | ROW_INSTDONE | EU row done bits of the selected subslice |
| 0x00fdc | MCR_SELECTOR | Bits 27:26 slice, bits 25:24 subslice whose replicated registers are read |
| 0x08504 | RC6_CTX_INFO | Power context information. Broadwell: reads 0 when the RC6 context is corrupted (section 15.1, step 9) |

### 5.9 Fuses and capabilities

| Offset | Name | Fields |
|---|---|---|
| 0x09120 | GEN8_FUSE2 (BDW) | bits 27:25 slice enable mask (3 bits); bits 23:21 subslice disable mask (same for every slice) |
| 0x09134 | EU_DISABLE0 (BDW) | bits 23:0 slice 0 (8 bits per subslice, subslice 0 lowest); bits 31:24 slice 1, low 8 bits |
| 0x09138 | EU_DISABLE1 (BDW) | bits 15:0 slice 1, upper 16 bits; bits 31:16 slice 2, low 16 bits |
| 0x0913c | EU_DISABLE2 (BDW) | bits 7:0 slice 2, upper 8 bits |
| 0x182168 | CHV_FUSE_GT | bit 10 subslice 0 disabled; bit 11 subslice 1 disabled; EU disable masks, one bit per EU, four EUs per row: subslice 0 row 0 bits 19:16, row 1 bits 23:20; subslice 1 row 0 bits 27:24, row 1 bits 31:28 |
| 0x120010 | HSW_EDRAM_CAP (BDW) | bit 0 eDRAM enabled. The size is not encoded on Gen8: it is 128 MiB when present |

Decoding on Broadwell: a slice exists if its enable bit is set; within it a subslice exists if its disable bit is clear; an EU exists
if its bit in the slice's 24-bit disable field is clear. On Cherryview a subslice has two rows of four EUs; EUs in a subslice =
8 - popcount(row 0 field) - popcount(row 1 field), and the hardware is expected to have the same count in both subslices. Power
gating abilities follow from the result: Broadwell can gate slices when it has more than one; Cherryview can gate subslices when it
has two and EUs when a subslice has more than two.

R_PWR_CLK_STATE (RCS base + 0xc8, saved per context) requests a smaller configuration for one context:

| Bits | Field |
|---|---|
| 31 | enable (the request below is honoured) |
| 18 | slice count request enable |
| 17:15 | slice count |
| 11 | subslice count request enable |
| 10:8 | subslice count |
| 7:4 | maximum EUs per subslice |
| 3:0 | minimum EUs per subslice |

Linux leaves it 0 on Gen8 (all slices powered whenever the render engine is awake).

## 6. Access patterns

### 6.1 Direct MMIO and posting

Registers are plain memory-mapped little-endian dwords. 64-bit quantities (timestamps, GPRs, counters, PDPs) are pairs of dwords; read
the upper half, the lower half, and the upper half again, and retry if the upper half changed. A write that must have taken effect
before the next step (ring enable, interrupt acknowledge, forcewake) is followed by a read of the same register ("posting read").

### 6.2 Forcewake

The GT power wells sleep (RC6) when idle, and a register read from a sleeping well returns garbage. Before touching any register in a
forcewake range the driver must wake the well and keep it awake.

Request and acknowledge registers are masked: bit 0 belongs to the OS driver. Sequence to acquire one domain:

1. Wait until bit 0 of the acknowledge register reads 0 (a previous release has completed). Time out after 50 ms.
2. Write 0x00010001 to the request register.
3. Wait until bit 0 of the acknowledge register reads 1. Time out after 50 ms.
4. Broadwell only: wait until GT_THREAD_STATUS (0x13805c) bits 2:0 read 0, at most 5 ms.

Release: write 0x00010000 to the request register. Releases should be delayed by about a millisecond and reference counted, so bursts
of register access do not bounce the well.

At driver start and after resume, clear all requests left by a previous owner by writing 0xffff0000 to each request register, then
read the acknowledge register back.

Domains:

| Platform | Domain | Request | Acknowledge |
|---|---|---|---|
| BDW | render (covers the whole GT) | 0x0a188 | 0x130044 |
| CHV | render | 0x1300b0 | 0x1300b4 |
| CHV | media | 0x1300b8 | 0x1300bc |

Broadwell: every register from 0x00000 to 0x3ffff needs the render domain. Registers at 0x40000 and above (display, interrupt master,
pcode mailbox) need none.

Cherryview ranges (anything not listed needs no forcewake):

| Range | Domains |
|---|---|
| 0x02000-0x03fff | render |
| 0x04000-0x04fff | render + media |
| 0x05200-0x07fff | render |
| 0x08000-0x082ff | render + media |
| 0x08300-0x084ff | render |
| 0x08500-0x085ff | render + media |
| 0x08800-0x088ff | media |
| 0x09000-0x0afff | render + media |
| 0x0b000-0x0b47f | render |
| 0x0d000-0x0d7ff | media |
| 0x0e000-0x0e7ff | render |
| 0x0f000-0x0ffff | render + media |
| 0x12000-0x13fff | media |
| 0x1a000-0x1bfff | media |
| 0x1e800-0x1e9ff | media |
| 0x30000-0x37fff | media |

Shadowed registers may be written (not read) without forcewake; the hardware latches the value and applies it when the well wakes:
0x2030, 0x12030, 0x1a030, 0x22030 (the RING_TAIL registers) and 0xa008 to 0xa00c (RPNSWREQ, RC_VIDEO_FREQ).

Gen8 has no GT FIFO: writes are not queued, so there is no FIFO free-entry check as on Gen6/Gen7.

### 6.3 Masked registers

See the start of section 5. A masked register can be written without knowing its current value, which is why workaround lists are
plain (register, value) pairs.

### 6.4 Pcode mailbox (Broadwell)

The power controller ("pcode") is reached through three registers:

| Register | Fields |
|---|---|
| 0x138124 mailbox | bit 31 run/busy; bits 7:0 command; bits 15:8 parameter 1; bits 23:16 parameter 2. After completion bits 7:0 hold the status |
| 0x138128 data 0 | request data in, reply data out |
| 0x13812c data 1 | second data word |

1. If bit 31 of the mailbox is set, another request is in flight: fail with "busy" (or wait).
2. Write data 0, write data 1 (0 unless the command needs it), then write the mailbox with bit 31 set and the command.
3. Poll bit 31 until it clears: spin for up to 500 us, then sleep-poll up to 20 ms for a read (a few hundred microseconds is the normal
   case).
4. For a read, the reply is in data 0. Status in mailbox bits 7:0: 0 success, 1 illegal command, 2 timeout, 3 illegal data,
   0x10 frequency out of range.

The only command the Gen8 render side needs is 0x1a (read the efficient-frequency limits, section 15.2).

### 6.5 IOSF sideband (Cherryview)

The Punit, clock control unit and PHYs are reached through a message bus:

| Register | Fields |
|---|---|
| 0x182100 doorbell | bits 31:24 device/function field (below); bits 23:16 opcode; bits 15:8 port; bits 7:4 byte enables (0xf); bits 3:1 BAR (0); bit 0 busy |
| 0x182104 data | data in/out |
| 0x182108 address | register address inside the target unit |

Opcodes: 0x00 read (MRD), 0x01 write (MWR), 0x06 register read (CRRDDA), 0x07 register write (CRWRDA). Ports: 0x03 Bunit, 0x04 Punit,
0x11 north cluster (NC), 0x12 DPIO, 0x14 clock control unit (CCK), 0x1a second DPIO PHY, 0x1b FLISDSI, 0xa9 CCU. The two DPIO
ports use opcodes 0x00/0x01; every other unit, including the Punit and CCK that the GT code needs, uses opcodes 0x06/0x07. The
device/function field is 0 for every unit (the kernel's DPIO device/function constant is also 0). The full sideband description
is in [DisplayLegacy.md](DisplayLegacy.md) section 6.2.

1. Wait until the doorbell busy bit is 0 (at most 5 ms; if it stays set, fail the access).
2. Write the address register, then for a write the data register (for a read write 0).
3. Write the doorbell: `devfn << 24 | opcode << 16 | port << 8 | 0xf0 | 1`.
4. Wait for busy to clear (busy-poll, at most 10 ms, without being preempted between step 2 and here); for a read, the result is
   in the data register.

Accesses must be serialised with a lock. Linux also holds a CPU latency request around Punit accesses so the CPU package does not
enter a deep idle state during the exchange.

### 6.6 Global GTT entries

GGTT entries are written as 64-bit little-endian values at BAR0 + 0x800000 + 8 x page_index, through a write-combining mapping. After
a group of updates, write 1 to GFX_FLSH_CNTL (0x101008) and read it back. On Cherryview, updates must not race with any CPU access
through the aperture (section 9.2).

## 7. Initialization

The order below is the order the Linux driver uses, reduced to what the hardware needs. Steps that only apply to one platform say so.
"Wait" means poll with the stated timeout and treat expiry as a failure unless the step says otherwise.

1. **Map and identify.** Enable PCI memory decoding and bus mastering. Map BAR0 (registers uncached; the upper 8 MiB write-combined
   for GGTT entries). Read the device ID and pick the platform row of section 1.
2. **Uncore.** Cherryview only: set bits 12 and 11 in GTFIFOCTL (0x120008) by read-modify-write (section 16.4). Clear stale forcewake
   requests: write 0xffff0000 to each request register of section 6.2 and read back the acknowledge. (Linux reads and clears
   GTFIFODBG (0x120000) only on Gen6/Gen7, which have a GT FIFO; Gen8 does not need it.)
3. **Global GTT.** Read GMCH control (config 0x50) and size the GGTT (section 4.1). Program the private PAT (section 9.4). Allocate a
   scratch page and point every GGTT entry at it, except ranges firmware still uses (the boot framebuffer). Write 1 to GFX_FLSH_CNTL.
4. **Stolen memory.** Read the base (config 0x5c) and size, subtract the reserved block described by 0x1082c0.
5. **Reset.** Take all forcewake domains. Perform a full GT reset (section 15.4) so that the engines start from a known state. On
   resume and on driver load Linux does this unless the display is being inherited in a way that forbids it.
6. **Topology.** Read the fuses of section 5.9 and compute slices, subslices and EUs. On Broadwell read HSW_EDRAM_CAP.
7. **GT hardware setup** (repeat steps 7 to 12 after every full reset and on resume, with all forcewake domains held):
   1. If eDRAM is present: set bits 19:16 of HSW_IDICR (0x9008) (OR in 0xf << 16).
   2. Address manager: write GEN8_L3_LRA_1_GPGPU (0x4dd4) = 0x67f1427f on Broadwell, 0x5ff101ff on Cherryview. Write HSW_GTT_CACHE_EN
      (0x4024) = 0xf0007fff. Rewrite the private PAT (it is lost in reset).
   3. Clock gating and global workarounds, Broadwell:
      - GAM_ECOCHK (0x4090): set bit 6.
      - FF_THREAD_MODE (0x20a0): clear bits 19 and 15.
      - RCS PSMI_CTL (0x2050): write 0x10001000 (masked set of bit 12).
      - UCGCTL6 (0x9430): set bit 14.
      - L3SQCREG1 (0xb100): general priority credits 30, high priority credits 2, using the procedure below.
      - UCGCTL1 (0x9400): set bit 16.
   4. The same for Cherryview:
      - FF_THREAD_MODE (0x20a0): clear bits 19 and 15.
      - RCS PSMI_CTL (0x2050): write 0x10001000.
      - UCGCTL1 (0x9400): set bit 7.
      - UCGCTL6 (0x9430): set bit 14.
      - L3SQCREG1 (0xb100): general priority credits 38, high priority credits 2.
   5. L3SQCREG1 procedure: read MISCCPCTL (0x9424) and write it back with bit 0 (DOP clock gate enable) cleared; read L3SQCREG1,
      clear bits 23:14, OR in `(general / 2) << 19 | (high / 2) << 14`, write it; read it back; wait 1 us; restore MISCCPCTL.
8. **Interrupts.** Reset every interrupt bank (section 14.3), install the handler, then enable the GT banks and the master.
9. **Engines.** For each engine present:
   1. Allocate a 4 KiB hardware status page, pin it in the GGTT, zero it.
   2. Render engine only: build the indirect-context workaround batch (section 10.7) in a GGTT-pinned page.
   3. Enable execlist mode (section 10.2).
10. **Default context image.** For each engine create a kernel context (context image and ring pinned in the GGTT, section 10.5),
    submit one request in it that, on the render engine, loads the context workaround registers (section 16.1) and runs the golden
    state batch (section 11.2); wait for it to complete; then submit a request in a second context so the first is switched out and
    saved. Copy the saved image (from the register-state page onwards) as the template for all later contexts of that engine.
11. **RC6.** Program and enable RC6 (section 15.1).
12. **Frequency scaling.** Read the frequency limits and enable RPS (section 15.2).
13. Release forcewake. From here on the GT may sleep whenever no forcewake reference is held and the engines are idle.

Failure checks: a forcewake acknowledge that never arrives (50 ms) means the GT is not responding and nothing below will work; an ESR
that reads non-zero after step 9.3 means the engine needs a reset before use; a default-context request that does not complete within
a few hundred milliseconds means execlist submission is not working (check GFX_MODE, the context descriptor and RING_CTL in the image).

## 8. Firmware

None. Gen8 does not use GuC, HuC or DMC firmware: the Linux driver's microcontroller support starts with Gen9, and submission on Gen8
always goes through ELSP as described here. Bit 31 of PMINTRMSK and bit 5 of the master interrupt register are GuC plumbing that
must stay unused. See [GuCHuC.md](GuCHuC.md) only for later generations.

The video BIOS/GOP and its data tables (VBT) belong to the display side ([DisplayLegacy.md](DisplayLegacy.md)).

## 9. Memory management

### 9.1 Address spaces

| Space | Size | Used for |
|---|---|---|
| Global GTT (GGTT) | 1 to 4 GiB, one for the device | context images, rings, status pages, workaround batches, scanout buffers, anything addressed by a register or a privileged command |
| Per-process GTT (PPGTT), Broadwell | 2^48 bytes per context group | user batches and all buffers they reference |
| PPGTT, Cherryview | 2^32 bytes per context group | same |

A batch started with the "PPGTT" address-space bit resolves every address through the context's PPGTT. Commands in the ring, and a
batch started in privileged mode, use the GGTT. Individual commands that write memory (MI_STORE_DATA_IMM, MI_STORE_REGISTER_MEM,
PIPE_CONTROL post-sync writes, MI_FLUSH_DW) have a "use global GTT" bit that is only honoured in privileged code.

With a 48-bit PPGTT, addresses written into commands must be in canonical form: bits 63:48 are copies of bit 47 (sign-extend any
address at or above 2^47). Structures referenced
through STATE_BASE_ADDRESS (surface state, dynamic state, instructions) are reached by 32-bit offsets and must lie within 4 GiB of
their base.

### 9.2 Global GTT

One level, 64-bit entries, entry n maps graphics address n x 4096.

| Bits | Field |
|---|---|
| 0 | present |
| 38:12 | physical page address (39-bit DMA addresses) |
| others | 0 |

There are no cache-control bits in a Gen8 GGTT entry: GGTT mappings always use PAT entry 0 (section 9.4). Unused entries point at a
scratch page rather than being left not-present, so a stray access cannot fault or reach a stale page.

Rules:

- Write entries through a write-combining mapping, then write 1 to GFX_FLSH_CNTL (0x101008) and read it back before the mapping is
  used.
- The last page of the GGTT should stay unused (a guard), and entries beyond the mappable aperture can only be reached by the GPU.
- Cherryview: the GGTT is not coherent with concurrent access through the aperture. Updating entries while another CPU reads or writes
  through BAR2 can corrupt the update or hang the machine, so Linux stops all other CPUs for the duration of an insert (or, with
  VT-d active, at least serialises it). A driver must provide the same exclusion.
- After a full reset the GGTT entries survive, but they must be rewritten on resume from system sleep.

### 9.3 PPGTT

x86-64 style tables of 512 64-bit entries in ordinary 4 KiB pages (which must have physical addresses below 2^39).

| Level | Index bits of the graphics address | Broadwell | Cherryview |
|---|---|---|---|
| PML4 | 47:39 | root; address goes in PDP0 | not present |
| PDP | 38:30 | one page per PML4 entry | four entries only, held in the context image (PDP0 to PDP3); address bits 31:30 |
| PD | 29:21 | | |
| PT | 20:12 | | |

Entry format, all levels:

| Bits | PTE (last level) | PDE, PDPE, PML4E |
|---|---|---|
| 0 | present | present |
| 1 | writable; 0 makes the page read-only for the GPU | writable (always 1) |
| 3 | PWT: PAT index bit 0 | PWT |
| 4 | PCD: PAT index bit 1 | PCD |
| 7 | PAT index bit 2 | in a PDE: 2 MiB page (not used on Gen8) |
| 11 | - | in a PDE: 64 KiB page hint (Gen9 and later only) |
| 38:12 | page address | next table address |

The three PAT bits of a PTE select one of the eight private PAT entries (section 9.4). The encodings Linux uses:

| Cache level wanted | PTE bits besides present/writable | PAT index | Intermediate-level entry |
|---|---|---|---|
| Cached in LLC (normal buffers on Broadwell) | bit 7 | 4 | present, writable, no cache bits (PAT 0) |
| Uncached | bits 3 and 4 | 3 | bits 3 and 4 |
| Write-through / display (scanout buffers, with eLLC) | bit 4 | 2 | no cache bits |

On Cherryview the PAT only controls snooping; Linux maps cached objects with the "LLC" encoding (PAT 4, which is programmed to snoop)
so the GPU sees data still sitting in CPU caches, and uncached objects with PAT 3 (no snoop) after flushing the CPU cache.

Allocation and update rules:

- Every unused entry points at a scratch structure of the level below: one scratch data page (its PTE made read-only), a scratch page
  table whose 512 entries all point at the scratch page, a scratch directory pointing at the scratch table, and so on up. An access to
  an unmapped address therefore reads zeros or is silently dropped instead of faulting.
- When a range is unmapped, its PTEs are rewritten to the scratch PTE, and a table that becomes empty may be freed after the parent
  entry has been pointed back at the scratch table.
- After modifying a table page, flush it from the CPU cache (`clflush` each line). This is required on Cherryview, which shares no
  cache with the CPU; Linux does it on both platforms.
- Cherryview: allocate and fill all four page directories when the address space is created; the four PDP entries live in the context
  image and are reloaded as described in section 10.8.
- Broadwell: the context image's PDP0 holds the PML4 address; the other three PDP slots are ignored. The PML4 page is allocated up
  front, the lower levels on demand.

### 9.4 Private PAT

Eight 8-bit entries in PRIVATE_PAT low (0x40e0, entries 0 to 3, entry 0 in bits 7:0) and high (0x40e4, entries 4 to 7).

Broadwell entry format: bits 1:0 memory type (0 uncached, 1 write-combining, 2 write-through, 3 write-back); bits 3:2 target cache
(0 follow the eLLC override, 1 LLC only, 2 LLC and eLLC, 3 also LLC and eLLC); bits 5:4 age hint for the LRU (0 to 3).

| Entry | Broadwell value | Meaning | Cherryview value | Meaning |
|---|---|---|---|---|
| 0 | 0x07 | write-back, LLC | 0x40 | snoop |
| 1 | 0x09 | write-combining, LLC + eLLC | 0x00 | no snoop |
| 2 | 0x0a | write-through, LLC + eLLC | 0x00 | no snoop |
| 3 | 0x00 | uncached | 0x00 | no snoop |
| 4 | 0x0b | write-back, LLC + eLLC, age 0 | 0x40 | snoop |
| 5 | 0x1b | same, age 1 | 0x40 | snoop |
| 6 | 0x2b | same, age 2 | 0x40 | snoop |
| 7 | 0x3b | same, age 3 | 0x40 | snoop |

Register values: Broadwell low = 0x000a0907, high = 0x3b2b1b0b; Cherryview low = 0x00000040, high = 0x40404040. On Cherryview only
bit 6 (snoop) of an entry has an effect. Entry 0 must snoop there because the GGTT always uses entry 0.

### 9.5 TLB invalidation

Three mechanisms exist and all are needed:

- **In-band, every request.** A PIPE_CONTROL (render) or MI_FLUSH_DW (other engines) with the TLB-invalidate bit before the batch
  starts (section 10.8). This covers mappings added since the context last ran.
- **PDP reload.** Cherryview (3-level): the four PDP registers are reloaded with MI_LOAD_REGISTER_IMM at the start of every request,
  because the hardware only re-reads them from the image on a full context restore.
- **Out-of-band, after unmapping pages that will be freed.** Write bit 0 of the engine's TLB control register (RTCR, M1TCR, M2TCR,
  BTCR, VTCR; section 5.2) for every engine that is awake, with forcewake held, and wait for the bit to read back 0. Linux polls for
  100 us busy and up to 4 ms in total. Without this a running batch can keep using a stale translation to a page that has been given
  back to the system.

### 9.6 Surface layout and tiling

Gen8 surfaces use the "Gen4 2D" mipmap layout with per-surface horizontal and vertical alignment, X and Y tiling (4 KiB tiles: X is
512 bytes x 8 rows, Y is 128 bytes x 32 rows), and separate stencil in W tiling. The shared layout algorithm is in
[Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md); what is specific to Gen8:

| Surface | Horizontal align (samples) | Vertical align |
|---|---|---|
| Depth, 16-bit (D16) | 8 | 4 |
| Depth, other formats | 4 | 4 |
| Stencil (8-bit, W-tiled) | 8 | 8 |
| Compressed formats | one block (4 for BC/ETC/EAC, 8 for FXT1) | one block (4) |
| HiZ, MCS auxiliary surfaces | fixed by the format | |
| Colour that may get an auxiliary surface (CCS for fast clear, or MCS) | 16 | 4 |
| Other colour | 4 | 4 |
| CCS itself | 256 / block width, 128 / block height (in CCS elements) | |

- RENDER_SURFACE_STATE carries the alignment explicitly (HALIGN 4/8/16, VALIGN 4/8/16) on Gen8; the values must match the layout.
- Multisampling: 2x, 4x and 8x. Depth, stencil and HiZ use the interleaved layout (samples widen the surface); colour render targets
  use the array layout (one slice per sample) with an MCS control surface. Multisampled surfaces are 2D, single-level and must be
  tiled.
- Fast colour clear uses a CCS surface with clear colours limited to 0 or 1 per channel (the clear colour is in the surface state, not
  in a separate buffer). HiZ applies to depth; the Gen8 sampler cannot read a HiZ-compressed depth buffer, so depth is resolved
  before texturing.
- Which formats can be sampled, rendered, blended, used as vertex input or fast-cleared is tabulated in
  [Gen8Broadwell.Formats.md](Gen8Broadwell.Formats.md).
- A view of one level of a compressed texture as an uncompressed surface is created by pointing a surface state at the tile that
  contains the level and using the X/Y offset fields (RENDER_SURFACE_STATE DW5: X Offset bits 31:25 in units of 4 pixels, Y Offset
  bits 23:21 in units of 4 rows on Gen8, which were 2 rows on Gen7). Conditions for a non-zero offset (isl): tiled, 2D, one level,
  one array slice, power-of-two bits per element, single-sampled, no auxiliary surface, and for 8-bit formats X a multiple of 16,
  for 16-bit formats X a multiple of 8. Otherwise the driver must copy instead.

### 9.7 Memory object control (MOCS)

On Gen8 the 7-bit MOCS field in each surface or buffer reference is a direct encoding (later generations index a table):

| Bits | Broadwell | Cherryview |
|---|---|---|
| 6:5 | memory type: 0 take from the PTE (uncached with fence if coherent), 1 uncached, 2 write-through, 3 write-back | 0 uncached, 3 write-back |
| 4:3 | target cache: 0 eLLC only, 1 LLC only, 2 LLC and eLLC, 3 L3 plus PAT-selected LLC/eLLC | 0 to 2 no caching, 3 L3 allowed |
| 1:0 | age for the LRU | - |

Values Mesa uses: 0x78 for ordinary buffers (write-back, L3 and LLC); 0x18 for buffers shared with the display or other processes
(cacheability taken from the PTE, L3 allowed); "uncached" is 0x20 on Broadwell and 0x00 on Cherryview. The kernel programs no MOCS
registers on Gen8.

## 10. Command submission

### 10.1 Objects

| Object | Where | Size | Content |
|---|---|---|---|
| Ring buffer | GGTT, one per context per engine | power of two pages, 4 KiB to 2 MiB (Linux: 16 KiB for user contexts, 4 KiB for kernel contexts) | commands the kernel writes: flushes, batch start, breadcrumb |
| Context image | GGTT, one per context per engine | RCS 20 pages; others 2 pages (Linux allocates one more guard page when debugging) | page 0: per-process status page; page 1 onwards: register state |
| Engine status page (HWSP) | GGTT, one per engine | 4 KiB | context status buffer copy, driver scratch |
| Batch buffer | PPGTT | any | user commands, ends with MI_BATCH_BUFFER_END |

The address of page 0 of the context image is the *logical ring context address* (LRCA) that identifies the context to the hardware.

### 10.2 Enabling execlist mode on an engine

With forcewake held:

1. HWSTAM (base + 0x98) = 0xffffffff.
2. GFX_MODE (base + 0x29c) = 0x80008000 (masked set of run-list enable).
3. MI_MODE (base + 0x9c) = 0x01000000 (masked clear of STOP_RING).
4. HWS_PGA (base + 0x80) = GGTT address of the engine status page; posting read.
5. Reset the context status buffer pointers (section 10.4).
6. Error reporting: EMR (base + 0xb4) = 0xffffffff; EIR (base + 0xb0) = 0xffffffff (clear); read ESR (base + 0xb8): if non-zero the
   engine carries an error from before and must be reset. Then EMR = 0xfffffffe, leaving only the instruction-error bit unmasked.
7. Engine IMR (base + 0xa8) = complement of the bits wanted (section 14.2).

The legacy RING_START/HEAD/TAIL/CTL registers are not programmed: the hardware loads them from the context image.

### 10.3 Submitting: the execlist submit port

An *execlist* is an ordered pair of contexts, element 0 run first, then element 1. Each element is a 64-bit context descriptor:

| Bits | Field |
|---|---|
| 0 | valid |
| 1 | force page-directory restore |
| 2 | force restore (reload the whole image even if this context is the one currently loaded) |
| 4:3 | addressing mode: 0 advanced context, 1 legacy 32-bit PPGTT (3-level), 2 advanced with accessed/dirty bits, 3 legacy 64-bit PPGTT (4-level) |
| 5 | L3/LLC coherency (set on Gen8) |
| 7:6 | fault handling (0) |
| 8 | privileged (the context may run privileged batches); Linux sets it for every context |
| 31:12 | LRCA: GGTT address of the context image, bits 31:12 |
| 52:32 | context ID, 21 bits, chosen by the driver, reported back in status events |
| others | 0 |

Use addressing mode 3 on Broadwell with a 4-level PPGTT and mode 1 on Cherryview. The context ID must be non-zero and unique among
the contexts the engine currently holds. Linux takes the lowest free number `tag` (0 to 62) of a 63-bit per-engine pool and writes
`(tag + 1) << 5` as the upper dword of the descriptor (descriptor bits 37 and up, the field later generations call the software
context ID), so the IDs are 0x20, 0x40, 0x60 and so on; the number returns to the pool when the context is switched out. Any
non-zero value that fits in bits 52:32 and is unique among in-flight contexts works.

To submit, write four dwords to ELSP (base + 0x230) in this exact order:

1. upper dword of element 1,
2. lower dword of element 1,
3. upper dword of element 0,
4. lower dword of element 0.

The fourth write triggers the submission. An unused element 1 is written as two zero dwords. Rules:

- Before writing ELSP, store the new tail offset in the RING_TAIL slot of each context image and make sure the store has reached
  memory (a write barrier; Cherryview in particular reads the image immediately).
- Submit only when the engine has no submission pending, that is after the status events of section 10.4 have shown that the previous
  ELSP write was taken. The hardware holds at most one pending pair in addition to the running one; writing a third loses it.
- The same context must not appear in both elements.
- A context that is already running may be resubmitted with a larger tail ("lite restore": the hardware just samples the new tail)
  only if the tail value actually differs from the one it last saw. Resubmitting with an identical tail hangs the engine
  (WaIdleLiteRestore). Linux therefore ends every request with two padding dwords (MI_ARB_CHECK, MI_NOOP) that the tail can be moved
  over, and otherwise sets the force-restore bit.
- Set force restore on the first submission after the image was modified by the CPU (after creation, after a reset fix-up, after
  changing register slots), because the hardware may still hold the old values if it is the current context.
- Gen8 hardware cannot preempt a running context from ELSP in a way the Linux driver uses (preemption is enabled from Gen9). A new
  pair written while a list is running takes effect only when the hardware reaches an arbitration point with arbitration enabled, and
  user batches are run with arbitration disabled, so in practice the new list starts when the running context's ring empties.

### 10.4 Context status buffer

The hardware reports every context switch as a 64-bit event in a six-entry circular buffer and raises the engine's context-switch
interrupt. The buffer is visible in two places: registers CONTEXT_STATUS_BUF 0..5 (base + 0x370 + 8n), and a copy in the engine status
page at dword index 0x10 (byte 0x40) onwards, with the hardware's write pointer mirrored in the low byte of dword index 0x1f (byte
0x7c). Reading the status page copy needs no forcewake and is what Linux does.

Event format: upper dword = context ID of the context the event is about; lower dword:

| Bit | Event |
|---|---|
| 0 | idle to active: the engine was idle and started the submitted list |
| 1 | preempted: the running list was replaced by the newly submitted one |
| 2 | element switch: element 0 finished, element 1 started |
| 3 | active to idle: the list finished and nothing else is pending |
| 4 | context complete: the context ran to the end of its ring (head reached tail) |
| 5 | the context was switched out waiting on a synchronous flip |
| 6 | ... waiting on vertical blank |
| 7 | ... waiting on a semaphore |
| 8 | ... waiting on a scan line |
| 11 | semaphore wait mode |
| 14:12 | display plane the wait refers to |
| 15 | lite restore: the preemption was a tail update of the same context |

Bits 5 to 14 come from the virtualisation code's model of the register; the submission code never looks at them, and with
"inhibit synchronous context switch" set in CONTEXT_CONTROL (section 10.5) a context is not switched out on those waits.

Pointer reset (at engine enable and after every reset): write CONTEXT_STATUS_PTR (base + 0x3a0) = 0xffff0505 (mask all, read pointer
5, write pointer 5) and read it back; set the driver's read index to 5 and store 5 in the write-pointer byte of the status page; fill
the six status-page entries with all-ones and flush them from the CPU cache. After a reset the hardware writes its first event to
entry 0, which is the entry after index 5.

Processing, on each context-switch interrupt (and whenever submission state is examined):

1. Read the write pointer byte from the status page (an atomic single-byte read; apply a read barrier before reading entries).
2. While the driver's read index differs from the write pointer: advance the read index by one modulo 6, read that 64-bit entry, and
   overwrite it in the status page with all-ones so a torn or stale read can be detected. If an entry reads as all-ones, the hardware
   has not finished writing it: reread it for up to 10 us, and if it is still all-ones read the same entry from the
   CONTEXT_STATUS_BUF register instead.
3. Interpret the event with the Gen8 rule: if bit 0 or bit 1 is set, the pending pair has become the active pair ("promote"). Otherwise
   the context in element 0 of the active pair has completed: drop it and make element 1 the head. When the active pair becomes empty
   the engine is idle.
4. After the loop, flush the status-page lines holding the buffer from the CPU cache (needed where the page is not coherent, harmless
   elsewhere), then submit the next pair if one is ready and nothing is pending.

The driver does not need to write the hardware read pointer during normal operation when it reads from the status page.

### 10.5 The logical ring context image

Page 0 is the per-process hardware status page (PPHWSP); the driver may use the area from byte 0xd0 (dword 0x34) as a scratch word
for post-sync writes that must go somewhere. Page 1 onwards is the register state, laid out as a sequence of MI_LOAD_REGISTER_IMM
commands that the hardware executes to restore the context and rewrites when saving. The driver must build the first part of it with
exactly this layout. Offsets are dword indices from the start of page 1; a register's value is in the dword after its address.
Addresses are absolute MMIO offsets (engine base + register offset).

Render engine (RCS):

| Dword | Content |
|---|---|
| 0x00 | MI_NOOP |
| 0x01 | MI_LOAD_REGISTER_IMM, 14 registers, force-posted: 0x1100101b |
| 0x02 | CONTEXT_CONTROL (base + 0x244) |
| 0x04 | RING_HEAD (0x34) |
| 0x06 | RING_TAIL (0x30) |
| 0x08 | RING_START (0x38) |
| 0x0a | RING_CTL (0x3c) |
| 0x0c | BB_ADDR_UDW (0x168) |
| 0x0e | BB_ADDR (0x140) |
| 0x10 | BB_STATE (0x110) |
| 0x12 | SBB_ADDR_UDW (0x11c) |
| 0x14 | SBB_ADDR (0x114) |
| 0x16 | SBB_STATE (0x118) |
| 0x18 | BB_PER_CTX_PTR (0x1c0) |
| 0x1a | INDIRECT_CTX (0x1c4) |
| 0x1c | INDIRECT_CTX_OFFSET (0x1c8) |
| 0x1e-0x20 | MI_NOOP x 3 |
| 0x21 | MI_LOAD_REGISTER_IMM, 9 registers, force-posted: 0x11001011 |
| 0x22 | CTX_TIMESTAMP (0x3a8) |
| 0x24 | PDP3 UDW (0x28c) |
| 0x26 | PDP3 LDW (0x288) |
| 0x28 | PDP2 UDW (0x284) |
| 0x2a | PDP2 LDW (0x280) |
| 0x2c | PDP1 UDW (0x27c) |
| 0x2e | PDP1 LDW (0x278) |
| 0x30 | PDP0 UDW (0x274) |
| 0x32 | PDP0 LDW (0x270) |
| 0x34-0x40 | MI_NOOP x 13 |
| 0x41 | MI_LOAD_REGISTER_IMM, 1 register: 0x11000001 |
| 0x42 | R_PWR_CLK_STATE (0xc8) |
| 0x44 | MI_BATCH_BUFFER_END when the image is built from nothing; otherwise the rest of the engine state follows |

Further slots that the
driver may need to locate in a render image copied from the default state: MI_MODE value at dword 0x58 + 1, BB_OFFSET at 0xc4 + 1,
CS_GPR0 at 0xd8 + 1.

Other engines (VCS, BCS, VECS):

| Dword | Content |
|---|---|
| 0x00 | MI_NOOP |
| 0x01 | MI_LOAD_REGISTER_IMM, 11 registers: 0x11000015 |
| 0x02-0x16 | CONTEXT_CONTROL, RING_HEAD, RING_TAIL, RING_START, RING_CTL, BB_ADDR_UDW, BB_ADDR, BB_STATE, SBB_ADDR_UDW, SBB_ADDR, SBB_STATE (same order and offsets as RCS) |
| 0x18-0x20 | MI_NOOP x 9 |
| 0x21 | MI_LOAD_REGISTER_IMM, 9 registers: 0x11000011 |
| 0x22-0x32 | CTX_TIMESTAMP, PDP3 UDW/LDW, PDP2, PDP1, PDP0 (as RCS) |
| 0x34-0x40 | MI_NOOP x 13 |
| 0x41 | MI_LOAD_REGISTER_IMM, 2 registers: 0x11000003 |
| 0x42 | register at base + 0x200 |
| 0x44 | EXCC (base + 0x28) |
| 0x46 | MI_BATCH_BUFFER_END when built from nothing |

MI_LOAD_REGISTER_IMM header: 0x11000000 | (2 x count - 1), plus bit 12 for "force posted".

Values to store when a context is created or reset:

| Slot | Value |
|---|---|
| CONTEXT_CONTROL | masked write: set bit 3 (inhibit synchronous context switch); clear bits 2 and 1 (save inhibit, resource streamer); bit 0 (restore inhibit) set only when the image has no valid engine state, i.e. it was built from nothing rather than copied from the default image. Typical values: 0x000f0008 with default state, 0x000f0009 without |
| RING_START | GGTT address of the ring |
| RING_HEAD, RING_TAIL | current offsets (0 for a new ring) |
| RING_CTL | (ring size in bytes - 4096) OR 1 |
| BB_STATE, BB_ADDR, SBB_* | 0 |
| CTX_TIMESTAMP | 0, or the saved run time when re-initialising |
| BB_OFFSET slot (RCS, dword 0xc4 + 1) | 0 |
| PDP3..PDP0 | Broadwell: PDP0 = physical address of the PML4 page, others 0. Cherryview: PDPn = physical address of page directory n |
| R_PWR_CLK_STATE (RCS) | 0, or a slice/subslice/EU request (section 5.9) |
| BB_PER_CTX_PTR (RCS) | 0 (no per-context batch on Gen8) |
| INDIRECT_CTX (RCS) | GGTT address of the workaround batch OR its length in 64-byte units |
| INDIRECT_CTX_OFFSET (RCS) | 0x17 << 6 = 0x5c0 |
| MI_MODE slot (RCS, only in images copied from the default) | make sure STOP_RING is not restored: clear bit 8 of the value and set bit 24 (its mask bit) |

A new image starts as a copy of the engine's default image (step 10 of section 7) for page 1 onwards, with page 0 zeroed, and then has
the slots above rewritten. Without a default image, zero everything, write the layout tables, and set restore inhibit so the hardware
does not load garbage engine state; the context's first run then initialises it.

### 10.6 Recording the default image

See step 10 of section 7. The image saved by the hardware after the first request contains real values for every state register. Only
page 1 onwards is kept. The ring registers and PDPs in the copy are overwritten for each new context as in section 10.5.

### 10.7 Indirect-context workaround batch (render engine)

During a context restore the render command streamer executes a driver-supplied sequence at a fixed point of the restore (dword offset
0x17, programmed through INDIRECT_CTX_OFFSET). It is a single buffer in the GGTT shared by all contexts, has no MI_BATCH_BUFFER_END, and
is padded with MI_NOOP to a multiple of 64 bytes; its length goes in the low six bits of INDIRECT_CTX. Content on Gen8, in order:

1. MI_ARB_ON_OFF, disable (0x04000000): no arbitration inside the workaround (WaDisableCtxRestoreArbitration).
2. Broadwell only (WaFlushCoherentL3CacheLinesAtContextSwitch):
   1. MI_STORE_REGISTER_MEM, global GTT: save L3SQCREG4 (0xb118) to a scratch dword in the GGTT.
   2. MI_LOAD_REGISTER_IMM: 0xb118 = 0x40400000 | (1 << 21) = 0x40600000 (flush coherent lines).
   3. PIPE_CONTROL (6 dwords) with CS stall and DC flush.
   4. MI_LOAD_REGISTER_MEM, global GTT: restore 0xb118 from the scratch dword.
3. PIPE_CONTROL (6 dwords) with flush-L3 (bit 27), store-data-index (bit 21), CS stall (bit 20) and post-sync "write immediate" (bits
   15:14 = 1), address field 0xd0, data 0: with store-data-index the address is an offset into the context's own status page, so
   this writes the PPHWSP scratch word (WaClearSlmSpaceAtContextSwitch).
4. MI_ARB_ON_OFF, enable (0x04000001).
5. MI_NOOP padding to a 64-byte boundary.

### 10.8 Commands around each request

A *request* is one unit of work in a context: the kernel writes this sequence into the context's ring, then advances the tail.
Sequence numbers are written to a dword in the global GTT that belongs to the context's timeline (Linux: dword 0x40, byte 0x100, of a
status page; kernel contexts use the engine status page, user contexts a page of their own).

1. Cherryview (3-level PPGTT) only, every request. The order and content of this step must not be changed: variations cause hangs
   and forcewake errors.
   1. MI_ARB_ON_OFF disable; MI_NOOP.
   2. A flush of the engine (step 2, flush variant), then an invalidate (step 2, invalidate variant).
   3. MI_LOAD_REGISTER_IMM for 8 registers with the force-posted bit (header 0x1100100f): PDP3 UDW, PDP3 LDW, PDP2 UDW, PDP2 LDW,
      PDP1 UDW, PDP1 LDW, PDP0 UDW, PDP0 LDW (absolute register addresses, engine base + 0x28c down to + 0x270), each followed by
      the half of the page directory address.
   4. MI_ARB_ON_OFF enable.
2. Invalidate before the batch, every request:
   - Render: PIPE_CONTROL, 6 dwords (0x7a000004): CS stall (bit 20), TLB invalidate (18), instruction cache invalidate (11), texture
     cache invalidate (10), VF cache invalidate (4), constant cache invalidate (3), state cache invalidate (2), post-sync write
     immediate (bits 15:14 = 1) with store-data-index (21), address 0xd0, data 0. The "flush" variant instead sets, with CS stall
     and address 0xd0: render target cache flush (12), depth cache flush (0), DC flush (5) and flush enable (7), and no post-sync
     write.
   - Other engines: MI_FLUSH_DW, 4 dwords: header 0x13000002 with store-index (bit 21) and post-sync "store dword" (bit 14), plus TLB
     invalidate (bit 18) for the invalidate variant, plus bit 7 (invalidate the video decoder's row-store cache) on VCS; then address
     0xd0, 0, 0. The flush variant is the same without bits 18 and 7.
3. Initial breadcrumb, for contexts whose sequence numbers live in a page of their own, so that a hang before the batch can be
   attributed: MI_STORE_DATA_IMM with the global-GTT bit (0x10400002; address low; address high = 0; value = sequence number - 1);
   MI_NOOP; MI_ARB_CHECK.
4. Start the batch (4 dwords on Gen8): MI_ARB_ON_OFF disable, then MI_BATCH_BUFFER_START (0x18800001, plus bit 8 to run the batch
   in the PPGTT, non-privileged; address low; address high). A privileged batch omits bit 8 and runs from the GGTT. Arbitration
   stays off for the whole batch on Gen8: a workaround forbids preempting GPGPU execution, and the driver does not preempt at all.
5. Final breadcrumb:
   - Render: PIPE_CONTROL with CS stall, TLB invalidate, render target cache flush, depth cache flush and DC flush (address and data
     0); then a second PIPE_CONTROL with post-sync write immediate, global-GTT address (bit 24), flush enable and CS stall that
     writes the request's sequence number (address low, address high = 0, value, 0).
   - Other engines: MI_FLUSH_DW (0x13000002) with post-sync store dword (bit 14); address with bit 2 set (global GTT); 0; sequence
     number. The address must be 8-byte aligned and must have bit 5 clear.
   - MI_USER_INTERRUPT (0x01000000).
   - MI_ARB_ON_OFF enable.
6. Busy-wait on the driver's hold word (Linux emits it on every execlists engine, Gen8 included): MI_ARB_CHECK; MI_SEMAPHORE_WAIT
   (0x0e000002) with global GTT (bit 22), poll mode (bit 15) and compare "equal" (4 << 12): header 0x0e40c002; data 0; address low =
   GGTT address of dword 0x32 (byte 0xc8) of the engine status page; address high 0; then MI_NOOP. The command stream waits here
   until that dword reads 0. On Gen8 the driver never sets it non-zero, so a new driver may leave these six dwords out; if it keeps
   them, the dword must be zeroed whenever the status page is (re)initialised.
7. The request's tail is here. After it come two padding dwords that are not part of the request: MI_ARB_CHECK (0x02800000),
   MI_NOOP. They exist so that a resubmission of the same context can advance the tail by 8 bytes (section 10.3,
   WaIdleLiteRestore).

The request has completed when the sequence number location shows its number; the user interrupt tells the driver to look. The ring
tail given to the hardware is always a multiple of 8 bytes. The ring must never become completely full: keep at least one cache line
(64 bytes) between tail and head.

MI command encodings used above (bits 31:29 = 0, opcode in bits 28:23):

| Command | Header | Length | Notes |
|---|---|---|---|
| MI_NOOP | 0x00000000 | 1 | |
| MI_USER_INTERRUPT | 0x01000000 | 1 | |
| MI_ARB_CHECK | 0x02800000 | 1 | arbitration point |
| MI_ARB_ON_OFF | 0x04000000 / 0x04000001 | 1 | bit 0 = enable |
| MI_BATCH_BUFFER_END | 0x05000000 | 1 | |
| MI_SEMAPHORE_WAIT | 0x0e000002 | 4 | bit 22 GGTT, bit 15 poll mode, bits 14:12 compare (0 >, 1 >=, 2 <, 3 <=, 4 =, 5 !=); data, address low, address high |
| MI_STORE_DATA_IMM | 0x10000002 | 4 (5 for a qword) | bit 22 GGTT; address low, address high, data |
| MI_LOAD_REGISTER_IMM | 0x11000001 | 2n + 1 | bit 12 force posted; at most 126 registers |
| MI_STORE_REGISTER_MEM | 0x12000002 | 4 | bit 22 GGTT; register, address low, high |
| MI_FLUSH_DW | 0x13000002 | 4 (genxml's full form is 5, 0x13000003, with a 64-bit immediate) | not on RCS; bit 21 store index, bits 15:14 post-sync op (1 = store dword), bit 18 TLB invalidate, bit 7 video-decoder invalidate; address dword bit 2 = global GTT |
| MI_LOAD_REGISTER_MEM | 0x14800002 | 4 | bit 22 GGTT |
| MI_LOAD_REGISTER_REG | 0x15000001 | 3 | source, destination |
| MI_BATCH_BUFFER_START | 0x18800001 | 3 | bit 8 PPGTT; bit 10 resource streamer; bit 15 predicated; bit 22 second-level batch |
| MI_MATH | 0x0d000000 | variable | ALU operations on the CS_GPR registers |

Full field tables are in [Gen8Broadwell.Commands.md](Gen8Broadwell.Commands.md).

### 10.9 Synchronisation

- **Completion.** Sequence numbers written by the breadcrumb plus MI_USER_INTERRUPT; a driver compares the stored number with the one
  it is waiting for (wrap-safe signed comparison).
- **Ordering between engines.** There is no hardware dependency tracking; the driver holds back a request until the requests it
  depends on have completed. MI_SEMAPHORE_WAIT can make one engine wait on a memory value written by another, but Linux does not rely
  on it on Gen8.
- **User-visible fences and buffer busy tracking** are driver constructs on top of request completion:
  [MemoryAndSubmission.md](MemoryAndSubmission.md).

## 11. Rendering and compute state

The Gen8 3D pipeline is the Gen7.5 (Haswell) pipeline with wider addresses and a regrouping of state packets. The stage model, shader
dispatch ABI (payload registers, URB layout, push constants, binding tables) and the meaning of most fields are described in
[Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md); the shader machine code in [ExecutionUnitIsa.md](ExecutionUnitIsa.md). This
section gives what a Gen8 driver must do differently and the constants it needs. Every packet named here is laid out bit by bit in
[Gen8Broadwell.Commands.md](Gen8Broadwell.Commands.md) and every indirect structure in
[Gen8Broadwell.Structures.md](Gen8Broadwell.Structures.md).

Command header: bits 31:29 type (3 = render), 28:27 subtype (0 common, 1 single-dword, 2 media, 3 3D), 26:24 opcode, 23:16
sub-opcode, 7:0 length = total dwords - 2.

### 11.1 What changed from Gen7.5

| Area | Gen8 form |
|---|---|
| Addresses | Every address field is 64 bits (two dwords), 48 significant. STATE_BASE_ADDRESS is 16 dwords and gains explicit buffer-size fields; 3DSTATE_VERTEX_BUFFERS elements carry a buffer size instead of an end address; 3DSTATE_INDEX_BUFFER carries a size; MI_BATCH_BUFFER_START, MI_STORE_DATA_IMM, PIPE_CONTROL, MI_STORE/LOAD_REGISTER_MEM all grow by one dword |
| Rasteriser | New 3DSTATE_RASTER holds cull mode, fill modes, front winding, depth offset enables and values, scissor enable, depth clip (viewport Z clip test) enable, antialiasing enable, multisample rasterisation mode. 3DSTATE_SF keeps line width, point width, provoking vertex select and viewport transform enable. Cherryview has its own, wider line width field in DW1 bits 29:12 of 3DSTATE_SF; Broadwell uses DW2 bits 27:18 |
| Setup back end | 3DSTATE_SBE is split: per-attribute swizzle/override tables move to 3DSTATE_SBE_SWIZ |
| Pixel shader | 3DSTATE_PS keeps kernel pointers and dispatch enables; new 3DSTATE_PS_EXTRA holds "pixel shader valid", kills pixels, computed depth mode, uses source depth/W, is-per-sample, oMask present, input coverage, attribute enable; new 3DSTATE_PS_BLEND holds the blend facts the windower needs (has writeable render target, alpha test, alpha-to-coverage, blend enable and factors of RT0, independent alpha blend) |
| Depth/stencil | The indirect DEPTH_STENCIL_STATE structure is gone. New 3DSTATE_WM_DEPTH_STENCIL holds depth and stencil test enables, functions, ops, masks and write enables inline. Stencil reference values live in COLOR_CALC_STATE (DW0) |
| Blend | BLEND_STATE starts with one global dword (alpha-to-coverage, alpha-to-one, independent alpha blend, alpha test enable and function, colour dither) followed by eight 2-dword entries. 3DSTATE_BLEND_STATE_POINTERS and 3DSTATE_CC_STATE_POINTERS carry a "pointer valid" bit 0 |
| Vertex fetch | New 3DSTATE_VF (primitive restart index and enable), 3DSTATE_VF_TOPOLOGY (primitive topology, no longer in 3DPRIMITIVE's hot path), 3DSTATE_VF_INSTANCING (per element: instancing enable and step rate), 3DSTATE_VF_SGVS (which element/component receives VertexID and InstanceID) |
| Multisample | Sample positions move from 3DSTATE_MULTISAMPLE to the new non-pipelined 3DSTATE_SAMPLE_PATTERN (all of 1x, 2x, 4x, 8x at once); 3DSTATE_MULTISAMPLE keeps the sample count and pixel location |
| Depth clears and resolves | New 3DSTATE_WM_HZ_OP performs HiZ depth clear, depth resolve, HiZ resolve and stencil clear on a rectangle, replacing the Gen7 "HiZ op" draw state |
| Streamout | 3DSTATE_SO_BUFFER is 8 dwords with a 64-bit base, a size, and a 64-bit "stream offset" address plus a stream offset value: writing 0xffffffff with the write-enable bit means "keep the current offset", any other value sets it. The SO_WRITE_OFFSET registers need not be loaded by MI_LOAD_REGISTER_MEM |
| Chroma key | New 3DSTATE_WM_CHROMAKEY (kill-pixel enable for media chroma keying) |
| Compute | New GPGPU_WALKER command launches compute thread groups directly (replacing MEDIA_OBJECT_WALKER tricks); MEDIA_VFE_STATE is 9 dwords with a 64-bit scratch address; INTERFACE_DESCRIPTOR_DATA gains a 64-bit-safe kernel offset relative to the instruction base |
| Surface state | RENDER_SURFACE_STATE is 16 dwords: 64-bit surface address and 64-bit auxiliary address, explicit HALIGN/VALIGN, per-surface MOCS, auxiliary mode (none, MCS, append, HiZ), 1-bit-per-channel clear colour, shader channel selects, sampler L2 bypass disable |
| Sampler state | SAMPLER_STATE is 4 dwords; has a 2-bit LOD pre-clamp mode (OpenGL mode is used), a base mip level field (write 0), trilinear filter quality; the border colour pointer (DW2 bits 23:6) is a 64-byte aligned offset from the dynamic state base |
| Push constants | 3DSTATE_CONSTANT_xS: 11 dwords, four buffers with 64-bit addresses and read lengths in 32-byte units |
| Viewport | SF_CLIP_VIEWPORT gains per-viewport X/Y min/max clip extents (dwords 12 to 15), used instead of changing the drawing rectangle |

### 11.2 Per-context initialisation

**Kernel side.** A new render context first runs the context workaround register writes (section 16.1) and then the golden state
batch, both in privileged mode, so that the saved context image is complete. The golden batch is decoded in
[Gen8Broadwell.GoldenState.md](Gen8Broadwell.GoldenState.md); it programs every 3D packet once with neutral values and issues a
one-vertex 3DPRIMITIVE.

**User side.** A user-mode driver cannot rely on any state in a fresh context beyond "not undefined". Mesa sends this sequence once at
the start of every render context, and again after anything that may have lost it:

1. PIPELINE_SELECT to 3D (0x69040000), preceded by the flushes of section 11.4 rule 8.
2. Load L3CNTLREG with the chosen L3 configuration (section 11.3) using MI_LOAD_REGISTER_IMM.
3. STATE_BASE_ADDRESS with all "modify enable" bits set, MOCS for every base, buffer sizes 0xfffff (in 4 KiB pages), general state
   base 0, and the surface, dynamic and instruction bases pointing at the driver's 4 GiB windows; surrounded by the flushes of
   section 11.4 rule 9. STATE_SIP with 0.
4. MI_LOAD_REGISTER_IMM INSTPM (0x20c0) = 0x00400040: set "CONSTANT_BUFFER address offset disable" (bit 6, mask bit 22), which makes
   the address in buffer slot 0 of 3DSTATE_CONSTANT_xS an absolute graphics address instead of an offset from the dynamic state base.
   The register is saved per context. This is only safe when the kernel isolates contexts (each context has its own INSTPM).
5. 3DSTATE_DRAWING_RECTANGLE with the maximum extent (0,0)-(65535,65535); clipping to the framebuffer is done through the viewport
   extents so this non-pipelined packet never has to change.
6. 3DSTATE_SAMPLE_PATTERN with the positions below.
7. 3DSTATE_AA_LINE_PARAMETERS with all zeros (legacy coverage computation), 3DSTATE_WM_CHROMAKEY with zero (disabled),
   3DSTATE_WM_HZ_OP with zero (clears any left-over override, see section 16.3), 3DSTATE_POLY_STIPPLE_OFFSET zero.
8. 3DSTATE_PUSH_CONSTANT_ALLOC_VS/HS/DS/GS/PS dividing the 32 KiB push-constant space (offset and size in KiB; Mesa gives VS, HS, DS
   and GS 6 KiB each and the pixel shader the remaining 8), followed by a 3DSTATE_CONSTANT_xS for each stage before the next draw
   so the allocation takes effect.

Sample positions, in pixel units (the fields are unsigned 0.4 fixed point: multiply by 16):

| Mode | Sample: (x, y) |
|---|---|
| 1x | 0: (0.5, 0.5) |
| 2x | 0: (0.75, 0.75); 1: (0.25, 0.25) |
| 4x | 0: (0.375, 0.125); 1: (0.875, 0.375); 2: (0.125, 0.625); 3: (0.625, 0.875) |
| 8x | 0: (0.5625, 0.3125); 1: (0.4375, 0.6875); 2: (0.8125, 0.5625); 3: (0.3125, 0.1875); 4: (0.1875, 0.8125); 5: (0.0625, 0.4375); 6: (0.6875, 0.9375); 7: (0.9375, 0.0625) |

A compute context needs only PIPELINE_SELECT to GPGPU (preceded, on Gen8, by an empty 3DSTATE_CC_STATE_POINTERS, section 16.3), the L3
configuration for compute, and STATE_BASE_ADDRESS.

### 11.3 L3 cache configuration and URB size

The GPU's L3 cache is divided into ways assigned to clients. L3CNTLREG (0x7034), saved per context:

| Bits | Field |
|---|---|
| 0 | SLM enable (shared local memory for compute) |
| 7:1 | URB allocation, in ways |
| 17:11 | read-only client pool (RO) |
| 24:18 | data cluster pool (DC) |
| 31:25 | "all clients" pool (ALL), used instead of separate RO and DC pools |

One way is 2 KiB per L3 bank, so its size is 2 KiB x number of banks: 4 KiB on Broadwell GT1 and Cherryview, 8 KiB on GT2, 16 KiB on
GT3. Only these combinations are validated (numbers are ways):

| # | SLM | URB | ALL | DC | RO | Platform |
|---|---|---|---|---|---|---|
| 1 | 0 | 48 | 48 | 0 | 0 | both (default for 3D) |
| 2 | 0 | 48 | 0 | 16 | 32 | both |
| 3 | 0 | 32 | 0 | 16 | 48 | both |
| 4 | 0 | 32 | 0 | 0 | 64 | both |
| 5 | 0 | 32 | 64 | 0 | 0 | both |
| 6 | 24 (BDW) / 32 (CHV) | 16 | 48 | 0 | 0 | both (compute with SLM) |
| 7 | 24 / 32 | 16 | 0 | 16 | 32 | both |
| 8 | 24 / 32 | 16 | 0 | 32 | 16 | both |

The SLM size has no register field: only the enable bit is written. A driver picks the row that best matches the weights it wants
(Mesa: no SLM for 3D; SLM for compute shaders that use shared local memory).

Changing L3CNTLREG requires the pipeline to be idle and the caches empty. Sequence used by Mesa on Gen8:

1. PIPE_CONTROL with DC flush and CS stall.
2. PIPE_CONTROL with texture, constant, instruction and state cache invalidate (rules 1 and 2 of section 11.4 add CS stall and a
   scoreboard stall).
3. PIPE_CONTROL with DC flush and CS stall again.
4. MI_LOAD_REGISTER_IMM L3CNTLREG = new value.

URB size follows from the L3 configuration: URB bytes = URB ways x way size, and on Gen8 the hardware replicates that per slice, so
the size to plan with is per slice (48 ways: 192 KiB on GT1/CHV, 384 KiB on GT2 and GT3).

URB allocation (3DSTATE_URB_VS/HS/DS/GS: DW1 bits 31:25 starting address in 8 KiB chunks, bits 24:16 entry size in 64-byte units minus
one, bits 15:0 number of entries):

1. Push constants occupy the first 32 KiB (4 chunks). On single-slice parts the first stage must start at chunk 4 or later even when
   fewer push constants are allocated.
2. Entry size per stage = the shader's output (VS, DS, GS) or patch (HS) size, in 64-byte units.
3. Minimum entries per stage: section 1.3; on Gen8 the VS needs at least 192 entries when tessellation is enabled. Disabled stages
   get 0 entries (and the start address of the first stage). Entry counts must be a multiple of 8 when the entry size is under 9 units.
4. Give every enabled stage the chunks its minimum needs, then divide the remaining chunks in proportion to what each stage could
   use up to its maximum entry count (section 1.3); round entry counts down to the granularity.
5. Stages are placed in order VS, HS, DS, GS, each starting where the previous one ends. Send all four packets whenever one changes.

### 11.4 PIPE_CONTROL rules

PIPE_CONTROL (0x7a000004, 6 dwords: header, flags, address low, address high, immediate data low, high) is the render engine's flush,
stall and post-sync-write command. Flag bits of DW1:

| Bit | Flag | Bit | Flag |
|---|---|---|---|
| 0 | depth cache flush | 13 | depth stall |
| 1 | stall at pixel scoreboard | 15:14 | post-sync op: 0 none, 1 write immediate, 2 write PS depth count, 3 write timestamp |
| 2 | state cache invalidate | 16 | generic media state clear |
| 3 | constant cache invalidate | 18 | TLB invalidate |
| 4 | VF cache invalidate | 19 | global snapshot count reset (never use) |
| 5 | DC flush | 20 | command streamer (CS) stall |
| 7 | pipe control flush enable | 21 | store data index (address is an offset in the status page) |
| 8 | notify (interrupt) | 23 | LRI post-sync (write the data to a register instead) |
| 9 | indirect state pointers disable | 24 | post-sync address is in the global GTT (privileged) |
| 10 | texture cache invalidate | 27 | flush L3 (kernel side only; the bit is not in genxml for Gen8, the value is from the kernel's command definitions; used in section 10.7) |
| 11 | instruction cache invalidate | | |
| 12 | render target cache flush | | |

Rules a Gen8 driver must apply when building one (from Mesa's validated set):

1. **CS stall needs company.** A PIPE_CONTROL with CS stall must also set at least one of: render target cache flush, depth cache
   flush, stall at pixel scoreboard, depth stall, a post-sync operation, DC flush. If none is wanted, add stall at pixel scoreboard.
2. **State cache invalidate** must be accompanied by CS stall on Gen8 and earlier (the documentation asks for a preceding CS-stall
   PIPE_CONTROL; Mesa sets the bit in the same command).
3. **VF cache invalidate** requires a post-sync operation on Gen8 (both platforms; Mesa adds a write immediate to a scratch
   address when none is present).
4. **TLB invalidate, media state clear, indirect state pointers disable** each require CS stall.
5. **Store data index** requires a non-zero post-sync operation. (Bit 26, "flush LLC", exists only from Gen12.5; leave it 0.)
6. **Depth stall** must not be combined with stall at pixel scoreboard or (for a pure stall) with render target flush; **render target
   flush and scoreboard stall** must not be used in a PIPE_CONTROL that writes PS depth count or a timestamp.
7. **Gen8, GPGPU pipeline.** While the pipeline select is GPGPU, a PIPE_CONTROL that has any post-sync operation, notify, depth
   stall, render target cache flush, depth cache flush or DC flush must also set CS stall (a PIPE_CONTROL that only invalidates
   read-only caches needs nothing extra).
8. **Around PIPELINE_SELECT.** Before switching: PIPE_CONTROL with render target cache flush, depth cache flush, DC flush and CS
   stall; then PIPE_CONTROL with texture, constant, state and instruction cache invalidate (which by rule 2 gains CS stall, and by
   rule 1 a scoreboard stall).
9. **Around STATE_BASE_ADDRESS.** Before: an end-of-pipe sync with render target, depth and DC flush. After: PIPE_CONTROL with texture,
   constant and state cache invalidate.
10. **End-of-pipe sync.** To know that all previous rendering has landed in memory (before the CPU reads a render target, or before
    changing non-pipelined state): PIPE_CONTROL with CS stall and a post-sync write immediate to a scratch address, together with
    the flush bits wanted. The CS stall alone only waits for the pipeline to drain to the last stage; the post-sync write waits for
    the writes to complete.
11. **Timestamps and occlusion counts** are read with post-sync ops 3 and 2; the 64-bit result is written at the address. The
    timestamp is in 80 ns ticks and only its low 36 bits are valid: mask the value and handle wrap-around when subtracting.

MI_FLUSH_DW is the equivalent for the other engines (section 10.8).

### 11.5 Draw-time facts

- **Thread counts.** 3DSTATE_VS, HS, DS "maximum number of threads" = platform maximum - 1. 3DSTATE_GS on Gen8 takes
  `max GS threads / 2 - 1`. 3DSTATE_PS "maximum number of threads per PSD" takes `64 - 2` = 62 on Gen8 (not 63).
- **Vertex buffers.** Up to 33 buffers and 34 elements. Each VERTEX_BUFFER_STATE has pitch, null flag, address-modify enable (must
  be set), MOCS, 64-bit address and size in bytes.
- **VF cache key defect.** The vertex-fetch cache identifies a buffer by (buffer index, low 32 bits of the address). Two buffers bound
  to the same index whose addresses differ only above bit 31 are confused. Whenever a vertex buffer slot or the index buffer is
  rebound to an address whose bits 47:32 differ from the previous binding of that slot, emit a PIPE_CONTROL with VF cache invalidate
  and CS stall (rule 3 adds a post-sync write) before the draw. Keeping all vertex and index buffers within one 4 GiB window avoids
  the flushes.
- **3DPRIMITIVE** (7 dwords): topology comes from 3DSTATE_VF_TOPOLOGY when set; DW1 bit 8 selects indexed ("random") access; counts
  and base values follow. Bit 10 of DW0 makes the parameters come from registers for indirect draws: 3DPRIM_END_OFFSET 0x2420,
  START_VERTEX 0x2430, VERTEX_COUNT 0x2434, INSTANCE_COUNT 0x2438, START_INSTANCE 0x243c, BASE_VERTEX 0x2440. Bit 8 makes the draw
  conditional on the MI_PREDICATE result.
- **Depth, HiZ, stencil buffers.** 3DSTATE_DEPTH_BUFFER (8 dwords), 3DSTATE_HIER_DEPTH_BUFFER (5), 3DSTATE_STENCIL_BUFFER (5) and
  3DSTATE_CLEAR_PARAMS (3) are sent together. Depth and stencil are always separate surfaces. The stencil buffer is W-tiled 8-bit, and
  its pitch is twice the pitch computed from its width, because the hardware stores two rows interleaved (equivalently: treat a W tile
  as 128 bytes wide and 32 rows high, like a Y tile). All pitch fields hold the pitch in bytes minus one.
- **HiZ operations.** Sequence: 3DSTATE_MULTISAMPLE for the surface's sample count; for a depth clear, a CC viewport (the clear
  value must lie in [0, 1]); a zeroed 3DSTATE_WM; the depth, HiZ and stencil buffer packets with 3DSTATE_CLEAR_PARAMS; 3DSTATE_WM_HZ_OP
  with the rectangle (x0, y0, x1, y1), sample count (log2), sample mask 0xffff and one operation: depth clear and/or stencil clear
  (with the stencil clear value, and the "full surface" bit when the rectangle covers the whole level), or depth resolve (decompress
  depth from HiZ), or HiZ resolve (rebuild HiZ from depth); a PIPE_CONTROL carrying a post-sync write immediate, which is what
  triggers the operation; then a zeroed 3DSTATE_WM_HZ_OP to return to normal rendering.
- **Queries.** Pipeline statistics are read from the counter registers with MI_STORE_REGISTER_MEM. On Broadwell the pixel shader
  invocation counter counts four times too many: divide PS_INVOCATION_COUNT by 4 (WaDividePSInvocationCountBy4).
- **Limits and must-be-zero fields.** VERTEX_ELEMENT_STATE source element offset: 0 to 2047. VERTEX_BUFFER_STATE pitch: 0 to 2048.
  The "constant buffer object control state" (MOCS) field of 3DSTATE_CONSTANT_xS must be 0 on Gen8. The sizes given to
  3DSTATE_PUSH_CONSTANT_ALLOC_xS must be multiples of 2 KiB. SAMPLER_STATE must use mip filter "none" for planar YUV surfaces.
- **D16 depth clears.** With a 16-bit depth buffer, a 3DSTATE_WM_HZ_OP depth clear that does not set "full surface" must, at one sample
  per pixel, cover a rectangle aligned to 8x4 pixel blocks relative to the buffer's top-left corner; the reference drivers only
  fast-clear D16 buffers in full.
- **Sampler border colour.** SAMPLER_BORDER_COLOR_STATE on Gen8 is four 32-bit values (red, green, blue, alpha) that the sampler
  interprets as float, signed or unsigned integer according to the format of the surface being sampled, so the driver stores the
  application's values unconverted; the per-format packing of Haswell is gone. The structure is 64-byte aligned in dynamic state.
- **Shader images.** Gen8 lacks the typed-surface format support of Gen9, so image load/store of many formats is done with untyped
  or raw-format surfaces plus address arithmetic in the shader; the driver uploads per-image parameters (offset, size, stride,
  tiling shifts, swizzling masks) as uniforms. This is compiler policy, not a hardware interface.
- **Compressed-texture copies** through an uncompressed view need the offset alignment of section 9.6.

### 11.6 Compute

Sequence for a compute dispatch: PIPELINE_SELECT GPGPU; STATE_BASE_ADDRESS; a PIPE_CONTROL with CS stall (required before
MEDIA_VFE_STATE whenever anything other than its scoreboard fields changes); MEDIA_VFE_STATE (maximum threads = the per-subslice
compute thread limit of section 1.3 x number of subslices - 1, number of URB entries 2, URB entry allocation size 2, "reset gateway
timer", and on Gen8 "bypass gateway control" set; CURBE allocation size = per-thread plus cross-thread constant registers, rounded
up to an even count of 32-byte units; when the kernel needs scratch memory, the 64-bit scratch space base pointer and the per-thread
scratch size, see below); MEDIA_CURBE_LOAD pointing at the push constants in dynamic state; MEDIA_INTERFACE_DESCRIPTOR_LOAD pointing at one
INTERFACE_DESCRIPTOR_DATA (kernel start offset from the instruction base, sampler and binding table pointers, CURBE read length,
threads per group, cross-thread constant read length); GPGPU_WALKER (15 dwords: SIMD size, thread depth/height/width counters, group
start and end in X, Y, Z, right and bottom execution masks); MEDIA_STATE_FLUSH. Indirect dispatch loads the group counts into
GPGPU_DISPATCHDIMX/Y/Z (0x2500, 0x2504, 0x2508) with MI_LOAD_REGISTER_MEM and sets the walker's indirect bit.

Per-thread scratch space (the same encoding is used by the "per-thread scratch space" fields of 3DSTATE_VS, HS, DS, GS and PS and by
MEDIA_VFE_STATE on Gen8): the field value n, 0 to 11, means 1 KiB << n per thread (1 KiB to 2 MiB), so the size must be a power of
two and n = log2(size) - 10. The scratch buffer must hold that size for every thread the stage may run (size x the stage's thread
limit; for compute, x threads per subslice x subslices). This differs from Haswell, where 0 means 2 KiB.

## 12. Display

Not covered here. Both platforms' display engines are driven by the same kernel driver but are documented separately:

- Broadwell: Haswell-style DDI display (pipes A to C, eDP transcoder, DDI ports, WRPLL/SPLL/LCPLL, power well, FBC, PSR, IPS) with
  the Gen8 display interrupt layout (DE pipe/port/misc banks of section 5.3) and an LPT-LP or WPT PCH: [DisplayLegacy.md](DisplayLegacy.md).
- Cherryview: Valleyview-style display (three pipes, DPIO PHYs reached over the sideband of section 6.5, DSI, display power wells
  through the Punit) with the VLV_IIR/VLV_IER interrupt pair: [DisplayLegacy.md](DisplayLegacy.md),
  [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md).

What the render side must know: scanout buffers live in the GGTT, are X-tiled or linear on Gen8 (Y-tiled scanout arrives with Gen9),
should be mapped with the display/write-through cache level, and on parts with eDRAM use the eLLC target.

## 13. Video and other engines

- **VCS (video).** The MFX fixed-function codec pipeline: AVC, MPEG-2, VC-1 and JPEG decode, VP8 decode, AVC and MPEG-2 encode
  (PAK), with motion estimation done by media kernels on the render engine. Broadwell GT3 has two identical VCS engines; work may be
  placed on either. The command tables are in [Gen8Broadwell.MediaCommands.md](Gen8Broadwell.MediaCommands.md). Neither reference tree
  contains code that drives them (the user-mode media driver is a separate project), so sequencing, the row-store and deblocking
  scratch buffer sizes and the bitstream formats are not documented (section 19).
- **VECS (video enhancement).** Denoise, deinterlace, colour processing, scaling. Commands are not in genxml for Gen8.
- **BCS (blitter).** 2D copy and fill with raster operations (the XY_* command family). genxml does not describe these commands for
  Gen8 (its definitions stop at Gen5), and Mesa performs Gen8 copies on the render engine. The kernel header gives the opcodes, which
  are unchanged from earlier generations: command type 2 in bits 31:29 and the opcode in bits 28:22, so XY_COLOR_BLT is 0x54000000,
  XY_SRC_COPY_BLT 0x54c00000, COLOR_BLT 0x50000000, SRC_COPY_BLT 0x50c00000 and XY_MONO_SRC_COPY_IMM_BLT 0x5c400000, each ORed with
  its length field (total dwords - 2) in the low bits. DW0 flags: bit 21 write alpha, bit 20 write RGB, bit 15 source is tiled, bit
  11 destination is tiled (the pitch of a tiled surface is then given in dwords, not bytes). DW1: bits 25:24 colour depth (0 = 8 bit,
  1 = 565, 2 = 1555, 3 = 32 bit), bits 23:16 raster operation (0xcc copy source, 0xf0 fill with the colour), bits 15:0 destination
  pitch. On Gen8 each address in these commands is two dwords, which makes the commands longer than the Gen5 layouts in
  [Gen4Gen5.Commands.md](Gen4Gen5.Commands.md); the Gen8 lengths are not in either source tree **(unverified: XY_COLOR_BLT 7 dwords,
  XY_SRC_COPY_BLT 10 dwords, from memory of the published command reference)**.
- All three use the same execlist submission as the render engine, with the 2-page context image and MI_FLUSH_DW in place of
  PIPE_CONTROL.

## 14. Interrupts

### 14.1 Master register

GEN8_MASTER_IRQ (0x44200):

| Bit | Source |
|---|---|
| 31 | master interrupt enable (the only writable bit) |
| 30 | PCU (power controller) |
| 23 | PCH (south display) |
| 22 | display misc |
| 20 | display port |
| 18, 17, 16 | display pipe C, B, A |
| 6 | GT bank 3: VECS |
| 5 | GuC (unused on Gen8) |
| 4 | GT bank 2: PM / frequency scaling |
| 3 | GT bank 1, upper half: VCS1 |
| 2 | GT bank 1, lower half: VCS0 |
| 1 | GT bank 0, upper half: BCS |
| 0 | GT bank 0, lower half: RCS |

### 14.2 GT banks

Each bank n has ISR, IMR, IIR, IER at 0x44300 + 0x10n (+0, +4, +8, +0xc).

| Bank | Bits 15:0 | Bits 31:16 |
|---|---|---|
| 0 | RCS | BCS |
| 1 | VCS0 | VCS1 |
| 2 | PM events (below) | (GuC, unused) |
| 3 | VECS | - |

Engine event bits, relative to the engine's 16-bit field (Linux writes the engine's own IMR at base + 0xa8 with the bits at the same
shifted positions as in the bank):

| Bit | Event |
|---|---|
| 0 | user interrupt (MI_USER_INTERRUPT executed) |
| 3 | command streamer error (see EIR) |
| 8 | context switch: a new entry is in the context status buffer |
| 11 | waiting on semaphore (MI_SEMAPHORE_WAIT stalled) |

PM event bits in bank 2 (and in PMINTRMSK):

| Bit | Event |
|---|---|
| 1 | down evaluation interval expired |
| 2 | up evaluation interval expired |
| 4 | down threshold crossed |
| 5 | up threshold crossed |
| 6 | down timeout |

### 14.3 Setup

Reset of one bank (IMR, IER, IIR): write IMR = 0xffffffff, IER = 0, then IIR = 0xffffffff twice with a posting read after each (the
IIR can hold a second latched event behind the first).

1. Write GEN8_MASTER_IRQ = 0 and read it back.
2. Reset GT banks 0 to 3, the PCU bank, and the display banks (the display document covers theirs).
3. Enable, for banks 0, 1 and 3: IER = the wanted bits, IMR = their complement. Wanted bits per engine field: user interrupt (bit 0),
   command streamer error (bit 3), context switch (bit 8) and wait-on-semaphore (bit 11): 0x0909. So bank 0 gets IER = 0x09090909
   and IMR = 0xf6f6f6f6, bank 1 the same (both halves are written whether or not VCS1 exists), bank 3 IER = 0x00000909.
4. Bank 2: leave IMR = 0xffffffff and IER = 0 until frequency scaling is enabled; the RPS code then sets IER and clears IMR for its
   events, and controls delivery of individual events with PMINTRMSK.
5. Per-engine IMR (base + 0xa8): unmasked bits = context switch, command streamer error, wait-on-semaphore always; user interrupt
   only while something is waiting for a request on that engine (unmask on first waiter, mask again when none remain). Value =
   complement of the unmasked bits shifted by the engine's shift in its bank (0 for RCS, VCS0, VECS; 16 for BCS and VCS1): RCS with
   a waiter 0xfffff6f6, without 0xfffff6f7; BCS with a waiter 0xf6f6ffff. Posting read after each write.
6. Write GEN8_MASTER_IRQ = 0x80000000.

### 14.4 Handling order

Broadwell:

1. Read GEN8_MASTER_IRQ; if no source bit is set, the interrupt is not ours.
2. Write GEN8_MASTER_IRQ = 0 to block further interrupts.
3. For each GT bank whose master bit is set: read GT_IIR(n); if non-zero, write the same value back to GT_IIR(n) to acknowledge, and
   dispatch the bits:
   - user interrupt: wake waiters for that engine;
   - context switch: process the context status buffer (section 10.4) and submit more work;
   - command streamer error: read the engine's EIR; if the low 16 bits are non-zero, write EMR = 0xffffffff to stop a storm, write
     the value back to EIR to clear, and schedule a reset of the engine (section 15.4);
   - wait-on-semaphore: read EXECLIST_STATUS_HI to learn which context is stalled (a scheduling hint only);
   - PM events: mask them in bank 2's IMR and hand them to the frequency-scaling worker, which re-enables them when done.
4. Handle display and PCU banks.
5. Write GEN8_MASTER_IRQ = 0x80000000.

Cherryview shares the master register but its display interrupts arrive through the Valleyview registers, and the order matters
because the Valleyview IIR is level-sensitive towards the CPU interrupt line:

1. Read GEN8_MASTER_IRQ (ignoring bit 31) and VLV_IIR (0x1820a4); if both are zero, not ours.
2. Write GEN8_MASTER_IRQ = 0.
3. Read VLV_IER (0x1820a0), remember it, write VLV_IER = 0.
4. Handle the GT banks as above (read IIR, write back, dispatch).
5. Acknowledge display hotplug and pipe status sources, then write the saved VLV_IIR value back to VLV_IIR.
6. Restore VLV_IER, write GEN8_MASTER_IRQ = 0x80000000.
7. Process the display events collected in step 5.

## 15. Power, clocks, thermal, reset

### 15.1 RC6

RC6 lets the GT power down when all engines are idle and no forcewake is held. Enabling (with forcewake held):

1. RC_CONTROL (0xa090) = 0 (disable while programming).
2. RC6_WAKE_RATE_LIMIT (0xa09c) = 40 << 16 (0x00280000).
3. RC_EVALUATION_INTERVAL (0xa0a8) = 125000; RC_IDLE_HYSTERSIS (0xa0ac) = 25.
4. For every engine: MAX_IDLE (base + 0x54) = 10.
5. RC_SLEEP (0xa0b0) = 0.
6. RC6_THRESHOLD (0xa0b8) = 625 on Broadwell, 0x186 on Cherryview.
7. Cherryview only: VLV_COUNTER_CONTROL (0x138104) = masked set of bits 15, 1 and 0 (0x80038003) to run the residency counters. Check
   PCBR (0x182120): if bits 31:12 are zero, firmware did not set up the power context area; take the last 32 KiB of stolen memory
   (address = stolen end + 1 - 32 KiB, rounded down to 4 KiB) and write that physical address to PCBR. (Linux does this before
   enabling RC6 and reserves nothing else; it has no separate "no stolen memory" check for Cherryview.)
8. The "busy" RC_CONTROL value: 0x90040000 on Broadwell (hardware enable, timeout mode, RC6 enable); 0x10000000 on Cherryview
   (timeout mode only: the Punit decides). Broadwell carries the RC6 context-corruption workaround, so Linux replaces its busy value
   by 0 (RC6 off while requests are running) and only enters RC6 by software request when the GT is idle (below). Linux writes the
   busy value when the GT becomes busy, not in this sequence.
9. Broadwell (RC6 context-corruption workaround): read RC6_CTX_INFO (0x8504). If it reads 0, the RC6 power context has been lost or
   corrupted: leave RC6 disabled (RC_CONTROL = 0, RC_STATE = 0) and keep the device out of runtime suspend. Repeat this check
   every time the GT goes idle, before forcing RC6 entry.

Broadwell only ("manual" RC6, because its step 8 value contains the RC6 enable bit): when the GT becomes busy Linux writes
RC_CONTROL = the busy value of step 8 (0, because of the workaround), and when the last request retires it checks RC6_CTX_INFO
(step 9) and forces entry by writing RC_CONTROL = 0x00040000 (RC6 enable without the hardware timers) and RC_STATE (0xa094) =
4 << 16 (software request for RC6). On Cherryview the value of step 8
stays in place and the Punit decides. Disabling (both): RC_CONTROL = 0, RC_STATE = 0, with all forcewake domains held.

Residency: GT_GFX_RC6 (0x138108) counts time in render RC6; on Cherryview 0x13810c counts media-well RC6.

- Broadwell: a 32-bit counter in units of 1.28 us. Keep the previous reading and add the difference modulo 2^32.
- Cherryview: a 40-bit counter in units of CZ clock periods, seen through a 32-bit window chosen by VLV_COUNTER_CONTROL bit 15
  (set = upper 32 bits, clear = lower 32 bits; a masked register). Read: set bit 15 and read the register (upper); then loop: clear
  bit 15 and read (lower), set bit 15 and read (upper) again, and repeat once if the upper value changed. Value = lower | upper << 8.
  Leave bit 15 set. Nanoseconds = count x 1,000,000 / CZ clock in kHz (section 15.2); wrap at 2^40.

RC6 is only safe if firmware set up the power context correctly. A driver that sees hangs on wake should first try with RC6 disabled.

### 15.2 Frequency scaling (RPS)

The GPU clock is requested in discrete steps. The driver raises it when the GPU is busy and lowers it when idle, using the
hardware's busy/idle accounting over evaluation intervals.

**Broadwell.** Units of 50 MHz.

1. Limits: read RP_STATE_CAP (0x145998): RP0 (bits 7:0) maximum, RP1 (15:8) efficient, RPn (23:16) minimum. Ask pcode with command
   0x1a (data in 0): bits 15:8 of the reply give the efficient frequency (RPe); clamp it into [RPn, RP0]. If the pcode read fails use
   RP1.
2. Enable: RC_VIDEO_FREQ (0xa00c) = RP1 << 24; RP_IDLE_HYSTERSIS (0xa070) = 10; choose events "up threshold" and "down threshold";
   then program the power-mode registers below, request the minimum frequency, and unmask the events (bank 2 IER/IMR, PMINTRMSK).
3. Request a frequency f: RPNSWREQ (0xa008) = f << 24. Then RP_INTERRUPT_LIMITS (0xa014) = max << 24, plus min << 16 only when f is
   already at the minimum (so no further "down" events arrive), and PMINTRMSK (0xa168) = complement of the events still useful: up
   threshold if f is below the maximum, down threshold if f is above the minimum (on Cherryview also down timeout in that case);
   always with bit 31 clear.
4. Current frequency: RPSTAT1 (0xa01c) bits 13:7.

Power-mode registers. Times are converted to register units with `ceil(ns x 12.5e6 / 1e9 / 16)` (1.28 us per unit):

| Mode (chosen from the current frequency) | Up interval | Down interval |
|---|---|---|
| low (below the efficient frequency region) | 16000 us | 32000 us |
| between | 13000 us | 32000 us |
| high | 10000 us | 32000 us |

RP_UP_EI (0xa068) = up interval; RP_UP_THRESHOLD (0xa02c) = up interval x 95 %; RP_DOWN_EI (0xa06c) = down interval;
RP_DOWN_THRESHOLD (0xa030) = down interval x 85 %; RP_CONTROL (0xa024) = 0x00000d92 (media turbo, hardware normal mode, is-graphics,
enable, up busy average, down idle average).

Governor, on each PM interrupt: an "up threshold" event raises the frequency by an adjustment that starts at 1 and doubles on each
consecutive up event; a "down threshold" event lowers it by an adjustment that starts at 1 and doubles on each consecutive down
event; a "down timeout" drops to the efficient frequency if above it, else to the minimum; direction changes reset the adjustment.
Clamp to the limits, write the request as in step 3. When the GT goes idle, request the minimum (or the idle frequency) before RC6;
when it becomes busy again, restore the last frequency, and give an immediate boost to the maximum when a client is waiting on a
request.

**Cherryview.** The Punit owns the frequency; codes are in Punit units and only even codes are valid.

1. Read the GPU PLL reference frequency `ref_khz` from the clock control unit (sideband port 0x14, section 6.5):
   - HPLL VCO: CCK register 0x08, bits 1:0 index the table 800, 1600, 2000, 2400 MHz.
   - CZ clock in kHz = round(2 x VCO kHz / (d + 1)), where d = bits 4:0 of CCK register 0x62. Bits 12:8 of the same register are the
     divider currently in effect; they differ from bits 4:0 only while a change is in progress.
   - `ref_khz` = round(2 x CZ kHz / (d + 1)), where d = bits 4:0 of CCK register 0x67.
2. Conversions: MHz = ref_khz x code / 4000 (rounded to nearest); code = round(2000 x MHz / ref_khz) x 2.
3. Limits from the Punit (port 0x04):
   - maximum (RP0): register 0x136, an 8-bit field selected by the total EU count from the fuses: 8 EUs (2 x 4): bits 31:24;
     12 EUs (2 x 6): bits 23:16; 16 EUs or anything else: bits 15:8.
   - guaranteed (RP1): register 0x136, bits 7:0.
   - efficient (RPe): register 0xdf (duty-cycle control), bits 15:8.
   - minimum (RPn): register 0x137, bits 15:8.
4. Enable: RP_DOWN_TIMEOUT (0xa010) = 1000000; RP_UP_THRESHOLD = 59400; RP_DOWN_THRESHOLD = 245000; RP_UP_EI = 66000; RP_DOWN_EI =
   350000; RP_IDLE_HYSTERSIS = 10; RP_CONTROL = 0x00000592 (as Broadwell without media turbo). Write Punit register 0x04 (turbo SoC override)
   = 0x0f: bit 0 override enable, bit 1 SoC TDP enable, bits 4:2 = 3 (CPU 50 %, SoC 50 % bias). Read Punit register 0xd8 (frequency
   status): bit 4 must be set (the GPU PLL is enabled; the conversions above assume it).
5. Request a frequency: write the code to Punit register 0xd4. Events used: up threshold, down threshold, down timeout. The governor
   is the same, with the adjustment starting at 2 (codes move in steps of two).
6. Note: Linux applies the power-mode table above (RP_UP_EI, RP_UP_THRESHOLD, RP_DOWN_EI, RP_DOWN_THRESHOLD and RP_CONTROL =
   0x00000d92) on Cherryview as well, every time the power mode changes, including the first request right after step 4 (only
   Valleyview is exempt). So the step 4 interval values are only in effect until the first frequency request.

Thermal throttling is done by the power controller on its own; the driver only sees lower actual frequencies.

### 15.3 Suspend and resume

Suspend: wait for the engines to idle, switch every engine to its kernel context (so user context images are saved), disable RPS
interrupts and RC6, mask and reset interrupts. On resume, everything from step 2 of section 7 is repeated: forcewake reset, PAT,
GGTT entries rewritten, GT workarounds, clock gating, execlist enable, RC6, RPS. Context images survive in memory; give every context
the force-restore bit on its first submission.

### 15.4 Hang detection and reset

Detection: a request that does not complete while its engine's ACTHD/head stop advancing (Linux uses a heartbeat request per engine
every few seconds and declares a hang when it is not executed in time), or a command streamer error interrupt.

Engine or full reset sequence:

1. Stop submission. For each engine to be reset: MI_MODE (base + 0x9c) = 0x01000100 (masked set of STOP_RING); wait until bit 9
   (MODE_IDLE) reads 1, up to about 1 ms busy and then the stop timeout (100 ms by default); posting read. If it times out but
   RING_HEAD equals RING_TAIL, treat the ring as stopped.
2. Per-engine reset handshake, RESET_CTL (base + 0xd0):
   - If bit 2 (catastrophic error) is set: write 0x00040004 and wait for the bit to clear (700 us).
   - Else if bit 1 (ready) is not already set: write 0x00010001 (request) and wait for bit 1 to become set (700 us).
   - If the wait fails on the first attempt, abandon this attempt (and clear the request, step 5); on later attempts go on regardless.
3. Write GDRST (0x941c) with the domain bits: bit 0 for a full reset, otherwise the per-engine bits of section 5.1. Wait for the
   written bits to read 0 (up to 2 ms). Linux performs this write-and-wait twice in a row on Gen8.
4. Wait 50 us.
5. For each engine: RESET_CTL = 0x00010000 (masked clear of the request bit).
6. Clear errors: write 0 to bit 0 of RING_FAULT (0x4094) by read-modify-write, posting read; clear each engine's EIR.
7. Recover software state: reset the context status buffer pointers; find the context that was running (EXECLIST_STATUS_HI before the
   reset, or the driver's own record); if it is the guilty one, rewrite its register state from the default image and move its
   RING_HEAD past the offending request (or cancel its remaining requests); otherwise set RING_HEAD back to the start of the
   interrupted request so it runs again. Set force-restore in its descriptor.
8. Re-run step 7 of section 7 for a full reset (workarounds, PAT, clock gating), re-enable execlists on each engine (section 10.2),
   and resubmit.

A full reset loses all engine state not held in context images, the PAT and the global chicken registers, but not GGTT entries.
Display is unaffected by a GT reset on Gen8.

Fault reporting: when RING_FAULT (0x4094) bit 0 is set, a page fault happened. The address is
`(FAULT_TLB_DATA1 & 0xf) << 44 | FAULT_TLB_DATA0 << 12`; FAULT_TLB_DATA1 bit 4 says GGTT (1) or PPGTT (0); RING_FAULT bits 16:12 give
the engine, 10:3 the source unit, 2:1 the fault type. Because unmapped PPGTT ranges point at scratch pages, faults are rare; they
indicate a not-present entry at a higher level or a GGTT access outside the table.

## 16. Quirks and workarounds

### 16.1 Render context workarounds

These registers are part of the render context image, so they are written with MI_LOAD_REGISTER_IMM inside the first request of
every new render context (before the golden state), and the recorded default image then carries them into every later context. In
the ring: a barrier (one PIPE_CONTROL with both the flush and the invalidate bits of section 10.8 step 2), one
MI_LOAD_REGISTER_IMM listing all registers, MI_NOOP, another barrier. All
are masked registers except where noted; "set" means write (bit << 16) | bit, "clear" means write bit << 16.

| Register | Operation | Platforms | Name / purpose |
|---|---|---|---|
| INSTPM 0x20c0 | set bit 7 | both | force ordering (no workaround name in the source) |
| MI_MODE 0x209c | set bit 14 | both | WaDisableAsyncFlipPerfMode |
| ROW_CHICKEN 0xe4f0 | set bit 8 | both | WaDisablePartialInstShootdown |
| ROW_CHICKEN 0xe4f0 | set bit 5 | both | WaDisableThreadStallDopClockGating (Broadwell: pre-production parts; applied to all) |
| HDC_CHICKEN0 0x7300 | set bits 11 and 4 | both | WaForceEnableNonCoherent, WaHdcDisableFetchWhenMasked |
| HDC_CHICKEN0 0x7300 | set bit 5 | BDW | WaForceContextSaveRestoreNonCoherent |
| HDC_CHICKEN0 0x7300 | set bit 14 | BDW GT3 | WaDisableFenceDestinationToSLM (pre-production; harmless later) |
| CACHE_MODE_0 0x7000 | clear bit 2 | both | turn the HiZ raw stall optimisation on (it is off after reset); a performance setting |
| CACHE_MODE_1 0x7004 | set bit 6 | both | Wa4x4STCOptimizationDisable |
| GT_MODE 0x7008 | field bits 9 and 7 = bit 9 only (write 0x02800200) | both | windower hashing mode 16x4 |
| ROW_CHICKEN2 0xe4f4 | set bit 0 | BDW | WaDisableDopClockGating |
| HALF_SLICE_CHICKEN3 0xe184 | set bit 1 | BDW | sampler power bypass disable (no workaround name in the source) |
| HIZ_CHICKEN 0x7018 | set bit 15 | CHV | 8x8 HiZ mode in 1x (improves HiZ throughput) |

The CACHE_MODE_0 and HIZ_CHICKEN rows are performance settings rather than errata. ROW_CHICKEN, ROW_CHICKEN2 and
HALF_SLICE_CHICKEN3 are replicated per slice/subslice; a write reaches every copy. The kernel has no "GT", "engine" or
user-whitelist workaround entries for Gen8: nothing is written to FORCE_TO_NONPRIV.

A driver should read each register back after the first context has run (through MI_STORE_REGISTER_MEM in that context) and check the
bits stuck; a mismatch means the context image is not being restored.

### 16.2 Global workarounds

In step 7 of section 7:

| Register | Value | Platforms | Name |
|---|---|---|---|
| GAM_ECOCHK 0x4090 | set bit 6 | BDW | WaSwitchSolVfFArbitrationPriority |
| FF_THREAD_MODE 0x20a0 | clear bits 19, 15 | both | WaVSRefCountFullforceMissDisable, WaDSRefCountFullforceMissDisable |
| RCS PSMI_CTL 0x2050 | masked set bit 12 | both | WaDisableSemaphoreAndSyncFlipWait (named so for Cherryview; Broadwell gets the same write) |
| UCGCTL6 0x9430 | set bit 14 | both | WaDisableSDEUnitClockGating |
| UCGCTL1 0x9400 | set bit 16 | BDW | WaDisableDopClockGating (EU TC unit; pairs with ROW_CHICKEN2 bit 0 in section 16.1) |
| UCGCTL1 0x9400 | set bit 7 | CHV | WaDisableCSUnitClockGating |
| L3SQCREG1 0xb100 | credits 30 / 2 (BDW), 38 / 2 (CHV) | both | WaProgramL3SqcReg1Default |
| GEN8_L3_LRA_1_GPGPU 0x4dd4 | 0x67f1427f (BDW), 0x5ff101ff (CHV) | both | WaIncreaseDefaultTLBEntries |
| HSW_GTT_CACHE_EN 0x4024 | 0xf0007fff | both | WaGttCachingOffByDefault: the page-walk caches are off after reset; they must stay off (write 0) only if 2 MiB pages are used |
| HSW_IDICR 0x9008 | OR in 0xf << 16 | BDW with eDRAM | IDI hash mask (no workaround name in the source) |
| GTFIFOCTL 0x120008 | set bits 12 and 11 | CHV | WaDisableShadowRegForCpd |

### 16.3 Workarounds in command streams

| Condition | Action |
|---|---|
| Every context restore (render) | indirect-context batch of section 10.7: arbitration off, L3 coherent-line flush (BDW), SLM clear |
| Resubmitting a running context | never with an unchanged tail (WaIdleLiteRestore, section 10.3) |
| Switching PIPELINE_SELECT to GPGPU on Gen8 | first send 3DSTATE_CC_STATE_POINTERS with a zero pointer (the "pointer valid" bit clear): a stale colour-calc pointer otherwise corrupts state after the switch |
| Broadwell, PS invocation count | divide by 4 |
| Broadwell, PIPE_CONTROL in GPGPU/media mode | CS stall always (section 11.4 rule 7) |
| VF cache invalidate | needs a post-sync op (rule 3); needed whenever a vertex/index buffer's address bits 47:32 change for a slot (section 11.5) |
| 3DSTATE_WM_HZ_OP | must be explicitly zeroed in a new context and after each HiZ operation; stale bits override the pipeline and can hang the GPU |
| Depth "PMA stall" (Gen8) | see below |

**Depth PMA fix.** With certain state the windower stalls at the pixel mask array for every pixel. Setting two bits in CACHE_MODE_1
(bit 11 "NP PMA fix enable" and bit 13 "NP early-Z-fails disable", with their mask bits 27 and 29) avoids the stall, but they may only
be set when all of the following hold, and must be cleared otherwise:

- a depth buffer is bound and HiZ is enabled for it;
- depth test is enabled;
- the pixel shader is valid and does not request early depth/stencil (early fragment tests) by itself;
- no HiZ operation (3DSTATE_WM_HZ_OP) is in progress, and thread dispatch is not forced;
- and either the pixel shader computes depth, or pixels can be killed (shader discard, oMask output, alpha-to-coverage, alpha test)
  while depth writes or stencil writes are enabled.

To change the bits: PIPE_CONTROL with CS stall, depth cache flush and render target cache flush; MI_LOAD_REGISTER_IMM of
CACHE_MODE_1 (0x28000800 | 0x2000 to set both, 0x28000000 to clear both); then PIPE_CONTROL with depth stall, depth cache flush and
render target cache flush.

### 16.4 Platform quirks

| Platform | Quirk |
|---|---|
| CHV | GTFIFOCTL (0x120008): set bit 12 (global well forcewake-policy fix) and bit 11 (C0 fix) at start-up and resume; without them forcewake state can be lost across CPU package power-down (WaDisableShadowRegForCpd) |
| CHV | Context image writes must be visible in memory before the ELSP write (section 10.3) |
| CHV | GGTT updates must exclude concurrent aperture access (section 9.2) |
| CHV | PAT entry 0 must have the snoop bit (section 9.4) |
| CHV | 32-bit PPGTT only; PDPs reloaded by MI_LOAD_REGISTER_IMM in every request |
| CHV | Line width goes in the CHV-specific field of 3DSTATE_SF (section 11.1) |
| CHV | No integer DWord multiply in the EUs' native ISA and no LLC: compiler and buffer-mapping policy differ (Mesa device info) |
| BDW | Forcewake needs the GT_THREAD_STATUS wait |
| BDW | eDRAM parts need HSW_IDICR bits 19:16 set |
| BDW GT3 | Two VCS engines; the reserved device IDs have only one |
| both | Per-engine reset (GDRST engine bits after the RESET_CTL handshake) is supported on both; full reset (bit 0) is the fallback |
| both | 64 KiB and 2 MiB GPU pages are not used (the hardware support is incomplete on Gen8) |
| both | Scanout cannot be Y-tiled |

## 17. Kernel-to-user interface

For reference when designing our own interface. The generic i915 interface (GEM objects, execbuffer2, contexts, wait, busy, mmap,
tiling, userptr, sync files) is described in [MemoryAndSubmission.md](MemoryAndSubmission.md). What a Gen8 user-mode driver relies
on in particular:

| Item | Gen8 behaviour |
|---|---|
| Address space | Full PPGTT per context (or per VM object shared by contexts). 48-bit on Broadwell: objects above 4 GiB must be flagged as "supports 48-bit address" in the execbuffer object entry; 4 GiB total on Cherryview |
| Relocations | 64-bit relocation entries; or none at all when user space assigns addresses itself ("soft-pin", which iris always does) |
| Batch start | Batches run from the PPGTT, non-privileged. Privileged ("secure") batches are not available to ordinary clients |
| Engines | Selected per execbuffer: render, blitter, video (the kernel balances between VCS0 and VCS1 on GT3 unless one is chosen), video enhance |
| Context isolation | Each context has its own register state for the engines; reported as a per-engine capability mask |
| Context parameters | priority (no preemption on Gen8, so it only orders the queue), no-error-capture, bannable/recoverable, slice/subslice/EU configuration ("SSEU") which programs R_PWR_CLK_STATE in the image |
| Reset reporting | per-context counts of batches active and pending during a reset |
| Topology | slice/subslice/EU masks from the fuses of section 5.9; eDRAM and LLC presence; timestamp frequency 12500000 Hz |
| Register reads | a small allowlist of registers readable through an ioctl (the render timestamp) |
| Performance | OA counters exist on Gen8 but are not covered here |
| Coherency | "has LLC" is true on Broadwell and false on Cherryview: on Cherryview user space must expect CPU cache flushes on map/unmap of buffers and prefers write-combined mappings |

Revision identification for user space: the PCI revision ID. No revision-specific workaround for Gen8 remains in either tree.

## 18. Implementation checklist

1. **Probe.** Match the device ID, map BAR0, read GMCH control. Test: sizes match what firmware reports; register reads outside the
   forcewake ranges (0x44200, 0x145998 on BDW) return sane values.
2. **Forcewake.** Implement the domain table and reference counting. Test: read RING_CTL of each engine with and without forcewake;
   on Broadwell GT_THREAD_STATUS reaches 0; the acknowledge arrives well within 50 ms.
3. **GGTT.** Program the PAT, scratch-fill the table, map a page and read it through the aperture. Test: write a pattern through
   BAR2 and read it back from the backing page. On Cherryview test under concurrent aperture access.
4. **Reset.** Full reset through GDRST. Test: GDRST bit 0 self-clears within 2 ms; engines read idle (MI_MODE bit 9) afterwards.
5. **Interrupts.** Reset and enable the banks. Test: an MI_USER_INTERRUPT in the first submitted context raises bank 0 bit 0.
6. **One engine in execlist mode.** Start with BCS or VCS (2-page image, no workaround batch). Build a context image from nothing
   with restore inhibit, a GGTT-only test (ring containing MI_STORE_DATA_IMM to a GGTT page, MI_USER_INTERRUPT), submit one element.
   Test: the status page shows events "idle to active" then "active to idle | context complete"; the store landed; RING_HEAD in the
   saved image equals the tail.
7. **CSB handling and second port.** Submit two contexts in one ELSP write, then a lite-restore tail update. Test: element switch
   event between them; no hang on resubmission; never an unchanged tail.
8. **PPGTT.** Build tables with scratch fill, put the root in the image, start a batch with the PPGTT bit. Test: a batch storing to
   a PPGTT-mapped page; unmapped addresses read scratch; on Cherryview the PDP reload sequence is present and a mapping added after the
   context first ran is visible.
9. **Render engine.** Indirect-context batch, context workarounds, golden state, default image capture. Test: the workaround
   registers read back correctly from a second context; a trivial clear through 3DSTATE_WM_HZ_OP or a one-triangle draw reaches a
   GGTT-visible render target.
10. **Reset recovery.** Submit a batch that loops forever; detect, reset, and continue with the next context. Test: the innocent
    context's results are intact; RING_FAULT clear.
11. **RC6 and RPS.** Enable RC6, check the residency counter advances when idle and that the first register access after idle still
    works (forcewake). Enable RPS; check RPSTAT1 (or the Punit status) follows requests and that up/down interrupts arrive under load.
12. **User-mode state.** L3 configuration, STATE_BASE_ADDRESS, PIPE_CONTROL rule checker (assert every rule of section 11.4 when
    building the command), URB allocation, then the draw path of the Gen7 document with the Gen8 packet changes of section 11.1.
13. **Suspend/resume** and repeated full resets under load.

## 19. Open gaps

Not covered:

- The display engine (see [DisplayLegacy.md](DisplayLegacy.md)); display interrupt bits are only named.
- Video: the MFX command tables are listed in the companion, but not how to sequence them, the scratch buffer sizes, or any VECS
  command. No reference driver for them is in the two source trees.
- Blitter (XY_*) command encodings for Gen8: not in genxml.
- The OA performance counter unit and the perf interface.
- The full 3D draw path shared with Gen7 (dispatch ABI, binding tables, payload layouts, format tables) is in the Gen7 document; this
  document only gives the Gen8 differences.
- GVT-g (mediated pass-through) hooks that exist on Broadwell.
- The reference user-mode drivers were read for what they do differently on Gen8 (iris for Broadwell in full; crocus and hasvk through
  their Gen8-only code paths). Vulkan- or GL-specific policy in them (descriptor layout, pipeline caching, resolve tracking) is not
  hardware fact and is left out.
- Cherryview Punit functions other than GPU frequency (display power wells, DSP frequency, thermal).
- The format-dependent rules for multisample control surfaces (MCS) and the full fast-clear/resolve state machine, which Gen8 shares
  with Gen7: see [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md).

Marked unverified in the text:

- The name of the golden-state command 0x791b (not present in genxml).
- The Gen8 lengths of the blitter XY_* commands (section 13).
- Bits 5 to 14 of a context status event and the execlist status register layout come from the kernel's virtualisation model of
  Broadwell, not from code that drives real hardware.
- Cherryview compute thread limit on parts with 8 EUs per subslice (Mesa assumes 6).
- The reset-survival statement for GGTT entries and "display is unaffected by a GT reset" are taken from the driver's behaviour (it
  does not rewrite the GGTT or touch display after a GT reset), not from a hardware statement.

Things stated from the sources but worth re-checking on hardware before relying on them:

- EXECLIST_STATUS bit meanings other than "context ID in the upper dword": the kernel only uses them for diagnostics.
- The Gen8 preemption statement: hardware behaviour when a second ELSP write arrives while a list runs is described from the
  driver's rules (it never preempts on Gen8), not from experiments.
- The context image offsets of MI_MODE (0x58), BB_OFFSET (0xc4) and CS_GPR0 (0xd8) in the render image: the kernel computes some of
  these by scanning the default image at run time; a new driver should do the same (search page 1 for the register address) instead of
  trusting constants.
- Nothing in this document has been run on real Broadwell or Cherryview hardware.
