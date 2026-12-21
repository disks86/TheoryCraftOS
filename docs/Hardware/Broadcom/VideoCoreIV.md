# Broadcom VideoCore IV 3D (V3D 2.x)

The 3D engine ("V3D") of the VideoCore IV multimedia processor found in the Raspberry Pi 0, 1, 2 and 3 and in the Broadcom Cygnus
SoCs: a tile-based renderer with a binning pass, a rendering pass, a cluster of 16-way SIMD shader processors (QPUs) and fixed-function
texture units. The GPU has no MMU: every address it uses is a bus address of contiguous memory.

Companion files:

- [VideoCoreIV.Packets.md](VideoCoreIV.Packets.md): every control-list packet, generated from the packet description, with the
  corrections made against the kernel driver.
- [VideoCoreIV.Qpu.md](VideoCoreIV.Qpu.md): the QPU instruction encoding tables (fields, opcodes, signals, register addresses).

Related documents (not part of this one):

- [Vc4Display.md](Vc4Display.md): the display side of the same chips (HVS, pixel valves, HDMI, DSI, DPI, VEC, TXP). The Linux `vc4`
  driver owns both the display and V3D, but they share no registers; this document covers only V3D.
- [VideoCoreVIandVII.md](VideoCoreVIandVII.md): V3D 3.x, 4.x and 7.x in the Raspberry Pi 4 and 5 (driven by `v3d`, not `vc4`).

---

## 1. Scope and identification

### Chips

| SoC | Board | CPU | V3D version | Notes |
|-----|-------|-----|-------------|-------|
| BCM2835 | Pi 1 A/B/A+/B+, Zero, Zero W, Compute Module 1 | ARM1176 | 2.1 | 250 MHz typical (unverified) |
| BCM2836 | Pi 2 B (v1.1) | Cortex-A7 | 2.1 | same GPU, different ARM-side address map |
| BCM2837 | Pi 3 B, 3 B+, 3 A+, Zero 2 W (RP3A0), CM3 | Cortex-A53 | 2.1 | same GPU |
| Cygnus (BCM11360 family) | Broadcom reference boards | Cortex-A9 | 2.6 | GIC interrupt, different clock tree |

V3D 2.x is the only 3D engine this document covers. The Pi 4 (BCM2711) and Pi 5 (BCM2712) use a different GPU (see
[VideoCoreVIandVII.md](VideoCoreVIandVII.md)); their device trees name `brcm,bcm2711-vc5` and `brcm,bcm2712-vc6` as the display
top node and the `vc4` driver drives only their display, never a V3D.

### Device-tree compatibles

| Compatible | Node | Meaning |
|------------|------|---------|
| `brcm,bcm2835-v3d` | V3D | V3D 2.1 on BCM2835/6/7 |
| `brcm,cygnus-v3d` | V3D | V3D 2.6 on Cygnus |
| `brcm,bcm2835-vc4` | DRM top node | binds the V3D and display components together (BCM2835/6/7) |
| `brcm,cygnus-vc4` | DRM top node | same, on Cygnus |

### Identification registers

Read these after the block is powered and clocked (section 7).

**V3D_IDENT0 (0x000)**: reads 0x02443356 on every supported part.

| Bits | Field | Value |
|------|-------|-------|
| 31:24 | TVER, technology version | 2 |
| 23:0 | ID | 0x443356, the ASCII bytes `V` `3` `D` in bits 7:0, 15:8, 23:16 |

A driver must refuse the device if IDENT0 is not exactly 0x02443356 (the Linux driver returns -EINVAL from bind).

**V3D_IDENT1 (0x004)**: configuration of the instance.

| Bits | Field | Meaning |
|------|-------|---------|
| 31:28 | VPMSZ | VPM memory size in KiB (unverified: the field is named in the sources, the unit is inferred) |
| 23:16 | NSEM | number of semaphores |
| 15:12 | TUPS | texture units per slice |
| 11:8 | QUPS | QPUs per slice |
| 7:4 | NSLC | number of slices |
| 3:0 | REV | revision |

The version Mesa uses is `IDENT0[31:24] * 10 + IDENT1[3:0]`: 21 on BCM283x, 26 on Cygnus. Mesa refuses any other value. Mesa's
simulator and the drm-shim report IDENT0 = 0x02000000 and IDENT1 = 0x00000001 (version 21) without the ID bytes; a real device
always has them.

**V3D_IDENT2 (0x008)**: exposed to user space but not decoded by any driver in the sources (fields unverified).

### Revision differences

The drivers treat 2.1 and 2.6 identically apart from the identification check and bus resources. No feature, quirk or packet in
the sources depends on the revision. Fragment-shader threading, branching in shaders, ETC1 textures and perfmon are reported as
always supported.

---

## 2. Sources

Mesa (`3a97c266f80c`):

- `src/broadcom/cle/vc4_packet.xml` (packet and shader-record description; source of [VideoCoreIV.Packets.md](VideoCoreIV.Packets.md))
- `src/gallium/drivers/vc4/`: `vc4_qpu_defines.h`, `vc4_qpu.c`, `vc4_qpu_disasm.c`, `vc4_qpu_validate.c`, `vc4_qpu_emit.c`,
  `vc4_qpu_schedule.c`, `vc4_qir_schedule.c`, `vc4_register_allocate.c`, `vc4_program.c`, `vc4_draw.c`, `vc4_emit.c`, `vc4_job.c`,
  `vc4_state.c`, `vc4_uniforms.c`, `vc4_resource.c`, `vc4_tiling.c`, `vc4_tiling.h`, `vc4_tiling_lt.c`, `vc4_formats.c`,
  `vc4_screen.c`, `vc4_blit.c`, `vc4_nir_lower_txf_ms.c`, `vc4_simulator.c`
- `src/broadcom/drm-shim/vc4_noop.c`
- `include/drm-uapi/drm_fourcc.h`

Linux (`21eda3ea57c5`):

- `drivers/gpu/drm/vc4/`: `vc4_v3d.c`, `vc4_irq.c`, `vc4_gem.c`, `vc4_render_cl.c`, `vc4_packet.h`, `vc4_validate.c`,
  `vc4_validate_shaders.c`, `vc4_qpu_defines.h`, `vc4_perfmon.c`, `vc4_regs.h` (V3D part), `vc4_drv.c`, `vc4_drv.h`, `vc4_bo.c`,
  `Kconfig`
- `include/uapi/drm/vc4_drm.h`
- `Documentation/devicetree/bindings/display/brcm,bcm2835-v3d.yaml`
- `arch/arm/boot/dts/broadcom/`: `bcm2835-common.dtsi`, `bcm2835-rpi-common.dtsi`, `bcm2835.dtsi`, `bcm2836.dtsi`, `bcm2837.dtsi`,
  `bcm283x.dtsi`, `bcm2835-rpi.dtsi`, `bcm-cygnus.dtsi`
- `drivers/pmdomain/bcm/bcm2835-power.c`, `drivers/pmdomain/bcm/raspberrypi-power.c`
- `drivers/firmware/raspberrypi.c`, `drivers/mailbox/bcm2835-mailbox.c`
- `include/soc/bcm2835/raspberrypi-firmware.h`, `include/dt-bindings/soc/bcm2835-pm.h`, `include/dt-bindings/power/raspberrypi-power.h`

Where Mesa's packet description and the kernel disagree, the kernel (which runs on real hardware and validates every job) is
taken as correct; each case is noted.

---

## 3. Hardware overview

```
              CPU writes control lists, shader records, uniforms, vertex data, textures into contiguous memory
                                                     |
             +----------------------------- V3D (one register block) -----------------------------+
             |  CT0  binning control thread ---> PTB (primitive tile binner) ---> tile lists       |
             |   |      |  vertex/coord shading on QPUs (VCD fetches attributes into VPM)          |
             |   |      v                                                                          |
             |   |   tile allocation memory + tile state data array (in memory)                   |
             |  CT1  rendering control thread ---> per tile: load ---> run tile list ---> store    |
             |          |  fragment shading on QPUs, TLB (tile buffer: colour, Z/stencil, VG mask) |
             |  QPU scheduler, 3 slices x 4 QPUs (Pi), each slice with TMU0/TMU1, SFU, uniform cache  |
             |  VPM (vertex pipe memory), L2 cache (L2C), per-slice caches (ICC, UCC, T0CC, T1CC)    |
             +------------------------------------------------------------------------------------+
                                      | AXI master through the V3D ASB bridge
                                    SDRAM (bus addresses 0x4000_0000 or 0xC000_0000 aliases)
```

- **Control threads.** Two independent command processors read control lists (CLs) from memory: thread 0 (CT0) is the binner,
  thread 1 (CT1) the renderer. Each is started by writing a start and an end address; it runs until the current address reaches
  the end address.
- **Binning (PTB).** CT0 runs a binning control list: state packets, shader state and draw calls. For each draw, the hardware runs
  the coordinate shader on the QPUs to get screen positions, clips, and appends each primitive to the list of every 64x64 tile it
  touches (32x32 in 4x MSAA). The per-tile lists go into tile allocation memory, allocated in blocks; the per-tile state goes in
  the tile state data array (TSDA). When the allocated memory runs out the binner raises the out-of-memory interrupt and waits for
  more (section 9).
- **Rendering.** CT1 runs a rendering control list that, for each tile, loads the tile buffer from memory, branches into the tile's
  binned list (which runs the vertex shader and fragment shader for the primitives in it), and stores the tile buffer.
- **QPUs.** Quad processors: 16-way SIMD in four cycles of four lanes, 64-bit instructions with a parallel ADD and MUL ALU, two
  32-entry register files (A, B), accumulators r0..r5, special function unit (reciprocal, rsqrt, exp2, log2) and access to the
  TMUs, VPM, TLB and uniforms. Two hardware threads per QPU for fragment shaders. On the Pi, IDENT1 reports 3 slices with 4 QPUs
  and 2 TMUs each (12 QPUs) (unverified: the slice counts come from public descriptions, the sources only decode the fields).
- **VPM.** Vertex pipe memory: the vertex cache/DMA (VCD) fetches attributes into it for vertex and coordinate shaders, and the
  shaders write shaded vertices back into it.
- **TLB.** The tile buffer: 64x64 pixels of colour (32 bits per pixel, or 64 bits in the HDR mode the kernel rejects), 24-bit Z
  with 8-bit stencil, and an 8-bit VG mask; with 4x MSAA, 32x32 pixels with four samples each. Fragment shaders write colour, Z
  and stencil state into it; loads and stores move it to and from memory.
- **Caches.** An L2 cache shared by all slices, and per-slice instruction (ICC), uniform (UCC) and texture (T0CC, T1CC) caches. None
  is coherent with CPU writes: the driver clears them before each job (section 10).
- **No MMU.** All addresses in control lists, shader records, uniforms and texture parameters are 32-bit bus addresses. Buffers must
  be physically contiguous (CMA). Isolation between clients is done in software by validating every job (section 10.6).

---

## 4. Bus resources

### Register block

| Property | BCM2835 | BCM2836 / BCM2837 | Cygnus |
|----------|---------|-------------------|--------|
| `reg` (as written in the device tree) | `<0x7ec00000 0x1000>` | `<0x7ec00000 0x1000>` | `<0x180a2000 0x1000>` |
| ARM physical address | 0x20c00000 | 0x3fc00000 | 0x180a2000 |
| Interrupt | `<1 10>`: GPU interrupt bank 1, line 10 of the BCM2835 interrupt controller | same (routed through the BCM2836 local controller) | GIC SPI 182, level high |
| Clock | `firmware_clocks 5` (V3D clock through the firmware) on the Pi; `BCM2835_CLOCK_V3D` on upstream non-firmware trees | same | `mipipll` channel 2, clock name `v3d_clk` |
| Reset | `<&pm BCM2835_RESET_V3D>` (reset id 0 of the PM block) | same | none in the sources |
| Power domain | `RPI_POWER_DOMAIN_V3D` (DT index 10; firmware domain 11, section 8) of the firmware power driver on Pi device trees; otherwise the PM block's `BCM2835_POWER_DOMAIN_GRAFX_V3D` (1), child of `BCM2835_POWER_DOMAIN_GRAFX` (0) | same | none in the sources |

The 0x7e000000 window is the VideoCore peripheral bus address; the device tree `ranges` map it to 0x20000000 (BCM2835) or
0x3f000000 (BCM2836/7) on the ARM side. The register block is 4 KiB and all registers are 32 bits wide, accessed with 32-bit reads
and writes.

### DMA addressing

The GPU sees memory through bus aliases, and every address written into a control list or shader record is such a bus address:

