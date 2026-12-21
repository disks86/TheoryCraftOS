# NVIDIA Turing, Ampere, Ada, Hopper and Blackwell (TU10x and later)

This document describes the NVIDIA GPU families from Turing (2018) onwards as the open drivers drive them: Linux nouveau
(nvkm) and nova-core for the kernel side, and Mesa NVK with its image layout library NIL, its macro engine compiler (MME)
and the NAK shader compiler for user space. It covers what is specific to these generations: chip identification, the
channel and work submission model (runlists, USERD, GPFIFO, doorbells), the host, 3D, compute, inline-to-memory, copy
and NVDEC classes and the methods NVK uses, the version 2 and version 3 page tables, image layouts (GOBs, block linear
tiling, PTE kinds, DRM modifiers) and the Turing macro engine.

Large tables are in companion files generated from the NVIDIA open headers that Mesa ships:

| Companion | Content |
|---|---|
| [TuringAndLater.Commands.md](TuringAndLater.Commands.md) | Host, 3D, compute, inline-to-memory, copy and NVDEC methods: offsets, fields, values |
| [TuringAndLater.Qmd.md](TuringAndLater.Qmd.md) | Compute launch descriptors (QMD) versions 2.2, 3.0, 4.0 and 5.0 bit by bit |
| [TuringAndLater.Descriptors.md](TuringAndLater.Descriptors.md) | Texture headers (versions 1 and 2), samplers, shader program header (SPH v4) |
| [TuringAndLater.Formats.md](TuringAndLater.Formats.md) | Format table: render target, depth and texture encodings, swizzles, capabilities |
| [TuringAndLater.Mmu.md](TuringAndLater.Mmu.md) | Version 2 and version 3 PDE, dual PDE and PTE layouts, PTE kind values |
| [TuringAndLater.Registers.md](TuringAndLater.Registers.md) | Ampere per-runlist registers and channel RAM, fault engine, client and type IDs |

Shared material lives elsewhere and is only referenced here: the GSP-RM firmware interface in [GspRm.md](GspRm.md), the
Falcon and RISC-V microcontrollers in [Falcon.md](Falcon.md), the video BIOS in [VideoBios.md](VideoBios.md), the display
engine in [DisplayEvo.md](DisplayEvo.md), the memory controller and FIFO history in [MemoryAndFifo.md](MemoryAndFifo.md),
the shader instruction sets in [ShaderIsa.md](ShaderIsa.md), Tegra integration in [Tegra.md](Tegra.md), and the earlier
generations in [MaxwellPascal.md](MaxwellPascal.md), [NVE0Kepler.md](NVE0Kepler.md), [NVC0Fermi.md](NVC0Fermi.md),
[NV50Tesla.md](NV50Tesla.md) and [NV30NV40.md](NV30NV40.md). Volta (GV100) shares most of the Turing host and 3D
interfaces; where this document says "Volta and later" the statement also holds for GV100, but GV100 itself is described
in [MaxwellPascal.md](MaxwellPascal.md).

## 1. Scope and identification

### 1.1 Chips

The PCI vendor ID is 0x10de for every chip. The chip is identified from the PMC boot registers in BAR0, not from the PCI
device ID.

| Chipset | Chip | Family (nouveau card type) | SM version | Notes |
|---|---|---|---|---|
| 0x162 | TU102 | Turing (TU100) | 7.5 | |
| 0x164 | TU104 | Turing | 7.5 | |
| 0x166 | TU106 | Turing | 7.5 | |
| 0x167 | TU117 | Turing | 7.5 | GSP falcon handled like TU116 |
| 0x168 | TU116 | Turing | 7.5 | |
| 0x170 | GA100 | Ampere (GA100) | 8.0 | compute only: no graphics engine, no display |
| 0x172 | GA102 | Ampere | 8.6 | |
| 0x173 | GA103 | Ampere | 8.6 | |
| 0x174 | GA104 | Ampere | 8.6 | |
| 0x176 | GA106 | Ampere | 8.6 | |
| 0x177 | GA107 | Ampere | 8.6 | |
| 0x180 | GH100 | Hopper (GH100) | 9.0 | data-centre part; GSP boot through FSP |
| 0x192 | AD102 | Ada (AD100) | 8.9 | |
| 0x193 | AD103 | Ada | 8.9 | |
| 0x194 | AD104 | Ada | 8.9 | |
| 0x196 | AD106 | Ada | 8.9 | |
| 0x197 | AD107 | Ada | 8.9 | |
| 0x1a0 | GB100 | Blackwell (GB10x) | 10.0 | data-centre part |
| 0x1a2 | GB102 | Blackwell (GB10x) | 10.0 | |
| 0x1b2 | GB202 | Blackwell (GB20x) | 12.0 | |
| 0x1b3 | GB203 | Blackwell (GB20x) | 12.0 | |
| 0x1b5 | GB205 | Blackwell (GB20x) | 12.0 | |
| 0x1b6 | GB206 | Blackwell (GB20x) | 12.0 | |
| 0x1b7 | GB207 | Blackwell (GB20x) | 12.0 | |

The SM version is the one NVK and NAK assign from the chipset: 0x1b0 and above 12.0, 0x1a0 and above 10.0, 0x190 and above
8.9, 0x180 and above 9.0, 0x17b 8.7 (Orin, an SoC, see [Tegra.md](Tegra.md)), 0x172 and above 8.6, 0x170 and above 8.0,
0x160 and above 7.5.

### 1.2 Identification registers

**NV_PMC_BOOT_0** (BAR0 0x000000, 32 bits, read only):

| Bits | Field | Meaning |
|---|---|---|
| 28:24 | ARCHITECTURE_0 | low five bits of the architecture |
| 23:20 | IMPLEMENTATION | chip within the architecture |
| 8 | ARCHITECTURE_1 | high bit of the architecture |
| 7:4 | MAJOR_REVISION | |
| 3:0 | MINOR_REVISION | |

nouveau computes `chipset = (BOOT_0 & 0x1ff00000) >> 20` and `chiprev = BOOT_0 & 0xff`, and derives the family from
`chipset & 0x1f0`: 0x160 Turing, 0x170 GA100/Ampere, 0x180 Hopper, 0x190 Ada, 0x1a0 GB10x, 0x1b0 GB20x. A BOOT_0 whose
bits 28:24 are zero belongs to a pre-NV10 chip. BAR0 0x000004 is the endianness register (PMC_BOOT_1); it is read before
anything else to make sure the register space is little endian.

**NV_PMC_BOOT_42** (BAR0 0x000a00, 32 bits, read only), read by nova-core:

| Bits | Field |
|---|---|
| 29:24 | ARCHITECTURE |
| 23:20 | IMPLEMENTATION |
| 19:16 | MAJOR_REVISION |
| 15:12 | MINOR_REVISION |

`chipset = (ARCHITECTURE << 4) | IMPLEMENTATION`. Architecture codes: 0x16 Turing, 0x17 Ampere, 0x18 Hopper, 0x19 Ada,
0x1a GB10x, 0x1b GB20x. nova-core treats a BOOT_0 with ARCHITECTURE_1 = 0 and ARCHITECTURE_0 below 0xc as a pre-Fermi chip.

The PCI device ID only selects a marketing name. Mesa carries NVIDIA's name table (`g_nv_name_released.h`, device ID and
subsystem ID to name) but no device-ID-to-chip mapping is needed or used; a device-ID table is therefore not reproduced here.

### 1.3 Engines per chip

The units present on each chip, as nouveau instantiates them when it drives the chip without GSP-RM (Turing) or the class
of the unit when GSP-RM drives it:

| Chips | Graphics | Copy engines (mask) | NVDEC (mask) | NVENC | Display | Notes |
|---|---|---|---|---|---|---|
| TU102 | yes | 0x1f | 0x1 | 0x1 | yes | SEC2, GSP falcons |
| TU104 | yes | 0x1f | 0x3 | 0x1 | yes | |
| TU106 | yes | 0x1f | 0x7 | 0x1 | yes | |
| TU116, TU117 | yes | 0x1f | 0x1 | 0x1 | yes | different GSP falcon setup (tu116) |
| GA100 | no | 0x3ff | | | no | |
| GA102 to GA107 | yes | 0x1f | 0x3 | | yes | |
| GH100 | from GSP-RM | | | | no display unit listed | runs only under GSP-RM; FSP |
| AD102 to AD107 | from GSP-RM | 0x1f | | | yes | runs only under GSP-RM; SEC2 |
| GB10x | from GSP-RM | | | | no display unit listed | runs only under GSP-RM; FSP |
| GB20x | from GSP-RM | | | | yes | runs only under GSP-RM; FSP |

On GA10x and later the engine set is read from the device information table (section 4.4) and from GSP-RM; nouveau does
not hard-code masks for Ada and Blackwell. Blank cells mean the source does not state the count; read the device
information table.

### 1.4 Driver model: GSP-RM

From Turing on the GPU contains a RISC-V GSP (GPU System Processor) that can run NVIDIA's resource manager firmware
(GSP-RM). With GSP-RM, the firmware owns almost all privileged hardware state: it initialises the memory controller, the
graphics context switching firmware, the runlists, the display and the clocks; the host driver allocates objects by
remote procedure call (see [GspRm.md](GspRm.md)). nouveau supports both models on Turing (TU10x, TU11x) and on GA102 to
GA107, and uses GSP-RM by default (option `NvGspRm`, default true; when the GSP-RM firmware is missing it falls back to
the non-GSP path on those chips). GA100, Ada, Hopper and Blackwell have no non-GSP path in nouveau: their GSP firmware
list has no fallback entry, so without GSP-RM firmware the device is not usable. On GA102 to GA107 without GSP-RM,
nouveau drives the FIFO, copy engines, display and graphics itself (graphics with the `gr/NET_img.bin` firmware, see
section 8). nova-core supports only GSP-RM.

What remains for the host driver on a GSP-RM system, and what this document therefore concentrates on, is everything a
channel's user sees: the usermode doorbell region, USERD, GPFIFO, push buffers, the classes and their methods, the page
table formats (the host driver writes page tables of its own address spaces), image layouts and the macro engine. The
non-GSP register sequences are documented as well (sections 7, 10, 14), because Turing can still be run that way and
because they describe the hardware the firmware programs.

## 2. Sources

| Source | Version | What was taken from it |
|---|---|---|
| Linux `drivers/gpu/drm/nouveau/nvkm` | 7.4-rc7 (21eda3ea) | chip tables, FIFO, runlist, MMU, fault, BAR, interrupt, top and GSP firmware lists |
| Linux `drivers/gpu/drm/nouveau/nvif`, `nouveau_*.c` | same | channel kick, fences, semaphores, user-mode doorbell |
| Linux `drivers/gpu/nova-core` | same | BOOT registers, GFW boot wait, PRAMIN window, TLB flush, VER2/VER3 VA split |
| Linux `include/uapi/drm/nouveau_drm.h` | same | kernel interface used by NVK |
| Mesa `src/nouveau/headers/nvidia` | 27.0.0-devel (3a97c266) | NVIDIA open class and hardware reference headers (all generated tables) |
| Mesa `src/nouveau/nil` | same | GOBs, tiling, image layout, PTE kinds, modifiers, descriptors, format table |
| Mesa `src/nouveau/mme` | same | Turing macro engine encoding and simulator |
| Mesa `src/nouveau/vulkan` | same | NVK state initialisation, draws, dispatch, copies, queries, barriers |
| Mesa `src/nouveau/compiler/nak` | same | QMD filling, shader program header |
| Mesa `src/nouveau/winsys` | same | class selection, channel creation |

The class headers (`cl*.h`) and the hardware reference headers (`hwref/*/dev_*.h`) were published by NVIDIA under the MIT
licence and are the authoritative field definitions. Behaviour stated without a header behind it comes from what the
drivers do and is marked where it was not confirmed by more than one driver.

## 3. Hardware overview

A Turing or later GPU is organised around these blocks, all reached through BAR0 register space (the "PRI" bus):

- **Host (PFIFO, PBDMA, runlists).** Fetches GPFIFO entries and push buffers of channels and delivers methods to engines.
  Each engine group is served by a runlist: a list in memory of channel groups (TSGs) and channels that the scheduler
  time-slices. PBDMA units fetch and decode push buffers; one or two PBDMAs feed each runlist.
- **Engines.** Graphics and compute (GR, one engine holding the 3D, compute, 2D and inline-to-memory classes), copy engines
  (CE, also called LCE; the ones paired with graphics are GRCE), video decode (NVDEC), video encode (NVENC), JPEG (NVJPG,
  Ampere and later), optical flow (OFA, Ampere and later), SEC2 (security falcon) and the GSP.
- **MMU and fault unit.** Per-address-space page tables (version 2 on Turing to Ada, version 3 on Hopper and Blackwell),
  a HUB TLB and per-GPC TLBs, and replayable and non-replayable fault buffers.
- **Frame buffer and L2 (FB, LTC).** Memory controllers, the L2 cache with compression tags and zero-bandwidth clear (ZBC)
  tables.
- **Display** (not on GA100, GH100, GB10x): the window-based display engine, see [DisplayEvo.md](DisplayEvo.md).
- **Microcontrollers.** Falcons (SEC2, PMU, FECS and GPCCS context switch controllers, NVDEC/NVENC) and RISC-V cores (GSP,
  and from Ampere some falcons have a RISC-V option). See [Falcon.md](Falcon.md).

Graphics hardware hierarchy: the GR engine contains GPCs (graphics processing clusters), each with TPCs (texture
processing clusters) of two SMs each (from Volta on, `mp_per_tpc = 2`). The kernel reports the GPC and TPC counts
(section 17). Per-SM occupancy limits that a driver needs for shared memory and register allocation:

| SM | Max warps per SM | Max workgroups per SM | Shared memory configurations (KiB) |
|---|---|---|---|
| 7.5 | 32 | 16 | 32, 64 |
| 8.0, 8.7 | 64 (8.0), 48 (8.7) | 32 (8.0), 16 (8.7) | 0, 8, 16, 32, 64, 100, 132, 164 |
| 8.6 | 48 | 16 | 0, 8, 16, 32, 64, 100 |
| 8.9 | 48 | 24 | 0, 8, 16, 32, 64, 100 |
| 9.0, 10.0 | 64 | 32 | 0, 8, 16, 32, 64, 100, 132, 164, 196, 228 |
| 12.0 | 48 | 24 | 0, 8, 16, 32, 64, 100 |

The maximum shared memory per workgroup is the last entry of the row. The shared memory sizes are those the QMD may select
(section 11.6); 0 KiB configurations leave the whole array as L1 cache.

## 4. Bus resources

### 4.1 PCI BARs

| nvkm name | PCI BAR | Content |
|---|---|---|
| BAR0 (PRI) | BAR0, 32-bit, 16 MiB | registers |
| BAR1 (FB) | next BAR (64-bit, prefetchable) | CPU window into a GPU virtual address space ("BAR1 VM"); used to map buffers for the CPU |
| BAR2 (INST) | next BAR after BAR1 (64-bit) | second window, used by the kernel for instance memory and page tables (BAR2 VM) |

nvkm locates BAR1 and BAR2 by counting: BAR1 follows BAR0, BAR2 follows BAR1, each 64-bit BAR occupying two PCI BAR
slots. The sizes depend on the board and on resizable BAR; nothing in the drivers fixes them. Under GSP-RM the firmware
owns BAR2 and the host driver maps its own BAR1 space through the firmware.

DMA addressing: 47 bits for Turing to Ada, 52 bits for Hopper and later (nova-core). The PCI configuration space is
mirrored in BAR0 as a 4 KiB window: 0x088000-0x088fff on Turing to Ada and 0x092000-0x092fff on Hopper and later
(nova-core).

### 4.2 Fixed BAR0 regions

| Range | Content |
|---|---|
| 0x000000-0x000fff | PMC: boot, interrupt and enable registers |
| 0x001700 | NV_PBUS_BAR0_WINDOW: selects the VRAM area visible through PRAMIN (Turing to Ada) |
| 0x002000-0x003fff | PFIFO (Turing): channel count, runlist and PBDMA control, engine status |
| 0x022700-0x0227ff | device information table (Turing) |
| 0x0224fc, 0x022800- | device information table (Ampere and later) |
| 0x040000-0x05ffff | PBDMA units: stride 0x2000 on Turing, 0x800 on Ampere and later |
| 0x100000- | PFB, MMU, fault and memory controller registers |
| 0x10fd40 | NV_XAL_EP_BAR0_WINDOW: PRAMIN window base on Hopper and Blackwell |
| 0x118000- | PGC6 always-on scratch and BSI registers (GFW boot status, usable FB size) |
| 0x400000- | graphics engine (FECS falcon at 0x409000, GPCCS falcon at 0x41a000) |
| 0x700000-0x7fffff | PRAMIN: 1 MiB window onto VRAM |
| 0x800000- | channel RAM (Turing): one 8-byte entry per channel |
| 0xb80000-0xbbffff | "virtual function" region: fault buffers, TLB invalidation, interrupt tree, usermode |
| 0xbb0000-0xbbffff | usermode region (priv base 0xb80000 + 0x30000, size 0x10000): doorbell and timer |

### 4.3 PRAMIN window

BAR0 0x700000 to 0x7fffff shows 1 MiB of VRAM starting at a 64 KiB aligned base.

- Turing to Ada: **NV_PBUS_BAR0_WINDOW** (0x001700): bits 23:0 BASE = VRAM address >> 16; bits 25:24 TARGET, 0 = video
  memory.
- Hopper: **NV_XAL_EP_BAR0_WINDOW** (0x10fd40): bits 21:0 BASE = VRAM address >> 16.
- Blackwell: the same register with bits 22:0 BASE.

Reading or writing VRAM through PRAMIN: compute `base = address & ~0xffff`; if `base` differs from the current window,
write the window register; access `0x700000 + (address - base)`, which must stay below 0x800000.

### 4.4 Device information table

The table lists the engines, their instance numbers, runlists, interrupt and reset IDs and register bases.

**Turing (and Volta)**: 64 words at BAR0 0x022700 + i * 4. Each word's bits 1:0 give its kind:

| Kind (bits 1:0) | Name | Fields |
|---|---|---|
| 0 | NOT_VALID | skip |
| 1 | DATA | bits 29:26 instance; bits 23:12 register address >> 12 (the engine's PRI base, as `(word & 0x00fff000)`); if bit 2: bits 9:3 MMU fault ID |
| 2 | ENUM | if bit 5: bits 29:26 engine ID; if bit 4: bits 24:21 runlist; if bit 3: bits 19:15 interrupt bit; if bit 2: bits 13:9 reset bit |
| 3 | ENGINE_TYPE | bits 30:2 type |

Bit 31 set means the next word continues the same entry (chained); an entry ends at the first word with bit 31 clear.
Engine types: 0 GR, 1 to 3 CE0 to CE2 (older numbering), 8 MSPDEC, 9 MSPPP, 0xa MSVLD, 0xb MSENC, 0xc VIC, 0xd SEC2,
0xe NVENC (with instance), 0xf NVENC1, 0x10 NVDEC, 0x12 IOCTRL, 0x13 CE (with instance, the Turing numbering), 0x14 GSP,
0x15 NVJPG.

**Ampere and later**: the number of words is `BAR0[0x0224fc] >> 20`; the words start at 0x022800. Bit 31 chains words of
one entry; a first word of zero is an empty slot. Entry layout:

| Word | Bits | Field |
|---|---|---|
| 0 | 29:24 | engine type |
| 0 | 19:16 | instance |
| 0 | 6:0 | MMU fault ID |
| 1 | 23:12 | register base >> 12 (`word & 0x00fff000`) |
| 1 | 4:0 | reset ID |
| 2 | 23:10 | runlist PRI base: `word & 0x00fffc00` is the BAR0 offset of the runlist's register block |
| 2 | 1:0 | engine index within the runlist |

Ampere engine types: 0 GR, 0xd SEC2, 0xe NVENC, 0x10 NVDEC, 0x12 IOCTRL, 0x13 CE, 0x14 GSP, 0x15 NVJPG, 0x16 OFA,
0x17 FLA. The runlist PRI base locates the per-runlist register block (section 10.6).

## 5. Register reference

This section lists the registers a driver touches when it drives the hardware without GSP-RM, grouped by unit. Offsets
are BAR0 byte offsets; all registers are 32 bits wide. "RW" means read/write, "R" read only, "W1C" write one to clear.
The Ampere per-runlist block, the channel RAM and the fault identifiers are generated in full in
[TuringAndLater.Registers.md](TuringAndLater.Registers.md).

### 5.1 PMC

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x000000 | BOOT_0 | R | section 1.2 |
| 0x000004 | BOOT_1 | RW | endianness |
| 0x000100 | INTR(0) | R | stall interrupt sources, one bit per unit (Turing without GSP) |
| 0x000104 | INTR(1) | R | non-stall interrupt sources |
| 0x000160 + 4 * leaf | INTR_EN_SET(leaf) | W | write 1 to enable a source |
| 0x000180 + 4 * leaf | INTR_EN_CLR(leaf) | W | write 1 to disable a source |
| 0x000200 | ENABLE | RW | unit enable (reset) bits; written 0xffffffff at init |
| 0x000204 | ENABLE_PBDMA | RW | PBDMA unit enables; written with the PBDMA mask on Kepler to Volta, not written on Turing |
| 0x000600 | ENABLE (Ampere) | RW | unit enables on GA100 and later, one bit per reset ID; written 0xffffffff at init. Reset a unit: clear its bit, read the register twice, set the bit, read twice |

Turing PMC interrupt bits (stall tree, gp100 layout): 0x04000000 display, 0x00000100 FIFO, 0x00000200 MMU fault,
0x40000000 PRI ring, 0x10000000 bus, 0x08002000 FB, 0x02000000 LTC, 0x01000000 PMU, 0x00200000 GPIO and I2C,
0x00100000 timer, 0x00040000 thermal. Engine bits come from the device information table (interrupt field).

### 5.2 Virtual function region (BAR0 0xb80000)

The region is called "VFN" in nouveau. Offsets relative to 0xb80000:

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| +0x0f40 | BAR1_BLOCK | RW | bit 31 enable; low bits instance block address (encoding (unverified)); BAR1 instance bind |
| +0x0f48 | BAR2_BLOCK | RW | as BAR1_BLOCK for BAR2: `0x80000000 | instance address`; clearing bit 31 disables |
| +0x0f50 | BIND_STATUS | R | bits 1:0 BAR1 bind pending, bits 3:2 BAR2 bind pending; poll until zero after a write |
| +0x1000 + 4 * leaf | INTR_LEAF(leaf) | R/W1C | pending bits of interrupt leaf (8 leaves) |
| +0x1200 + 4 * leaf | INTR_LEAF_EN_SET(leaf) | W | enable |
| +0x1400 + 4 * leaf | INTR_LEAF_EN_CLR(leaf) | W | disable |
| +0x1600 | INTR_TOP | R | bit n set when leaf 2n or 2n+1 has a pending bit |
| +0x1608 | INTR_TOP_EN_SET | W | write 0xf to re-arm the tree |
| +0x1610 | INTR_TOP_EN_CLR | W | write 0xf to disarm the tree |
| +0x3000 + 0x20 * i | FAULT_BUF_LO(i) | RW | fault buffer i (i = 0, 1): bit 0 ADDR_MODE (0 virtual, 1 physical), bits 2:1 physical aperture (0 VRAM, 2 coherent, 3 non-coherent system memory), bit 3 VOL, bits 31:12 address bits 31:12 (section 9.7) |
| +0x3004 + 0x20 * i | FAULT_BUF_HI(i) | RW | address bits 63:32 |
| +0x3008 + 0x20 * i | FAULT_BUF_GET(i) | RW | bits 19:0 consumer index; bit 30 GETPTR_CORRUPTED and bit 31 OVERFLOW, write 1 to clear |
| +0x300c + 0x20 * i | FAULT_BUF_PUT(i) | R | bits 19:0 producer index; bit 30 GETPTR_CORRUPTED, bit 31 OVERFLOW |
| +0x3010 + 0x20 * i | FAULT_BUF_SIZE(i) | RW | bits 19:0 entry count; bit 29 overflow interrupt enable; bit 30 SET_DEFAULT (write 1 to make the hardware load its default entry count into bits 19:0); bit 31 enable |
| +0x3080 | FAULT_ADDR_LO | R | non-buffered fault: bits 1:0 physical aperture (for physical faults), bits 31:12 address bits 31:12 |
| +0x3084 | FAULT_ADDR_HI | R | address bits 63:32 |
| +0x3088 | FAULT_INST_LO | R | bits 31:12 instance block address bits 31:12; bits 11:10 instance aperture (0 VRAM, 2 coherent, 3 non-coherent); bits 8:0 MMU engine ID (nouveau uses bits 7:0) |
| +0x308c | FAULT_INST_HI | R | instance address bits 63:32 |
| +0x3090 | FAULT_INFO1 | R | same layout as fault entry info1 (section 9.7) |
| +0x3094 | FAULT_ACK | W | write 0x80000000 to release the fault registers |
| +0x30a0 | TLB_FLUSH_PDB_LO | RW | page directory base bits 39:8 (`pdb >> 8`) |
| +0x30a4 | TLB_FLUSH_PDB_HI | RW | bits 7:0 = page directory base bits 47:40 |
| +0x30b0 | TLB_FLUSH_CTRL | RW | see below |
| +0x30000 + 0x080 | USERMODE_TIME_LO | R | PTIMER nanoseconds bits 31:0 |
| +0x30000 + 0x084 | USERMODE_TIME_HI | R | PTIMER bits 63:32 |
| +0x30000 + 0x090 | USERMODE_DOORBELL | W | write the channel's work submit token |

**TLB_FLUSH_CTRL** (0xb830b0):

| Bits | Field | Meaning |
|---|---|---|
| 0 | ALL_VA (PAGE_ALL) | invalidate every virtual address of the selected page directory |
| 1 | ALL_PDB | invalidate for every page directory, ignoring PDB_LO/HI |
| 2 | HUBTLB_ONLY | only the HUB TLB, not the GPC TLBs (for BAR1/BAR2 mappings) |
| 8:7 | ACK | 0 none, 1 global (wait for all TLBs, including peers over NVLink), 2 intranode |
| 31 | TRIGGER | write 1 to start; reads 1 until the flush has completed |

The usermode region is exposed to user space as the TURING_USERMODE_A (0xc461) object (AMPERE_USERMODE_A 0xc561,
HOPPER_USERMODE_A 0xc661, BLACKWELL_USERMODE_A 0xc761); a user process may map it to ring doorbells itself. The time
registers must be read high, low, high and retried until both high reads agree.

### 5.3 PFIFO (Turing, without GSP-RM)

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x002004 | PBDMA_CONFIG | R | bits 7:0 number of PBDMA units |
| 0x002008 | CHANNEL_CONFIG | R | number of channels |
| 0x002100 | INTR_0 | R/W1C | FIFO interrupt status (section 14.2) |
| 0x002140 | INTR_EN_0 | RW | FIFO interrupt enable |
| 0x00252c | INTR_BIND_ERROR | R | bits 7:0 bind error code |
| 0x00254c | INTR_SCHED_ERROR | R | bits 7:0 scheduler error code |
| 0x00256c | INTR_CHSW_ERROR | R/W1C | channel switch error; write the read value back |
| 0x0025a0 | INTR_PBDMA_ID | R/W1C | bit i: PBDMA i has an interrupt; write the bit back after handling that PBDMA |
| 0x002390 + 4 * i | PBDMA_MAP(i) | R | runlists served by PBDMA i |
| 0x002630 | RUNLIST_BLOCK | RW | bit r: runlist r is blocked from scheduling |
| 0x002634 | PREEMPT | RW | write 0x01000000 | TSG ID to preempt a TSG; bit 20 (0x100000) reads 1 while pending |
| 0x002638 | RUNLIST_PREEMPT | W | bit r: preempt runlist r |
| 0x002640 + 8 * e | ENGINE_STATUS(e) | R | see below |
| 0x002a00 | INTR_RUNLIST | R/W1C | runlist update completion bits |
| 0x002a04 | INTR_RUNLIST_EN | RW | runlist interrupt enable; set to 0xbfffffff (masked) at init on Kepler to Volta; nouveau does not write it on Turing |
| 0x002a30 | INTR_CTXSW_TIMEOUT | R/W1C | bit e: engine e hit a context switch timeout |
| 0x002b00 + 0x10 * r | RUNLIST_BASE_LO(r) | RW | runlist address bits 31:0; nouveau writes the plain VRAM address and no aperture bits (target encoding (unverified)) |
| 0x002b04 + 0x10 * r | RUNLIST_BASE_HI(r) | RW | address bits 63:32 |
| 0x002b08 + 0x10 * r | RUNLIST_SUBMIT(r) | W | number of entries; writing starts the update |
| 0x002b0c + 0x10 * r | RUNLIST_SUBMIT_INFO(r) | R | bit 15 (0x8000) update pending |
| 0x003080 + 4 * i | PBDMA_STATUS(i) | R | bits 15:13 (mask 0xe000) non-zero while PBDMA i is busy |
| 0x003200 + 4 * e | CTXSW_TIMEOUT_INFO(e) | R | see section 14.2 |
| 0xb65000 | (doorbell enable) | RW | bit 31 must be set for usermode doorbells to work (Turing); the register's name is (unverified) |
| 0x800000 + 8 * chid | CHANNEL_INST(chid) | RW | bit 31 bound; low bits instance block address >> 12; write 0 to unbind |
| 0x800004 + 8 * chid | CHANNEL_CTRL(chid) | RW | write bit 10 (0x400) to enable, bit 11 (0x800) to disable; status bits (unverified) |

**ENGINE_STATUS(e)** (0x002640 + 8 * e):

| Bits | Field |
|---|---|
| 31 | busy |
| 30 | faulted |
| 28 | next ID is a TSG |
| 27:16 | next channel or TSG ID |
| 15 | channel switch in progress |
| 14 | context save in progress |
| 13 | context load in progress |
| 12 | previous ID is a TSG |
| 11:0 | previous (current) channel or TSG ID |

### 5.4 PBDMA

Turing PBDMA i is at 0x040000 + 0x2000 * i; Ampere and later at 0x040000 + 0x800 * i. Offsets within the unit:

| Offset | Name | Use |
|---|---|---|
| +0x0ac | (name (unverified)) | bits 17:16 are set when handling a CTXNOTVALID interrupt |
| +0x0c0 | METHOD0 | faulting method: bits 18:16 subchannel, bits 13:2 method address; write 0x80600008 to replace it by a NOP when acknowledging |
| +0x0c4 | DATA0 | faulting method data |
| +0x108 | INTR_0 | interrupt status (W1C) |
| +0x10c | INTR_EN_0 (Turing) | interrupt enable; written 0xfffffeff at init (everything except bit 8) |
| +0x120 | CHANNEL | bits 11:0 channel being processed |
| +0x12c | TIMEOUT | written 0x000f4240 (1 000 000) at init |
| +0x13c | INTR_MASK_HIGH (unverified name) | bits 0x10000100 cleared at init |
| +0x148 | INTR_1 | high-priority interrupt status (W1C) |
| +0x14c | INTR_EN_1 (Turing) | written 0xffffffff at init |
| +0x15c | STATUS (Ampere) | bits 15:13 non-zero while busy |
| +0x170 | INTR_EN_0 (Ampere) | enable set |
| +0x180 | INTR_EN_1 (Ampere) | enable set |
| +0x190 | INTR_EN_0_CLR (Ampere) | |
| +0x1a0 | INTR_EN_1_CLR (Ampere) | |

PBDMA INTR_0 bits: 0 MEMREQ, 1 MEMACK_TIMEOUT, 2 MEMACK_EXTRA, 3 MEMDAT_TIMEOUT, 4 MEMDAT_EXTRA, 5 MEMFLUSH, 6 MEMOP,
7 LBCONNECT, 8 LBREQ, 9 LBACK_TIMEOUT, 10 LBACK_EXTRA, 11 LBDAT_TIMEOUT, 12 LBDAT_EXTRA, 13 GPFIFO, 14 GPPTR, 15 GPENTRY,
16 GPCRC, 17 PBPTR, 18 PBENTRY, 19 PBCRC, 20 XBARCONNECT, 21 METHOD, 22 METHODCRC, 23 DEVICE, 25 SEMAPHORE, 26 ACQUIRE,
27 PRI, 29 NO_CTXSW_SEG, 30 PBSEG, 31 SIGNATURE. PBDMA INTR_1 bits: 0 HCE_RE_ILLEGAL_OP, 1 HCE_RE_ALIGNB, 2 HCE_PRIV,
3 HCE_ILLEGAL_MTHD, 4 HCE_ILLEGAL_CLASS, 31 CTXNOTVALID.

PBDMA init on Turing: 0x13c &= ~0x10000100; INTR_0 (+0x108) = 0xffffffff; INTR_EN_0 (+0x10c) = 0xfffffeff; INTR_1
(+0x148) = 0xffffffff; INTR_EN_1 (+0x14c) = 0xffffffff; TIMEOUT (+0x12c) = 0x000f4240. On Ampere and later: INTR_0
(+0x108), INTR_1 (+0x148), INTR_0 set-tree (+0x170) and INTR_1 set-tree (+0x180) all = 0xffffffff.

Handling a PBDMA INTR_0 interrupt: read status & enable, METHOD0, DATA0 and CHANNEL (+0x120, masked to the channel-ID
width); if a status bit in 0xc67fe000 (Turing) or 0xc6afe000 (Ampere: bit 23 DEVICE added, bits 20 XBARCONNECT and 22 METHODCRC dropped)
is set, mark the channel as faulted and recover its TSG (section 10.9); write 0x80600008 to METHOD0, then write the status
back to INTR_0. INTR_1 bit 31 (CTXNOTVALID): read the channel from +0x120, fault it, and on Ampere set bits 17:16 of +0x0ac;
then write the status back to INTR_1. Ampere writes any unhandled bits to the enable-clear registers (+0x190, +0x1a0) so they
do not fire again. On Turing, bit 23 (DEVICE) is a software-method trap that nouveau tries to handle before reporting.

### 5.5 Fault unit, BAR and FB registers (Turing without GSP)

| Offset | Name | Use |
|---|---|---|
| 0x100ce0 | VRAM size (name (unverified)) | bits 9:4 magnitude, bits 3:0 scale: `size = magnitude << (scale + 20)` bytes; if bit 30 is set (ECC), usable size is `size / 16 * 15` |
| 0x100ee0 | FAULT_INTR_VECTOR | bits 15:0 interrupt vector of the non-buffered fault |
| 0x100ee4 + 4 * i | FAULT_BUF_INTR_VECTOR(i) | bits 31:16 interrupt vector of fault buffer i |
| 0x001718 | (IFB flush) | read to recover from an IFB fault |
| 0x1fa80c | VPR status | bit 4: VPR (video protected region) is locked and must be scrubbed (Turing, GA10x) |
| 0x100c10 | sysmem flush page | system memory "flush page" address >> 8 (address must fit in 40 bits); written at preinit and init |
| 0x100c80 | MMU control | bits 12:11 and 0 select the big page size: 64 KiB = mask 0x1801 value 0x1001 (Maxwell layout); Volta and later only accept 64 KiB and nouveau does not write it |
| 0x100cc4 | MMU debug control | bits 18:17 = min(debug buffer size >> 16, 2) |
| 0x100cc8 | MMU debug write buffer | address >> 8 of a 4 KiB-aligned buffer the MMU writes debug data to |
| 0x100ccc | MMU debug read buffer | address >> 8 of the read buffer (same size) |
| 0x1fac80, 0x1facc4, 0x1facc8, 0x1faccc | copies | after the writes above, copy 0x100c80, 0x100cc4, 0x100cc8 and 0x100ccc into these registers (Pascal and later; meaning (unverified)) |
| 0x1183a4 | NV_USABLE_FB_SIZE_IN_MB | usable VRAM in MiB (GA102 and later: `size = value << 20`) |
| 0x17e338 | ZBC table index (LTC) | bits 3:0 (Turing) or bits 4:0 (GA102 and later) select the zero-bandwidth-clear table entry |
| 0x17e33c, ... | ZBC colour value words | written after selecting the index (non-GSP only) |

### 5.6 GPU firmware status (PGC6, always on)

| Offset | Name | Use |
|---|---|---|
| 0x1180f8 | NV_PGC6_BSI_SECURE_SCRATCH_14 | bit 26 BOOT_STAGE_3_HANDOFF (set when the boot firmware has handed off) |
| 0x118128 | NV_PGC6_AON_SECURE_SCRATCH_GROUP_05_PRIV_LEVEL_MASK | bit 0 READ_PROTECTION_LEVEL0: 1 when level 0 may read group 05 |
| 0x118234 | NV_PGC6_AON_SECURE_SCRATCH_GROUP_05(0) | bits 7:0 GFW boot progress; 0xff when complete |
| 0x001400 + 4 * i | NV_PBUS_SW_SCRATCH(i) | 64 software scratch registers |
| 0x0200bc | NV_THERM_I2CS_SCRATCH (GH100) | FSP boot status; 0xff when complete |
| 0xad00bc | NV_THERM_I2CS_SCRATCH (GB202) | as above |
| 0x824100 + 4 * i | NVDEC ucode version fuses (16) | |
| 0x824140 + 4 * i | SEC2 ucode version fuses (16) | |
| 0x8241c0 + 4 * i | GSP ucode version fuses (16) | |
| 0x820c04 | NV_FUSE_STATUS_OPT_DISPLAY (GA100 and later; 0x021c04 on Turing) | bit 0 set: display disabled |
| 0x8f2c00 + 8 * i, 0x8f2c04 + 8 * i | FSP command queue head and tail (Hopper and later) | |
| 0x8f2c80 + 8 * i, 0x8f2c84 + 8 * i | FSP message queue head and tail | |

## 6. Access patterns

- **Register access.** All registers are 32 bits and must be accessed with aligned 32-bit loads and stores. BAR0 is
  uncached MMIO.
- **Polling.** Driver waits use these limits: runlist update and preempt 10 000 ms (`chan_msec`) with a short delay per
  poll; PBDMA idle after removing channels 2 000 ms; TLB flush 2 000 ms; GFW boot 4 s at 1 ms per poll.
- **Doorbells and USERD.** The CPU writes GPFIFO entries to memory, then the new GP_PUT to USERD offset 0x8c, issues a
  write barrier, reads USERD back once (to flush the write through BAR1 into VRAM when USERD lives in VRAM), and finally
  writes the channel's token to the usermode doorbell (0xbb0090). Without the doorbell, Turing and later do not notice a
  new GP_PUT.
- **Read-modify-write.** The FIFO enable registers (0x800004 + 8 * chid) take a set-bit write; they are not plain values.
- **Counters across two registers.** 64-bit counters split into two words (PTIMER through usermode, TOP_LEVEL_GET in
  USERD) are read high, low, high and retried while the high words differ; TOP_LEVEL_GET_HI bit 31 says whether the value
  is valid.
- **Memory ordering for the GPU.** Semaphore releases by the host class are ordered after preceding work only when their
  WFI bit asks for it (section 10.7); kernel fences use RELEASE_WFI = enabled followed by a system membar.

## 7. Initialization

This section gives the sequences for Turing without GSP-RM, then what changes with GSP-RM.

### 7.1 Wait for the GPU firmware (GFW) boot

After reset the VBIOS's boot firmware (devinit, run by the GPU itself on Turing and later) must finish before the driver
touches the GPU. On Turing, Ampere and Ada:

1. Repeat every 1 ms, for at most 4 s:
2. Read 0x118128. If bit 0 is 0, the progress register is not readable yet; continue.
3. Read 0x118234. If bits 7:0 equal 0xff, the boot has completed; stop.

On Hopper and Blackwell the FSP (a separate security processor) boots the GPU; the driver waits until
NV_THERM_I2CS_SCRATCH (0x0200bc on GH100, 0xad00bc on GB202) reads 0xff, then talks to the FSP through its queues
(0x8f2c00 and following) to boot GSP-RM. The FSP protocol is in [GspRm.md](GspRm.md).

### 7.2 Units (Turing without GSP-RM)

1. Write 0xffffffff to PMC ENABLE (0x000200) to take all units out of reset (GA100 and later also 0x000600).
2. Read VRAM size and set up the memory controller (the VBIOS has done the training; see [VideoBios.md](VideoBios.md)).
   If 0x1fa80c bit 4 is set, VRAM is locked by the video protected region: boot the `nvdec/scrubber.bin` HS ucode on
   NVDEC0's falcon (mailbox 0 = 0, see [Falcon.md](Falcon.md)), then read 0x1fa80c again; if bit 4 is still set, fail
   with an I/O error. If the scrubber image is missing, nouveau only warns and continues.
3. FB init (non-GSP): write the sysmem flush page address >> 8 to 0x100c10; allocate two MMU debug buffers in instance
   memory (size `1 << big_page_shift`, at least 4 KiB, 4 KiB aligned) and write their addresses >> 8 to 0x100cc8 (write
   buffer) and 0x100ccc (read buffer); set 0x100cc4 bits 18:17 to `min(size >> 16, 2)`; copy 0x100c80, 0x100cc4,
   0x100cc8 and 0x100ccc to 0x1fac80, 0x1facc4, 0x1facc8 and 0x1faccc.
4. Set up BAR2 (section 9.6) so that instance memory can be accessed, then BAR1.
5. Initialise the MMU and fault buffers (section 9.7).
6. Initialise PFIFO (section 10.2) and the PBDMAs.
7. Load the falcon firmware through the ACR (access controlled region) flow: SEC2 runs the ACR ucode, which verifies and
   loads the FECS and GPCCS context-switch firmware. Firmware names are in section 8.
8. Initialise the graphics engine: run the `sw_nonctx`, `sw_bundle_init`, `sw_method_init` and `sw_veid_bundle_init`
   register lists from the firmware, start FECS and GPCCS, and generate the golden context image. These steps are generic
   to the Fermi-style graphics engine and are described in [NVC0Fermi.md](NVC0Fermi.md) and
   [MaxwellPascal.md](MaxwellPascal.md).
9. Enable interrupts (section 14).

### 7.3 Graphics engine bring-up differences (TU10x, TU11x and GA102 to GA107 without GSP-RM)

The PGRAPH init sequence is the Pascal one in [MaxwellPascal.md](MaxwellPascal.md) section 7.9, with these changes
(GPC_UNIT(g, r) = 0x500000 + 0x8000 * g + r, GPC_BCAST(r) = 0x418000 + r, TPC_UNIT(g, t, r) = GPC_UNIT(g, 0x4000 + 0x800 * t + r)):

| Step | TU10x, TU11x | GA102 to GA107 |
|---|---|---|
| GPC MMU | 0x418880 = rd32(0x100c80) & 0xf8001fff; 0x418890 = 0; 0x418894 = 0; 0x4188b4 = rd32(0x100cc8); 0x4188b8 = rd32(0x100ccc); 0x4188b0 = rd32(0x100cc4) | the same without the 0x418890 write |
| register lists | `sw_nonctx.bin` | regions 48, 49, 50 and 51 of `NET_img.bin`, applied in that order |
| active FBPs | 0x408850 and 0x408958 bits 3:0 = rd32(0x12006c) & 0xf | not written |
| SWDX PES mask | as Pascal (0x4181d0) | as Pascal |
| floorsweeping (`init_fs`) | see below | see below |
| FECS exceptions | 0x409c24 = 0x006e0003 | 0x409c24 = 0x006e0003 |
| 0x40a790 | not written | 0x40a790 = 0xc0000000 |
| per TPC | TPC_UNIT(g, t, 0x430) = 0x403f0000; for each of the two SMs (s = 0, 1): TPC_UNIT(g, t, 0x610) = 1 and TPC_UNIT(g, t, 0x72c + 0x80 * s) = 4 | same |
| ROP exceptions | per ROP as Pascal | 0x41bcbc = 0x40000000; 0x41bc38 = 0x40000000; 0x41ac94 = rd32(0x502c94) |
| exception2 | 0x40011c = 0x400134 = 0xffffffff | not written |
| after ZBC | 0x4188a4 bits 25:24 = 3 | same |
| golden context generation | 0x419bd8 bits 10:8 = 0 | same |
| FECS reset | 0x409614 = 0x70, wait 10 us, set bits 10:8, wait 10 us, read back | 0x409614 = 0x10 and 0x41a614 = 0x20, wait 10 us, 0x409614 = 0x110 and 0x41a614 = 0xa20, wait 10 us, read both back |
| GPCCS reset | (none) | 0x41a610 = 0, wait 1 ms, 0x41a610 = 1 |
| GR colour ZBC entry | as Pascal ([MaxwellPascal.md](MaxwellPascal.md) section 11.5) | 0x41bcb4 bits 4:0 = entry, then the four L2-format colour words to 0x41bcec, 0x41bcf0, 0x41bcf4, 0x41bcf8 (all zero for an unused entry); depth and stencil entries as Pascal |
| interrupt vector | PMC bit | `rd32(0x400154) & 0xfff` (stall) and `rd32(0x400160) & 0xfff` (non-stall) are the GR vectors in the interrupt tree (section 14.1) |
| maximum GPC / TPC / PPC per chip | 6 / 6 / 3 | 7 / 6 / 3 |
| classes | FERMI_TWOD_A, KEPLER_INLINE_TO_MEMORY_B, TURING_A, TURING_COMPUTE_A | FERMI_TWOD_A, KEPLER_INLINE_TO_MEMORY_B, AMPERE_B, AMPERE_COMPUTE_B |

Floorsweeping (`init_fs`), done after the SWDX PES mask:

1. SM ID config as Pascal: for each SM s at (g, t), `dist[s / 4] |= ((g << 4) | t) << ((s % 4) * 8)` and
   `gpcs[g + gpc_max * (t / 4)] |= s << ((t % 4) * 8)`; write `dist[i]` to 0x405b60 + 4i for i < ceil(tpc_total / 4) and the 16
   `gpcs` words to 0x405ba0 + 4i.
2. 0x405b00 = `(tpc_total << 8) | gpc_nr`.
3. For each SM s at (g, t): write s to GPC_UNIT(g, 0x0c10 + 4 * t'), where t' is the "PES-aware" TPC number: the sum of the
   TPC counts of the PES units of GPC g before the one that contains TPC t, plus the number of TPCs of that PES's mask below
   bit t.
4. Distribution skip table: for each GPC g and PPC p, start from the PPC's TPC mask and remove its lowest set bit once for
   every TPC the PPC has above `ppc_tpc_min` (the smallest TPC count of any PPC); XOR the result with the original mask (this
   leaves the removed bits) and OR it into byte g of an eight-word array; write the words to 0x4064d0 + 4i (i = 0..7).
5. TPC counts per GPC: for i = 0..3, word i holds `tpc_nr[g]` in 4-bit fields for GPCs 8i..8i+7; write it to both 0x406028 + 4i
   and 0x405870 + 4i.

`NET_img.bin` (GA102 to GA107): a header of two 32-bit words (version, region count) followed by `count` region descriptors of
three 32-bit words (region ID, data size, data offset from the start of the file). Region IDs used: 0 FECS data, 1 FECS code,
2 GPCCS data, 3 GPCCS code, 4 bundle init list (address/value pairs), 5 context register list (address/index/value), 7 method
init list, 28 VEID bundle init list (as `sw_veid_bundle_init`), 34 64-bit bundle list (entries of three words: address, value
bits 63:32, value bits 31:0), 48 to 51 the four non-context register lists. The FECS and GPCCS images from regions 0 to 3 are
loaded through ACR together with `fecs_bl`/`fecs_sig` and `gpccs_bl`/`gpccs_sig` (FECS boot loader entry 0x7e00, GPCCS 0x3400,
GPCCS loaded with forced privileged load).

### 7.4 With GSP-RM

1. Wait for GFW boot (7.1).
2. Load the GSP-RM firmware image and boot it (Turing to Ada through the "booter" falcon ucode run on SEC2; Hopper and
   Blackwell through the FSP and "fmc" image). See [GspRm.md](GspRm.md) and [Falcon.md](Falcon.md).
3. Create the root client, device and subdevice objects, then a virtual address space, channels and engine objects by
   GSP-RM calls. GSP-RM returns, for each channel, the USERD location and the work submit token to write to the doorbell.

The channel-level state in sections 10 and 11 is identical with or without GSP-RM.

## 8. Firmware

| Chip | Firmware files (under `nvidia/<chip>/`) | Use |
|---|---|---|
| TU102, TU104, TU106, TU116, TU117 | `gsp/booter_load-<v>.bin`, `gsp/booter_unload-<v>.bin`, `gsp/bootloader-<v>.bin`, `gsp/gsp-<v>.bin` | GSP-RM boot (v = 535.113.01 or 570.144) |
| TU10x, TU11x | `sec2/desc.bin`, `sec2/image.bin`, `sec2/sig.bin`; `acr/bl.bin`, `acr/ucode_ahesasc.bin`, `acr/ucode_asb.bin`, `acr/unload_bl.bin`, `acr/ucode_unload.bin` | non-GSP secure boot |
| TU10x, TU11x | `gr/fecs_bl.bin`, `gr/fecs_inst.bin`, `gr/fecs_data.bin`, `gr/fecs_sig.bin`, `gr/gpccs_bl.bin`, `gr/gpccs_inst.bin`, `gr/gpccs_data.bin`, `gr/gpccs_sig.bin`, `gr/sw_ctx.bin`, `gr/sw_nonctx.bin`, `gr/sw_bundle_init.bin`, `gr/sw_method_init.bin`, `gr/sw_veid_bundle_init.bin` | non-GSP graphics |
| GA100 | GSP-RM booter set as Turing (535.113.01, 570.144) | |
| TU102, TU104, TU106, TU116 (not TU117) | `nvdec/scrubber.bin` | VPR scrubber (non-GSP) |
| GA102, GA103, GA104, GA106, GA107 | GSP-RM booter set (535.113.01, 570.144) | GSP-RM boot |
| GA102, GA103, GA104, GA106, GA107 | `sec2/desc.bin`, `sec2/image.bin`, `sec2/sig.bin`, `sec2/hs_bl_sig.bin`; `acr/ucode_ahesasc.bin`, `acr/ucode_asb.bin`, `acr/ucode_unload.bin`; `gr/fecs_bl.bin`, `gr/fecs_sig.bin`, `gr/gpccs_bl.bin`, `gr/gpccs_sig.bin`, `gr/NET_img.bin`; `nvdec/scrubber.bin` | non-GSP secure boot, graphics (the register lists and FECS/GPCCS images are packed in `NET_img.bin`) and VPR scrubber |
| AD102, AD103, AD104, AD106, AD107 | GSP-RM booter set (535.113.01, 570.144) | |
| GH100 | `gsp/fmc-570.144.bin`, `gsp/bootloader-570.144.bin`, `gsp/gsp-570.144.bin` | FSP boot |
| GB100, GB102, GB20x | `gsp/fmc-570.144.bin`, `gsp/bootloader-570.144.bin`, `gsp/gsp-570.144.bin` | FSP boot |

The GSP-RM image is the same for all chips of a version; the booter and fmc images are per chip. The interface version
the host driver speaks must match the image version (the r535 and r570 protocol definitions differ). Firmware file formats
(falcon headers, signatures, RISC-V ELF of GSP-RM) are described in [Falcon.md](Falcon.md) and [GspRm.md](GspRm.md).

The graphics engine also contains firmware-driven units the 3D class depends on: FECS (front-end context switch, at BAR0
0x409000) and GPCCS (per-GPC context switch, at 0x41a000). User space reaches FECS through the SET_FALCON04 method and
the MME scratch registers (section 11.9).

## 9. Memory management

### 9.1 Address spaces and page sizes

Every channel runs in a GPU virtual address space described by a page directory base (PDB). Turing, Ampere and Ada use
the version 2 page table format with 49-bit virtual addresses; Hopper and Blackwell use version 3 with 57-bit addresses.
Pages are 4 KiB ("small"), 64 KiB ("big", the only big page size nouveau programs on these chips) and 2 MiB (a PTE in the
PDE0 level). The PDE0 level is a "dual" level: each 16-byte entry points both to a small-page table and to a big-page
table that cover the same 2 MiB.

**Version 2 virtual address split (TU10x, GA10x, AD10x):**

| VA bits | Level | Entries | Entry size | Table size |
|---|---|---|---|---|
| 48:47 | PDE3 (root, the PDB) | 4 | 8 bytes | 32 bytes |
| 46:38 | PDE2 | 512 | 8 bytes | 4 KiB |
| 37:29 | PDE1 | 512 | 8 bytes | 4 KiB |
| 28:21 | PDE0 (dual) | 256 | 16 bytes | 4 KiB |
| 20:16 | big page table (64 KiB pages) | 32 | 8 bytes | 256 bytes |
| 20:12 | small page table (4 KiB pages) | 512 | 8 bytes | 4 KiB |
| 11:0 | offset within a 4 KiB page | | | |

A 2 MiB page is a PTE placed directly in a PDE0 slot; a 1 GiB mapping in PDE1 is not used by nouveau.

**Version 3 virtual address split (GH100, GB10x, GB20x):**

| VA bits | Level | Entries |
|---|---|---|
| 56 | PDE4 (root) | 2 |
| 55:47 | PDE3 | 512 |
| 46:38 | PDE2 | 512 |
| 37:29 | PDE1 | 512 |
| 28:21 | PDE0 (dual) | 256 |
| 20:12 | page table | 512 |
| 11:0 | offset | |

### 9.2 Version 2 entries

The authoritative bit tables are in [TuringAndLater.Mmu.md](TuringAndLater.Mmu.md); the summary:

**PDE (8 bytes):** bit 0 IS_PTE (0 for a directory entry; VALID in a PTE), bits 2:1 APERTURE (0 invalid, 1 video
memory, 2 system memory coherent, 3 system memory non-coherent), bit 3 VOL (volatile: do not cache in L2), bit 5 NO_ATS,
bits 53:8 address of the next level >> 12 for system memory (bits 32:8 for video memory). Because the address field
starts at bit 8 and holds `address >> 12`, a driver can build the entry as `(address >> 4) | flags` for a 4 KiB aligned
address.

**Dual PDE (16 bytes):** the low 8 bytes point to the big-page table: bits 2:1 APERTURE_BIG, bit 3 VOL_BIG, bit 5
NO_ATS, bits 53:4 address >> 8 (ADDRESS_BIG_SHIFT 8, because a 256-byte big-page table only needs 256-byte alignment).
The high 8 bytes point to the small-page table: bits 66:65 APERTURE_SMALL, bit 67 VOL_SMALL, bits 117:72 address >> 12.

**PTE (8 bytes):**

| Bits | Field |
|---|---|
| 0 | VALID |
| 2:1 | APERTURE: 0 video memory, 1 peer memory, 2 system coherent, 3 system non-coherent |
| 3 | VOL |
| 4 | ENCRYPTED |
| 5 | PRIVILEGE (only privileged engines may access) |
| 6 | READ_ONLY |
| 7 | ATOMIC_DISABLE |
| 53:8 | address >> 12 (system memory) |
| 32:8 | address >> 12 (video memory); 35:33 peer ID for peer memory |
| 55:36 | COMPTAGLINE (compression tag line, Turing only, see 9.4) |
| 63:56 | KIND |

Building a PTE for a page at physical address `pa`: `pte = 1 | aperture << 1 | vol << 3 | priv << 5 | ro << 6 |
kind << 56 | (pa >> 4)`. For consecutive pages of size `s` the address field grows by `s >> 4`.

**Special encodings (version 2):**

| Situation | Encoding |
|---|---|
| sparse (unbacked, reads 0, writes dropped, no fault) PTE | VALID = 0, VOL = 1 (value 0x8) |
| big-page PTE that says "use the small-page table for this 64 KiB" | VALID = 0, PRIVILEGE = 1 (value 0x20) |
| sparse dual PDE | VOL_BIG = 1 in the low word, everything else 0 |
| invalid entry | 0 |

**Page directory pointer in the instance block** (byte offsets within the channel's instance block, section 10.2):

| Offset | Content |
|---|---|
| 0x200 (64 bits) | PDB address, with bits: 1:0 target (0 video memory, 2 system coherent, 3 system non-coherent), bit 2 VOL for system memory, bit 4 fault replay TEX, bit 5 fault replay GCC, bit 10 VER2 page table format, bit 11 big page size is 64 KiB |
| 0x208 (64 bits) | address space limit - 1 |
| 0x21c | 0 (subcontext setup) |
| 0x298, 0x29c | valid subcontext mask (64 bits) |
| 0x2a0 + 0x10 * i | subcontext i PDB low word (same encoding as 0x200), or 1 if subcontext i is not used |
| 0x2a4 + 0x10 * i | subcontext i PDB high word, or 1 if unused |
| 0x2a8 + 0x10 * i | 0 |

nouveau uses one subcontext (mask bit 0) and points all 64 subcontext slots at the same page directory when they are in
the mask. The exact meaning of the value 1 for unused slots is (unverified); nouveau writes it.

### 9.3 Version 3 entries (Hopper, Blackwell)

The version 3 formats replace the separate VOL, PRIVILEGE, READ_ONLY and ATOMIC bits with a PCF ("page control field")
code. The address field holds the address directly (bits 51:12 of the entry are bits 51:12 of the address, no shift).
Exact positions and all PCF values are in [TuringAndLater.Mmu.md](TuringAndLater.Mmu.md). nouveau chooses:

| Entry | Situation | PCF |
|---|---|---|
| PDE | next level in video memory | VALID_CACHED_ATS_NOT_ALLOWED |
| PDE | next level in coherent system memory | VALID_UNCACHED_ATS_ALLOWED |
| PDE | next level in non-coherent system memory | VALID_CACHED_ATS_ALLOWED |
| PTE | sparse | SPARSE |
| big-page PTE | defer to small pages | NO_VALID_4KB_PAGE |
| dual PDE (big half) | sparse | SPARSE_ATS_ALLOWED |
| PTE | mapping | PRIVILEGE or REGULAR, combined with READ_ONLY or READ_WRITE, combined with ATOMIC_UNCACHED_ACD (volatile mappings) or ATOMIC_CACHED_ACD |

The PCF values of the header decompose into bits: for the 5-bit PTE PCF (when VALID = 1) bit 0 uncached, bit 1
privileged, bit 2 read only, bit 3 atomics disabled, bit 4 access counting disabled (the `_ACD` names; `_ACE` names have
bit 4 clear); for example REGULAR_RW_ATOMIC_CACHED_ACD = 0x10 and PRIVILEGE_RO_ATOMIC_UNCACHED_ACD = 0x17. With VALID = 0
the PTE PCF values 0 to 3 mean INVALID, SPARSE, MAPPING_NOWHERE and NO_VALID_4KB_PAGE. The 3-bit PDE PCF is bit 0
uncached (or, for an invalid entry, sparse) and bit 1 ATS not allowed. nova-core's bit-field names for PTE PCF bits 1 and 4
are the other way round (bit 1 "ACD", bit 4 "privileged"); the header names are authoritative and nova-core's own
read-write mapping value (0x08, no atomics) is REGULAR_RW_NO_ATOMIC_CACHED_ACE under either reading.

### 9.4 Kinds and compression

The PTE KIND field tells the L2 how the data in the page is organised. Turing reduced the list to a handful of kinds
(complete values in [TuringAndLater.Mmu.md](TuringAndLater.Mmu.md)):

| Kind | Value | Use |
|---|---|---|
| PITCH | 0x00 | linear data (Turing and later treat it like generic memory) |
| Z16 | 0x01 | 16-bit depth |
| S8 | 0x02 | 8-bit stencil |
| S8Z24 | 0x03 | 24-bit depth in the high bits, stencil in the low byte (D24S8 with stencil low) |
| ZF32_X24S8 | 0x04 | 32-bit float depth plus stencil |
| Z24S8 | 0x05 | depth low, stencil high |
| GENERIC_MEMORY | 0x06 | everything else: colour images, buffers, block linear or pitch |
| INVALID | 0x07 | |
| GENERIC_MEMORY_COMPRESSIBLE | 0x08 | compressible colour data and Z32F |
| GENERIC_MEMORY_COMPRESSIBLE_DISABLE_PLC | 0x09 | compressible, without PLC |
| S8_COMPRESSIBLE_DISABLE_PLC | 0x0a | |
| Z16_COMPRESSIBLE_DISABLE_PLC | 0x0b | |
| S8Z24_COMPRESSIBLE_DISABLE_PLC | 0x0c | |
| ZF32_X24S8_COMPRESSIBLE_DISABLE_PLC | 0x0d | |
| Z24S8_COMPRESSIBLE_DISABLE_PLC | 0x0e | |
| SMSKED_MESSAGE | 0x0f | defined by the header; nouveau rejects it for mappings (maps to INVALID) |

The nouveau kind table for TU102 maps each kind 0x0 to 0xf to the kind used when compression is not available:
0x0 to 0x7 map to themselves; 0x8 and 0x9 to 0x6; 0xa to 0x2; 0xb to 0x1; 0xc to 0x3; 0xd to 0x4; 0xe to 0x5; 0xf to
0x7 (invalid). "PLC" is a further compression mode the kinds can switch off; what it compresses is (unverified).

NVK's choice of kind on Turing to Ada (uncompressed / compressed):

| Format | Kind |
|---|---|
| Z16_UNORM | Z16 / Z16_COMPRESSIBLE_DISABLE_PLC |
| X8Z24_UNORM, S8X24_UINT, S8_UINT_Z24_UNORM | Z24S8 / Z24S8_COMPRESSIBLE_DISABLE_PLC |
| X24S8_UINT, Z24X8_UNORM, Z24_UNORM_S8_UINT | S8Z24 / S8Z24_COMPRESSIBLE_DISABLE_PLC |
| X32_S8X24_UINT, Z32_FLOAT_S8X24_UINT | ZF32_X24S8 / ZF32_X24S8_COMPRESSIBLE_DISABLE_PLC |
| Z32_FLOAT | GENERIC_MEMORY / GENERIC_MEMORY_COMPRESSIBLE |
| S8_UINT | S8 / S8_COMPRESSIBLE_DISABLE_PLC |
| everything else | GENERIC_MEMORY / GENERIC_MEMORY_COMPRESSIBLE |

On Blackwell (3D class BLACKWELL_A and later) every format uses GENERIC_MEMORY or GENERIC_MEMORY_COMPRESSIBLE.

Compression needs backing storage in the L2 compression tag memory, which the PMU or GSP firmware initialises; nouveau
therefore allows compressible kinds only under GSP-RM and otherwise replaces a compressible kind by its uncompressed
equivalent from the table above. GSP-RM allocates tags for all of VRAM with a 1:1 mapping, one tag line per 64 KiB of
VRAM. On Turing (chipset below 0x170) the PTE must carry the tag line in bits 55:36 (COMPTAGLINE): for a VRAM page at
physical address `pa`, `comptagline = 1 + (pa >> 16)`; consecutive PTEs advance by `page_size >> 16`. From GA100 on the
PTE has no tag line; the kind alone selects compression.

### 9.5 TLB invalidation

After changing page tables:

1. Write `pdb >> 8` (bits 39:8 of the PDB address) to 0xb830a0 and `pdb >> 40` (bits 47:40) to 0xb830a4 (nouveau writes
   0 there because its page directories are below 2^40; nova-core writes the high bits).
2. Write 0xb830b0 = 0x80000000 | flags: bit 0 to invalidate all addresses of this PDB (nouveau always sets it), bit 1 to
   ignore the PDB and invalidate every address space, bit 2 to restrict to the HUB TLB (nouveau uses bits 1 and 2 together
   for the address spaces of BAR1 and BAR2, value 0x7). Bits 8:7 select acknowledgement (0 none, 1 global, 2 intranode); global is needed
   when the memory is
   being unmapped or its permissions reduced.
3. Poll 0xb830b0 until bit 31 reads 0, for at most 2 s.

From a channel, the same operation is available as host methods MEM_OP_A to MEM_OP_D with OPERATION =
MMU_TLB_INVALIDATE (0x9); the older register interface at 0x100cb8 (PDB), 0x100cbc (trigger) and 0x100cec, with status in
0x100c80, is still used for fault replay and cancel: replay global uses type 0xb, targeted cancel uses
`0x1b | hub << 20 | gpc << 15 | client << 9` (encoding (unverified) beyond what nouveau writes).

### 9.6 BAR1 and BAR2

BAR1 and BAR2 are CPU windows into GPU virtual address spaces. Each has an instance block (with the PDB fields of 9.2)
that the driver binds:

1. Build the address space and its instance block in VRAM.
2. Write 0xb80f48 (BAR2) or 0xb80f40 (BAR1) = `0x80000000 | (instance block VRAM address >> 12)`. For BAR2, nouveau also
   sets bit 30 when it builds the BAR2 address space over only half of the BAR2 aperture; this is a debug option
   ("NvBar2Halve", off by default), and the precise meaning of bit 30 is (unverified).
3. Poll 0xb80f50 until bits 3:2 (BAR2) or bits 1:0 (BAR1) read zero, for at most 2 s.
4. To unbind, clear bit 31 of the same register.

### 9.7 Faults

A memory access the MMU cannot translate is reported in a fault buffer or in the FAULT_* registers at 0xb83080 to
0xb83094 (the latter for faults that cannot be buffered). There are two buffers: nouveau's kernel consumes buffer 0 itself
(the non-replayable faults, which kill a channel) and hands buffer 1 to user space as the VOLTA_FAULT_BUFFER_A (0xc369)
object for replayable faults (shared virtual memory); nouveau only enables buffer 0. The mapping of index 0 to
non-replayable and 1 to replayable follows that use and is otherwise (unverified).

**Fault buffer setup (non-GSP):**

1. Set bit 30 (SET_DEFAULT) of 0xb83010 + 0x20 * i and read the register back: bits 19:0 now hold the hardware's entry
   count. Allocate `entries * 32` bytes (nouveau uses instance memory, reached through BAR2; the address written below is
   that BAR2 virtual address, so ADDR_MODE = virtual).
2. Write 0xb83010 + 0x20 * i with `mask 0xc0000000 -> 0x40000000` (disable, keep the default size).
3. Write the address high word to 0xb83004 + 0x20 * i, then the low word to 0xb83000 + 0x20 * i.
4. Set bit 31 of 0xb83010 + 0x20 * i.
5. The interrupt vector of the buffer is `BAR0[0x100ee4 + 4 * i] >> 16`; of the register path `BAR0[0x100ee0] & 0xffff`.

**Fault buffer entry (32 bytes):**

| Offset | Content |
|---|---|
| 0x00 | instance block address bits 31:12 in bits 31:12 (low bits not part of the address) |
| 0x04 | instance block address bits 63:32 |
| 0x08 | faulting virtual address bits 31:0 (bits 11:0 zero) |
| 0x0c | faulting virtual address bits 63:32 |
| 0x10 | timestamp bits 31:0 |
| 0x14 | timestamp bits 63:32 |
| 0x18 | info0: bits 7:0 MMU engine ID (nouveau reads only these; by analogy with FAULT_INST_LO the engine ID may extend to bit 8, the rest is (unverified)) |
| 0x1c | info1: bit 31 VALID, bits 28:24 GPC ID, bit 20 client type (1 = HUB, 0 = GPC), bits 19:16 access type, bits 14:8 client ID, bits 4:0 fault type |

The consumer reads GET (0xb83008 + 0x20 * i) and PUT (0xb8300c + 0x20 * i); while they differ it takes the entry at GET,
advances GET modulo the entry count and writes the new GET back before decoding the entry. (nouveau does not test or clear
the entry's VALID bit; whether clearing it is needed is (unverified).) The buffer's interrupt vector fires when entries
arrive. The bit layout of info1 matches the NV_PFAULT_* field definitions in the hardware reference header
(fault type 4:0, client 14:8, access type 19:16, client type 20, GPC 28:24, protected mode 29, replayable 30, valid 31).

Fault types: 0 PDE, 1 PDE_SIZE, 2 PTE, 3 VA_LIMIT_VIOLATION, 4 UNBOUND_INST_BLOCK, 5 PRIV_VIOLATION, 6 RO_VIOLATION,
7 WO_VIOLATION, 8 PITCH_MASK_VIOLATION, 9 WORK_CREATION, 0xa UNSUPPORTED_APERTURE, 0xb COMPRESSION_FAILURE,
0xc UNSUPPORTED_KIND, 0xd REGION_VIOLATION, 0xe POISONED, 0xf ATOMIC_VIOLATION. Access types, client IDs and MMU engine
IDs per chip are in [TuringAndLater.Registers.md](TuringAndLater.Registers.md) (TU102 engine IDs, for example: 1 display,
3 PTP, 6 PMU, 8 perf, 9 IFB, 0x1f physical, 0x20 to 0x2e HOST0 to HOST14, 0x40 graphics, 0x80 BAR1, 0xc0 BAR2, as
NVIDIA's `dev_fault.h` gives them). nouveau's own TU102 engine table swaps perf and IFB (8 IFB, 9 perf) and keys its IFB
recovery on 8; which of the two is right is (unverified), so a driver should treat both 8 and 9 as candidates and decode the
fault from the header values. GA100 keeps these numbers but moves NVDEC0 from 10 to 25 (10 becomes OFA0) and adds 4 FLA;
GH100 renumbers the whole table (for example 6 SEC, 10 perf, 55 IFB, 56 physical, HOST0 at 64, graphics at 384, BAR1 at
256, BAR2 at 320), which needs all 9 bits of the engine ID field. Always decode from the chip's own table.

**Recovery:** a fault from BAR1 or BAR2 is fixed by rebinding that BAR; an IFB fault by reading 0x001718; any other
fault by finding the channel whose instance block matches and recovering its TSG (section 10.9).

### 9.8 Image layouts (NIL)

#### GOBs

Images that are not linear are "block linear": the image is divided into blocks, each block into GOBs (groups of bytes).
A GOB is 512 bytes covering 64 bytes by 8 rows. On Turing and later the byte arrangement inside a GOB depends on the GOB
type:

| GOB type | Used for | Chips |
|---|---|---|
| TuringColor2D | colour images | Turing to Ada (and Blackwell for texels of 4 bytes or more) |
| FermiZS | depth and stencil images | Turing to Ada |
| Blackwell8Bit | colour images with 1-byte elements | Blackwell |
| Blackwell16Bit | colour images with 2-byte elements | Blackwell |
| BlackwellZ24 | 24-bit depth formats (Z24X8, X8Z24, Z24S8, S8Z24, X24S8, S8X24) | Blackwell |

Byte offset of byte (x, y) inside a GOB, `0 <= x < 64`, `0 <= y < 8`:

- TuringColor2D: `(x / 32) * 256 + ((y / 4) % 2) * 128 + ((x / 16) % 2) * 64 + (y % 4) * 16 + x % 16`.
- Blackwell16Bit: `(x / 32) * 256 + ((x / 16) % 2) * 128 + ((y / 4) % 2) * 64 + (y % 4) * 16 + x % 16`.
- Blackwell8Bit: `(x / 8) * 64 + y * 8 + x % 8`.
- FermiZS and BlackwellZ24: NVK never accesses these from the CPU and the arrangement is (unverified).

In each layout a row of the GOB is split into contiguous runs of 16 bytes (8 bytes for Blackwell8Bit) and the formula is
the complete mapping. The L2 works in 32-byte sectors (`offset / 32`); for TuringColor2D a sector therefore holds rows
y and y+1 (y even) of one 16-byte column.

#### Blocks

A block ("tile") is `2^x_log2` GOBs wide, `2^y_log2` GOBs high and `2^z_log2` GOBs deep. x_log2 is 0 except for sparse
images. The block dimensions in bytes are `(64 << x_log2, 8 << y_log2, 1 << z_log2)`. Within a block the GOBs are in
linear order: x fastest, then y, then z; within an image the blocks are in linear order, x fastest, then y, then z
(hence "block linear"). For a mip level with row pitch `P` bytes (a multiple of the block width) and height `H` rows
padded to a multiple of the block height:

```text
bw = 64 << x_log2           bh = 8 << y_log2           bd = 1 << z_log2
block_bytes = bw * bh * bd
blocks_per_row = P / bw     blocks_per_slice = blocks_per_row * (H / bh)
block = (z / bd) * blocks_per_slice + (y / bh) * blocks_per_row + (x / bw)
gob   = ((z % bd) * (bh / 8) + (y % bh) / 8) * (bw / 64) + (x % bw) / 64
offset = block * block_bytes + gob * 512 + gob_offset(x % 64, y % 8)
```

The z part agrees with NIL's z-slice offset function: slice `z` of a level starts at
`(z >> z_log2) * blocks_per_slice * block_bytes + (z % bd) * bw * bh`. The x ordering of GOBs inside a block with
x_log2 > 0 is (unverified).

#### Choosing the block size

NVK's choice mimics the NVIDIA driver:

1. 2D images: `y_log2` = 4 if the height in pixels is at least 86, 3 if at least 43, 2 if at least 22, 1 if at least 11,
   else 0. 3D images: `z_log2` = 4 if the depth is at least 11, 3 if at least 6, 2 if at least 3, 1 if at least 2, else
   0. `x_log2` = 0.
2. If the image will be viewed as 2D slices of a 3D image, `z_log2` = 0.
3. Clamp to the level size (also applied by the hardware per mip level): if the level is smaller than one block in width,
   height or depth (in bytes), `x_log2` = 0; `y_log2 = min(y_log2, ceil_log2(height_in_GOBs))`;
   `z_log2 = min(z_log2, ceil_log2(depth))`.
4. Video surfaces: `y_log2` = 1.
5. If a maximum block size is imposed (alignment limit), reduce `y_log2` while the block is taller than deep and `y_log2`
   is not zero, else reduce `z_log2`, until the block fits.

Sparse images use fixed block shapes so that one sparse page (64 KiB) is one block:

| Element size | 2D block (elements) | 3D block (elements) |
|---|---|---|
| 1 byte | 256 x 256 | 64 x 32 x 32 |
| 2 bytes | 256 x 128 | 32 x 32 x 32 |
| 4 bytes | 128 x 128 | 32 x 32 x 16 |
| 8 bytes | 128 x 64 | 32 x 16 x 16 |
| 16 bytes | 64 x 64 | 16 x 16 x 16 |

#### Mip levels, layers and size

1. For each level `l`: compute the level extent in bytes (width in elements times element size, height in rows, depth);
   clamp the tiling to that extent (step 3 above); pad the extent to a multiple of the clamped block; the level's row
   pitch is the padded width; the level starts at the running offset; add the padded size to the running offset. The
   first level whose clamped tiling differs from the tiling chosen for the image begins the mip tail (tracked only for
   sparse residency; otherwise the mip tail starts at level 0). When an explicit row pitch is given for a block linear
   image it must equal the padded level width, or the layout is rejected.
2. The array layer stride is the running offset rounded up to the level 0 block size.
3. The image size is `layer stride * layers`, rounded up to the image alignment, which is the level 0 block size, at
   least 4 KiB (at least 64 KiB for sparse images).
4. Multisampled images store samples as extra pixels: 2 samples as 2x1, 4 as 2x2, 8 as 4x2, 16 as 4x4 pixels per pixel.
   NVK uses the Direct3D-compatible layouts for 2 and 8 samples. Sample s of a pixel sits at: 2x2 (4 samples)
   `(s & 1, s >> 1)`; plain 2x1 `(s, 0)` and plain 4x2 `(s & 3, s >> 2)` (not used by NVK); the Direct3D 2x1 layout is
   mirrored (sample s at x = 1 - s);
   the 4x2 Direct3D layout places samples 0 to 7 at (2,0), (1,1), (3,1), (1,0), (0,1), (0,0), (2,1), (3,0). The 4x4
   arrangement is (unverified).
5. The kernel's "tile mode" for a buffer object is `(y_log2 << 4) | (z_log2 << 8)` of level 0.

Linear images (one level, one layer, one sample, 2D) have a row pitch that is the width in bytes rounded up to 128 bytes
(32 bytes when an explicit pitch is given; an explicit pitch must be a multiple of that alignment).

#### DRM format modifiers

Block linear images shared with other drivers are described by a 64-bit DRM modifier:

| Bits | Field |
|---|---|
| 63:56 | vendor, 0x03 = NVIDIA |
| 27:26 and 22 | sector layout: 3-bit value `bit22 | bits27:26 << 1`; 0 Tegra K1, 1 desktop, 2 Blackwell 8 bpp, 3 Blackwell 16 bpp |
| 25:23 | compression: 0 none, 1 ROP 3D one, 2 ROP 3D two, 3 CDE horizontal, 4 CDE vertical |
| 21:20 | GOB kind version: 0 Fermi, 1 G80, 2 Turing |
| 19:12 | PTE kind |
| 11:5 | must be 0 |
| 4 | 1 (block linear) |
| 3:0 | log2 block height in GOBs (`y_log2`) |

Bits 55:28 must be zero. Linear is modifier 0; 0x00ffffffffffffff means "no modifier". Turing to Ada colour images use GOB
kind version 2 with the desktop sector layout; Blackwell 8-bit and 16-bit colour images use version 2 with sector layouts
2 and 3. NVK imports and exports modifiers only for uncompressed 2D single-sample images.

## 10. Command submission

### 10.1 Overview

Work reaches an engine like this:

1. A **push buffer** in GPU memory holds methods: 32-bit headers followed by data words (10.5).
2. A **GPFIFO** ring in GPU memory holds 8-byte entries, each pointing to a push buffer segment (10.4).
3. The channel's **USERD** page holds GP_PUT; software advances it after writing entries (10.3).
4. Software writes the channel's work submit token to the **doorbell** (0xbb0090). The host looks up the channel, its PBDMA
   fetches the new GPFIFO entries and push buffer data, and delivers methods to the engine bound to each subchannel.
5. Channels are grouped in **TSGs** (timeslice groups, class KEPLER_CHANNEL_GROUP_A 0xa06c); the scheduler runs the TSGs of
   a **runlist** in turn. Each engine type is served by one runlist.

### 10.2 Channel instance block and RAMFC

Each channel has a 4 KiB instance block in VRAM, zeroed before use. Its first 512 bytes are RAMFC, the saved PBDMA state;
the rest holds the page directory pointer (9.2) and engine context pointers. Values nouveau writes for Turing (GV100
layout):

| Offset | Value |
|---|---|
| 0x008 | USERD address bits 31:0 (plain VRAM address, no target bits; not written on GA100 and later, where the runlist entry carries USERD) |
| 0x00c | USERD address bits 63:32 |
| 0x010 | 0x0000face (signature checked by the PBDMA; INTR_0 SIGNATURE on mismatch) |
| 0x030 | 0x7ffff902 |
| 0x048 | GPFIFO base address bits 31:0 |
| 0x04c | GPFIFO base address bits 63:32, OR `log2(entries) << 16` (nouveau computes ilog2 of the entry count) |
| 0x084 | 0x20400000 |
| 0x094 | `0x30000000 | devm`, where devm is the channel's engine mask passed by the caller (the kernel's own channels use 0xfff, user channels bit 0) (field meaning (unverified)) |
| 0x0e4 | 0x20 for a privileged channel, else 0 |
| 0x0e8 | channel ID |
| 0x0f4 | 0x1000, plus 0x100 for a privileged channel |
| 0x0f8 | Turing: 0x10003080; GA100 and later: 0x80000000 | non-stall interrupt vector of the engine |
| 0x210, 0x214 | graphics context: virtual address of the context buffer bits 31:0 | 4, and bits 63:32 |
| 0x0ac | bit 16 (0x10000) set when a graphics context is bound; bit 17 (0x20000) set when a copy engine context is bound |
| 0x220, 0x224 | copy engine context address (BAR2 virtual address of the context buffer), bits 31:0 and 63:32 |
| 0x218 | 0 (written with a zero mask, i.e. left unchanged) |

GPFIFO size: `entries = 2^(bits 20:16 of 0x04c)`, entry count is the ring size in bytes divided by 8. The magic constants
0x030, 0x084, 0x094, 0x0f4 and 0x0f8 come from NVIDIA's driver; their individual fields are (unverified).

### 10.3 USERD

USERD is a 512-byte area per channel (in VRAM on Turing, located by RAMFC 0x008 or the runlist entry). The PBDMA writes
GET values into it and reads PUT values from it. Fields (offsets in bytes, from the host class header):

| Offset | Field | Writer | Meaning |
|---|---|---|---|
| 0x40 | Put | host (legacy) | DMA put pointer (not used with GPFIFO) |
| 0x44 | Get | GPU | DMA get pointer |
| 0x48 | Reference | GPU | value of the last SET_REFERENCE method |
| 0x4c | PutHi | | |
| 0x58 | TopLevelGet | GPU | GPU address of the push buffer being fetched, bits 31:0 |
| 0x5c | TopLevelGetHi | GPU | bits 7:0 = address bits 39:32; bit 31 set when the value is valid |
| 0x60 | GetHi | GPU | |
| 0x88 | GPGet | GPU | index of the next GPFIFO entry the PBDMA will read |
| 0x8c | GPPut | CPU | index one past the last valid GPFIFO entry |

Before a channel is first used, nouveau zeroes offsets 0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88 and 0x8c.

Free GPFIFO slots: `free = GPGet - cur - 1`, plus the ring size if negative. A push buffer region may be reused once
TopLevelGet has moved past it, or (as nouveau does for its own channel) once a semaphore released after it has been seen.

### 10.4 GPFIFO entries

Each entry is two 32-bit words:

| Word | Bits | Field |
|---|---|---|
| 0 | 0 | FETCH: 0 unconditional, 1 conditional |
| 0 | 31:2 | GET: push buffer address bits 31:2 |
| 1 | 7:0 | GET_HI: push buffer address bits 39:32 |
| 1 | 9 | LEVEL: 0 main, 1 subroutine |
| 1 | 30:10 | LENGTH in 32-bit words; 0 makes a control entry |
| 1 | 31 | SYNC: 0 proceed, 1 wait (the kernel sets it for a push buffer submitted with "no prefetch") |

A control entry (LENGTH = 0) carries an opcode in word 1 bits 7:0: 0 NOP, 1 ILLEGAL, 2 GP_CRC, 3 PB_CRC. The kernel
submits user push buffers with LEVEL = subroutine and its own push buffer with LEVEL = main. Building word 1:
`(address >> 32) | (subroutine ? 1 << 9 : 0) | (length_in_bytes >> 2) << 10 | (no_prefetch ? 1 << 31 : 0)`.

### 10.5 Push buffer format

Each method header is a 32-bit word:

| Bits | Field |
|---|---|
| 31:29 | SEC_OP: 1 INC_METHOD, 3 NON_INC_METHOD, 4 IMMD_DATA_METHOD, 5 ONE_INC, 0 and 2 use TERT_OP, 7 END_PB_SEGMENT |
| 28:16 | count of data words (INC, NON_INC, ONE_INC) or 13-bit immediate data (IMMD) |
| 15:13 | subchannel |
| 11:0 | method address >> 2 |

- INC (1): the following `count` words go to methods `m, m+4, m+8, ...`.
- NON_INC (3): all `count` words go to method `m` (used for upload streams such as LOAD_MME_INSTRUCTION_RAM, inline data).
- ONE_INC (5): the first word goes to `m`, the rest to `m + 4`.
- IMMD (4): no data word; the 13-bit value in bits 28:16 is the data.
- SEC_OP 0 and 2 are the older formats selected by TERT_OP (bits 17:16), with an 11-bit count in bits 28:18 and the method
  in bits 12:2: SEC_OP 0 with TERT_OP 0 is the old INC_METHOD, TERT_OP 1 SET_SUB_DEV_MASK, 2 STORE_SUB_DEV_MASK, 3
  USE_SUB_DEV_MASK (sub-device masks for SLI); SEC_OP 2 with TERT_OP 0 is the old NON_INC_METHOD. SEC_OP 6 is reserved.
  New code uses only SEC_OP 1, 3, 4 and 5.

The maximum count is 0x1fff. Methods below 0x100 are host methods, handled by the PBDMA on any subchannel; methods from
0x100 go to the engine object bound on the subchannel. The class of a subchannel is set with SET_OBJECT (method 0x0000,
bits 15:0 class, bits 20:16 engine ID); NVK binds:

| Subchannel | Class |
|---|---|
| 0 | 3D (TURING_A 0xc597 ... BLACKWELL_B 0xce97), bound with SET_OBJECT by NVK |
| 1 | compute (TURING_COMPUTE_A 0xc5c0 ... BLACKWELL_COMPUTE_B 0xcec0), bound with SET_OBJECT by NVK |
| 2 | memory to memory: only Fermi's 0x9039 is bound here; from Kepler on the inline-to-memory methods are part of the 3D and compute classes (and of KEPLER_INLINE_TO_MEMORY_B 0xa140) |
| 3 | 2D (FERMI_TWOD_A 0x902d) |
| 4 | copy (TURING_DMA_COPY_A 0xc5b5 ... BLACKWELL_DMA_COPY_B 0xcab5), or NVDEC (0xc4b0 and later) on a video channel |

The 2D, copy and video objects are created through the kernel (object allocation ioctl) rather than with a SET_OBJECT in
NVK's push buffers; how the kernel binds them to subchannels 3 and 4 is (unverified). NVK asks the kernel for the classes a
channel supports and, per role, picks the numerically highest class whose low byte is 0xb5 (copy), 0x2d (2D), 0x97 (3D),
0x40 or else 0x39 (memory to memory), 0xc0 (compute) or 0xb0 (video decode).

### 10.6 Runlists

**Turing.** A runlist is an array of 16-byte entries in VRAM. For each TSG: one TSG entry followed by the entries of its
channels.

| Entry | Word 0 | Word 1 | Word 2 | Word 3 |
|---|---|---|---|---|
| TSG | `(128 << 24) | (3 << 16) | 1` (bit 0 = 1 marks a TSG entry) | number of channels in the TSG | TSG ID | 0 |
| channel | USERD address bits 31:0 (512-byte aligned) OR `runqueue << 1` | USERD address bits 63:32 | instance block address bits 31:0 (4 KiB aligned) OR channel ID | instance block address bits 63:32 |

The runqueue selects which of the runlist's two PBDMAs (0 or 1) serves the channel. Bit 0 of word 0 is 0 in a channel
entry. The meaning of 128 and 3 in the TSG word as timeslice timeout and scale
follows NVIDIA's encoding (timeslice = 128 << 3 units) and is (unverified).

Updating a runlist (nouveau keeps two buffers, aligned to 4 KiB, and alternates):

1. Write the new entries to the idle buffer.
2. Write its address to 0x002b00 + 0x10 * r (low) and 0x002b04 + 0x10 * r (high), then the entry count to
   0x002b08 + 0x10 * r.
3. Poll 0x002b0c + 0x10 * r until bit 15 clears (at most 10 s).

**Ampere and later.** Each runlist has its own register block at the runlist PRI base from the device information table
(offsets relative to it; full definitions in [TuringAndLater.Registers.md](TuringAndLater.Registers.md)):

| Offset | Register | Use |
|---|---|---|
| +0x004 | CHANNEL_CONFIG | bits 3:0 log2 of the channel count; bits 31:4 BAR0 offset of the channel RAM (`value & 0xfffffff0`) |
| +0x008 | DOORBELL_CONFIG | bits 31:16 runlist ID used in doorbell tokens |
| +0x010, +0x014 | PBDMA_CONFIG(0..1) | bit 31 valid; PBDMA ID = `((value & 0x03fffc00) - 0x040000) / 0x800` |
| +0x080, +0x084 | SUBMIT_BASE_LO/HI | runlist address |
| +0x088 | SUBMIT | entry count; writing starts the update |
| +0x08c | SUBMIT_INFO | bit 15 pending |
| +0x090 | INTERNAL_DOORBELL | `(gfid << 16) | channel ID` |
| +0x094 | BLOCK (unverified name) | bit 0 blocks the runlist |
| +0x098 | PREEMPT | 0 preempts the whole runlist; `0x01000000 | TSG ID` preempts a TSG; bit 20 pending |
| +0x100 | INTR_0 | interrupt status |
| +0x120, +0x128 | INTR_0_EN_SET_TREE(0), (1) | |
| +0x140, +0x148 | INTR_0_EN_CLEAR_TREE(0), (1) | |
| +0x160 | INTR_VECTORID(0) | bits 11:0 interrupt vector of the runlist |
| +0x180 | INTR_RETRIGGER(0) | write 1 to re-arm |
| +0x200 + 0x40 * e | ENGINE_STATUS0(e) | bits 15:13: 0 invalid, 1 valid, 5 save (ID in 11:0), 6 load (ID in 27:16), 7 switch |
| +0x224 + 0x40 * e | ENGINE_STATUS_DEBUG / context switch timeout info (e) | |
| +0x300 | DOORBELL enable (unverified name) | bit 31 enables doorbells |

The channel RAM of a runlist has one 32-bit word per channel at `chram_base + 4 * chid`; writing 2 enables the channel,
3 disables it, 0xffffffff clears it (unbinds). Runlist initialisation: write 0 to +0x088, preempt the runlist, set
+0x300 bit 31, write INTR_0 = 0xffffffff, clear tree 0 = 0xffffffff, set tree 0 = 0x000f1307, clear tree 1 = 0xffffffff,
set tree 1 = 0.

### 10.7 Doorbell tokens

| Chip | Token written to 0xbb0090 |
|---|---|
| Volta | channel ID |
| Turing | `(runlist ID << 16) | channel ID` |
| Ampere, Ada, Hopper | `(doorbell ID << 16) | channel ID`, doorbell ID = bits 31:16 of the runlist's DOORBELL_CONFIG (+0x008) |
| GB20x | `0x40000000 | (runlist ID << 16) | channel ID` (bit 30 set) |

Under GSP-RM the token is returned by the firmware when the channel is allocated; it must be used as is.

### 10.8 Channel bring-up and teardown (Turing, without GSP-RM)

1. Allocate the instance block, USERD (zeroed as in 10.3), GPFIFO ring and push buffer.
2. Fill RAMFC (10.2) and the page directory pointer (9.2).
3. Bind: write `0x80000000 | (instance address >> 12)` to 0x800000 + 8 * chid.
4. Add the channel (and its TSG) to the runlist and commit (10.6).
5. Enable: set bit 10 at 0x800004 + 8 * chid; then ring the doorbell with the channel's token so the host notices any
   GP_PUT already written.
6. Bind objects: emit SET_OBJECT on each subchannel.

Teardown: disable (set bit 11 at 0x800004 + 8 * chid), preempt the TSG (write `0x01000000 | tsgid` to 0x002634 and poll
bit 20 clear), remove it from the runlist and commit, write 0 to 0x800000 + 8 * chid.

### 10.9 Recovery

When a channel faults or hangs:

1. Block the runlist (0x002630 bit r) and preempt it (0x002638).
2. Disable all channels of the TSG and remove them from the runlist.
3. Wait up to 2 s for the runlist's PBDMAs to become idle (0x003080 + 4 * i, bits 15:13 zero).
4. For each engine whose status (0x002640 + 8 * e) shows the TSG as current or next, reset the engine.
5. Commit the updated runlist and clear the PBDMA/engine fault state.
6. Unblock the runlist and wait for the update to finish.

The kernel then reports the channel as killed; nouveau returns ENODEV from a later submission on that channel.

### 10.10 Semaphores and fences

Host class semaphores (any subchannel; field values in [TuringAndLater.Commands.md](TuringAndLater.Commands.md)):

- Volta-style: SEM_ADDR_LO (0x5c, address bits 31:2), SEM_ADDR_HI (0x60, bits 7:0 or more = address bits 39:32 and up),
  SEM_PAYLOAD_LO (0x64), SEM_PAYLOAD_HI (0x68), SEM_EXECUTE (0x6c: bits 2:0 operation, 0 ACQUIRE (equal), 1 RELEASE,
  2 ACQ_STRICT_GEQ, 3 ACQ_CIRC_GEQ, 4 ACQ_AND, 5 ACQ_NOR, 6 REDUCTION; bit 12 ACQUIRE_SWITCH_TSG; bit 20 RELEASE_WFI;
  bit 24 PAYLOAD_SIZE 32 or 64 bits; bit 25 RELEASE_TIMESTAMP; bits 30:27 REDUCTION for operation 6: 0 IMIN, 1 IMAX, 2 IXOR,
  3 IAND, 4 IOR, 5 IADD, 6 INC, 7 DEC; bit 31 REDUCTION_FORMAT 0 signed, 1 unsigned).
- Legacy: SEMAPHOREA to D (0x10 to 0x1c), still present up to Hopper (the Blackwell host headers in Mesa do not list them).

The kernel's fence on Turing and later:

1. SEM_ADDR_LO/HI = fence address, SEM_PAYLOAD_LO = sequence number.
2. SEM_EXECUTE = RELEASE | RELEASE_WFI enabled | 32-bit payload | no timestamp.
3. MEM_OP_A = 0, MEM_OP_B = 0, MEM_OP_C = MEMBAR_TYPE SYS_MEMBAR, MEM_OP_D = OPERATION MEMBAR (0x5): a system-wide
   memory barrier.
4. NON_STALL_INTERRUPT = 0 to raise the non-stall interrupt.

Waiting for another channel's fence: SEM_ADDR_LO/HI, SEM_PAYLOAD_LO = value, SEM_EXECUTE = ACQ_CIRC_GEQ |
ACQUIRE_SWITCH_TSG (let other TSGs run while waiting) | 32-bit payload.

The kernel reclaims GPFIFO slots by reading GPGet (USERD 0x88) and push buffer space by reading TopLevelGet (USERD 0x58 and
0x5c, valid when bit 31 of 0x5c is set).

### 10.11 Engine-side reports

The 3D and compute classes have their own semaphore: SET_REPORT_SEMAPHORE_A (address bits 39:32 or more), B (bits 31:0),
C (payload), D (control). D bits: 1:0 OPERATION (0 RELEASE, 1 ACQUIRE, 2 REPORT_ONLY, 3 TRAP); bit 4 RELEASE after all
preceding reads (0) or writes (1) complete; bits 15:12 PIPELINE_LOCATION; bits 27:23 REPORT (which counter to write);
bit 28 STRUCTURE_SIZE: 0 four words, 1 one word; also bit 2 FLUSH_DISABLE, bit 3 REDUCTION_ENABLE, bits 7:5 SUB_REPORT,
bit 20 AWAKEN_ENABLE. A four-word report writes a 64-bit value followed by a 64-bit timestamp
(16 bytes); a one-word report writes only the 32-bit payload. NVK uses:

- Availability flags: OPERATION RELEASE, release after all preceding writes, pipeline location ALL, one word.
- Timestamps: OPERATION RELEASE, release after all preceding writes, pipeline location of the stage, four words.
- Occlusion: OPERATION REPORT_ONLY, REPORT = ZPASS_PIXEL_CNT64, four words, FLUSH_DISABLE set.
- Pipeline statistics (OPERATION REPORT_ONLY, four words): REPORT = VS_INVOCATIONS, GS_INVOCATIONS, GS_PRIMITIVES_GENERATED,
  CLIPPER_INVOCATIONS,
  CLIPPER_PRIMITIVES_GENERATED, PS_INVOCATIONS, TS_INVOCATIONS, VTG_PRIMITIVES_OUT; transform feedback: STREAMING_
  PRIMITIVES_SUCCEEDED and _NEEDED.
- On the compute class there is no pipeline location: NVK emits WAIT_FOR_IDLE first when the release must follow compute
  work.
- On the copy class: SET_SEMAPHORE_A (address high), SET_SEMAPHORE_B (low), SET_SEMAPHORE_PAYLOAD, then LAUNCH_DMA with
  SEMAPHORE_TYPE = RELEASE_FOUR_WORD_SEMAPHORE, FLUSH_ENABLE, and DATA_TRANSFER_TYPE = NONE (or NON_PIPELINED after a
  zero-sized copy, LINE_LENGTH_IN = 0 and LINE_COUNT = 0, when previous copies must complete first).

## 11. Rendering and compute state

### 11.1 Classes per chip

The classes each chip exposes (as GSP-RM lists them to nouveau), with the corresponding Mesa header:

| Chips | Host channel | 3D | Compute | Copy | Inline to memory | Usermode |
|---|---|---|---|---|---|---|
| TU10x, TU11x | TURING_CHANNEL_GPFIFO_A 0xc46f | TURING_A 0xc597 | TURING_COMPUTE_A 0xc5c0 | TURING_DMA_COPY_A 0xc5b5 | KEPLER_INLINE_TO_MEMORY_B 0xa140 | TURING_USERMODE_A 0xc461 |
| GA100 | AMPERE_CHANNEL_GPFIFO_A 0xc56f | AMPERE_A 0xc697 (no graphics hardware; compute use) | AMPERE_COMPUTE_A 0xc6c0 | AMPERE_DMA_COPY_A 0xc6b5 | 0xa140 | AMPERE_USERMODE_A 0xc561 |
| GA10x | 0xc56f | AMPERE_B 0xc797 | AMPERE_COMPUTE_B 0xc7c0 | AMPERE_DMA_COPY_B 0xc7b5 | 0xa140 | 0xc561 |
| AD10x | 0xc56f | ADA_A 0xc997 | ADA_COMPUTE_A 0xc9c0 | 0xc7b5 | 0xa140 | 0xc561 |
| GH100 | HOPPER_CHANNEL_GPFIFO_A 0xc86f | HOPPER_A 0xcb97 | HOPPER_COMPUTE_A 0xcbc0 | HOPPER_DMA_COPY_A 0xc8b5 | 0xa140 | HOPPER_USERMODE_A 0xc661 |
| GB10x | BLACKWELL_CHANNEL_GPFIFO_A 0xc96f | BLACKWELL_A 0xcd97 | BLACKWELL_COMPUTE_A 0xcdc0 | BLACKWELL_DMA_COPY_A 0xc9b5 | BLACKWELL_INLINE_TO_MEMORY_A 0xcd40 | 0xc661 |
| GB20x | BLACKWELL_CHANNEL_GPFIFO_B 0xca6f | BLACKWELL_B 0xce97 | BLACKWELL_COMPUTE_B 0xcec0 | BLACKWELL_DMA_COPY_B 0xcab5 | 0xcd40 | BLACKWELL_USERMODE_A 0xc761 |

All chips also expose FERMI_TWOD_A (0x902d). Video classes: NVDEC 0xc4b0 (Turing), 0xc6b0 (GA100), 0xc7b0 (GA10x),
0xc9b0 (Ada), 0xb8b0 (GH100), 0xcdb0 (GB10x), 0xcfb0 (GB20x); NVENC 0xc4b7, 0xc7b7, 0xc9b7, 0xcfb7; NVJPG 0xb8d1,
0xcdd1, 0xcfd1; OFA 0xc7fa, 0xc9fa, 0xb8fa, 0xcdfa, 0xcffa. Mesa carries method headers for NVDEC 0xc5b0, 0xc6b0, 0xc7b0
and 0xc9b0 only.

A class with a higher number keeps the methods of the earlier one at the same offsets and adds or changes a few. Every
method NVK uses, with its fields and values and the first class that has it, is in
[TuringAndLater.Commands.md](TuringAndLater.Commands.md).

### 11.2 3D state initialisation

NVK initialises a 3D channel once with this sequence (3D subchannel; values in the Commands companion):

1. SET_OBJECT with the 3D class, engine 0.
2. Upload the macros (11.9): for each macro `m`, LOAD_MME_START_ADDRESS_RAM_POINTER = m, LOAD_MME_START_ADDRESS_RAM =
   position; LOAD_MME_INSTRUCTION_RAM_POINTER = position, then the instruction words with LOAD_MME_INSTRUCTION_RAM
   (non-incrementing). Turing to Hopper: SET_MME_DATA_FIFO_CONFIG = 4 KiB.
3. Through the SET_PRIV_REG macro (11.10), clear bit 3 of the SM dispatch control register (0x419ba4 on Volta to Ada,
   0x4243a4 on Hopper and later; makes helper invocations able to load memory) and bit 14 of the warp error report mask
   (0x419ea8, Hopper 0x4246a8; disables the out-of-range address exception for outputs not consumed downstream).
   Each call passes value 0, the bit as mask, and the register address as the macro's three parameters.
4. Basic state: SET_MME_SHADOW_SCRATCH slots NVK uses for conservative-raster state (~0, forcing the first write) and
   tessellation parameters (0); SET_TESSELLATION_PARAMETERS {ISOLINE, INTEGER spacing, LINES}; SET_RENDER_ENABLE_C = TRUE;
   SET_Z_COMPRESSION, SET_STENCIL_COMPRESSION and SET_COLOR_COMPRESSION(0..7) = ENABLE; SET_CT_SELECT target count 1;
   SET_ALIASED_LINE_WIDTH_ENABLE = TRUE; primitive restart off; SET_BLEND_SEPARATE_FOR_ALPHA on;
   SET_SINGLE_CT_WRITE_CONTROL on; SET_SINGLE_ROP_CONTROL off; two-sided stencil on; SET_ALPHA_TO_COVERAGE_OVERRIDE
   {qualify by anti-alias enable = 1, by PS sample mask output = 0}; SHADE_MODE OGL_SMOOTH; SET_API_VISIBLE_CALL_LIMIT
   = 128; SET_ZCULL_STATS on; SET_REDUCE_COLOR_THRESHOLDS_ENABLE = FALSE with the per-format "all covered, all hit once"
   thresholds UNORM8 4, UNORM10 0xff, UNORM16 0xff, FP11 0x3f, FP16 0xff, SRGB8 4; SET_SHADER_CACHE_CONTROL = 1 on Ada and
   later, else 0.
5. CHECK_SPH_VERSION {current 3, oldest supported 3} and CHECK_AAM_VERSION {current 2, oldest 2}.
6. SET_L2_CACHE_CONTROL_FOR_VAF_REQUESTS {system memory volatile = 0, EVICT_NORMAL} and EVICT_NORMAL for the five ROP
   request classes (prefetch read, non-interlocked read, interlocked read, non-interlocked write, interlocked write);
   SET_BLEND_PER_FORMAT_ENABLE SNORM8_UNORM16_SNORM16; SET_ATTRIBUTE_DEFAULT (0,0,0,1 for diffuse, specular, generic,
   fixed-function texture and DX9 colour 0; 0,0,0,0 for DX9 colours 1 to 15); SET_DA_OUTPUT vertex ID uses array start;
   SET_RENDER_ENABLE_CONTROL conditional constant buffer load off; SET_PS_OUTPUT_SAMPLE_MASK_USAGE {enable, qualified by
   anti-alias enable}; SET_BLEND_OPT_CONTROL allow float pixel kills; SET_BLEND_FLOAT_OPTION zero times anything is zero;
   SET_BLEND_STATE_PER_TARGET on; alpha test off; two-sided light off; colour clamp on; SET_PS_SATURATE all off.
7. SET_ZPASS_PIXEL_COUNT off and every SET_STATISTICS_COUNTER enable off (queries turn them on); SET_POINT_SIZE 1.0,
   SET_ATTRIBUTE_POINT_SIZE on, SET_POINT_SPRITE on with SET_POINT_SPRITE_SELECT {RMODE ZERO, ORIGIN TOP, all textures
   passthrough}; anti-aliased points off; SET_FILL_VIA_TRIANGLE disabled; polygon smooth off; SET_VIEWPORT_PIXEL centre at
   half integers; SET_ANTI_ALIAS_ENABLE = TRUE; SET_POST_PS_INITIAL_COVERAGE = TRUE; SET_OFFSET_RENDER_TARGET_INDEX by
   viewport index = FALSE; SET_WINDOW_ORIGIN {UPPER_LEFT, no flip}, window offset 0, 0; SET_ZCULL_BOUNDS both unbounded
   flags off; SET_ZCULL {Z on, stencil off}; clip ID test off; SET_VIEWPORT_SCALE_OFFSET on; SET_VIEWPORT_CLIP_CONTROL
   {min Z zero / max Z one off, pixel min and max Z CLAMP, geometry guardband and line/point cull guardband SCALE_256,
   geometry clip WZERO_CLIP, Z guardband same as XY}; SET_SCISSOR_ENABLE(0..15) = FALSE; SET_CT_MRT_ENABLE = TRUE.
8. Turing and later: SET_ROOT_TABLE_VISIBILITY(0..7) = 3 for binding groups 0 to 4 (each field 2 bits); for each root
   table 0..7, SET_ROOT_TABLE_SELECTOR {table i, offset 0} followed by 64 zero words of LOAD_ROOT_TABLE data (one-increment
   header). Ampere B and later: SET_ROOT_TABLE_PREFETCH = 0x3f. SET_VARIABLE_PIXEL_RATE_SAMPLE_ORDER(0..12) = 0xa23eb139,
   0xfb72ea61, 0xd950c843, 0x88fac4e5, 0x1ab3e1b6, 0xa98fedc2, 0x2107654b, 0xe0539773, 0x698badcf, 0x71032547, 0xdef05397,
   0x56789abc, 0x1234 (the same values the NVIDIA driver writes).
9. SET_SHADER_LOCAL_MEMORY_WINDOW = 0xff000000 (the GPU virtual address window through which shaders address local
   memory; it must not overlap a real mapping). Then BIND_GROUP_CONSTANT_BUFFER(group 0..4) {valid = 0, slot 0..15} to
   unbind every constant buffer slot; SET_RT_LAYER {0, V selects layer}.
10. SET_POINT_CENTER_MODE OGL, SET_EDGE_FLAG true, SET_SAMPLER_BINDING INDEPENDENTLY, SET_PRIMITIVE_TOPOLOGY_CONTROL
    use separate topology state, SET_VERTEX_STREAM_SUBSTITUTE_A/B = address of a zero-filled page.
11. Volta and later: SET_PS_WARP_WATERMARKS {low 8, high = max warps per SM * SMs per TPC (2)} and
    SET_PS_REGISTER_WATERMARKS {low 0x80, high 0x1000} (values the NVIDIA driver uses; their exact effect is (unverified)).
    Disable all 32 vertex streams (SET_VERTEX_STREAM_A_FORMAT(b).enable = 0). Hopper and later:
    SET_TEXTURE_HEADER_VERSION MAJOR = 1 (NVK then writes version 2 texture headers; how the value maps to the layout
    is (unverified)). Constant buffer 0: store its address in two scratch registers,
    select it (SET_CONSTANT_BUFFER_SELECTOR_A..C), bind it as slot 0 of all five binding groups and fill it with zeros
    through LOAD_CONSTANT_BUFFER.
12. Texture header pool: SET_TEX_HEADER_POOL_A/B = address, C = number of headers - 1; INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI.
    Sampler pool: SET_TEX_SAMPLER_POOL_A/B/C likewise, INVALIDATE_SAMPLER_CACHE_NO_WFI. The same on the compute class.

### 11.3 Shader programs

From Volta on there is no program region base: every program address is a full 64-bit GPU virtual address.

- A 3D stage program is a 128-byte shader program header (SPH, version 4 for SM 7.3 and later; field layout in
  [TuringAndLater.Descriptors.md](TuringAndLater.Descriptors.md)) immediately followed by the code. The code must be
  128-byte aligned, so the header starts 128 bytes before it.
- SET_PIPELINE_PROGRAM_ADDRESS_A(i)/B(i) = address of the header of pipeline stage `i` (high, low). SET_PIPELINE_SHADER(i)
  enables the stage and gives its type; SET_PIPELINE_REGISTER_COUNT(i) the number of GPRs; SET_PIPELINE_BINDING(i) the
  binding group (constant buffer and texture binding set) the stage uses.
- Ampere B and later: SET_PIPELINE_PROGRAM_PREFETCH(i) = `min(ceil(code_size / 256), 127)` (in 256-byte units).
- Compute programs are given by address in the QMD (11.6) and have no SPH.
- After writing code to memory, invalidate the instruction caches: INVALIDATE_SHADER_CACHES_NO_WFI with INSTRUCTION set
  (or INVALIDATE_SHADER_CACHES with WFI).

### 11.4 Constant buffers and binding

- SET_CONSTANT_BUFFER_SELECTOR_A = size in bytes, B = address high, C = address low; then LOAD_CONSTANT_BUFFER_OFFSET and
  LOAD_CONSTANT_BUFFER(i) words write into the selected buffer through the pipeline (ordered with draws).
  BIND_GROUP_CONSTANT_BUFFER(group) {valid, shader slot} binds the selected buffer to a slot of a binding group.
- The minimum constant buffer alignment is 64 bytes on Turing and later (256 before).
- Shaders can also use a bindless constant buffer handle, 16 bytes, second 64-bit word zero:
  - Turing to Ada: bits 44:0 = base address >> 4; bits 63:45 = size >> 4.
  - Hopper and later: bits 50:0 = base address >> 6; bits 63:51 = size >> 4.
- NVK's constant buffer 0 holds its root descriptor table; macros keep its address in scratch registers (11.9).

### 11.5 Textures, samplers and images

- A texture handle used by shaders is 32 bits: bits 19:0 texture header index in the header pool, bits 31:20 sampler
  index in the sampler pool (SET_SAMPLER_BINDING = INDEPENDENTLY means the two indices are independent).
- Texture headers are 32 bytes. Turing to Ada use version 1 headers, Hopper and later version 2; the layout is selected by
  HEADER_VERSION (version 1 bits 87:85: 0 1D buffer, 1 pitch colour key, 2 pitch, 3 block linear, 4 block linear colour
  key; version 2 bits 127:124: 1 pitch colour key, 2 pitch, 3 block linear, 4 block linear colour key, 5 1D raw typed,
  6 1D structured buffer). Bit layouts in [TuringAndLater.Descriptors.md](TuringAndLater.Descriptors.md).
- Block linear header fields: address (512-byte aligned), GOBS_PER_BLOCK_WIDTH = ONE_GOB, GOBS_PER_BLOCK_HEIGHT =
  `y_log2`, GOBS_PER_BLOCK_DEPTH = `z_log2`, TILE_WIDTH_IN_GOBS = `x_log2`, width, height, depth or array size, mip levels,
  RES_VIEW_MIN/MAX_MIP_LEVEL, MULTI_SAMPLE_COUNT, MIN_LOD_CLAMP, LOD quality HIGH, SECTOR_PROMOTION NO_PROMOTION,
  BORDER_SIZE BORDER_SAMPLER_COLOR, NORMALIZED_COORDS. Format and component swizzle from
  [TuringAndLater.Formats.md](TuringAndLater.Formats.md).
- Pitch headers: address 32-byte aligned, pitch in units of 32 bytes (`pitch >> 5`).
- Buffer views: 1D buffer header on Turing to Ada, 1D raw typed header on Hopper and later (using the sRGB-variant
  component encodings for colour formats as the version 2 table requires).
- A null descriptor (Volta and later) is 32 zero bytes.
- Samplers are 32 bytes (TEXSAMP0 to TEXSAMP7 words, in the Descriptors companion).
- Storage images use the same texture headers; the shader's image instructions take the header index.

### 11.6 Compute dispatch

1. SET_OBJECT with the compute class on subchannel 1.
2. Once: SET_SHADER_SHARED_MEMORY_WINDOW_A/B = 0xfe000000 (Hopper and later: 0x100000000, which must be 4 GiB aligned) and
   SET_SHADER_LOCAL_MEMORY_WINDOW_A/B = 0xff000000; texture header and sampler pools as in 11.2.
3. Shader local memory (scratch): SET_SHADER_LOCAL_MEMORY_A/B = buffer address; SET_SHADER_LOCAL_MEMORY_NON_THROTTLED_A/B =
   bytes per TPC, C = 0xff. Size: `bytes_per_warp = align(slm_per_thread * 32 + crs_per_warp, 0x200)`;
   `bytes_per_tpc = align(bytes_per_warp * max_warps_per_sm * 2, 0x8000)`; buffer size =
   `align(bytes_per_tpc * tpc_count, 0x20000)`. The 3D class takes the same buffer through SET_SHADER_LOCAL_MEMORY_A to E
   (A/B address, C/D size, E bytes per warp).
4. Build the QMD in memory (256 or 384 bytes, 256-byte aligned; layouts in [TuringAndLater.Qmd.md](TuringAndLater.Qmd.md)):
   QMD version; program address (Hopper and earlier: full address; Blackwell: address >> 4); register count; barrier count;
   CTA (workgroup) size; grid size; shared memory size (rounded up to 256 bytes); shader local memory size per thread
   (rounded to 16 bytes); call-return stack size (Turing: rounded to 0x200; not present from version 3); the three shared
   memory configuration fields; up to 8 constant buffers (valid bit, address, size: version 2 and 3 store the size >> 4
   and the address unshifted, version 4 and 5 store the address >> 6); API_VISIBLE_CALL_LIMIT = NO_CHECK; SAMPLER_INDEX =
   INDEPENDENTLY; SM_GLOBAL_CACHING_ENABLE on version 2 and 3; release semaphores if wanted. Blackwell QMDs also need
   QMD_TYPE = 2 and QMD_GROUP_ID = 0x1f.
5. Launch: SEND_PCAS_A = QMD address >> 8; then SEND_SIGNALING_PCAS_B {INVALIDATE = TRUE, SCHEDULE = TRUE} on Turing, or
   SEND_SIGNALING_PCAS2_B = INVALIDATE_COPY_SCHEDULE on Ampere and later.
6. Indirect dispatch: copy the three group counts from the indirect buffer into the QMD's grid fields on the GPU before
   step 5, using the inline-to-memory methods of the compute class (LINE_LENGTH_IN, LINE_COUNT, OFFSET_OUT_UPPER/OFFSET_OUT,
   LAUNCH_DMA, LOAD_INLINE_DATA) or a macro; wrap the copy in SET_RENDER_ENABLE_OVERRIDE = ALWAYS_RENDER and restore
   USE_RENDER_ENABLE after it so that conditional rendering does not suppress it.
7. Dependent launches: QMD version 2.2 uses DEPENDENT_QMD_SCHEDULE_ENABLE with type GRID and FIELD_COPY; later versions use
   DEPENDENT_QMD0_ENABLE with ACTION = QMD_INVALIDATE_COPY_SCHEDULE or QMD_DECREMENT_DEPENDENCE, and DEPENDENCE_COUNTER.
8. CALL_MME_MACRO on the compute class exists from AMPERE_COMPUTE_B (0xc7c0) on.

### 11.7 Draws

- SET_DRAW_CONTROL_A (0x0260): bits 3:0 topology, bit 4 primitive ID start (FIRST), bits 6:5 instance ID (FIRST, SUBSEQUENT,
  UNCHANGED), bits 8:7 split mode, bit 9 instance iterate enable; SET_DRAW_CONTROL_B = instance count.
- DRAW_VERTEX_ARRAY_BEGIN_END_A (0x0270) = first vertex, _B (0x0274) = vertex count: one non-indexed draw.
- Indexed: DRAW_INDEX_BUFFER_BEGIN_END_A (0x0268) = first index, _B (0x026c) = index count. NVK writes SET_DRAW_CONTROL_A,
  SET_DRAW_CONTROL_B and these two as one incrementing sequence of four words. The index buffer is set by
  SET_INDEX_BUFFER_A/B (address), SET_INDEX_BUFFER_SIZE_A/B (Turing and later: size) and SET_INDEX_BUFFER_E (index size:
  one, two or four bytes).
- Before Turing the BEGIN (0x1618) / END (0x1614) pair with SET_INDEX_BUFFER_F (first, count) was used; it remains in the
  class.
- Indirect and multi-draws are done by macros that read the indirect buffer with MME DMA (11.9) and emit the draw
  methods.
- Vertex buffers: SET_VERTEX_STREAM_A_FORMAT(i) (stride, enable), SET_VERTEX_STREAM_A_LOCATION_A/B(i) (address),
  SET_VERTEX_STREAM_SIZE_A/B(i) (size, Turing and later), SET_VERTEX_STREAM_A_FREQUENCY(i) and SET_VERTEX_STREAM_INSTANCE_A/B
  for instanced streams.
- Render targets: SET_COLOR_TARGET_A/B(i) (address), _WIDTH, _HEIGHT, _FORMAT, _MEMORY (block width, height and depth
  in GOBs as log2, layout block linear or pitch, third dimension control), _THIRD_DIMENSION, _ARRAY_PITCH, _LAYER.
  Depth: SET_ZT_A/B (address), SET_ZT_FORMAT, SET_ZT_BLOCK_SIZE, SET_ZT_ARRAY_PITCH, SET_ZT_SIZE_A to C, SET_ZT_LAYER,
  SET_ZT_SELECT. All fields are in [TuringAndLater.Commands.md](TuringAndLater.Commands.md).

### 11.8 Inline to memory and copies

**Inline to memory** (I2M, methods of the 3D and compute classes and of 0xa140): LINE_LENGTH_IN = bytes per line,
LINE_COUNT = lines, OFFSET_OUT_UPPER/OFFSET_OUT = destination, PITCH_OUT, then LAUNCH_DMA {DST_MEMORY_LAYOUT PITCH,
COMPLETION_TYPE FLUSH_DISABLE or RELEASE_SEMAPHORE, SYSMEMBAR_DISABLE} and the data words with LOAD_INLINE_DATA
(non-incrementing).

**Copy engine** (subchannel 4):

1. Pitch source or destination: OFFSET_IN_UPPER/OFFSET_IN, OFFSET_OUT_UPPER/OFFSET_OUT, PITCH_IN, PITCH_OUT,
   LINE_LENGTH_IN (bytes, or elements when remapping), LINE_COUNT.
2. Block linear source or destination: SET_SRC_BLOCK_SIZE / SET_DST_BLOCK_SIZE {WIDTH ONE_GOB, HEIGHT `y_log2`, DEPTH
   `z_log2`, GOB_HEIGHT FERMI_8}, SET_SRC_WIDTH (bytes), SET_SRC_HEIGHT, SET_SRC_DEPTH, SET_SRC_LAYER (same for DST), and the
   origin SRC_ORIGIN_X (bytes) / SRC_ORIGIN_Y (and DST). On BLACKWELL_DMA_COPY_B the block size also takes KIND_BPP: BL_32
   for TuringColor2D, BL_8 and BL_16 for the Blackwell 8-bit and 16-bit GOBs, BL_24 for Z24.
3. Optional component remapping: SET_REMAP_CONST_A/B, SET_REMAP_COMPONENTS {DST_X..DST_W each one of SRC_X..SRC_W,
   CONST_A, CONST_B or NO_WRITE; COMPONENT_SIZE = bytes - 1; NUM_SRC_COMPONENTS and NUM_DST_COMPONENTS = count - 1}. With
   remapping, widths and line lengths are in components instead of bytes. NVK uses it to copy one aspect of a packed
   depth/stencil image to or from a buffer:
   - Z24S8 depth: 1-byte components, DST_X = SRC_X, DST_Y = SRC_Y, DST_Z = SRC_Z, DST_W = NO_WRITE.
   - Z24S8 stencil: 1-byte components, DST_W = SRC_X, others NO_WRITE.
   - Z32F_S8X24 depth: 4-byte components, DST_X = SRC_X, others NO_WRITE.
   - Z32F_S8X24 stencil: two copies; the first with 1-byte components and DST_X = SRC_X, the second with 2-byte
     components and DST_Z = SRC_X (others NO_WRITE). Why two passes are needed is (unverified).
4. LAUNCH_DMA: DATA_TRANSFER_TYPE (NONE, PIPELINED, NON_PIPELINED), FLUSH_ENABLE, SEMAPHORE_TYPE, INTERRUPT_TYPE,
   SRC_MEMORY_LAYOUT and DST_MEMORY_LAYOUT (PITCH or BLOCKLINEAR), MULTI_LINE_ENABLE, REMAP_ENABLE, SRC_TYPE/DST_TYPE
   (virtual or physical).
5. NVK splits linear copies into pieces of at most 128 KiB lines (1 << 17 bytes) and loops over layers and depth slices.

Field-level definitions for all copy methods are in [TuringAndLater.Commands.md](TuringAndLater.Commands.md).

### 11.9 Macro engine (MME), Turing encoding

The 3D class (and from AMPERE_COMPUTE_B the compute class) contains a macro engine: a small processor that executes
uploaded programs when a CALL_MME_MACRO method arrives, reads its parameters from the method stream and emits methods to
the class. Turing replaced the Fermi macro engine with a new, dual-issue design used unchanged through Blackwell (with one
Blackwell change, noted below).

**Programs and calls.**

- Instruction memory is loaded through LOAD_MME_INSTRUCTION_RAM_POINTER (0x0114, word index) and
  LOAD_MME_INSTRUCTION_RAM (0x0118, data, auto-incrementing). The start address of macro `m` is set through
  LOAD_MME_START_ADDRESS_RAM_POINTER (0x011c) = m and LOAD_MME_START_ADDRESS_RAM (0x0120) = instruction word index.
- CALL_MME_MACRO(j) (0x3800 + 8j) starts macro j with its data word as the first parameter; following words written to
  CALL_MME_DATA(j) (0x3804 + 8j) are further parameters. Writing a sequence with a one-increment header (first word to
  CALL_MME_MACRO, the rest to CALL_MME_DATA) is the usual way to pass several parameters.
- SET_MME_SHADOW_SCRATCH(i) (0x3400 + 4i, 256 registers) are general-purpose state registers that both the push buffer
  and macros can write; macros read them with the STATE operation. NVK keeps per-channel state there (constant buffer 0
  address, draw counters, view mask, dynamic state shadows).
- MME data RAM: 0xc00 32-bit words reached by DREAD/DWRITE; SET_MME_DATA_RAM_ADDRESS sets the base for DMA operations;
  SET_MME_MEM_ADDRESS_A/B a GPU address; MME_DMA_READ (count) copies words from memory into data RAM; MME_DMA_SYNC writes
  a value into data RAM once DMA is done; MME_DMA_READ_FIFOED (count) makes the words at the memory address arrive as
  macro parameters, available after the EXTENDED barrier operation (below). SET_MME_DATA_FIFO_CONFIG sets the FIFO size.

**Instruction format.** Each instruction is 96 bits, stored as three 32-bit words in reverse order: word 0 of the stored
instruction holds bits 95:64, word 1 bits 63:32, word 2 bits 31:0. Bit fields:

| Bits | Field |
|---|---|
| 0 | END_NEXT: the instruction after this one is the last one executed |
| 4:1 | PRED_MODE |
| 9:5 | PRED: register tested by the predicate |
| 14:10 | ALU0 OP |
| 19:15 | ALU0 DST |
| 24:20 | ALU0 SRC0 |
| 29:25 | ALU0 SRC1 |
| 45:30 | IMM0 (16 bits) |
| 50:46 | ALU1 OP |
| 55:51 | ALU1 DST |
| 60:56 | ALU1 SRC0 |
| 65:61 | ALU1 SRC1 |
| 81:66 | IMM1 (16 bits) |
| 84:82 | OUT0 MTHD source |
| 88:85 | OUT0 EMIT source |
| 91:89 | OUT1 MTHD source |
| 95:92 | OUT1 EMIT source |

**Registers (5-bit operand codes):** 0 to 23 general registers R0 to R23; 24 ZERO (reads 0, writes discarded); 25 IMM
(the ALU's own immediate, sign-extended from 16 bits); 26 IMMPAIR (the other ALU's immediate, sign-extended); 27 IMM32
(`IMM0 << 16 | IMM1`); 28 LOAD0, 29 LOAD1 (the next parameter words: if an instruction references LOAD0 it pops one
parameter into LOAD0, and if it also references LOAD1 a second parameter into LOAD1; LOAD1 without LOAD0 is not allowed).

**Predicate:** PRED_MODE is one of 16 four-letter codes; letter `i` controls, in order, ALU0, ALU1, OUT0, OUT1. "U" means
unconditional, "T" execute if PRED is non-zero, "F" execute if PRED is zero. Codes: 0 UUUU, 1 TTTT, 2 FFFF, 3 TTUU, 4 FFUU,
5 TFUU, 6 TUUU, 7 FUUU, 8 UUTT, 9 UUTF, 10 UUTU, 11 UUFT, 12 UUFF, 13 UUFU, 14 UUUT, 15 UUUF.

**ALU operations (5-bit):** x = SRC0, y = SRC1, result written to DST.

| Code | Op | Result |
|---|---|---|
| 0 | ADD | x + y; sets carry |
| 1 | ADDC | x + y + carry (only in ALU1, paired with ADD in ALU0: 64-bit add) |
| 2 | SUB | x - y; sets borrow |
| 3 | SUBB | x - y - borrow (ALU1 after SUB in ALU0) |
| 4 | MUL | low 32 bits of signed x * y; high 32 bits kept for MULH |
| 5 | MULH | the high 32 bits of the previous MUL or MULU (sources must be ZERO) |
| 6 | MULU | unsigned multiply, low 32 bits; high kept |
| 7 | EXTENDED | special operation selected by x and y; the only known one is x = 0x1000, y = 1: wait until MME_DMA_READ_FIFOED data has arrived |
| 8 | CLZ | count leading zeros of x |
| 9 | SLL | x << (y & 31) |
| 10 | SRL | x >> (y & 31), logical |
| 11 | SRA | x >> (y & 31), arithmetic |
| 12 | AND | x & y |
| 13 | NAND | ~(x & y) |
| 14 | OR | x \| y |
| 15 | XOR | x ^ y |
| 16 | MERGE | insert a bit field of y into x: IMM bits 15:10 destination bit, 9:5 width, 4:0 source bit; result = x with bits [dst, dst+width) replaced by bits [src, src+width) of y |
| 17 | SLT | all ones if signed x < y, else 0 |
| 18 | SLTU | unsigned x < y |
| 19 | SLE | signed x <= y |
| 20 | SLEU | unsigned x <= y |
| 21 | SEQ | x == y |
| 22 | STATE | read the class's shadow state at method address `(x + y) * 4` (for example the scratch registers) |
| 23 | LOOP | repeat the next `IMM - 1` instructions (the loop body ends at this instruction + IMM - 1) `max(x, 1)` times; DST and SRC1 must be ZERO |
| 24 | JAL | jump to this instruction + IMM bits 14:0; IMM bit 15 must be set (its function is unknown); operands ZERO |
| 25 to 29 | BLT, BLTU, BLE, BLEU, BEQ | compare x with y; if the result equals IMM bit 15, jump by the 13-bit signed offset in IMM bits 12:0 (offset -4096, value 0x1000, ends the macro); DST must be ZERO |
| 30 | DREAD | DST = data RAM[x] (Blackwell: data RAM[x + IMM]) |
| 31 | DWRITE | data RAM[x] = y (Blackwell: index x + IMM) |

Two STATE operations may not be issued in the same instruction.

**Outputs.** Each of the two output slots has a method source and an emit source (3 and 4 bits): 0 none, 1 ALU0 result,
2 ALU1 result, 3 LOAD0, 4 LOAD1, 5 IMM0, 6 IMM1, 7 reserved, 8 IMM0 >> 12, 9 IMM1 >> 12, 10 IMM32 (emit only, since the
method field is 3 bits). A method source sets the current method: bits 11:0 of the value are the method address >> 2 and
bits 15:12 the auto-increment (in methods) applied after each emit. An emit source sends its value as data to the current
method, then advances the method by the increment. OUT0 is evaluated before OUT1.

**Execution.** Per instruction: pop parameters (LOAD0/LOAD1), evaluate the predicate, then ALU0, ALU1, OUT0, OUT1 in that
order, each only if its predicate letter allows it. The macro ends after the instruction following one with END_NEXT set,
or when a branch takes the 0x1000 offset. The 24 registers are not initialised.

### 11.10 Privileged registers through FECS (SET_PRIV_REG)

User channels cannot write privileged graphics registers, but a firmware method of FECS can. NVK's protocol (all through
the 3D class):

1. WAIT_FOR_IDLE.
2. SET_MME_SHADOW_SCRATCH(0) = 0, SET_MME_SHADOW_SCRATCH(1) = new value, SET_MME_SHADOW_SCRATCH(2) = mask of the bits to
   change.
3. SET_FALCON04 = register address. The FECS firmware performs `reg = (reg & ~mask) | (value & mask)` and then writes 1 to
   scratch 0.
4. Spin (in a macro: read scratch 0 with STATE and emit NO_OPERATION) until scratch 0 reads 1.

This needs FECS firmware support for the method; under GSP-RM the firmware provides it. Registers written this way by NVK:
SM dispatch control (0x419ba4, Hopper 0x4243a4), warp error report mask (0x419ea8, Hopper 0x4246a8) and the conservative
rasterisation control (0x418800, Hopper 0x420800; mask bits 24:23).

### 11.11 Barriers and cache maintenance

| Need | Methods |
|---|---|
| Shader writes visible to later shader reads (3D) | INVALIDATE_SHADER_CACHES {DATA, FLUSH_DATA} (implies a wait for idle) |
| Wait for preceding work | WAIT_FOR_IDLE (3D or compute); copy engine: a zero-sized NON_PIPELINED LAUNCH_DMA; video: host WFI |
| Texture data | INVALIDATE_TEXTURE_DATA_CACHE_NO_WFI {LINES ALL} |
| Render target data read as texture | INVALIDATE_RASTER_CACHE_NO_WFI |
| Shader global data and constants | INVALIDATE_SHADER_CACHES_NO_WFI {GLOBAL_DATA, CONSTANT} |
| Texture headers or samplers changed | INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI, INVALIDATE_SAMPLER_CACHE_NO_WFI |
| QMD rewritten | INVALIDATE_SKED_CACHES |
| CPU writes in system memory | host: before Hopper SET_REFERENCE 0, from Hopper WFI plus MEM_OP_A..D MEMBAR; then MEM_OP_D = L2_SYSMEM_INVALIDATE |
| Macro reads memory written earlier | SET_REFERENCE then MME_DMA_SYSMEMBAR (Turing and later) |

### 11.12 Queries

Every query result is a 16-byte record {64-bit value, 64-bit timestamp} written with SET_REPORT_SEMAPHORE_A..D (10.11).
Occlusion queries write ZPASS_PIXEL_CNT64 (OPERATION REPORT_ONLY, four words, FLUSH_DISABLE) at begin and end and
subtract; pipeline statistics write one REPORT_ONLY four-word record per counter at begin and end. Timestamps use
OPERATION RELEASE, release after all preceding writes, the pipeline location of the requested stage and the four-word
structure, whose second 64-bit word is the GPU time in nanoseconds. On the compute class (which has no pipeline location)
NVK issues WAIT_FOR_IDLE before a RELEASE with four words. Availability is a separate one-word RELEASE with pipeline
location ALL.

## 12. Display

Turing and later use the window-based display engine introduced with Volta. The display classes are:

| Chips | Display | Core channel | Window channel | Window immediate | Cursor | Capabilities |
|---|---|---|---|---|---|---|
| TU10x, TU11x | TU102_DISP 0xc570 | 0xc57d | 0xc57e | 0xc57b | 0xc57a | GV100_DISP_CAPS 0xc373 |
| GA10x | GA102_DISP 0xc670 | 0xc67d | 0xc67e | 0xc67b | 0xc67a | 0xc373 |
| AD10x | AD102_DISP 0xc770 | 0xc77d | 0xc67e (GA102 class) | 0xc67b | 0xc67a | 0xc373 |
| GB20x | GB202_DISP 0xca70 | 0xca7d | 0xca7e | 0xca7b | 0xca7a | GB202_DISP_CAPS 0xca73 |

GA100, GH100 and GB10x have no display. The channel protocol, the method sets, head and SOR programming, and
link training are in [DisplayEvo.md](DisplayEvo.md); under GSP-RM, mode setting is split between the host driver
(channel methods) and firmware calls for output and link control (see [GspRm.md](GspRm.md)).

Scanout surfaces are pitch or block linear; a block linear surface shared with user space is described by its DRM
modifier (9.8), whose block height and GOB layout the window channel's surface methods must be given (see
[DisplayEvo.md](DisplayEvo.md)). Which Blackwell 8-bit and 16-bit GOB layouts scanout accepts is (unverified).

## 13. Video and other engines

- **NVDEC.** One or more NVDEC engines (counts in 1.3) on their own runlists. A video channel binds the NVDEC class on
  subchannel 4 and drives it with the methods in [TuringAndLater.Commands.md](TuringAndLater.Commands.md):
  SET_APPLICATION_ID (codec), SET_CONTROL_PARAMS, SET_DRV_PIC_SETUP_OFFSET (picture parameters), SET_IN_BUF_BASE_OFFSET
  and SET_SLICE_OFFSETS_BUF_OFFSET (bitstream), SET_PICTURE_LUMA_OFFSET0..16 and SET_PICTURE_CHROMA_OFFSET0..16
  (reference and output surfaces), SET_NVDEC_STATUS_OFFSET, then EXECUTE, followed by SEMAPHORE_A..D for completion. The codec-specific
  picture structures live in memory and follow NVIDIA's open `nvdec_drv.h` layouts, which are outside this document.
  Output surfaces are NV12/P010 in block linear layout with `y_log2` = 1 (9.8).
- **NVENC, NVJPG, OFA.** Classes listed in 11.1; NVK and nouveau use none of them, and their method sets are not covered.
- **Copy engines.** Up to 10 (GA100) or 5 logical copy engines; some are tied to the graphics runlist (GRCE), the others
  have their own runlists. NVK's transfer queue uses a channel on a copy-engine runlist (kernel engine flag CE).
- **SEC2, GSP, PMU, FECS, GPCCS.** Firmware-driven falcons and RISC-V cores, see [Falcon.md](Falcon.md).

## 14. Interrupts

### 14.1 Delivery

- Turing without GSP-RM uses two trees. The PMC tree (0x000100 stall, 0x000104 non-stall, enable set 0x000160 + 4 * leaf,
  clear 0x000180 + 4 * leaf) reports unit-level sources by bit (section 5.1). The virtual function tree at 0xb80000 reports
  numbered vectors.
- From Ampere, and on Turing under GSP-RM, all interrupts use the vector tree. Vector `v` is bit `v % 32` of leaf
  `v / 32`. Leaf registers: pending (read, write 1 to clear) at 0xb81000 + 4 * leaf, enable set at 0xb81200 + 4 * leaf,
  enable clear at 0xb81400 + 4 * leaf. The top register 0xb81600 has bit `n` set when leaf 2n or 2n+1 has a pending bit.
  Disarm the whole tree by writing 0xf to 0xb81610 and re-arm by writing 0xf to 0xb81608.
- On GA100 and later without GSP-RM the units that used PMC bits have fixed bits in leaf 4 of the vector tree: display
  bit 26 (vector 154), GPIO and I2C bit 21 (vector 149), PRI ring bit 30 (vector 158). There are 8 leaves (vectors 0 to
  255). The graphics engine's vectors are read from 0x400154 bits 11:0 (stall) and 0x400160 bits 11:0 (non-stall).
- Vectors are discovered, not fixed: the fault unit's vectors from 0x100ee0 and 0x100ee4 + 4 * i, each runlist's vector
  from its +0x160 register (Ampere), the non-stall vector of an engine from GSP-RM or from the device information. With
  GSP-RM most stall interrupts go to the firmware and the host sees only non-stall (fence) interrupts and those GSP-RM
  forwards.

Handler outline:

1. Disarm the tree (write 0xf to 0xb81610).
2. Read 0xb81600; for each set bit n read leaves 2n and 2n+1; for each pending bit call the vector's handler.
3. Each handler clears its source, then the leaf bit (write the bit to 0xb81000 + 4 * leaf).
4. Re-arm the tree (write 0xf to 0xb81608).

### 14.2 FIFO interrupts (Turing without GSP-RM)

Initialise by writing 0xffffffff to 0x002100 and 0x7fffffff to 0x002140. INTR_0 (0x002100) bits:

| Bit | Source | Handling |
|---|---|---|
| 0 | BIND_ERROR | read the code from 0x00252c bits 7:0; write 1 to clear |
| 1 | CTXSW_TIMEOUT | read 0x002a30 (engine mask); for each engine e read 0x003200 + 4 * e; recover the channel group; write the mask back to 0x002a30 |
| 8 | SCHED_ERROR | code in 0x00254c bits 7:0; write 1 to clear |
| 16 | CHSW_ERROR | read 0x00256c and write the value back; write 1 to clear |
| 29 | PBDMA | for each PBDMA in 0x0025a0, read and handle its INTR_0 and INTR_1 (5.4) |
| 30 | RUNLIST | read 0x002a00; for each runlist bit set, write that bit back (wakes runlist-update waiters) |
| 31 | NON_STALL | non-stall (fence) interrupt; write 1 to clear and wake fence waiters |

Any other pending bit is masked off in 0x002140 and cleared.

CTXSW_TIMEOUT_INFO(e) (0x003200 + 4 * e): if bits 31:30 are non-zero the entry is not a real timeout and is skipped;
bits 15:14 give the context switch state: 1 LOAD (the incoming TSG ID is in bits 29:16), 2 SAVE and 3 SWITCH (the
outgoing TSG ID is in bits 13:0).

PBDMA interrupts: a METHOD-class error (bits listed in 5.4) is acknowledged by replacing the faulting method with a NOP:
write 0x80600008 to METHOD0 (+0x0c0) and clear the bits. CTXNOTVALID (INTR_1 bit 31): set bits 17:16 of +0x0ac and clear the interrupt (the
meaning of those bits is
(unverified)).
Errors in the error mask (0xc67fe000 on Turing, 0xc6afe000 from Ampere) kill the channel (10.9).

### 14.3 Ampere runlist interrupts

Per runlist, the handler reads INTR_0 (+0x100) and its enable (+0x120) and handles `status & enable`:

| Bits | Source | Handling |
|---|---|---|
| 2:0 | context switch timeout of engine e (bit e) | read +0x224 + 0x40 * e and decode it as CTXSW_TIMEOUT_INFO (14.2); recover the TSG; write the bit to +0x100 |
| 9:8 | other runlist errors (meaning (unverified)) | write the bits to +0x100 |
| 16 | PBDMA 0 of the runlist (PBDMA_CONFIG(0)) | handle its INTR_0 and INTR_1 (5.4) |
| 17 | PBDMA 1 of the runlist | as bit 16 |

Bits left unhandled are written to the enable-clear register +0x140 so they stop firing. Enable tree 0 is set to
0x000f1307 at initialisation (bits 0 to 2, 8, 9, 12 and 16 to 19; bit 12 and bits 18 and 19 are not handled by nouveau and
their meaning is (unverified)); tree 1 is unused. After handling, write 1 to INTR_RETRIGGER (+0x180). The runlist's own
vector is `rd32(base + 0x160) & 0xfff`. Teardown: clear bit 31 of +0x300 (doorbells off).

## 15. Power, clocks, thermal, reset

- Clocks, voltage, fans and power capping are owned by GSP-RM on every chip in this family (and by the PMU firmware when
  Turing runs without GSP). nouveau does not reclock Turing and later; there is nothing a host driver can safely program
  directly. See [GspRm.md](GspRm.md) for the firmware calls and [VideoBios.md](VideoBios.md) for the performance tables.
- Reset: engine resets are by the reset ID from the device information table (Turing: PMC ENABLE bit; Ampere: the reset
  register set by GSP-RM or the engine's own reset). A whole-GPU reset is a PCI function level reset or a secondary bus
  reset; after it, wait for the GFW boot again (7.1).
- Suspend and resume, as nouveau does them (driver level, both firmware models):
  1. Quiesce users: shared virtual memory and device memory migration, then display (if any heads exist).
  2. Evict every buffer object from VRAM to system memory.
  3. Wait for the kernel's copy channel and its general channel to go idle; save the fence state.
  4. Suspend the object tree: each engine and subdevice runs its fini step with the suspend flag, in reverse order of init.
     Without GSP-RM, instance memory objects that must survive (and the bootstrapped ones, such as the BAR2 page tables)
     are copied out of VRAM into system memory word by word and copied back on resume.
  5. Resume runs the object tree's init again (which rebinds BAR1/BAR2, 9.6, and restores instance memory), restores the
     fences, re-runs the VBIOS init scripts, then resumes display, memory migration and shared virtual memory.
- Suspend under GSP-RM (detail in [GspRm.md](GspRm.md) section 15): allocate a system-memory buffer of the size RM asks
  for, describe it with the 3-level radix page list, and fill a suspend/resume metadata block pointing to it. Ask RM to
  save the driver's preserved instance memory, the bootstrapped objects and the GSP non-WPR heap ("FB save/restore"). Wait
  200 ms (nouveau's empirical delay: without it Turing resets every channel after resume and runtime suspend becomes
  unreliable). Send `UNLOADING_GUEST_DRIVER` with the PM-transition flag and power level 3, then poll GSP mailbox 0
  (falcon +0x040) for 0x80000000 for up to 2 s. On Turing to Ada: reset the GSP falcon, run FWSEC-SB, then the
  booter_unload ucode on SEC2 with the metadata address in mailboxes 0/1 (0xff/0xff for a full unload); skip it if WPR2
  (0x1fa828) is already clear, and fail with EIO if WPR2 is still set afterwards. On Hopper and Blackwell: poll the
  RISC-V CPUCTL HALTED bit up to 4000 times, 1 to 2 ms apart. Resume boots RM with the suspend/resume metadata in place of the WPR
  metadata (booter_load mailboxes, or the FMC boot parameters on Hopper and later); RM restores VRAM itself, after which
  the driver frees the save buffer.
- The usable framebuffer size after the firmware's reservations is in 0x1183a4 (MiB).

## 16. Quirks and workarounds

| Item | Behaviour and workaround |
|---|---|
| Doorbell enable (Turing) | Doorbells do nothing until bit 31 of 0xb65000 is set. |
| GPPut write ordering | Write GPPut to USERD, issue a write barrier, read USERD back, then ring the doorbell; otherwise the PBDMA can read a stale GPPut. |
| VPR scrub (TU10x, GA10x, non-GSP) | If 0x1fa80c bit 4 is set at boot, run the `nvdec/scrubber.bin` ucode on NVDEC0 and check the bit again (7.2 step 2). |
| Compression without GSP | Compression tags are not initialised; use the uncompressed kind (9.4). |
| Turing PTE comptagline | Compressible kinds need COMPTAGLINE in the PTE on Turing; Ampere and later do not. |
| Helper invocation loads | Clear bit 3 of the SM dispatch control register (11.10); otherwise memory loads from helper invocations can return wrong data. |
| Out-of-range output writes | Clear bit 14 of the warp error report mask (11.10); otherwise writes to outputs not consumed by the next stage raise an exception and kill the context. |
| Unused subcontext slots | Instance block 0x2a0 + 0x10 * i set to 1 for unused subcontexts. |
| Two STATE ops in one MME instruction | Not allowed; split them. |
| MME JAL | Bit 15 of the immediate must be set. |
| Shared memory window (Hopper and later) | Must be 4 GiB aligned (0x100000000). |
| Shader local memory sizes | Per-warp size aligned to 0x200, per-TPC to 0x8000, total to 0x20000. |
| Code alignment | Shader code 128-byte aligned, the 128-byte SPH directly in front of it; SET_PIPELINE_PROGRAM_PREFETCH is capped at 127 units of 256 bytes. |
| BAR1/BAR2 TLB flush | Use ALL_PDB with HUB_ONLY (0x7 in TLB_FLUSH_CTRL). |
| Blackwell MME DREAD/DWRITE | The immediate is added to the address. |


## 17. Kernel-to-user interface

This section describes the interface of the Linux nouveau DRM driver that NVK uses; another kernel needs to provide the
same services in its own form.

**ioctls** (DRM command base 0x40 + number): GETPARAM 0x00, CHANNEL_ALLOC 0x02, CHANNEL_FREE 0x03, GROBJ_ALLOC 0x04
(deprecated), NVIF 0x07, SVM_INIT 0x08, SVM_BIND 0x09, VM_INIT 0x10, VM_BIND 0x11, EXEC 0x12, GET_ZCULL_INFO 0x13,
GEM_NEW 0x40, GEM_PUSHBUF 0x41 (legacy), GEM_CPU_PREP 0x42, GEM_CPU_FINI 0x43, GEM_INFO 0x44.

**GETPARAM** {u64 param, u64 value}:

| Param | Value |
|---|---|
| 3 PCI_VENDOR, 4 PCI_DEVICE | PCI IDs |
| 5 BUS_TYPE | 0 AGP, 1 PCI, 2 PCIe, 3 SoC (an integrated GPU reports 1 or 2 by its bus) |
| 8 FB_SIZE | VRAM available to buffers, in bytes |
| 9 AGP_SIZE | GART space available, in bytes |
| 11 CHIPSET_ID | chipset (1.2) |
| 12 VM_VRAM_BASE | 0 (deprecated) |
| 13 GRAPH_UNITS | bits 7:0 GPC count, bits 31:8 total TPC count, bits 63:32 ROP count |
| 14 PTIMER_TIME | current GPU time in ns |
| 15 HAS_BO_USAGE, 16 HAS_PAGEFLIP | 1 |
| 17 EXEC_PUSH_MAX | maximum push entries per EXEC |
| 18 VRAM_BAR_SIZE | BAR1 size |
| 19 VRAM_USED | VRAM in use |
| 20 HAS_VMA_TILEMODE | 1: buffer tile mode can be set per mapping |

**CHANNEL_ALLOC**: {u32 fb_ctxdma_handle, u32 tt_ctxdma_handle, s32 channel (out), u32 pushbuf_domains, u32
notifier_handle, struct {u32 handle, u32 grclass} subchan[8], u32 nr_subchan}. On Kepler and later `tt_ctxdma_handle` selects
the engine: 0x01 graphics (and compute), 0x30 copy, 0x300 NVDEC. The kernel returns the classes available on the channel
in `subchan`.

**Memory**: GEM_NEW {info {u32 handle, u32 domain, u64 size, u64 offset, u64 map_handle, u32 tile_mode, u32 tile_flags},
u32 channel_hint, u32 align}. Domains: bit 0 CPU, 1 VRAM, 2 GART, 3 MAPPABLE, 4 COHERENT, 5 NO_SHARE. On Fermi and later
`tile_flags` bits 15:8 carry the PTE kind (bit 3 NONCONTIG is reported back by GEM_INFO) and `tile_mode` the block layout
`(y_log2 << 4) | (z_log2 << 8)` (9.8).

**VM_INIT** {u64 kernel_managed_addr, u64 kernel_managed_size}: switches the client to user-managed virtual addresses,
keeping the given range for the kernel. **VM_BIND** {u32 op_count, u32 flags (RUN_ASYNC 1), u32 wait_count, u32 sig_count,
u64 wait_ptr, u64 sig_ptr, u64 op_ptr}, each op {u32 op (0 MAP, 1 UNMAP), u32 flags (SPARSE 1 << 8), u32 handle, u32
pad, u64 addr, u64 bo_offset, u64 range}. A sparse map creates PTEs with the sparse encoding (9.2, 9.3).

**EXEC** {u32 channel, u32 push_count, u32 wait_count, u32 sig_count, u64 wait_ptr, u64 sig_ptr, u64 push_ptr}; each push
{u64 va, u32 va_len, u32 flags (NO_PREFETCH 1)}; each sync {u32 flags (type in bits 3:0: 0 syncobj, 1 timeline syncobj), u32
handle, u64 timeline_value}. The kernel writes one GPFIFO entry per push (10.4), then its fence (10.10).

**User-space doorbell**: user space may map the usermode object (TURING_USERMODE_A and later) and read the PTIMER from it
(0x080/0x084), but NVK submits only through EXEC.

## 18. Implementation checklist

1. Identify the chip from BOOT_0 / BOOT_42 and select the per-chip tables (1.1, 1.3, 3).
2. Map BAR0, find BAR1/BAR2, set the DMA mask (47 or 52 bits).
3. Wait for GFW boot (Turing to Ada) or FSP boot (Hopper, Blackwell) (7.1).
4. Load and boot GSP-RM ([GspRm.md](GspRm.md)), or on Turing and GA102 to GA107 the non-GSP path (7.2, 7.3).
5. Read the device information table (4.4) or query engines from GSP-RM.
6. Build page tables in the version 2 or version 3 format (9.1 to 9.3); implement TLB flush (9.5) and BAR binding (9.6).
7. Set up fault buffers and handle faults (9.7).
8. Allocate channels: instance block, RAMFC, USERD, GPFIFO (10.2 to 10.4); runlists (10.6) or GSP-RM channel allocation;
   doorbell token (10.7).
9. Implement the submission path: GPFIFO entry, GPPut, barrier, doorbell (6, 10.4); fences with host semaphores (10.10).
10. Interrupts: vector tree, non-stall fence interrupts, FIFO and PBDMA errors and recovery (14, 10.9).
11. User-space side: image layout (9.8), format tables ([TuringAndLater.Formats.md](TuringAndLater.Formats.md)), texture
    headers and samplers, 3D initialisation (11.2), shader binding (11.3), constant buffers (11.4), compute dispatch with
    QMDs (11.6), draws (11.7), copies (11.8), macros (11.9), barriers (11.11), queries (11.12).
12. Display through [DisplayEvo.md](DisplayEvo.md).
13. Verify: run simple fills and copies, compare block linear results against the GOB formulas (9.8), then a 3D clear and a
    compute dispatch writing a buffer.

## 19. Open gaps

- GSP-RM protocol, display programming, clocks, power and thermal control are deferred to [GspRm.md](GspRm.md),
  [DisplayEvo.md](DisplayEvo.md) and [VideoBios.md](VideoBios.md); this document does not repeat them.
- Hopper (GH100) and GB10x are described only as far as nouveau and NVK handle them; their engine counts are not stated by
  the sources.
- The PCI device ID to chip mapping is not provided (identification uses BOOT_0/BOOT_42).
- Meanings of the RAMFC constants (0x030, 0x084, 0x094, 0x0f4, 0x0f8), of the TSG entry word `(128 << 24) | (3 << 16)`,
  and of the value 1 in unused subcontext slots are (unverified).
- The name and full meaning of 0xb65000 (doorbell enable on Turing) and of Ampere runlist offsets +0x094 and +0x300 are
  (unverified).
- BAR2 bind bit 30 ("halve") and the runlist base target encoding are (unverified).
- The remaining bits of fault buffer entry info0 (including whether the engine ID extends to bit 8), whether software
  must clear an entry's VALID bit, and the mapping of fault buffer 0 to non-replayable and 1 to replayable faults are
  (unverified).
- TU102 MMU engine IDs 8 and 9: NVIDIA's `dev_fault.h` gives 8 perf and 9 IFB, nouveau's table the reverse (9.7).
- The meaning of the 0x1fac80/0x1facc4/0x1facc8/0x1faccc copies of the FB configuration registers (5.5) is (unverified).
- The non-GSP graphics bring-up of 7.3 follows nouveau; the names and full meaning of the individual GPC, TPC and ROP
  writes (for example 0x419bd8, 0x4188a4, 0x40a790, the per-TPC 0x430/0x610/0x72c values) are (unverified).
- Clock, voltage and power management on Turing without GSP-RM is done by the PMU firmware that nouveau does not load;
  nouveau does not reclock these chips, so no reclocking sequence is documented.
- Non-GSP suspend on Turing relies on nouveau's generic object-tree fini/init; whether any Turing-specific register must
  be saved beyond instance memory is (unverified).
- The exact effect of SET_PS_WARP_WATERMARKS and SET_PS_REGISTER_WATERMARKS values (11.2) is (unverified).
- The GOB byte arrangement of FermiZS and BlackwellZ24, and GOB order inside a block with `x_log2` > 0, are (unverified).
- The 16-sample (4x4) sample layout is unknown.
- The meaning of "PLC" in the compressible kinds is (unverified).
- ETC2, EAC and ASTC formats are exposed only on Tegra; whether discrete chips decode them is (unverified).
- The Blackwell host class headers in Mesa are reduced extracts; methods missing from them (for example the legacy
  SEMAPHOREA..D) may still exist on the hardware (unverified).
- Whether TURING_COMPUTE_A accepts QMD version 2.3 is (unverified).
- MME: the EXTENDED operation other than the DMA FIFO barrier, and bit 15 of the JAL immediate, are unknown.
- CHECK_SPH_VERSION is programmed with 3 while the SPH layout is version 4; the relation is (unverified).
- Access codes in the generated tables (`RWXVF` and similar) are copied from the hardware reference headers; their exact
  semantics are inferred.
- NVENC, NVJPG and OFA method sets are not covered; NVDEC picture structures are not covered.
- Which Blackwell GOB layouts display scanout accepts is (unverified).
- Why NVK copies the stencil aspect of Z32F_S8X24 in two passes is (unverified).
- The meaning of PBDMA +0x0ac bits 17:16 and of Ampere runlist INTR_0 bits 8 and 9 is (unverified).
- How the kernel binds the 2D and copy objects to subchannels 3 and 4 is (unverified).