| SoC | `dma-ranges` | GPU address of RAM byte 0 | RAM visible |
|-----|--------------|---------------------------|-------------|
| BCM2835 | bus 0x40000000 maps to RAM 0, length 0x20000000 | 0x40000000 (L2-cached alias) | 512 MiB |
| BCM2836 / BCM2837 | bus 0xC0000000 maps to RAM 0, length 0x3f000000 | 0xC0000000 (uncached alias) | ~1 GiB |

Allocate GPU buffers from contiguous memory below the visible limit and translate CPU physical addresses with the `dma-ranges`
offset. Buffers are mapped write-combined on the CPU side.

### Related blocks on the Raspberry Pi

| Block | Bus address | Use for V3D |
|-------|-------------|-------------|
| PM (power management / watchdog) | 0x7e100000, size 0x114 | V3D power domain and reset (section 15) |
| ASB (AXI bridges) | 0x7e00a000, size 0x24 | V3D master/slave bridge stop requests (section 15) |
| ARM mailbox | 0x7e00b880, size 0x40, interrupt `<0 1>` | firmware property channel for clocks and power (section 8) |

---

## 5. Register reference

All offsets are from the V3D register base. Access is 32-bit. "W1C" means write 1 to clear. Fields not listed are reserved
(write 0, ignore on read). Reset values are not given by the sources.

### Identification and scratch

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x000 | IDENT0 | R | see section 1 |
| 0x004 | IDENT1 | R | see section 1 |
| 0x008 | IDENT2 | R | not decoded (unverified) |
| 0x010 | SCRATCH | RW | scratch register, no hardware effect |

### Caches

| Offset | Name | Access | Fields |
|--------|------|--------|--------|
| 0x020 | L2CACTL | RW | bit 2 L2CCLR (write 1: clear the L2 cache), bit 1 L2CDIS (disable), bit 0 L2CENA (enable) |
| 0x024 | SLCACTL | W | bits 27:24 T1CC (clear TMU1 cache, one bit per slice), bits 19:16 T0CC (TMU0 cache), bits 11:8 UCC (uniform cache), bits 3:0 ICC (instruction cache). Write 0xf in a field to clear that cache in every slice |

The Linux driver writes:

- before a binning job: L2CACTL = 0x4 (L2CCLR), then SLCACTL = 0x0f0f0f0f (all four caches);
- before a rendering job: L2CACTL = 0x4, then SLCACTL = 0x0f0f0000 (texture caches only; see GFXH-16 in section 16 for why the
  instruction and uniform caches are not cleared here);
- on a suspected hang: SLCACTL = 0x00000f0f (ICC and UCC only).

### Interrupts

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x030 | INTCTL | R / W1C | interrupt status; write the set bits back to acknowledge |
| 0x034 | INTENA | R / W1S | write 1 to enable an interrupt; reads return the enabled set |
| 0x038 | INTDIS | R / W1C | write 1 to disable an interrupt; reads return the enabled set |

Bits, common to all three:

| Bit | Name | Meaning |
|-----|------|---------|
| 3 | INT_SPILLUSE | spill memory used (meaning and use unverified: no driver enables it) |
| 2 | INT_OUTOMEM | binner out of overflow memory; stays asserted until BPOA/BPOS give it new memory |
| 1 | INT_FLDONE | binning flush done: the binning CL executed its final FLUSH |
| 0 | INT_FRDONE | render frame done: the rendering CL executed its last store with end-of-frame |

### Control threads

`n` = 0 for the binning thread (CT0), 1 for the rendering thread (CT1).

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x100 + 4n | CTnCS | RW | control and status (fields below) |
| 0x108 + 4n | CTnEA | RW | end address: the thread runs until CTnCA reaches this address. Writing it starts the thread |
| 0x110 + 4n | CTnCA | RW | current address: write the start address before writing CTnEA; reads give the progress |
| 0x118 + 4n | CTnRA0 | R | return address of the current sub-list call (BRANCH_TO_SUB_LIST) |
| 0x120 + 4n | CTnLC | RW | list counter (fields unverified) |
| 0x128 + 4n | CTnPC | R | primitive list counter (fields unverified) |

CTnCS fields:

| Bit | Name | Meaning |
|-----|------|---------|
| 15 | RSTA | write 1 to reset the control thread |
| 12 | SEMA | semaphore state (meaning of the field width unverified) |
| 8 | RTSD | return stack depth (width unverified; sub-lists nest at most one level in practice) |
| 5 | RUN | thread is running; write 0 to stop (unverified) |
| 4 | SUBS | subsequent: set when a control thread is waiting on the other (unverified) |
| 3 | ERR | error |
| 0 | MODE | mode bit (meaning unverified) |

No driver in the sources writes CTnCS; Linux only reads it for the hang dump. The register is listed so a driver can decode a hang.

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x130 | PCS | R | pipeline control and status: bit 8 BMOOM (binner out of memory), bit 3 RMBUSY, bit 2 RMACTIVE, bit 1 BMBUSY, bit 0 BMACTIVE |
| 0x134 | BFC | R/W1C | binning flush count: number of binning flushes completed (unverified: write behaviour) |
| 0x138 | RFC | R/W1C | rendering frame count: number of frames completed (unverified: write behaviour) |

### Binner memory

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x300 | BPCA | R | current address in the binner's memory pool |
| 0x304 | BPCS | R | remaining size of the binner's memory pool |
| 0x308 | BPOA | RW | overflow memory address: give the binner a new block when it runs out |
| 0x30c | BPOS | RW | overflow memory size in bytes; writing it hands the block to the binner |
| 0x310 | BXCF | RW | binner debug configuration (fields unverified, not used) |

### QPU scheduler (user programs)

| Offset | Name | Description |
|--------|------|-------------|
| 0x410 | SQRSV0 | reserve QPUs 0-7 from the scheduler (fields unverified) |
| 0x414 | SQRSV1 | reserve QPUs 8-15 (fields unverified) |
| 0x418 | SQCNTL | scheduler control (fields unverified) |
| 0x430 | SRQPC | user program request: program counter; writing queues the program (unverified) |
| 0x434 | SRQUA | user program request: uniforms address |
| 0x438 | SRQUL | user program request: uniforms length |
| 0x43c | SRQCS | user program request control and status |

These run "user" QPU programs (general-purpose compute) outside the graphics pipeline. Neither Linux nor Mesa uses them and the
Linux driver offers no ioctl for them: a driver may leave them alone.

### VPM

| Offset | Name | Description |
|--------|------|-------------|
| 0x500 | VPACNTL | VPM allocator control (fields unverified) |
| 0x504 | VPMBASE | VPM base for user programs, in units the sources do not state. Linux writes 0 on every power-up and after every reset, which gives all of the VPM to the graphics pipeline |

### Performance counters

| Offset | Name | Description |
|--------|------|-------------|
| 0x670 | PCTRC | counter clear: write 1 in bit i to zero counter i |
| 0x674 | PCTRE | counter enable: bit 31 global enable, bits 15:0 per-counter enable |
| 0x680 + 8i | PCTR(i) | counter i value, 32 bits, i = 0..15 |
| 0x684 + 8i | PCTRS(i) | counter i event select, an event number from the table in section 17 |

### Debug and error

| Offset | Name | Description |
|--------|------|-------------|
| 0xf00 | DBGE | debug and error status (fields unverified) |
| 0xf04 | FDBGO | FEP (front-end pipe) debug, overrun flags (fields unverified) |
| 0xf08 | FDBGB | FEP debug, busy flags (fields unverified) |
| 0xf0c | FDBGR | FEP debug, ready flags (fields unverified) |
| 0xf10 | FDBGS | FEP debug, stall flags (fields unverified) |
| 0xf20 | ERRSTAT | error status (fields unverified) |

A driver reads these only for the hang dump.

---

## 6. Access patterns

- **Power first.** Every register access needs the V3D power domain on and the V3D clock running (section 15). With the block
  off, reads return garbage or hang the bus (unverified which). Linux keeps the block runtime-suspended when idle and resumes it
  before submitting a job; a driver may instead keep it powered whenever a client is open.
- **Plain MMIO.** Registers are direct 32-bit MMIO; there is no indirect or indexed access and no locking protocol with
  firmware. The VideoCore firmware does not touch V3D while the ARM driver owns it (the Pi firmware must be told by the device
  tree not to use V3D itself; that is the default with the KMS overlay).
- **Ordering.** Write CTnCA before CTnEA: CTnEA is the doorbell. Clear the caches before the doorbell write. Memory written by the
  CPU must be visible on the bus before the doorbell: buffers are write-combined, so a write barrier (`wmb`) before the register
  write suffices.
- **One job per thread.** Do not write CTnCA/CTnEA while the thread is still running; wait for its completion interrupt (FLDONE
  for CT0, FRDONE for CT1).
- **Interrupt acknowledgement** is by writing the read INTCTL value back to INTCTL. INTENA and INTDIS are set/clear masks, so
  enabling one interrupt does not disturb the others.
- **Locking.** The registers are shared by the submission path, the interrupt handler, the out-of-memory worker and the hang
  timer. Linux serialises job queue manipulation and submission with one spinlock taken with interrupts off, and the bin-memory
  slot allocator with another.

---

## 7. Initialization

### Driver bind (Linux order)

1. Map the 4 KiB register block.
2. Get the clock (optional; on the Pi it is the firmware clock) and the reset control (optional; warn if absent: without it the
   hang path cannot reset the GPU, see section 15).
3. Get the interrupt line and install the handler with the line left masked at the interrupt controller (Linux requests it
   "not auto-enabled"); nothing is unmasked in V3D yet.
4. Power the block on (section 15): power domain, then the power-up sequence below (clock, VPMBASE, interrupt enable). Linux does
   this by enabling runtime PM and taking a runtime reference for the rest of bind.
5. Read IDENT0. If it is not 0x02443356, drop the power reference and fail (Linux returns -EINVAL).
6. Write BPOA = 0 and BPOS = 0, so the binner has no stale overflow memory.
7. Set a 40 ms autosuspend delay and drop the power reference; the block suspends after 40 ms idle.

The OUTOMEM interrupt is only enabled once the binner memory has been allocated ("First use" below).

On every power-up (runtime resume) and after every reset:

1. Enable the clock.
2. Write VPMBASE = 0 (all VPM to the graphics pipeline).
3. Enable interrupts (section 14) and unmask the line at the interrupt controller.

On power-down (runtime suspend): disable interrupts (section 14), then the clock. The binner memory must not be in use when the
block is suspended (Linux keeps a reference while any job holds it).

On unbind: stop the hang timer and wait for a pending reset to finish, disable interrupts (section 14), let completed jobs be
retired, then write BPOA = 0 and BPOS = 0.

### First use

Allocate the binner memory pool (section 9) when a client first creates a buffer or shader buffer, or the first job with a
binning list arrives. Then enable INT_OUTOMEM (INTENA = 0x4); this also delivers an OUTOMEM that was already pending while masked.
Do not enable OUTOMEM before the pool exists: nothing could satisfy it and the interrupt would stay asserted.

There is nothing else to set up: there are no page tables, no rings, no firmware to load and no context state. A job carries its
whole state in its control lists.

---

## 8. Firmware

V3D runs no firmware: the control threads and QPUs execute only what the driver submits.

On the Raspberry Pi the VideoCore firmware (`start*.elf`, loaded by the boot ROM before the ARM starts) owns the clocks and the
power rails. The ARM reaches it through the mailbox property channel to switch V3D power and set its clock. A driver may instead
drive the PM block directly (section 15) when the firmware does not manage V3D (Linux supports both; Raspberry Pi device trees use
the firmware path).

### Mailbox property protocol

Mailbox registers (offsets from 0x7e00b880):

| Offset | Name | Use |
|--------|------|-----|
| 0x00 | MAIL0_RD | read a message from the VideoCore |
| 0x10 | MAIL0_POL | read without popping |
| 0x18 | MAIL0_STA | status of mailbox 0: bit 31 full, bit 30 empty |
| 0x1c | MAIL0_CNF | configuration: bit 0 enables the "data available" interrupt |
| 0x20 | MAIL1_WRT | write a message to the VideoCore |
| 0x38 | MAIL1_STA | status of mailbox 1: bit 31 full |

A message is a 32-bit word: bits 31:4 the bus address of a 16-byte-aligned buffer, bits 3:0 the channel. The property channel is 8.
Wait until MAIL1_STA is not full, write the message, then wait for a reply on MAIL0 with the same channel: read MAIL0_RD while
MAIL0_STA does not report empty. Linux gives up after one second without a reply.

The buffer (in uncached memory reachable by the VideoCore, bus address):

| Word | Content |
|------|---------|
| 0 | total size in bytes, including this header and the end tag, a multiple of 4, below 1 MiB |
| 1 | request code 0x00000000; the firmware replaces it with 0x80000000 (success) or 0x80000001 (parse error) |
| 2.. | tags: {tag id, value buffer size in bytes, request/response size (bit 31 set by the firmware on response), value buffer} |
| last | end tag 0x00000000 |

Tags used for V3D:

| Tag | Id | Request values | Response |
|-----|----|----------------|----------|
| GET_DOMAIN_STATE | 0x00030030 | u32 domain, u32 state | u32 domain, u32 state |
| SET_DOMAIN_STATE | 0x00038030 | u32 domain (**11** = V3D), u32 state (1 on, 0 off) | same layout |
| SET_POWER_STATE | 0x00028001 | u32 device id, u32 state (older interface; not used for V3D) | same |
| GET_CLOCK_RATE | 0x00030002 | u32 clock id (5 = V3D) | u32 clock id, u32 rate in Hz |
| GET_MAX_CLOCK_RATE | 0x00030004 | u32 clock id | u32 clock id, u32 Hz |
| GET_MIN_CLOCK_RATE | 0x00030007 | u32 clock id | u32 clock id, u32 Hz |
| SET_CLOCK_RATE | 0x00038002 | u32 clock id, u32 Hz, u32 skip-turbo | u32 clock id, u32 Hz set |
| SET_CLOCK_STATE | 0x00038001 | u32 clock id, u32 state (bit 0 on) | same |

**Firmware power-domain numbering.** The firmware's domain number is the device-tree index plus one: the device tree names V3D
as `RPI_POWER_DOMAIN_V3D` = 10, and the mailbox request carries 11 (`drivers/pmdomain/bcm/raspberrypi-power.c`). The
domain interface is newer than the old SET_POWER_STATE one. To detect it, send GET_DOMAIN_STATE for the ARM domain (DT index 22,
firmware 23) with the state word preset to 0xffffffff: an old firmware skips unknown tags without error, so the interface exists
only if the state came back changed. Without it Linux does not register the V3D domain at all (only USB uses the old interface).
Treat every domain as off at boot: the driver can only switch off what it switched on.

**Tag layout.** Each tag in the buffer is: u32 tag id; u32 value-buffer size in bytes; u32 request/response size (write 0; the
firmware sets bit 31 and the response length); then the value buffer, padded to a multiple of 4. The overall buffer is the 8-byte
header, the tags, and the 4-byte end tag. Success is word 1 == 0x80000000.

---

## 9. Memory management

### Buffers

- All GPU-visible memory is physically contiguous and addressed by its bus address (section 4). There is no GPU virtual address
  space, so a buffer's GPU address is fixed for its life and must never be moved while a job may use it.
- Linux allocates buffers with the DMA/CMA allocator, rounds sizes up to the page size, keeps a per-size cache of freed buffers
  to avoid CMA fragmentation, and maps them write-combined to user space.
- Buffer kinds the Linux driver distinguishes: user buffers, validated shader buffers, the binner pool, kernel-built job buffers
  (validated CL copy, RCL, shader records), and dumb/scanout buffers.
- **Purgeable buffers.** User space may mark cached buffers DONTNEED; under memory pressure the kernel frees their pages and marks
  them purged. A buffer in use by a job, a scanout buffer or a shader buffer cannot be purged while in use.

### Binner memory pool

The binner writes per-tile primitive lists into tile allocation memory and needs more as it goes:

- Allocate one 16 MiB buffer whose first and last byte have the same top four address bits (`start & 0xf0000000 == end &
  0xf0000000`). The binner stores 28-bit pointers in the tile state and takes bits 31:28 from the TSDA address, so the whole pool
  must sit inside one 256 MiB window. If an allocation crosses the boundary, keep it allocated (so the allocator returns a
  different range), try again, and free the rejected tries afterwards.
- Divide it into 32 slots of 512 KiB, tracked by a 32-bit bitmap.
- Each binning job gets one slot for its TSDA and initial tile allocation (section 10.6 rewrites its TILE_BINNING_MODE_CONFIG).
- When the binner exhausts its memory it raises INT_OUTOMEM. The handler gives it another slot (section 14). Each overflow slot
  belongs to the job that used it and is freed when that job's render completes.
- Keep the pool allocated while any job may use it. Linux reference-counts it per open file and drops it when the last user goes.

### Tile allocation and TSDA sizes

- TSDA: 48 bytes per tile, rounded up to 4096 bytes. The binner initialises it itself when the AUTO_INIT_TSDA flag is set.
- Tile allocation: the per-tile lists start in blocks of the initial block size and continue in blocks of the block size
  (32/64/128/256 bytes; the kernel forces initial 32 and block 128). When a block fills, the binner allocates the next from the
  pool and links to it with a branch (encoding of the link unverified).
- The renderer reads tile (x, y)'s list starting at `tile_alloc_base + (y * width_in_tiles + x) * 32`: the first 32-byte initial
  block of each tile is at a fixed position. With the kernel's flags that holds because the initial block size is 32.
- The tile lists contain compressed primitive packets (48, 49) and PRIMITIVE_LIST_FORMAT/shader-state packets written by the binner;
  their exact contents are not needed by the driver (unverified encoding).

### Surface layouts

Three memory layouts exist for textures and render targets:

| Layout | Code | Used for |
|--------|------|----------|
| Raster (linear) | 0 | scanout, small render targets, RGBA32R textures (sampling unsupported on the Pi, see 11.7) |
| T-format | 1 | textures and render targets whose level is wide and tall enough |
| LT-format (linear tile) | 2 | small textures and small mip levels |

The **utile** is the unit of both tiled layouts: a 64-byte block stored contiguously, its rows `utile_w * cpp` bytes apart.

| Bytes per pixel | Utile (w x h pixels) |
|-----------------|----------------------|
| 1 | 8 x 8 |
| 2 | 8 x 4 |
| 4 | 4 x 4 |
| 8 | 2 x 4 |

Within a utile, pixel (x, y) is at byte `y * utile_w * cpp + x * cpp`.

**LT format.** Utiles laid out in raster order. With `stride` the row pitch in bytes (a multiple of `utile_w * cpp`), the byte
offset of pixel (x, y) is

```
(y / uh) * (stride * uh) + (x / uw) * 64 + (y % uh) * uw * cpp + (x % uw) * cpp
```

**T format.** Built from three levels:

1. A 1 KiB *subtile* is 4 x 4 utiles stored in LT order (row by row of utiles).
2. A 4 KiB *tile* is 2 x 2 subtiles. Their memory order depends on the tile row. With subtile coordinates (sx, sy) inside the tile,
   sy = 0 being the bottom half (the half nearer the start of the image in memory row order is called "bottom" in the Broadcom
   terms used by the sources; in image coordinates with y growing downward it is the top), take `i = sy * 2 + sx` and look up the
   subtile's position in memory: on even tile rows `{0, 3, 1, 2}[i]`, on odd tile rows `{2, 1, 3, 0}[i]`. The result is a 1 KiB
   offset inside the tile.
3. Tiles are stored row by row; even tile rows run left to right, odd tile rows right to left. On an odd row the tile at column
   `tx` is stored at position `tiles_per_row - 1 - tx`. Tile offset = `4096 * (ty * tiles_per_row + position)`.

Pixel offset = tile offset + subtile offset (1024 * map value) + utile offset inside the subtile (64 * (uy_in_subtile * 4 +
ux_in_subtile)) + offset inside the utile. A T-format image is padded to whole tiles: width and height aligned to 8 utiles (a tile
is 8 utiles wide: 2 subtiles of 4 utiles). Tiles are 32x32 pixels at cpp 4, 64x32 at cpp 2, 64x64 at cpp 1, 16x32 at cpp 8.

Worked example (cpp 4, utile 4x4, tile 32x32 pixels): pixel (37, 5) is in tile (1, 0) (even row, position 1, offset 4096), subtile
(sx = 0 since 37 % 32 = 5 < 16, sy = 0) giving i = 0 and map value 0, utile (1, 1) in the subtile (offset 64 * 5 = 320), pixel (1, 1)
in the utile (offset 16 + 4 = 20): byte 4096 + 0 + 320 + 20 = 4436.

**Choosing the layout per level** (Mesa and the kernel agree): a level uses LT when its width is at most 4 utiles or its height
is at most 4 utiles (`w <= 4 * utile_w || h <= 4 * utile_h`), otherwise T, unless the resource is linear. Mip level sizes for
levels 1 and up are computed by Mesa from the power-of-two-rounded base size (`max(pot(w0) >> level, 1)`), level 0 uses the real
size. The kernel's bounds check instead shifts the real size (`max(w0 >> level, 1)`), which is never larger, so a Mesa-laid-out
chain always passes. For ETC1 all of this is done in 4x4 blocks (`w = ceil(w / 4)`, `h = ceil(h / 4)`, 8 bytes per block).

**Strides and alignment.**

- Raster: width aligned to utile_w pixels (16 bytes at cpp 2 and 4, 8 bytes at cpp 1); the kernel checks the same. A 4x MSAA
  raster resource is aligned to 32x32 pixels and its stride is `width * cpp * 4`.
- T: width and height aligned to 8 utiles; row pitch therefore a multiple of 128 bytes (Mesa asserts 128-byte alignment).
- LT: width and height aligned to utiles.
- Level size = stride * aligned height.

**Mip chain placement.** The levels are stored smallest first: level `n-1` at the lowest offset, level 0 last. Mesa computes
offsets from 0 upward, then shifts the whole chain so that level 0 starts at a 4096-byte boundary (P0 holds only address bits
31:12). The texture parameter gives the base (level 0) address; the hardware finds level `k` below it by subtracting the sizes of
levels 1..k. A cube map stores six such chains; the cube-map stride is `align(level0_offset + level0_size, 4096)` and faces follow
each other at that stride.

**MSAA buffers.** Multisampled colour and Z/stencil buffers are only stored and loaded in the tile buffer's own format, as whole
tiles (STORE/LOAD_FULL_RES). Each 32x32-pixel tile takes 16 KiB. Tile (tx, ty) is at `(ty * tiles_per_row + tx) * 16384` with
`tiles_per_row = ceil(width / 32)`. Inside a tile, sample `s` of pixel (x, y) is at

```
(y / 2) * 1024 + (x / 2) * 64 + (y & 1) * 8 + (x & 1) * 4 + s * 16
```

(2x2 pixel quads of 64 bytes, four samples per pixel, 4 bytes per sample).

The format modifier for T-format buffers shared between processes is `DRM_FORMAT_MOD_BROADCOM_VC4_T_TILED` =
`(0x07 << 56) | 1`. Linux records it per buffer (SET_TILING); the display reads it to scan out T-format buffers.

---

## 10. Command submission

### 10.1 Jobs

A job is a binning control list (BCL), run by CT0, and a rendering control list (RCL), run by CT1, using the same buffers. The
binning pass must complete for all tiles before rendering starts; the two threads synchronise through the semaphore packets.
Jobs from all clients run strictly in order: the hardware has one of each thread and no preemption or context switching. Between
jobs there is no state to save; each BCL begins with a full set of state packets.

### 10.2 Starting a thread

1. Make all CPU writes to the lists and their buffers visible (write barrier).
2. Clear the caches: L2CACTL = 0x4, then SLCACTL as in section 5 (0x0f0f0f0f before a bin job, 0x0f0f0000 before a render job).
3. Write CTnCA = bus address of the first byte of the list.
4. Write CTnEA = bus address one past the last byte of the list. The thread starts.

A job with an empty BCL (start equals end) skips the bin step and goes straight to rendering.

### 10.3 Binning control list

Packets are documented byte-exactly in [VideoCoreIV.Packets.md](VideoCoreIV.Packets.md). A BCL that the Linux kernel accepts looks
like this, and a driver that builds its own lists should keep the same shape:

1. TILE_BINNING_MODE_CONFIG (112): tile allocation address and size, TSDA address, width and height in tiles, flags. Must come
   once, before anything that draws.
2. START_TILE_BINNING (6): resets the binner's state counters and starts writing tile lists.
3. PRIMITIVE_LIST_FORMAT (56) with data type 1 (16-bit index) and primitive type 2 (triangles list). START_TILE_BINNING resets
   the per-tile state-change counters, and the draw packets change the "current compressed primitive format" as they go, so the
   format must be reset once at the start of each binning pass; the binner copies it into each tile list. It is on the kernel's
   BCL whitelist (10.6) and Mesa emits it right after START_TILE_BINNING.
4. State: CLIP_WINDOW (102), CONFIGURATION_BITS (96), DEPTH_OFFSET (101), POINT_SIZE (98), LINE_WIDTH (99), RHT_X_BOUNDARY (100),
   CLIPPER_XY_SCALING (105), CLIPPER_Z_SCALING (106), VIEWPORT_OFFSET (103), FLAT_SHADE_FLAGS (97). Z_CLIPPING (104) exists in the
   packet description but is not on the kernel's BCL whitelist and Mesa never emits it: a list containing it is rejected.
5. For each draw: GL_SHADER_STATE (64) pointing at a shader record, then GL_INDEXED_PRIMITIVE (32) or GL_ARRAY_PRIMITIVE (33).
   State packets may be repeated between draws.
6. INCREMENT_SEMAPHORE (7): tells CT1 binning is complete (the RCL waits for it).
7. FLUSH (4): writes a terminating return into every tile list and raises INT_FLDONE.

FLUSH must be the very last byte and INCREMENT_SEMAPHORE the byte before it. INCREMENT_SEMAPHORE takes effect only once the
FLUSH completes. FLUSH caps every tile list with a return (RETURN_FROM_SUB_LIST, 18), which the render list's BRANCH_TO_SUB_LIST
relies on. FLUSH_ALL (5) additionally writes all current state into every tile list, and it too caps every tile list with a
return, so it cannot be used in the middle of a binning pass to refresh state (Mesa's HW-2116 notes say so); Mesa never emits
it. Whether FLUSH_ALL also raises INT_FLDONE is unverified.

**State counters (HW-2116).** The binner tracks state changes with a global counter that increments on the first state packet
after a draw or after START_TILE_BINNING; when it bins a primitive into a tile it compares the tile's copy of the counter to
decide which state packets to copy into that tile's list. The counter is small and wraps; at wrap the hardware tries to rewrite
all state into every tile, and that is broken. Hence the limit of 0x1ef0 draws per binning pass (section 16).

Mesa emits per job (summary of what real programs produce): TILE_BINNING_MODE_CONFIG with only width/height in tiles and the 4x
MSAA flag set (the kernel fills in addresses, sizes and the other flags), START_TILE_BINNING, PRIMITIVE_LIST_FORMAT (16-bit index,
triangles), then for each draw the dirty state (CLIP_WINDOW, CONFIGURATION_BITS, the rasteriser's DEPTH_OFFSET/POINT_SIZE/LINE_WIDTH,
CLIPPER_XY_SCALING, CLIPPER_Z_SCALING, VIEWPORT_OFFSET, FLAT_SHADE_FLAGS), GL_SHADER_STATE and the draw (GEM_HANDLES before an
indexed draw), and at job end INCREMENT_SEMAPHORE + FLUSH. Mesa emits CLIP_WINDOW with at least 1x1 size (a zero-size window hangs
the binner).

**Viewport state packets.**

- CLIPPER_XY_SCALING: half-width and half-height of the viewport in 1/16 pixel, as floats (`scale_x * 16`, `scale_y * 16`).
- CLIPPER_Z_SCALING: Z scale and Z offset (from the viewport transform, used for Zs = Zc/Wc * scale + offset).
- VIEWPORT_OFFSET: viewport centre X and Y in 12.4 signed fixed point (`translate * 16`).
- Z_CLIPPING: minimum and maximum Zw for depth clipping, as floats.
- CONFIGURATION_BITS: culling, winding, depth offset enable, MSAA rasteriser mode, coverage, depth test function, Z writes and
  early Z (see 11.3).

### 10.4 Rendering control list

The kernel generates the RCL itself (user space cannot submit one); a driver of our own should do the same. For a frame of
`tiles_x x tiles_y` tiles (64x64, or 32x32 with MSAA):

1. If clearing: CLEAR_COLORS (114) with the colour (both words), Z (24 bits) and stencil.
2. If clearing, a first "dummy" tile: TILE_COORDINATES (115) (0, 0), then STORE_TILE_BUFFER_GENERAL (28) with all 16 flag bits
   zero (buffer = none, clears not disabled) and address word 0. This makes the hardware apply the clear values to the tile buffer
   before the first real tile. (Kernel-built lists do this.)
3. TILE_RENDERING_MODE_CONFIG (113): colour buffer address (or 0 if no colour store), width and height in pixels, flags
   (MSAA, colour format, memory layout, decimation). The kernel accepts from user space only the memory-format, colour-format,
   4x-MSAA and 4x-decimate bits, so the early-Z direction bit stays 0 (LT/LE) in every list it builds. Mesa sets 4x MSAA and
   decimate 4x together for an MSAA frame (the MSAA bit makes general loads/stores walk 32x32 pixels, decimate makes the colour
   store resolve).
4. For every tile, in the chosen order (default: rows in increasing Y, each row in increasing X, from (min_x, min_y) to
   (max_x, max_y); with FIXED_RCL_ORDER a direction whose INCREASING flag is clear is walked from max down to min):
   1. Loads: if a colour read buffer exists, LOAD_TILE_BUFFER_GENERAL (29) for colour, or LOAD_FULL_RES (27) with Z/stencil
      disabled for an MSAA source. If both colour and Z/stencil reads exist, the colour load must be followed by TILE_COORDINATES
      and a STORE_TILE_BUFFER_GENERAL with buffer none and all three clears disabled, so that the first load executes before the
      second is issued. Then the Z/stencil load (29 with the ZS buffer, or 27 with colour disabled).
   2. TILE_COORDINATES (115) with the tile's column and row.
   3. On the very first tile of a job that has a BCL: WAIT_ON_SEMAPHORE (8): waits for the BCL's INCREMENT_SEMAPHORE.
   4. BRANCH_TO_SUB_LIST (17) to `tile_alloc_base + (row * bin_tiles_x + column) * 32`. The tile list returns at its end.
   5. Stores, in this order, each present one only:
      - MSAA colour full-res store (26): address | disable-Z/stencil (bit 1); plus disable-clear (bit 2) if any store follows,
        otherwise EOF (bit 3) on the last tile.
      - MSAA Z/stencil full-res store (26): address | disable-colour (bit 0); disable-clear if a Z/stencil or colour store follows,
        otherwise EOF on the last tile.
      - Z/stencil general store (28): the user's 16 flag bits, plus "disable colour clear" (bit 13) only if the colour store
        follows (the Z/stencil clear is not disabled); EOF (bit 3 of the address word) on the last tile if no colour store
        follows.
      - Colour store: STORE_MS_TILE_BUFFER (24) (resolved colour in the TILE_RENDERING_MODE_CONFIG format and address), or
        STORE_MS_TILE_BUFFER_AND_EOF (25) on the last tile.

      Every store after the first is preceded by another TILE_COORDINATES. A store normally clears what it stored, so the
      disable-clear bits keep the colour data alive for the colour store that comes later.
5. The RCL ends after the last tile's stores; CT1's end address is the byte after them.

A job must have at least one store surface (colour, Z/stencil, MSAA colour or MSAA Z/stencil): the kernel rejects a job with
none, so every tile ends with at least one store. Whether a tile without a store would hang is unverified.

**Full-resolution buffer addresses.** For tile (x, y) of an MSAA store or load: `base + offset + 16384 * (ceil(width / 32) * y + x)`
(the full-res store ignores TILE_COORDINATES for addressing).

**Tile order flags** (submit flags, section 17): by default the kernel may choose any order; FIXED_RCL_ORDER asks for the order
given by INCREASING_X and INCREASING_Y, needed when rendering into a buffer that is also the source (overlapping blits).

### 10.5 Completion and fences

- INT_FLDONE: CT0 reached its end (the BCL's FLUSH executed). The job moves from the bin queue to the render queue.
- INT_FRDONE: CT1 executed an end-of-frame store. The job is complete: increment the global finished sequence number, free its
  binner slots, signal its fence, and start the next render job.
- Linux numbers jobs with a 64-bit sequence number (seqno) assigned at submission; `WAIT_SEQNO` and buffer waits compare against
  the finished seqno. DRM sync objects carry the same fences for in/out synchronisation.
- Bin and render overlap across jobs: while job N renders, job N+1 may bin (but a bin job uses binner memory slots, which are freed
  only when rendering completes; with all slots taken the OOM worker waits).

### 10.6 Validation (security model without an MMU)

Because the GPU can reach all memory, the Linux kernel never runs a list as user space wrote it. A driver that exposes the GPU
to untrusted programs must do the equivalent. The kernel's rules:

**Binning CL.** Copy it into a kernel buffer and parse it packet by packet. Only these packets are accepted: HALT, NOP, FLUSH,
FLUSH_ALL, START_TILE_BINNING, INCREMENT_SEMAPHORE, GL_INDEXED_PRIMITIVE, GL_ARRAY_PRIMITIVE, PRIMITIVE_LIST_FORMAT,
GL_SHADER_STATE, CONFIGURATION_BITS, FLAT_SHADE_FLAGS, POINT_SIZE, LINE_WIDTH, RHT_X_BOUNDARY, DEPTH_OFFSET, CLIP_WINDOW,
VIEWPORT_OFFSET, CLIPPER_XY_SCALING, CLIPPER_Z_SCALING, TILE_BINNING_MODE_CONFIG, and the software packet GEM_HANDLES (254), which is
consumed and not copied. Parsing stops at HALT. A packet that runs past the end, or any other opcode, fails the job. After parsing:
the last byte must be FLUSH, the one before INCREMENT_SEMAPHORE, and there must have been exactly one TILE_BINNING_MODE_CONFIG
followed by START_TILE_BINNING before any draw.

**TILE_BINNING_MODE_CONFIG** is rewritten by the kernel: width and height in tiles must be nonzero, double-buffer and 64-bit colour
are rejected. TSDA size = `align(48 * tiles, 4096)`, must be under 512 KiB. Take a binner slot; TSDA at its start (zeroed), tile
allocation right after the TSDA up to the end of the slot. Flags are forced to auto-initialise TSDA, initial block size 32 and
block size 128 (the user's other flags are kept only if they are MS 4x).

**Draws.** GEM_HANDLES names the index buffer (an index into the job's buffer handle list). For GL_INDEXED_PRIMITIVE: index size
1 or 2 bytes, `offset <= size` and `(size - offset) / index_size >= length`; the packet's address is replaced by the buffer's bus
address plus offset, and its maximum index feeds the attribute check. For GL_ARRAY_PRIMITIVE: `max_index = first + length - 1`,
checked for overflow. Each draw records the largest index used by the current shader state.

**Shader records.** User space passes shader records separately, each preceded by `3 + nattr` u32 buffer indices: fragment,
vertex, coordinate shader buffers, then one buffer per attribute. GL_SHADER_STATE's payload from user space must have only its low
4 bits set (nattr and extended; any other bit fails the job); the kernel ORs in the address of its own copy of the record. Records
are consumed in the order of the GL_SHADER_STATE packets, each copied to the next 16-byte-aligned position, and there may be no
more GL_SHADER_STATE packets than `shader_rec_count`. A draw before any GL_SHADER_STATE fails. Then:

- The FS, VS and CS buffers must be validated shader buffers (created by CREATE_SHADER_BO) and the user's code offsets must be 0;
  the kernel writes `bo_bus_address + shader_offset` (see 11.9).
- The record's FS single-threaded flag must match the validated shader (threaded shaders must have the flag clear; unthreaded ones
  set). VS and CS must not be threaded shaders.
- Uniform streams follow in the uniforms buffer in FS, VS, CS order. For each shader: as many texture buffer indices (u32) as the
  validator counted texture samples, then the uniform data (`uniforms_size` bytes). The kernel copies the data, rewrites every
  texture parameter P0 with the texture buffer's address (checking the access, below), writes the stream's address into the
  record, and writes the stream address into each uniforms-address reset slot the validator recorded.
- For each attribute: `offset + size_minus_1 + 1 <= bo_size`; with a nonzero stride, `(bo_size - offset - attr_size) / stride >=
  max_index`. The kernel writes the buffer's bus address plus offset into the attribute record.

**Texture accesses.** For each texture sample (P0..P3 configuration uniforms):

- A direct access (UBO-style: a single S write of an address) is checked as `p0 <= bo_size - 4` and the clamp uniform `p1 <=
  bo_size - p0 - 4`.
- Otherwise decode P0/P1 (and P2/P3 if the sample used them, section 11.7): width or height 0 means 2048; type = P0 bits 7:4 plus P1
  bit 31 as bit 4. Bytes per pixel: 4 for RGBA8888, RGBX8888, RGBA32R; 2 for RGBA4444, RGBA5551, RGB565, LUMALPHA, S16F, S16; 1 for
  LUMINANCE, ALPHA, S8; ETC1 counts as 8 bytes per 4x4 block on `ceil(w / 4) x ceil(h / 4)`. BW1, A4, A1, RGBA64 and YUV422R are
  rejected. Cube maps need a cube stride parameter (P2 or P3 of type 1), at most once.
- Level layout: RGBA32R is raster, otherwise each level is LT or T as in section 9. The base level (P0 offset) must fit: `offset +
  5 * cube_stride + level0_size <= bo_size` (the 5 covers the last cube face). Each mip level 1..levels is located below the base
  and must not underflow the buffer.

**Render setup.** The six surfaces of the submit (colour read, colour write, Z/stencil read, Z/stencil write, MSAA colour write,
MSAA Z/stencil write) are checked: 16-byte aligned offsets (load/store and MSAA surfaces); Z/stencil surfaces 4 bytes per pixel
with the format field 0; colour surfaces BGR565 dithered or not (2 bytes) or RGBA8888 (4 bytes); tiling raster, T or LT; width and
height at most 4096; a Z/stencil write may not be full-resolution; a full-resolution surface carries no load/store bits; MSAA
surfaces carry neither bits nor flags; only the buffer, tiling and format fields may be set in load/store bits; surface size (per
the layout rules, or `16384 * (ceil(width / 32) * max_y_tile + max_x_tile)` for full-res) must fit in the buffer. The tile range
needs `min <= max` in both directions and, with a BCL, `max_x_tile <= bin_tiles_x` and `max_y_tile <= bin_tiles_y` (the kernel
compares with `>`, so one tile past the binned area is accepted). At least one of the four write surfaces must be present.

### 10.7 Job memory layout (Linux)

The kernel copies a job into one contiguous buffer: the BCL at offset 0, the shader records at `align(bcl_size, 16)`, then the
uniform streams; the generated RCL goes in its own buffer. The original user buffers stay referenced until the job completes.
Mesa throttles itself to five jobs in flight.

---

## 11. Rendering and compute state

### 11.1 Pipeline summary

For each draw call the hardware:

1. Fetches vertex attributes (VCD) into the VPM, using the shader record's attribute records and the coordinate shader's attribute
   select bits.
2. Runs the **coordinate shader** (CS) during binning to produce clip-space and screen-space positions, clips (if enabled), culls,
   and bins the primitive.
3. During rendering, for each tile, refetches the vertices of the binned primitives and runs the **vertex shader** (VS) to produce
   screen position and varyings.
4. Rasterises, interpolates varyings (as plane coefficients), runs early Z, then the **fragment shader** (FS), which writes
   stencil setup, Z and colour to the TLB.

Shaders are QPU programs. Fragment shaders may run with two threads per QPU (single-threaded flag clear) and must then use only half
the registers (11.8).

### 11.2 Shader record

GL_SHADER_STATE points to a 16-byte aligned record. Layout (byte offsets; full field tables in
[VideoCoreIV.Packets.md](VideoCoreIV.Packets.md)):

| Bytes | Field |
|-------|-------|
| 0-1 | flags: bit 0 FS single-threaded, bit 1 point size included in shaded vertex data, bit 2 enable clipping, bit 3 shaded clip coordinates (NV records only) |
| 2 | FS number of uniforms (unused by hardware; write 0) |
| 3 | FS number of varyings (number of 32-bit varying components the FS reads) |
| 4-7 | FS code address |
| 8-11 | FS uniforms address |
| 12-13 | VS number of uniforms (unused) |
| 14 | VS attribute array select bits (bit i = attribute record i is fetched for the VS) |
| 15 | VS total attributes size (bytes of VPM input per vertex) |
| 16-19 | VS code address |
| 20-23 | VS uniforms address (the packet XML wrongly says byte 16) |
| 24-25 | CS number of uniforms (unused) |
| 26 | CS attribute array select bits |
| 27 | CS total attributes size |
| 28-31 | CS code address |
| 32-35 | CS uniforms address |
| 36 + 8i | attribute record i, i = 0..nattr-1 |

Attribute record (8 bytes): bus address of the first element (u32), number of bytes minus 1 (u8), stride in bytes (u8), VS VPM
offset (u8), CS VPM offset (u8). The VCD copies `bytes` raw bytes per vertex from `address + index * stride` to the given byte
offset of the vertex's VPM input; the shader reads 32-bit words (`align(bytes, 4)` per attribute) and converts the format itself.
Mesa lays attributes out consecutively: offset of attribute i = sum of `align(size, 4)` of the live attributes before it, and the
total attributes size is the sum over all.

Extended record (GL_SHADER_STATE bit 3): the record is 100 + 4 * nattr bytes; after eight attribute-record slots (bytes 36..99), one u32
per attribute at byte 100 + 4i extends the stride beyond 255: the kernel takes stride bits 31:8 from that word and bits 7:0 from the
attribute record's 8-bit stride (whether the hardware reads bits 7:0 of the extended word is unverified; write the full stride there and
its low byte in the record). Records always occupy 36 + 8 * nattr bytes in normal form. Mesa reserves 104 + 8 * 32 bytes per draw (a
conservative maximum).

Hardware requirements found by the drivers: at least one attribute must be fetched (Mesa adds a 16-byte dummy attribute if a draw
has none, and the shader must read it: every fetched attribute must be consumed); number of attribute arrays 0 in the packet means 8.

### 11.3 Fixed-function state

**CONFIGURATION_BITS (96)**, three payload bytes:

| Bits | Field | Values |
|------|-------|--------|
| 0 | enable forward-facing primitives | 1 = draw front faces |
| 1 | enable reverse-facing primitives | 1 = draw back faces |
| 2 | clockwise primitives | 1 = clockwise is front |
| 3 | enable depth offset | |
| 4 | antialiased points and lines | |
| 5 | coverage read type | |
| 7:6 | rasteriser oversample mode | 0 none, 1 4x MSAA, 2 16x (only set when the frame is MSAA) |
| 8 | coverage pipe select | |
| 10:9 | coverage update mode | 0 non-zero, 1 odd, 2 OR, 3 zero |
| 11 | coverage read mode (leave) | |
| 14:12 | depth test function | 0 never, 1 less, 2 equal, 3 lequal, 4 greater, 5 notequal, 6 gequal, 7 always |
| 15 | Z updates enable | |
| 16 | early Z enable | |
| 17 | early Z updates enable | |

Mesa: depth test disabled is expressed as function ALWAYS with Z updates off. "Early Z updates enable" (bit 17) is always set, so
the early-Z buffer stays correct for a later draw that uses it. "Early Z enable" (bit 16) is set only when all of these hold: depth test
on with function LESS or LEQUAL (only the less-than direction, because the rendering mode config's early-Z direction bit is fixed at
LT/LE in kernel-built lists); stencil off, or the Z-fail op is KEEP for the front face and (if two-sided) the back face; the fragment
shader does not write depth (Mesa keeps early Z for shaders that discard); and the frame is not MSAA (HW-2905, section 16). The
rasteriser oversample bits are masked off when the frame is not MSAA.

**DEPTH_OFFSET (101)**: factor and units, each the top 16 bits of a float (sign, 8-bit exponent, 7-bit mantissa). Mesa writes
`units * 2` because the hardware's unit is half of GL's for 24-bit depth (unverified reason; the factor 2 is in the code).

**POINT_SIZE (98)**, **LINE_WIDTH (99)**: floats. Point size is used when the shader does not write one. Clamp point size to at
least 0.125 (HW-2726).

**CLIP_WINDOW (102)**: scissor rectangle in pixels, left, bottom, width, height; never zero-sized.

**FLAT_SHADE_FLAGS (97)**: bit i = varying component i is flat-shaded (taken from the provoking vertex).

**RHT_X_BOUNDARY (100)**: for RHT (vector/OpenVG) primitives; not used by GL drivers.

### 11.4 Stencil and TLB writes

Stencil is configured by the fragment shader writing **tlb_stencil_setup** (write address 43) once per thread before writing Z
or colour, with up to three words written in sequence:

| Bits | Field |
|------|-------|
| 31:30 | which faces this word configures: 1 front, 2 back, 3 both |
| 29:28 | write mask code: 0 = mask 0x01, 1 = 0x03, 2 = 0x0f, 3 = 0xff (when the mask is not one of these, a separate mask word is written) |
| 27:25 | Z-fail op |
| 24:22 | Z-pass op |
| 21:19 | stencil-fail op |
| 18:16 | stencil function (compare function codes as for depth) |
| 15:8 | reference value |
| 7:0 | value mask |

Stencil ops: 0 zero, 1 keep, 2 replace, 3 increment (saturate), 4 decrement (saturate), 5 invert, 6 increment wrap, 7 decrement wrap.
When the write mask is not one of the four codes, Mesa leaves bits 29:28 at 0 and writes a third, full write-mask word holding the
front mask in bits 7:0 and the back mask in bits 15:8 (remaining bits written as 0; their meaning is unverified). Mesa sends: when
two-sided stencil is off, one word with faces = 3 (both); when it is on, a front word (faces = 1) and a back word (faces = 2), even
if they are equal; then the write-mask word if the front or the back mask has no code. The reference value is inserted into bits
15:8 when the uniforms are built, so it can change without recompiling.

Z: write `ftoi(z * 0xffffff)` (24-bit) to **tlb_z** (44). If the FS does not write Z, it must still write the interpolated Z
payload from register B15 to tlb_z when depth testing is on (Mesa always writes tlb_z for fragment shaders that use depth or
stencil; unverified whether required otherwise).

Colour: write the packed pixel (RGBA8888 in the render target's channel order, usually by the MUL unit's 8888 pack) to
**tlb_color_all** (46), or per-sample with **tlb_color_ms** (45) four times for MSAA. The TLB converts to 565 on store. Reading the
destination colour (blending done in the shader) uses the COLOR_LOAD signal (8): the result arrives in r4.

Fragment shaders end with SCOREBOARD_UNLOCK on the last instruction (or the PROG_END handles it, see 11.8), and must wait for the
scoreboard (WAIT_FOR_SCOREBOARD, or implicitly on first TLB access) before the first TLB access.

### 11.5 Shader inputs and outputs

**Vertex and coordinate shaders** read attributes from the VPM and write results to the VPM:

- VPM read setup (write to vr_setup, A-side address 49): `0x00001a00 | (count & 0xf) << 20 | word_offset` reads up to 16 words of
  32 bits, horizontal, stride 1. Each subsequent read of the `vpm` read address (48) returns the next word. Mesa issues one setup per
  16 words. Bit layout from the Broadcom documentation, as cited in the sources (unverified): NUM bits 23:20 (0 means 16), STRIDE
  17:12, HORIZ bit 11, LANED bit 10, SIZE bits 9:8 (2 = 32-bit), ADDR bits 7:0.
- VPM write setup (vw_setup, B-side address 49): Mesa writes `0x00001a00` once at the start (horizontal 32-bit, stride 1, address 0);
  each write to `vpm` (48) stores the next word.
- **Coordinate shader output** per vertex, in order: clip-space Xc, Yc, Zc, Wc (floats); screen X and Y packed as two 16-bit
  integers in one word (Xs in the low half, Ys in the high half, each `ftoi(clip * viewport_scale * 16 / Wc)`, i.e. 12.4 fixed
  point relative to the viewport centre); Zs (float, `Zc / Wc * z_scale + z_offset`); 1/Wc; then the point size if the record's
  flag says so.
- **Vertex shader output** per vertex: packed Xs|Ys, Zs, 1/Wc, optional point size, then the varying components the FS reads, in
  the order the FS expects (the record's FS varyings count says how many).
- Every attribute word fetched into the VPM must be read by the shader (the simulator enforces it; Mesa reads a dummy word when no
  attribute is used).

**Fragment shaders**:

- Varying component i: read the `vary` read address (35) to get the per-pixel interpolation value, multiply by W (register A15,
  the W payload, actually 1/W perspective factor as given by hardware) and add r5, which the read of vary loads with the plane's
  C coefficient: `result = vary * A15 + r5`. Flat-shaded components are handled by the hardware through FLAT_SHADE_FLAGS. Varyings
  are read in order; every component counted in the record must be read.
- Point sprite coordinates come as two extra varyings first when drawing points, and line coordinate as one extra when drawing
  lines (Mesa reads them before the user varyings; their presence follows the primitive type).
- Fragment coordinates: x_pix (A-side read 41) and y_pix (B-side read 41) give integer pixel coordinates; Z is in B15 (24-bit
  integer, convert with itof and scale by 1/0xffffff) and W in A15.
- Front facing: the rev_flag (B-side read 42) is 0 for front, 1 for back.
- MSAA: ms_flags (A-side read 42) holds the sample coverage mask (unverified bit layout; Mesa reads it as the sample mask).

**Uniforms.** Each read of the `unif` read address (32) returns the next 32-bit word of the shader's uniform stream (the same value in
every lane). The stream address comes from the shader record; writing `uniforms_addr` (40) restarts it at a new address (used to
loop back in branching shaders, section 11.9). Texture configuration words are consumed from the same stream by TMU writes.

### 11.6 Special function unit

Write the operand to sfu_recip (52), sfu_recipsqrt (53), sfu_exp (54, 2^x) or sfu_log (55, log2 x); the result appears in r4 after
two further instructions (read r4 no earlier than the third instruction after the write). r4 cannot be written by ALU ops.

### 11.7 Texture unit

Each slice has TMU0 and TMU1. Mesa's code generator uses only TMU0 (write addresses 56-59, signal LOAD_TMU0); the kernel validator
accepts either unit and tracks each separately; TMU_NOSWAP writes are rejected by the kernel. A sample request:

1. Write the optional coordinates first: tmu0_r (58) for the cube-map third coordinate or the border colour, tmu0_t (57) for T, tmu0_b
   (59) for the LOD bias or explicit LOD.
2. Write tmu0_s (56) last: this submits the request.
3. In a normal (non-direct) request each coordinate write also pulls the next uniform from the stream as configuration: the first
   write of a request takes P0, the second P1, the third P2, the fourth P3. So a 2D sample (T then S) consumes P0 and P1. At most
   four writes per request.
4. Collect the result with the LOAD_TMU0 signal (10) on a later instruction; the result appears in r4 on the next instruction. For
   non-float formats it is one packed RGBA8888 word per pixel; for 16-bit float colour two LOAD_TMU reads are needed per pixel,
   RG1616 first, then BA1616 (from the hardware description quoted in Mesa's scheduler).

FIFO limits: per QPU, the request FIFO (TFREQ) holds 8 coordinate words (only the components written take slots: four (s, t) requests or
eight S-only requests) and the result FIFO (TFRCV) 8 colour slots, i.e. 4 requests' worth of results. A single-threaded shader may have
at most 8 coordinate words and 4 requests outstanding, a threaded shader half of that (4 words, 2 requests), because the FIFO is per QPU
and shared by both threads. Results come back in request order. A threaded shader must thread-switch (THRSW) after issuing texture
requests before collecting them, because the other thread shares the FIFO.

**Direct (general memory) access.** Writing an address to tmu0_s as the first write of a request (no T, R or B write before it)
is a direct memory read: each lane gets the 32-bit word at its bus address, and no configuration uniform is consumed. Mesa uses
this for UBOs, texel fetches and MSAA textures; the kernel requires the address to be formed as `ADD(clamped_offset,
uniform_base)` where `clamped_offset = MIN(MAX(x, 0), uniform_limit)` (section 11.9), and treats `uniform_base` as P0 and
`uniform_limit` as P1 when it checks and relocates the access.

**Texture parameters.**

P0 (first configuration word):

| Bits | Field |
|------|-------|
| 31:12 | base address bits 31:12 (level 0 must be 4 KiB aligned) |
| 11:10 | CSWIZ: cache swizzle (Mesa writes 0) |
| 9 | CMMODE: cube map mode |
| 8 | FLIPY: flip Y |
| 7:4 | TYPE bits 3:0 |
| 3:0 | MIPLVLS: number of mip levels below the base (last level index) |

P1:

| Bits | Field |
|------|-------|
| 31 | TYPE bit 4 |
| 30:20 | HEIGHT (0 = 2048) |
| 19 | ETCFLIP: ETC1 flip |
| 18:8 | WIDTH (0 = 2048) |
| 7 | MAGFILT: 0 linear, 1 nearest |
| 6:4 | MINFILT: 0 linear, 1 nearest, 2 nearest-mip-nearest, 3 nearest-mip-linear, 4 linear-mip-nearest, 5 linear-mip-linear |
| 3:2 | WRAP_T: 0 repeat, 1 clamp, 2 mirror, 3 border |
| 1:0 | WRAP_S: same codes |

P2 and P3 (optional, consumed by the third and fourth coordinate writes; bits 31:30 give the type):

| Type (31:30) | Meaning | Fields |
|--------------|---------|--------|
| 0 | ignored | |
| 1 | cube map stride | bits 29:12 the byte stride between faces with its low 12 bits zero (so a multiple of 4 KiB, below 1 GiB), bit 0 BSLOD (disable automatic LOD, use bias as LOD) |
| 2 | child image dimensions | bits 22:12 height, bits 10:0 width |
| 3 | child image offsets | bits 22:12 Y offset, bits 10:0 X offset |

Texture types (P0 TYPE plus P1 bit 31):

| Value | Type | Bytes/pixel | Notes |
|-------|------|-------------|-------|
| 0 | RGBA8888 | 4 | |
| 1 | RGBX8888 | 4 | alpha reads 1 |
| 2 | RGBA4444 | 2 | |
| 3 | RGBA5551 | 2 | |
| 4 | RGB565 | 2 | |
| 5 | LUMINANCE | 1 | |
| 6 | ALPHA | 1 | |
| 7 | LUMALPHA | 2 | |
| 8 | ETC1 | 4x4 block in 8 bytes | |
| 9 | S16F | 2 | 16-bit float, filtering unverified |
| 10 | S8 | 1 | |
| 11 | S16 | 2 | |
| 12 | BW1 | 1 bit | rejected by the kernel |
| 13 | A4 | 4 bits | rejected by the kernel |
| 14 | A1 | 1 bit | rejected by the kernel |
| 15 | RGBA64 | 8 | 16-bit float RGBA; rejected by the kernel |
| 16 | RGBA32R | 4 | raster layout; rejected for sampling by Mesa on the Pi (see below) |
| 17 | YUV422R | 2 | raster YUYV; rejected by the kernel |

The hardware returns RGBA8888 in r4 for 8-bit formats; the shader applies the swizzle. Mesa's format table:

| Gallium format | Texture type | Shader swizzle | Render target |
|----------------|--------------|----------------|---------------|
| R8G8B8A8_UNORM, R8G8B8X8 | RGBA8888 | xyzw | yes (RGBA8888) |
| B8G8R8A8_UNORM, B8G8R8X8 | RGBA8888 | zyxw | yes (RGBA8888, the TLB stores as BGRA) |
| B5G6R5_UNORM | RGB565 | xyz1 | yes (565) |
| ETC1_RGB8 | ETC1 | xyz1 | no |
| S8_UINT_Z24_UNORM, X8Z24 | RGBA8888 | (depth read as the 24 high bits, `value >> 8`, nearest only) | depth buffer |
| B4G4R4A4 | RGBA4444 | yzwx | no |
| A1B5G5R5 | RGBA5551 | | no |
| A8, L8, I8, R8 | ALPHA | per format | no |
| L8A8, R8G8 | LUMALPHA | per format | no |

Only RGBA8888 and BGR565 can be rendered to. The hardware cannot sample raster textures (RGBA32R) correctly on the Pi, so Mesa
copies a linear resource into a T/LT shadow texture before sampling. Limits: 2048x2048 texture size (the kernel accepts up to
4096 for render surfaces), 12 mip levels (2048 = 2^11), 16 samplers per shader stage.

**Texel fetch (txf) and MSAA textures** go through direct access: Mesa computes the address of the texel or sample (using the
layouts of section 9) in the shader and issues an S-only read.

### 11.8 QPU instruction set

Encoding tables: [VideoCoreIV.Qpu.md](VideoCoreIV.Qpu.md). Summary:

**Instruction forms** (selected by the 4-bit signal field, bits 63:60):

| Signal | Form |
|--------|------|
| 0-13 except 13 | ALU instruction with that signal |
| 13 (small immediate) | ALU instruction whose RADDR_B field is a small immediate (mux B selects it) |
| 14 (load immediate) | write a 32-bit immediate (bits 31:0) through both write ports, with conditions and pack |
| 15 (branch) | branch |

**ALU instruction.** One ADD op (bits 28:24) and one MUL op (bits 31:29) execute in parallel. Each takes two operands from muxes:
0-5 = accumulators r0-r5, 6 = the regfile A value read at RADDR_A, 7 = the regfile B value at RADDR_B (or the small immediate).
Only one A and one B register can be read per instruction. The ADD result goes to WADDR_ADD and the MUL result to WADDR_MUL;
with WS = 0, ADD writes regfile A space and MUL regfile B space, with WS = 1 the other way round (addresses 32-63 are I/O
addresses, some differing by file). COND_ADD and COND_MUL make each write conditional per lane on the flags. SF = 1 updates the
flags (Z, N, C per lane) from the ADD result, or from the MUL result if the ADD is a NOP.

**Pack/unpack.** PM = 0: PACK applies to the regfile-A write (16-bit halves, 8-bit lanes, 8888 replicate, optional saturation),
UNPACK applies to the regfile-A read (16a, 16b as float16 to float32 for float ops or sign-extended integer, 8a..8d byte to
0.0..1.0 or integer, 8d_rep replicate). PM = 1: PACK applies to the MUL result (8888, 8a..8d from a 0.0..1.0 float), UNPACK applies to
r4 reads.

**Branch.** Bits 55:52 condition (all/any lanes Z/N/C set/clear, 15 always), bit 51 REL (target relative to PC), bit 50 REG (add
the value of regfile A register RADDR_A), bits 31:0 immediate target in bytes. The branch has three delay slots that always
execute. A relative branch's target is `PC + 4 instructions + imm / 8`: for a branch at instruction index `ip` to reach index
`dest`, encode `imm = (dest - (ip + 4)) * 8`. WADDR_ADD/MUL receive the return address (link), usually NOP (39).

**Load immediate.** Bits 31:0 the value; mode bits 59:57: 0 = the same 32-bit value in all lanes; 1 = per-lane signed 2-bit values,
3 = per-lane unsigned 2-bit values: the 32-bit immediate is split into sixteen 2-bit values, one per SIMD lane (which bits go
to which lane is unverified; no driver in the sources uses these modes).

**NOP.** sig = 1, WADDR_ADD = WADDR_MUL = 39, RADDR_A = RADDR_B = 39, all ops and muxes 0: `0x100009e7_009e7000`.

**Signals with side effects:**

| Signal | Effect |
|--------|--------|
| 2 THREAD_SWITCH | switch to the other thread after the 2 delay slots (threaded FS only) |
| 3 PROG_END | end the program after 2 delay slots |
| 4 WAIT_FOR_SCOREBOARD | wait until this fragment's earlier quads at the same location have finished (before the first TLB access) |
| 5 SCOREBOARD_UNLOCK | release the scoreboard (FS end) |
| 6 LAST_THREAD_SWITCH | the final thread switch of a threaded FS; after it the thread runs to the end without switching |
| 7 COVERAGE_LOAD | load coverage into r4 (rejected by the kernel validator) |
| 8 COLOR_LOAD | load the TLB colour for this pixel into r4 |
| 9 COLOR_LOAD_END | load colour and end (rejected by the kernel validator) |
| 10, 11 LOAD_TMU0/1 | pop a texture result into r4 |
| 12 ALPHA_MASK_LOAD | load the alpha mask into r4 (rejected by the kernel validator) |
| 0 SW_BREAKPOINT | debug break (rejected by the kernel validator) |

**Register access rules** (enforced by Mesa's QPU validator; violating them gives wrong results, and some hang the QPU):

- A physical register (regfile A/B 0-31) written by one instruction cannot be read by the next one (2-cycle register-file
  latency); accumulators can.
- After a write to an SFU address, r4 cannot be read, and nothing may write r4 (SFU, TMU load, colour load), for the next two
  instructions.
- MUL vector rotation (small immediate 48-63) needs both MUL operands in r0-r3; rotate-by-r5 may not follow a write of r5; the
  rotated accumulator may not have been written by the previous instruction.
- After a write to tlb_z, the ms_flags register cannot be read for two instructions.
- At most one access to a peripheral per instruction (TMU, TLB, SFU, VPM, uniforms-address, mutex, varyings and uniform reads count
  as peripherals; the exact grouping follows the validator's check, unverified for corner cases).
- After writing uniforms_addr, wait two instructions before reading the next uniform.
- TMU_NOSWAP must be written at least three instructions before the first TMU coordinate write.
- The first two instructions must not perform an access that implicitly waits on the scoreboard (TLB access).
- The last three instructions (PROG_END and its delay slots) must not access the VPM, varyings or uniforms, nor read or write
  register 14 of either file, and PROG_END itself must not write a physical register. The very last instruction must not write
  tlb_z.
- Threading: no THREAD_SWITCH while the scoreboard is locked, none after LAST_THREAD_SWITCH, none within the two delay slots of
  another; texture results requested before a switch must be collected after it, in order.
- A threaded fragment shader may use only registers 0-15 of regfile A and B (the two threads split the files); accumulators and
  flags are lost across a thread switch.
- The final thread switch of a threaded shader must use LAST_THREAD_SWITCH (needed by the BCM2708 B0 silicon in all Pi boards).

**Latencies.** Register file write to read: 2 instructions. SFU: result in r4 three instructions after the write. Branch: 3
delay slots. TMU: unbounded; the LOAD_TMU signal stalls until the result arrives.

### 11.9 Shader validation (kernel)

User space uploads shader code with CREATE_SHADER_BO; the kernel validates it once and marks the buffer read-only. The rules:

- Size a multiple of 8. Parse 64-bit instructions until PROG_END, followed by exactly the two delay slots: the program must end
  with them inside the buffer.
- Signals SW_BREAKPOINT, COVERAGE_LOAD, COLOR_LOAD_END and ALPHA_MASK_LOAD are rejected.
- Write addresses HOST_INT (38), TMU_NOSWAP (36), TLB_ALPHA_MASK (47), MUTEX_RELEASE (51) and VPM_ADDR (50, the VPM DMA trigger)
  are rejected. VPM data and setup writes (48, 49), TLB writes and stencil setup are allowed: they touch no main memory. Reads are
  not restricted beyond the uniform rules below.
- Branches must be relative, not register-based, with a target that is 8-byte aligned and inside the program (before PROG_END's
  last delay slot), and the instruction after its delay slots must also lie inside. A branch may not sit in another branch's
  delay slots, nor within three instructions after a thread switch, and it must not write a register (both write addresses 39).
  Each branch target and each post-delay-slot instruction starts a new basic block for the other checks. If a backward branch
  (a loop) is not followed by a uniform-stream reset before the end of the program, the kernel appends one extra uniform slot to
  the stream and fills it with the stream's base address.
- Texture accesses are tracked per TMU: each non-direct TMU write consumes one uniform (P0..P3); the S write ends the sample. An
  S write that is the first write of a sample is a direct access and consumes no configuration uniform. At most four writes per
  sample. The kernel records each sample (direct or not, and how many parameters) so that it can check
  and relocate the texture at submit time (10.6).
- A direct access must write to tmu0_s/tmu1_s the result of `ADD(r, uniform)` where `r` was produced by `MIN(MAX(x, small immediate
  0), uniform)` in the preceding instructions (tracking which registers hold a clamped value, and invalidating them on any other
  write, and for accumulators across a thread switch). The final ADD must be on the ADD unit (not MUL), take the clamped register as its
  first (A) input and a uniform as its second (B) input, and use no small immediate. The clamp is an unconditional ADD-unit MAX with the
  small immediate 0 as one operand, followed by an unconditional ADD-unit MIN whose first input is that MAX result and whose second
  input is a uniform. An instruction may not set up a texture on both the ADD and the MUL write. The two uniforms become the texture
  parameters P0 (base offset, the ADD's uniform) and P1 (limit, the MIN's uniform) checked at submit.
- A basic block entered by a branch must reset the uniform stream before reading a uniform or setting up a texture: an
  unconditional ADD (signal none, scoreboard unlock, colour load or TMU load; no regfile-A pack) writing uniforms_addr through the
  regfile-A side (a B-side write, i.e. a relative change, is rejected). Its first operand must be a register (regfile A, regfile B
  or r0-r3) last written by an unconditional, unpacked load-immediate of `uniforms_size + 4`, where `uniforms_size` is the byte
  count of uniforms read so far; its second operand must be a uniform read. The kernel later stores the stream's base address in
  that uniform slot, so the reset points back into validated uniforms.
- In a non-direct texture setup write, the same instruction may not also read a uniform; a direct access may not use a small
  immediate.
- Threaded shaders (any THREAD_SWITCH) may use only the lower 16 registers of each file; a thread switch must be at least three
  instructions after the previous one; the record's single-threaded flag must agree (10.6).
- The kernel counts uniforms read (uniforms_size) and the number of texture samples to know how many texture handles precede the
  stream.

**Placement.** The kernel copies the code to offset `((++counter % 4) * 256)` inside a shader buffer large enough for it, zeroes the
rest, and adds that offset to the addresses it writes in shader records. Spreading code across the four 256-byte offsets avoids the
QPU instruction-cache livelock described as GFXH-16 (section 16). Shader buffers cannot be mapped writable and cannot be exported.

### 11.10 Compute and user programs

The hardware can run "user" QPU programs through the SRQ registers (section 5), but the sources contain no driver for them and
the Linux driver exposes none. Mesa's vc4 driver supports only graphics (OpenGL ES 2.0 class).

---

## 12. Display

Not part of V3D. The display engine of these SoCs (HVS compositor, pixel valves, HDMI, DSI, DPI, VEC composite video and the TXP
writeback) is documented in [Vc4Display.md](Vc4Display.md). The only interaction is buffer sharing: V3D renders into contiguous
buffers (raster or T-format, `DRM_FORMAT_MOD_BROADCOM_VC4_T_TILED`) that the HVS scans out.

---

## 13. Video and other engines

The VideoCore IV's video codec (H.264), ISP and camera blocks are run by the VideoCore firmware and reached through VCHIQ/MMAL,
not through V3D; they are outside this document.

---

## 14. Interrupts

One interrupt line (section 4). Sources in INTCTL/INTENA/INTDIS (section 5): FRDONE (bit 0), FLDONE (bit 1), OUTOMEM (bit 2),
SPILLUSE (bit 3, never enabled).

**Enable** (after power-up or reset):

1. `mask = FLDONE | FRDONE`, plus OUTOMEM if the binner pool has been allocated.
2. INTCTL = mask (clear anything stale), INTDIS = ~mask, INTENA = mask.

**Disable:** INTDIS = 0xffffffff, then INTCTL = 0xffffffff. Wait for a running handler and the OOM worker to finish.

**Handler order:**

1. `status = INTCTL`; write `status` back to INTCTL to acknowledge.
2. If OUTOMEM: write INTDIS = OUTOMEM (the bit stays asserted until new memory is supplied, so it must be masked) and defer to a
   worker that may sleep.
3. If FLDONE: the current bin job finished. Move it to the render queue; if no render job is running, start it (section 10.2);
   then start the next bin job if one is queued and its performance monitor matches the active one.
4. If FRDONE: the current render job finished. Advance the finished seqno, release its binner slots, signal its fence, start the
   next render job, or a bin job that was waiting for a perfmon change.
5. Report "handled" if any of the bits was set.

**Out-of-memory worker:**

1. Take a free 512 KiB slot (the bitmap); if none is free, wait for one (Linux waits for render completions, up to about 500 ms,
   then logs an error).
2. The previous overflow slot is now owned by the job currently binning (freed when it renders); if no job is binning, by the last
   job queued for render; if none exists, free it at once.
3. BPOA = pool base + slot * 512 KiB; BPOS = 512 KiB.
4. INTCTL = OUTOMEM (clear), INTENA = OUTOMEM (re-enable).

---

## 15. Power, clocks, thermal, reset

### Clock

The V3D clock is set by the firmware on the Pi (clock id 5) and by `mipipll` channel 2 on Cygnus. The sources set no rate; the
firmware's default applies (250 MHz on BCM2835/6, 300 MHz on BCM2837 (unverified, from board documentation)). There is no DVFS
in the driver; the firmware may scale it with its own turbo logic. No thermal sensor belongs to V3D.

### Power domain through the PM block (non-firmware path)

PM registers (base 0x7e100000) are written with the password 0x5a000000 in bits 31:24 OR'ed into every write. The V3D domain is
in PM_GRAFX (offset 0x10c):

| Bit(s) | Name | Meaning |
|--------|------|---------|
| 14:13 | INRUSH | inrush current limit: 0 = 3.5 mA, 1 = 5 mA, 2 = 10 mA, 3 = 20 mA |
| 12 | ENAB | defined in the sources but never written for GRAFX (unverified meaning) |
| 6 | V3DRSTN | V3D reset, active low: 1 = out of reset |
| 5 | ISFUNC | isolation removed: domain functional |
| 4 | MRDONE | memory repair done |
| 3 | MEMREP | start memory repair |
| 2 | ISPOW | power isolation removed |
| 1 | POWOK | power good |
| 0 | POWUP | power switch on |

GRAFX power-on:

1. If POWUP is set, the domain is already on (the firmware left it on): do nothing.
2. For INRUSH = 0, 1, 2, 3 in turn: read-modify-write PM_GRAFX with the new INRUSH and POWUP set, and poll POWOK for up to 3 µs.
   The intent is to start at the lowest current and raise it only as needed, because too much current at once can keep POWOK
   from ever setting. Note that Linux does not leave the loop early: it always steps through all four settings and judges
   success by the poll after the last one (20 mA). If POWOK is not set, clear POWUP and INRUSH and fail.
3. Set ISPOW.
4. Set MEMREP; poll MRDONE for up to 1 µs (if not set: clear ISPOW, clear POWUP and INRUSH, fail).
5. Set ISFUNC.

Every PM write is a read-modify-write of the register with 0x5a000000 OR'ed in. GRAFX power-off: clear ISFUNC (functional
isolation on), then ISPOW (electrical isolation on), then POWUP (power switches open).

V3D sub-domain on (after GRAFX):

1. Enable the V3D clock, wait 1 µs, disable it (lets the reset propagate).
2. Set V3DRSTN in PM_GRAFX.
3. Enable the V3D clock.
4. ASB master bridge (ASB base 0x7e00a000, ASB_V3D_M_CTRL at 0x0c): clear bit 0 (REQ_STOP, written with the 0x5a000000 password)
   and poll bit 1 (ACK) clear for up to 100 µs.
5. Same for the slave bridge, ASB_V3D_S_CTRL at 0x08.

V3D sub-domain off: set REQ_STOP in ASB_V3D_S_CTRL and wait for ACK, then the same for ASB_V3D_M_CTRL, disable the clock, clear
V3DRSTN.

**Reset** of V3D = V3D sub-domain off, then on. The reset status reads as asserted when V3DRSTN is 0. The ASB block's BRDG_ID
register (offset 0x20) reads 0x62726467 (`"brdg"`), which identifies the bridge block.

### Power domain through the firmware (Raspberry Pi)

Mailbox tag SET_DOMAIN_STATE (0x00038030) with firmware domain 11 (DT index 10 plus one) and state 1 (on) or 0 (off). The firmware
performs the sequence above. The reset line `<&pm BCM2835_RESET_V3D>` is still the PM block's (the firmware path and the PM reset
coexist on Pi device trees).

### Runtime power management

Linux suspends V3D 40 ms after the last job (autosuspend). Suspend: disable interrupts, disable the clock (the firmware power
domain is switched by the generic power-domain code). Resume: enable the clock, VPMBASE = 0, enable interrupts.

### Hang detection and recovery

1. When a job is submitted, arm a 100 ms timer.
2. On expiry, if no bin or render job is queued, stop watching. Otherwise read CT0CA and CT1CA. If the binning thread's address
   changed since the last check (while a bin job is active) or the rendering thread's did (while a render job is active), record
   the new values, forget any earlier cache clear, and re-arm.
3. If neither moved: the first time, apply the GFXH-16 workaround: SLCACTL = 0x00000f0f (clear ICC and UCC) and re-arm.
4. If still stuck on the next expiry, the GPU is hung. Make sure the block stays powered, capture the hang state (CT0CA/EA,
   CT1CA/EA, CT0CS, CT1CS, CT0RA0, CT1RA0, BPCA, BPCS, BPOA, BPOS, VPMBASE, DBGE, FDBGO, FDBGB, FDBGR, FDBGS, ERRSTAT, plus the
   job's buffers) for debugging, then reset (from a context that may sleep):
   1. disable interrupts (section 14);
   2. if a reset line exists: reset V3D (V3D sub-domain off, then on, above), then VPMBASE = 0. Without a reset line (Cygnus) the
      GPU is not reset at all; only the software state below is recovered;
   3. enable interrupts (section 14);
   4. the bin job in progress (if any) is stopped (its perfmon is stopped without capturing values) and moved to the back of the
      bin queue, so it will be submitted again; the next bin job is started;
   5. the render job in progress (if any) is retired exactly as if FRDONE had arrived: finished seqno advanced, binner slots
      freed, fence signalled (no error status is set on the fence), next render job started;
   6. re-arm the timer.

---

## 16. Quirks and workarounds

| Id | Condition | Workaround |
|----|-----------|------------|
| HW-2116 | the binner's state counter wraps incorrectly after many draws in one job | end the job (flush) before 0x1ef0 (7920) draw calls |
| GFXH-515 / SW-5891 | array (non-indexed) draws are emitted internally with 16-bit indices | keep `first + count <= 65535`; split larger draws and rebase the attribute addresses to the new first vertex |
| (Mesa) | a LINE_LOOP of exactly 2 vertices draws nothing | draw it as LINES, twice (forward and back) |
| HW-2726 | points of size 0 break the pipeline | clamp the point size to at least 0.125 |
| HW-2905 | a full-resolution load corrupts early-Z state | disable early Z whenever the frame is MSAA |
| GFXH-16 | the QPU instruction and uniform caches can livelock when many QPUs fetch the same lines | place each shader at one of four 256-byte offsets (11.9); on a stall, clear ICC and UCC (SLCACTL = 0x0f0f) before declaring a hang; do not clear ICC/UCC before render jobs |
| (hardware) | CLIP_WINDOW of zero width or height | hangs the binner: emit at least 1x1 |
| (hardware) | binner pool crossing a 256 MiB boundary | pointers are 28-bit inside the TSDA's 256 MiB window: keep the whole pool inside one window |
| (hardware) | rasteriser oversample bits in CONFIGURATION_BITS with a non-MSAA frame | mask them out unless the frame is MSAA |
| (simulator, observed by Mesa) | draws with no attributes | fetch a 16-byte dummy attribute and read it in the shader |
| (Mesa) | job memory | flush a job once its referenced buffers exceed 128 MiB |
| (BCM2708 B0) | threaded fragment shaders | the last thread switch must be LAST_THREAD_SWITCH |
| (hardware) | raster (RGBA32R) texture sampling | broken on the Pi: copy to a T/LT shadow texture |
| (hardware) | clearing a 565 colour buffer | pack the clear colour as RGBA8888 anyway (the hardware converts on store) and write the same value in both clear words; pack Z as Z24 with stencil in the separate byte |
| (source discrepancy) | CLIPPER_Z_SCALING opcode | 106 in both drivers; the Broadcom documentation says 105 (which is CLIPPER_XY_SCALING) |

---

## 17. Kernel-to-user interface (Linux `vc4`)

For reference when designing our own interface. Ioctls are DRM driver ioctls at `DRM_COMMAND_BASE + n`, all read/write:

| n | Ioctl | Argument |
|---|-------|----------|
| 0x00 | SUBMIT_CL | `drm_vc4_submit_cl` |
| 0x01 | WAIT_SEQNO | {u64 seqno, u64 timeout_ns}; on timeout the kernel writes the remaining time back |
| 0x02 | WAIT_BO | {u32 handle, u32 pad, u64 timeout_ns} |
| 0x03 | CREATE_BO | {u32 size, u32 flags (0), u32 handle (out), u32 pad} |
| 0x04 | MMAP_BO | {u32 handle, u32 flags (0), u64 offset (out, fake mmap offset)} |
| 0x05 | CREATE_SHADER_BO | {u32 size, u32 flags (0), u64 data pointer, u32 handle (out), u32 pad (0)} |
| 0x06 | GET_HANG_STATE | `drm_vc4_get_hang_state` (root only) |
| 0x07 | GET_PARAM | {u32 param, u32 pad, u64 value (out)} |
| 0x08 | SET_TILING | {u32 handle, u32 flags (0), u64 modifier: linear or VC4 T-tiled} |
| 0x09 | GET_TILING | same, modifier out |
| 0x0a | LABEL_BO | {u32 handle, u32 len, u64 name pointer} (debug name for memory statistics) |
| 0x0b | GEM_MADVISE | {u32 handle, u32 madv, u32 retained (out), u32 pad} |
| 0x0c | PERFMON_CREATE | {u32 id (out), u32 ncounters (1..16), u8 events[16]} |
| 0x0d | PERFMON_DESTROY | {u32 id} |
| 0x0e | PERFMON_GET_VALUES | {u32 id, u64 pointer to ncounters u64 values} |

**drm_vc4_submit_cl** (in order): u64 pointers bin_cl, shader_rec, uniforms, bo_handles; u32 bin_cl_size, shader_rec_size,
shader_rec_count, uniforms_size, bo_handle_count; u16 width, height (pixels); u8 min_x_tile, min_y_tile, max_x_tile, max_y_tile;
six surfaces (color_read, color_write, zs_read, zs_write, msaa_color_write, msaa_zs_write), each {u32 hindex (index into
bo_handles, or 0xffffffff if absent), u32 offset, u16 bits, u16 flags (bit 0 READ_IS_FULL_RES)}. For color_write, `bits` is the
TILE_RENDERING_MODE_CONFIG flag word (payload bytes 8-9: memory format, colour format, 4x MSAA, decimate 4x only) and flags must
be 0; for color_read, zs_read and zs_write it is the low 16 bits of a load/store general packet (buffer, tiling, pixel format
only); for the MSAA surfaces both bits and flags must be 0. Then u32 clear_color[2]; u32 clear_z; u8 clear_s (plus 24 pad bits); u32 flags;
u64 seqno (out); u32 perfmonid (0 = none); u32 in_sync, out_sync (syncobj handles, 0 = none); u32 pad2.

Submit flags: bit 0 USE_CLEAR_COLOR, bit 1 FIXED_RCL_ORDER, bit 2 RCL_ORDER_INCREASING_X, bit 3 RCL_ORDER_INCREASING_Y.

**drm_vc4_get_hang_state**: u64 pointer to an array of {u32 handle, u32 paddr, u32 size, u32 pad}; u32 bo_count (in: array capacity,
out: needed); u32 start_bin, start_render; the registers CT0CA, CT0EA, CT1CA, CT1EA, CT0CS, CT1CS, CT0RA0, CT1RA0, BPCA, BPCS, BPOA,
BPOS, VPMBASE, DBGE, FDBGO, FDBGB, FDBGR, FDBGS, ERRSTAT; u32 pad[16].

**GET_PARAM ids:** 0 V3D_IDENT0, 1 V3D_IDENT1, 2 V3D_IDENT2 (register values); 3 SUPPORTS_BRANCHES, 4 SUPPORTS_ETC1, 5
SUPPORTS_THREADED_FS, 6 SUPPORTS_FIXED_RCL_ORDER, 7 SUPPORTS_MADVISE, 8 SUPPORTS_PERFMON (always 1). Unknown ids give -EINVAL.

**Madvise values:** 0 WILLNEED, 1 DONTNEED; internally 2 purged, 3 not supported (e.g. shader, imported and kernel buffers).
`retained` reports whether the pages still exist.

**Performance counter events** (values written to PCTRS):

| Id | Event |
|----|-------|
| 0 | FEP valid primitives that produced no rendered pixels |
| 1 | FEP valid primitives that rendered |
| 2 | FEP early-Z/near/far clipped quads |
| 3 | FEP valid quads |
| 4 | TLB quads with no pixels passing the stencil test |
| 5 | TLB quads with no pixels passing Z and stencil |
| 6 | TLB quads with any pixel passing Z and stencil |
| 7 | TLB quads with all pixels having zero coverage |
| 8 | TLB quads with any pixel having non-zero coverage |
| 9 | TLB quads with valid pixels written to the colour buffer |
| 10 | PLB primitives discarded as outside the viewport |
| 11 | PLB primitives that needed clipping |
| 12 | PSE primitives discarded as reversed |
| 13 | QPU total idle clock cycles |
| 14 | QPU cycles vertex/coordinate shading |
| 15 | QPU cycles fragment shading |
| 16 | QPU cycles executing valid instructions |
| 17 | QPU cycles stalled waiting for TMUs |
| 18 | QPU cycles stalled waiting for the scoreboard |
| 19 | QPU cycles stalled waiting for varyings |
| 20 | QPU instruction cache hits |
| 21 | QPU instruction cache misses |
| 22 | QPU uniform cache hits |
| 23 | QPU uniform cache misses |
| 24 | TMU texture quads processed |
| 25 | TMU texture cache misses |
| 26 | VPM cycles the VDW (write DMA) was stalled |
| 27 | VPM cycles the VCD (read DMA) was stalled |
| 28 | L2C cache hits |
| 29 | L2C cache misses |

Perfmon use: start = for each counter i, PCTRS(i) = event; PCTRC = mask; PCTRE = 0x80000000 | mask. Stop = read PCTR(i) and add
to the accumulated value, then PCTRE = 0. Jobs run only while their perfmon (or none) is the active one; a job with a different
perfmon waits until the queue ahead drains.

---

## 18. Implementation checklist

1. **Power and identify.** Bring up the domain (firmware tag or PM sequence) and the clock; read IDENT0 = 0x02443356; decode IDENT1
   and log slices/QPUs/TMUs/VPM size. Test: the value matches on a Pi 1, 2 and 3.
2. **Interrupts.** Enable FLDONE/FRDONE; verify the handler acknowledges by write-back and that INTENA reads back the mask.
3. **Contiguous buffers.** Allocate from CMA-like contiguous memory below the bus window; map write-combined; translate to bus
   addresses. Test: CPU writes, GPU reads through a trivial job (step 5).
4. **Binner pool.** 16 MiB inside one 256 MiB window, 32 slots; OUTOMEM handling.
5. **Clear-only job.** No BCL; an RCL of CLEAR_COLORS, dummy tile, TILE_RENDERING_MODE_CONFIG and per-tile TILE_COORDINATES +
   STORE_MS_TILE_BUFFER(_AND_EOF) for a raster RGBA8888 buffer. Test: FRDONE fires and the buffer holds the colour; check 565 too.
6. **First triangle.** BCL with binning config, START_TILE_BINNING, clip window, configuration bits, viewport packets, a shader
   record (hand-assembled CS/VS/FS: constant colour), GL_ARRAY_PRIMITIVE, INCREMENT_SEMAPHORE, FLUSH. RCL with WAIT_ON_SEMAPHORE
   and BRANCH_TO_SUB_LIST. Test against a CPU-rasterised reference.
7. **Tiled layouts.** Implement LT and T address functions (section 9) with host tests round-tripping images; render to T format
   and sample it.
8. **Textures.** P0/P1 uniforms, TMU sequencing, all supported types, mip chains and cube maps; then the direct-access path.
9. **Depth/stencil and MSAA.** Z/stencil loads and stores, stencil setup words, full-res MSAA stores and resolve.
10. **Validation.** If untrusted programs can submit lists or shaders, implement the checks of 10.6 and 11.9 before exposing the
    device; fuzz them with truncated and bit-flipped lists and shaders.
11. **Hang recovery.** Force a hang (e.g. a shader with an infinite branch loop on a kernel test path) and check the reset path
    resumes the queue.
12. **Perf counters and power management.** Perfmon start/stop, runtime suspend/resume with VPMBASE restore.
13. **Workarounds.** Apply every row of section 16; test the draw-count split (HW-2116), 65535-vertex split and 2-vertex line loop.

---

## 19. Open gaps

- Nothing in this document has been checked on real hardware.
- IDENT2 fields, VPMSZ unit, and the field layouts of CTnCS (beyond the bit positions named), CTnLC, CTnPC, BFC/RFC write
  behaviour, BXCF, the QPU scheduler registers (SQRSV0/1, SQCNTL, SRQPC/UA/UL/CS), VPACNTL, VPMBASE units, DBGE, FDBGO/B/R/S and
  ERRSTAT are not given by the sources (unverified).
- INT_SPILLUSE is never enabled by any driver; its meaning is unverified.
- The encoding of the binner-written tile lists (compressed primitive packets 48/49, block link format) is not in the sources.
- NV_SHADER_STATE (65) and VG_SHADER_STATE (66) records are named but not described; the NV record's "shaded clip coordinates"
  flag is the only known field.
- FLUSH_ALL: it caps the tile lists like FLUSH and writes all state (Mesa), but whether it raises INT_FLDONE is unverified. Whether
  a tile with no store at all would hang is unverified (the kernel never builds one).
- The VPM setup register bit decomposition (NUM/STRIDE/HORIZ/LANED/SIZE/ADDR) comes from a comment citing Broadcom documentation,
  not from code that uses every field (unverified).
- Load-immediate per-lane 2-bit modes: which immediate bits go to which lane is unverified (no driver uses them).
- ms_flags bit layout and the bits above 15 of the stencil write-mask word are unverified.
- The "FS number of uniforms" shader-record field width (16 bits at byte 2 in the XML overlaps the varyings count) is unverified;
  write 0. Whether the hardware uses bits 7:0 of the extended-stride word is unverified.
- User QPU programs (general-purpose compute through SRQ registers) are not covered by any source and are not documented.
- Clock rates per board and DVFS are firmware policy, not covered; the 250/300 MHz values are unverified.
- PM_GRAFX ENAB bit meaning is unverified. The GRAFX inrush loop in Linux does not stop at the first setting that gives POWOK;
  whether stopping early is safe on the hardware is unverified.
- S16F/RGBA64 filtering behaviour is unverified (only the two-read RG1616/BA1616 result format is known). TMU1 is never used by
  Mesa; its behaviour is assumed identical to TMU0.
- Behaviour of reads of the V3D registers while the power domain is off is unverified.
