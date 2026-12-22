# NVIDIA memory and channel infrastructure (all generations)

This document describes the memory and command-submission machinery shared by every NVIDIA GPU from NV04 to Blackwell, as far
as a driver needs it: video-memory sizing and allocation, instance memory and the BAR apertures, the page-table formats of each
MMU generation, DMA objects and the object hash table, the PFIFO channel structures (RAMFC, RAMHT, RAMRO, the instance block,
USERD), runlists, channel groups and PBDMAs, the pushbuffer and GPFIFO encodings with every method-header format, fences and
semaphores, MMU fault reporting and channel recovery, and the nouveau kernel-to-user interface (the legacy ABI16 pushbuf
interface and the VM_BIND/EXEC interface).

Companion files in this folder:

- [MemoryAndFifo.Tables.md](MemoryAndFifo.Tables.md): the PTE storage-kind tables (NV50, GF100, GM200, TU102), every MMU fault
  engine, reason, hub-client, GPC-client and access enumeration from GF100 to TU102, the NV50 VM-trap enumerations, the PBDMA
  interrupt bit names, and every definition of the GH100 MMU format header (VER3 PDE, dual PDE and PTE, PCF values).
- [MemoryAndFifo.HostClasses.md](MemoryAndFifo.HostClasses.md): the host methods, GPFIFO entry fields, pushbuffer header fields
  and USERD layout of every GPFIFO channel class from NV50 (0x506f) to Blackwell (0xca6f).

Related documents: [NV30NV40.md](NV30NV40.md) (the NV3x/NV4x chip document, with the PGRAPH side of the pre-NV50 object
model and the tiling and Z-compression regions), [NV50Tesla.md](NV50Tesla.md), [NVC0Fermi.md](NVC0Fermi.md),
[NVE0Kepler.md](NVE0Kepler.md), [MaxwellPascal.md](MaxwellPascal.md), [TuringAndLater.md](TuringAndLater.md) and
[Tegra.md](Tegra.md) (the per-generation chip documents: PGRAPH, context switching, the interrupt tree, the integrated parts),
[GspRm.md](GspRm.md) (GSP-RM, which owns the FIFO and MMU on GH100 and later and optionally on TU102 to AD10x),
[Falcon.md](Falcon.md) (the falcon and RISC-V microcontrollers, including the VPR scrubber), [VideoBios.md](VideoBios.md)
(the VBIOS memory-type tables), [DisplayEvo.md](DisplayEvo.md) (the display channels, which have their own DMA-channel
format), [ShaderIsa.md](ShaderIsa.md) (shader instructions; not used here).

Register offsets are BAR0 (MMIO) byte offsets unless noted. "ms" timeouts are the ones nouveau uses; the hardware does not
specify them. A fact taken from a source other than nouveau or Mesa names that source in brackets beside it ([envytools],
[hwref TU104], [nvgpu], [open-rm]; the exact files are in section 2). What no source settles is listed in section 19, together
with the hardware test that would settle it.

## 1. Scope and identification

### 1.1 Generations covered

The chip generation comes from PMC_BOOT_0 (0x000000); the decoding into the chipset numbers used below (0x50 NV50, 0xc0
GF100, 0xe4 GK104, 0x117 GM107, 0x162 TU102, ...) is described in the chip documents. This table lists what changes in the
memory and FIFO blocks.

| Generation | Chipsets | Channel model | Channels | Channel class | MMU / page tables | GPU VA |
|---|---|---|---|---|---|---|
| NV04/NV05 | 0x04, 0x05 | PIO + DMA pushbuffer, CACHE1, RAMFC 32 B | 16 | 0x006b (NV03_CHANNEL_DMA) | None for the GPU; DMA objects; PCI GART page list in a DMA object | 32-bit DMA objects |
| NV10/NV11/NV15/NV1A | 0x10-0x1a | as NV04, RAMFC 32 B with REF_CNT | 32 | 0x006e (NV10_CHANNEL_DMA) | as NV04 | as NV04 |
| NV17-NV2x/NV3x | 0x17-0x3x | as NV10, RAMFC 64 B, semaphores, CALL/RETURN from NV25 | 32 | 0x176e (NV17_CHANNEL_DMA) | as NV04 | as NV04 |
| NV40 family | 0x40-0x4e, C51-C73 | as NV17, RAMFC 128 B, RAMFC moved | 32 | 0x406e (NV40_CHANNEL_DMA) | NV04 GART, or NV41/NV44 PCIe GART tables | as NV04 |
| NV50 (Tesla 1) | 0x50 | GPFIFO, per-channel instance block, runlist | 128 | 0x506f | NV50 two-level, PD in the instance block | 40 bits |
| G84-GT21x, MCP7x/MCP89 | 0x84-0xaf | as NV50, smaller RAMFC, engine area | 128 | 0x826f (G84-G98), 0x866f in class headers for GT21x | NV50 format | 40 bits |
| Fermi | 0xc0-0xd9 | GPFIFO, RAMFC in the instance block, PBDMAs, PFIFO-wide runlist | 128 | 0x906f | GF100 two-level, big page 64 or 128 KiB | 40 bits |
| Kepler | 0xe0-0xf1, 0x106-0x108, 0xea (GK20A) | Multiple runlists (one per engine), PTOP, channel RAM at 0x800000 | 4096 (GK104), 1024 (GK208), 128 (GK20A) | 0xa06f, 0xa16f (GK110) | GF100 format | 40 bits |
| Maxwell | 0x117-0x12b | as Kepler; TSG entries in the runlist | 2048 (GM107), from 0x2008 (GM200+) | 0xa16f (GM107), 0xb06f (GM200) | GF100 format, sparse support (GM200) | 40 bits |
| Pascal | 0x130-0x13b | as Maxwell, runqueue selector in the runlist | from 0x2008 | 0xc06f | GP100 "VER2" five-level, 2 MiB pages, replayable faults | 49 bits |
| Volta | 0x140 | 16-byte runlist entries with USERD and instance, subcontexts, fault buffers in the MMU | from 0x2008 | 0xc36f | VER2 | 49 bits |
| Turing | 0x162-0x168 | as Volta; doorbell in USERMODE, runlist registers at 0x2b00 | from 0x2008 | 0xc46f | VER2; MMU registers moved to 0xb83000 | 49 bits |
| Ampere/Ada | 0x170-0x19x | Per-runlist register blocks found through PTOP, channel RAM per runlist | per runlist | 0xc56f | VER2 | 49 bits |
| Hopper | 0x180 (GH100) | GSP-RM only | from GSP-RM | 0xc86f | VER3 six-level with PCF | 57 bits |
| Blackwell | 0x1a0 (GB10x), 0x1b0 (GB20x) | GSP-RM only; doorbell token bit 30 on GB20x | from GSP-RM | 0xc96f, 0xca6f | VER3 | 57 bits |

The chipset numbers in the GH100/GB rows are the families nouveau uses; see [TuringAndLater.md](TuringAndLater.md) and
[GspRm.md](GspRm.md) for the exact identification. On TU102 to AD10x nouveau can run either directly on the hardware or on
GSP-RM; everything in sections 9 and 10 below that names a register is the direct (non-GSP) path. On GH100 and later the host
never programs the FIFO or the MMU invalidate registers itself: GSP-RM allocates channels and runlists and the host only builds
page tables, writes GPFIFO entries, USERD GP_PUT and rings the doorbell.

### 1.2 Integrated parts

- NV1A (nForce IGP) and NV1F (nForce2 IGP) take "VRAM" from system memory, sized from the host bridge (section 9.1).
- C51/MCP6x (NV4x IGPs) are handled as NV44-class chips; their VRAM is stolen memory whose size is reported through 0x10020c
  like discrete NV4x. No source gives a per-IGP sizing rule different from that one; the boards were not checked (section 19,
  hardware tests). nouveau reports the memory type of NV4E (C51) as unknown.
- MCP77/MCP79 (0xaa, 0xac) and MCP89 (0xaf) use NV50-format page tables with no compression; VRAM is a stolen system-memory
  range given by 0x100e10/0x100e14 (section 9.1). Every "VRAM" PTE on these chips uses aperture 3 (system non-coherent) with
  the stolen base added to the address (9.5.1).
- GK20A, GM20B, GP10B and later Tegra GPUs have no VRAM at all: every allocation is system memory, mapped with the
  non-coherent aperture, and there is no BAR2 ([Tegra.md](Tegra.md)). GK20A encodes that aperture as 3 (the GF100 encoding);
  GM20B and GP10B encode it as 0 (9.5.2).

## 2. Sources

Everything here was taken from the following, read as reference only:

- Linux 21eda3ea, `drivers/gpu/drm/nouveau`: `nvkm/subdev/fb` (VRAM sizing, tiling regions, flush page, NV50 VM trap),
  `nvkm/subdev/mmu` (every page-table format, kind tables, TLB invalidate, BAR VMM), `nvkm/subdev/instmem`, `nvkm/subdev/bar`,
  `nvkm/engine/dma` (DMA objects), `nvkm/engine/fifo` (every PFIFO generation, RAMHT, runlists, channel groups, PBDMA
  interrupts, MMU fault decoding, recovery), `nvkm/subdev/top` (PTOP), `nvkm/subdev/fault` (replayable fault buffers),
  `nvkm/subdev/vfn` (USERMODE), `nvif/chan*.c` (GPFIFO ring management), `nouveau_dma.[ch]`, `nouveau_chan.c`,
  `nouveau_fence.c` and `nv04/nv10/nv17/nv50/nv84/nvc0/gv100_fence.c`, `nouveau_gem.c`, `nouveau_abi16.c`, `nouveau_exec.c`,
  `nouveau_uvmm.c`, `nouveau_bo.c`; the hardware reference headers `include/nvhw/class/*.h` and `include/nvhw/ref/*/*.h`.
- Linux 21eda3ea, `include/uapi/drm/nouveau_drm.h` (the uAPI).
- Mesa 3a97c266, `src/nouveau/headers/nvidia/classes/cl*6f.h` (all GPFIFO channel classes, generated into the HostClasses
  companion) and `src/nouveau/headers/nv_push.h` (how NVK encodes headers).
- Mesa 3a97c266, `src/nouveau/headers/nvidia/hwref/` (NVIDIA's published hardware reference headers): `maxwell/gm107/dev_mmu.h`
  (GF100-family PDE/PTE fields), `pascal/gp100/dev_mmu.h` and `dev_fb.h` (VER2 fields, GP100 fault buffer),
  `volta/gv100/dev_fb.h`, `dev_mmu.h` and `dev_fault.h` (fault-buffer registers, MMU engine ids), `turing/tu102/dev_mmu.h`,
  `ampere/ga100/dev_runlist.h` (per-runlist block and channel RAM fields), `hopper/gh100/dev_mmu.h` (VER3). Where this document
  gives a field from these headers it says "hwref"; nouveau does not necessarily use every such field.

Sources used to close the gaps of the first version (all read only; each fact taken from them carries the tag in brackets):

- [hwref TU104], [hwref GA100], [hwref GV100]: NVIDIA's published register manuals, `nvidia-open-gpu-doc/manuals/`
  `turing/tu104/` (`dev_ram.ref.txt` RAMFC, RAMIN, USERD, runlist entries, pushbuffer and GPFIFO formats; `dev_pbdma.ref.txt`
  PBDMA registers, interrupts, TIMEOUT, INTR_STALL, CONFIG, SET_CHANNEL_INFO, SEM_EXECUTE, ACQUIRE; `dev_fifo.ref.txt`
  PFIFO interrupts, runlist 0x2b00 registers, CTXSW timeout info, timeouts, PCCSR channel RAM; `dev_vm.ref.txt` fault buffers,
  invalidate, fault status; `dev_mmu_fault.ref.txt` fault-buffer entry; `dev_bus.ref.txt` BAR0 window and BAR bindings;
  `dev_ctrl.ref.txt` VIRTUAL_CHANNEL_CFG; `dev_usermode.ref.txt` doorbell handle; `dev_nv_xve3g_fn0.ref.txt` PCI BARs;
  `pri_mmu_both.ref.txt`, `pri_mmu_hub.ref.txt`, `pri_mmu_hshub.ref.txt` MMU control, invalidate, debug buffers, HSMMU),
  `ampere/ga100/` (`dev_runlist.ref.txt`, `dev_ram.ref.txt`, `dev_pbdma.ref.txt` INTR_NOTIFY, `dev_nv_xve3g_fn0.ref.txt`) and
  `volta/gv100/` (`dev_mmu.ref.txt` kinds, `pri_mmu_hshub.ref.txt`); the published host class header
  `classes/host/clc76f.h`.
- [open-rm]: NVIDIA's open kernel modules 620.85.02 (`nvidia-open-gpu-kernel-modules`): published reference headers
  `src/common/inc/swref/published/` (`maxwell/gm107/dev_fb.h`, `dev_mmu.h`; `pascal/gp100/dev_fb.h`; `disp/v02_04` and
  `disp/v03_00/dev_disp.h`) and the driver sources `src/nvidia/src/kernel/gpu/mem_sys/arch/maxwell/kern_mem_sys_gm107.c`
  (system-memory flush buffer) and `src/nvidia/src/kernel/gpu/disp/inst_mem/arch/v03/disp_inst_mem_0300.c` (display DMA
  objects).
- [nvgpu]: NVIDIA's Tegra GPU driver (`nvgpu/drivers/gpu/nvgpu`): generated register headers `include/nvgpu/hw/gk20a`,
  `gm20b`, `gp10b`, `gv11b` (`hw_pbdma_*.h`, `hw_fifo_*.h`, `hw_ram_*.h`, `hw_gmmu_*.h`, `hw_fb_*.h`) and
  `gk20a/fifo_gk20a.c`, `gk20a/mm_gk20a.c`.
- [envytools]: the envytools reverse-engineering database and documentation: `rnndb/bus/pmc.xml`, `rnndb/bus/pbus.xml`,
  `rnndb/fifo/nv4_pfifo.xml`, `g80_pfifo.xml`, `gf100_pfifo.xml`, `rnndb/memory/g80_pfb.xml`, `nv10_pfb.xml`;
  `docs/hw/memory/g80-vm.rst` (channel structure, DMA objects, NV50 page tables), `docs/hw/bus/pbus.rst`,
  `docs/hw/memory/g80-remap.rst`, `docs/hw/fifo/intro.rst`, `dma-pusher.rst`, `puller.rst`. envytools is
  reverse-engineered; where it and nouveau disagree, the text gives both and says which one mainline follows.

Generated material: the two companion files were produced by a script that parses the C tables and header definitions listed
above; regenerate them rather than editing by hand. Two prose lines were corrected in place after generation (the kind
markers in Tables section 1 and the AMPERE_CHANNEL_GPFIFO_B heading in HostClasses); carry those corrections into the
generator.

## 3. Hardware overview

### 3.1 Memory spaces

A GPU memory access names an **aperture** and an address:

- **VRAM** (video memory, "vidmem", FB): the board's local memory, behind the frame-buffer controller (PFB) and, from GF100, the
  L2 cache (LTC). On integrated parts VRAM is replaced by stolen or ordinary system memory.
- **System memory, coherent** ("SYS_MEM_COHERENT", nouveau's HOST target): host RAM reached over PCIe with snooping.
- **System memory, non-coherent** ("SYS_MEM_NONCOHERENT", NCOH): host RAM without snooping; the CPU must map it uncached or
  write-combined, or flush.
- **Peer memory** (GH100 VER3 PTE aperture 1): another GPU's memory over NVLink or PCIe peer-to-peer (not used by nouveau).

Up to NV4x the GPU has no general MMU: engines address memory through **DMA objects** (context DMAs, "ctxdma"), 16-byte
descriptors giving a base, a limit and a target. A DMA object for system memory either names a physically contiguous range or
points at a page list (the NV04 PCI GART); NV41 and NV44 add a real GART page table for PCIe system memory. From NV50 every
channel has a **virtual address space** described by page tables, and DMA objects survive only as windows into that space
(NV50 to GF100) and for the display engine.

### 3.2 Instance memory

**Instance memory** (instmem, PRAMIN, RAMIN) is the VRAM the GPU reads its own control structures from: DMA objects, the
RAMHT, RAMFC, graphics contexts, and from NV50 the channel instance blocks and page tables. On NV04-NV4x it is the top of VRAM,
seen through a window at BAR0 0x700000 (and on NV40 also through PCI BAR2/BAR3). From NV50 it is any VRAM, reached through a
movable 1 MiB BAR0 window or mapped through the BAR2 (NV50) or BAR3 (later "BAR2") virtual aperture.

### 3.3 Channels

A **channel** is one stream of commands. Each has:

- a **pushbuffer**: memory containing 32-bit method headers and data (section 10.3);
- a control area, **USERD**: the PUT/GET pointers the host writes and reads (section 10.2);
- a saved state, **RAMFC** ("FIFO context"): the copy of the FIFO registers kept while the channel is not loaded;
- from NV50, an **instance block**: a 4 KiB (64 KiB on NV50/G84) block in instance memory holding RAMFC, the page-directory
  pointer and the pointers to each engine's context;
- up to NV50, a **RAMHT** (hash table) that maps the 32-bit object handles used by SET_OBJECT to DMA or engine objects.

Commands go through **subchannels**: eight slots per channel, each bound to one object (an engine class instance) with method
0x0000 SET_OBJECT. Methods 0x0000-0x00fc are host (PFIFO) methods understood by the channel itself; methods from 0x0100 go to
the engine bound to the subchannel.

### 3.4 Fetching commands

- **NV04-NV4x**: PFIFO has one active channel at a time. The **DMA pusher** reads the pushbuffer from GET up to PUT, decodes
  headers and fills **CACHE1**, a small FIFO of (method, data) pairs. The **puller** takes entries from CACHE1, looks object
  handles up in RAMHT, and hands methods to PGRAPH (or other engines) or raises a software-method interrupt. Switching
  channels saves CACHE1/DMA state into RAMFC and loads the next channel's.
- **NV50 and later**: each channel has a **GPFIFO** (indirect buffer, "IB"), a ring of 8-byte entries each pointing at a
  segment of pushbuffer. The host writes entries and advances GP_PUT. A **PBDMA** (pushbuffer DMA unit, "runqueue" in nouveau)
  fetches entries and segments, decodes methods and sends them to its engine. Which channels are scheduled is described by a
  **runlist** in memory, and from Kepler there is one runlist per engine (or group of engines) with one or more PBDMAs serving
  it. Kepler adds **TSGs** (time-slice groups, "channel groups"), sets of channels sharing one engine context and timeslice.

### 3.5 Engines served

| Generation | Engines on PFIFO (engine numbers used in RAMHT, runlists or fault reports) |
|---|---|
| NV04-NV4x | 0 software, 1 PGRAPH, 2 PMPEG (NV31+/NV40) |
| NV50 | 0 software/DMA, 1 GR, 2 MPEG |
| G84-GT21x | 0 software/DMA, 1 GR, 2 MPEG (MSPPP on G98+), 3 ME (CE on G98+), 4 VP (MSPDEC), 5 CIPHER (SEC), 6 BSP (MSVLD) |
| GF100 | 0 GR, 1 MSPDEC, 2 MSPPP, 3 MSVLD, 4 CE0, 5 CE1, 15 software (runlist engine indexes) |
| GK104+ | Discovered from PTOP (section 5.10): GR, CEn, MSPDEC/MSPPP/MSVLD, MSENC, VIC, SEC2, NVENCn, NVDECn, NVJPG, OFA, GSP |

## 4. Bus resources

### 4.1 PCI BARs

| BAR | NV04-NV3x | NV40 family | NV50-G9x | GF100 and later |
|---|---|---|---|---|
| BAR0 | 16 MiB MMIO | 16 MiB MMIO | 16 MiB MMIO | 16 MiB MMIO, not prefetchable. TU104: 32-bit only, base field [31:24] of config offset 0x10, so exactly 16 MiB; GA100: the same 16 MiB, but ADDRESS_TYPE and PREFETCHABLE are strap-set there, so the BAR may read back as 64-bit (ADDRESS_TYPE 2) and prefetchable [hwref TU104/GA100 dev_nv_xve3g_fn0]. No published manual for GH100 or later gives a BAR0 size; read it from the BAR as for any PCI device |
| BAR1 | VRAM aperture (linear, physical) | VRAM aperture | VM aperture through the BAR1 page tables (section 9.6) | VM aperture through the BAR1 VMM; also holds USERD on GF100-GP10x |
| BAR2/3 | none | PRAMIN (instance memory) window: PCI resource 2, or 3 when BAR0/BAR1 are 64-bit | BAR3 in PCI numbering ("BAR2" in nouveau): VM aperture for instance memory | "BAR2": VM aperture for instance memory, page tables and runlists (absent on GK20A/GM20B) |

On TU104 the PCI header fixes the rest [hwref TU104 dev_nv_xve3g_fn0]: BAR1 is 64-bit and prefetchable with a minimum size of
64 MiB (base field [31:26]) at config 0x14/0x18; the instance-memory BAR is 64-bit and prefetchable with a minimum of 16 MiB
(base [31:24]) at config 0x1c/0x20 (PCI resource 3); config 0x24 (PCI resource 5) is an I/O BAR (bit 0 reads 1).

nouveau calls the PCI resource that maps instance memory "BAR2" whatever its PCI index; this document follows that. On a
64-bit BAR layout the index is computed after the 64-bit BARs (BAR0 at resource 0, BAR1 at 1-2, the instance BAR at 3).

### 4.2 BAR0 regions used here

| Range | Use | Chips |
|---|---|---|
| 0x002000-0x003fff | PFIFO (CACHE1, interrupts, RAMHT/RAMFC configuration, channel mode) | NV04-NV50 |
| 0x002000-0x002fff | PFIFO control (interrupts, runlists, preempt, engine status, fault reporting) | GF100-TU10x |
| 0x003000-0x003fff | Channel table (NV50: 0x002600 instead), PBDMA idle state (GK104+, 0x3080) | GF100 |
| 0x040000-0x05ffff | PBDMA registers, stride 0x2000 (0x800 on GA100+) | GF100+ |
| 0x100000-0x101fff | PFB and MMU (VRAM configuration, tiling, flush page, TLB invalidate, fault buffers on GV100) | all |
| 0x001700-0x00171f | BAR and instance-memory control (BAR0 PRAMIN window base, BAR1/BAR2 binding, flush) | NV50+ |
| 0x022400-0x0227ff | PTOP (device information table, unit counts) | GK104+ |
| 0x700000-0x7fffff | PRAMIN window (1 MiB on NV50+, the start of instance memory on NV04-NV4x) | all |
| 0x800000-0x9fffff | PIO/DMA USERD (NV04-NV3x, 64 KiB per channel); channel RAM (GK104-TU10x, 8 bytes per channel) | NV04-NV3x, GK104+ |
| 0xc00000-0xcfffff | USERD (NV40: 0x1000 per channel; NV50: 0x2000 per channel) | NV40, NV50 |
| 0x810000 (+0x10000) | USERMODE (doorbell, PTIMER copy) | GV100 |
| 0xb80000 + 0x30000 | USERMODE | TU102, GA100+ (non-GSP) |
| 0xb65000 + 4i | NV_CTRL_VIRTUAL_CHANNEL_CFG(i), i = 0..63: [11:0] MASK (reset 0xfff), [27:16] SET, bit 31 PENDING_ENABLE [hwref TU104 dev_ctrl]; the same register GA100 moved into the runlist block (+0x300). nouveau's "doorbell enable" sets bit 31 of entry 0 | TU102 |
| 0xb80f40-0xb80f50 | BAR1/BAR2 binding and status | TU102+ |
| 0xb83000-0xb830ff | MMU fault buffers, invalidate | TU102+ |

### 4.3 Interrupts

PFIFO, the MMU (fault buffers), PFB and the BARs signal through the PMC interrupt tree (PMC_INTR 0x000100 bits; on TU102 and
later the vector-based tree in [TuringAndLater.md](TuringAndLater.md)). The PFIFO bit is 0x00000100 in PMC_INTR from NV04
to TU10x. PMC_INTR (0x000100) bits that matter here [envytools rnndb/bus/pmc.xml, bitset nv_pmc_intr], which agree with
nouveau's per-chip interrupt tables (`nvkm/subdev/mc/nv50.c`, `g84.c`, `gf100.c`):

| Bit | NV04-G80 | G84-GT21x | GF100+ |
|---|---|---|---|
| 0 (0x1) | PVPE (NV17+; nouveau's MPEG on NV50) | PVPE (to G98, and GT200) or PPPP (G98+, MCP77+) | PPPP (to GM107) |
| 5 / 6 / 7 | | | PCOPY0 / PCOPY1 / PCOPY2 (GK104+) |
| 8 (0x100) | PFIFO | PFIFO | PFIFO |
| 12 (0x1000) | PGRAPH | PGRAPH | PGRAPH |
| 13 (0x2000) | | UNK13 (GT215) | PBFB (one bit per FB partition in 0x000180) |
| 14, 15, 17 | | PCIPHER/PSEC, PBSP/PVLD, PVP2/PPDEC | 15 PVLD and 17 PPDEC to GM107; 15 PSEC2 and 17 PVDEC from GM107 |
| 20 (0x100000) | PTIMER | PTIMER | PTIMER |
| 21 (0x200000) | PNVIO (GPIO, I2C; G80+) | PNVIO | PNVIO |
| 24 (0x1000000) | PCRTC (to G80) | | PDAEMON |
| 25 (0x2000000) | PCRTC2 (to G80) | | PMFB (one bit per partition in 0x00017c; nouveau: LTC) |
| 26 (0x4000000) | PDISPLAY (G80+) | PDISPLAY | PDISPLAY |
| 27 (0x8000000) | | UNK27 (GT215) | PFFB |
| 28 (0x10000000) | PBUS (BAR faults, PRAMIN errors) | PBUS | PBUS |
| 29 (0x20000000) | | PPCI | PPCI |
| 30 (0x40000000) | | | PIBUS (priv ring) |
| 31 | SOFTWARE (write 1 to raise) | SOFTWARE | SOFTWARE |

The NV50-family PFB VM trap has no PMC bit of its own: nouveau polls it (0x100c90) whenever any of PMPEG (bit 0), PFIFO (8) or
PGRAPH (12) interrupts on NV50 (FB mask 0x00001101), and additionally on the G84 engine bits 14, 15 and 17 (mask 0x0002d101),
because a VM trap is always reported together with the faulting engine's own interrupt. On GF100+ the FB unit owns bit 13
(PBFB) and bit 27 (PFFB), together 0x08002000. GT215 and later have a second, non-stall tree at 0x000104 with enable 0x000144
(bit 8 PFIFO only on GT215:GF100; the full layout on GF100+) and a tree routed to PDAEMON at 0x000108/0x000148; the enables
0x000140/0x000144/0x000148 have only bit 0 (hardware) and bit 1 (software) [envytools pmc.xml].

### 4.4 Clocks and reset

PFIFO, PFB and the MMU are on the host clock domain and are reset through PMC_ENABLE (0x000200); the PFIFO enable bit is
0x00000100 (NV50 init toggles it, section 7.4). Engine resets used during channel recovery come from the PTOP reset field
(GK104+) and are written to PMC_ENABLE (or, on Ampere and later, to the per-engine reset register given by PTOP; see
[TuringAndLater.md](TuringAndLater.md)).

## 5. Register reference

### 5.1 PFB and MMU (NV04-NV4x)

| Offset | Name | Fields and use |
|---|---|---|
| 0x100000 | PFB_BOOT_0 (NV04/NV05) | [1:0] RAM amount (0 32 MiB, 1 4 MiB, 2 8 MiB, 3 16 MiB); bit 2 128-bit width; [5:3] type (0x00/0x08/0x10 SGRAM 8 Mbit, 16 Mbit, 16 Mbit 4-bank; 0x18/0x20/0x28 SDRAM 16 Mbit, 64 Mbit, 64 Mbit x16); bit 8 UMA enable; [15:12] UMA size |
| 0x100200 | PFB_CFG0 | NV10: bit 0 = DDR (else SDRAM). NV10-NV4x: [1:0] + 1 = memory partitions. NV50: bit 2 = second row-bit set (two ranks) |
| 0x100204 | PFB_CFG1 | NV50: [15:12] column bits, [19:16] row bits A - 8, [23:20] row bits B - 8, [25:24] log2(banks) - 2 |
| 0x10020c | PFB_CSTATUS | NV10-NV4x: VRAM size in bytes, bits 31:24 significant. NV50: size, with bits 7:0 holding address bits 39:32 |
| 0x100240 + 16i | TILE[i].ADDR | NV20-NV4x (NV44 class: 0x100600); bit 0 enable, bit 1 compression (NV20), bit 4 alternate bank (NV30+), base address |
| 0x100244 + 16i | TILE[i].LIMIT | Last byte of region i |
| 0x100248 + 16i | TILE[i].PITCH | Pitch of region i |
| 0x100300 + 4i | ZCOMP[i] | Z-compression tag range of region i (NV20-NV4x; formats in [NV30NV40.md](NV30NV40.md)) |
| 0x100320 | ZCOMP tags | Number of compression tags - 1 (0 = none); also used on NV50/G84/GT215 |
| 0x10033c | NV40 | Bit 15 cleared at NV40 FB init; not named by envytools (`rnndb/memory/nv10_pfb.xml`) or any other source (section 19) |
| 0x100474 | NV41/NV44 RAM type | Bit 2 GDDR3, bit 1 DDR2, bit 0 DDR1 |
| 0x100800 | GART PT (NV41) / GART base (NV44) | NV41: 2 \| page-table address; NV44: address \| 0x10. NV44 FB init writes 1 |
| 0x100804 | NV44 GART size | (pages / 4) * 4096 |
| 0x100808 | NV44 GART flush trigger | Write 0x20, poll bit 0 until clear, then write 0 |
| 0x100810 | NV41 GART flush | Write 0x22, poll bit 5 until clear (2000 ms), then write 0 |
| 0x100814 | NV44 GART flush limit | GART limit - 4096 |
| 0x100818 | NV44 dummy page | Address of the 16 KiB page unused slots point at |
| 0x10081c | (unused here) | |
| 0x100820 | GART enable/state | Written 0 at NV41/NV44 init |
| 0x10082c | NV44 | Written 1 at init; unnamed in every source (envytools `nv44-pfb.rst` and `nv44-host-mem.rst` are empty stubs; section 19) |
| 0x100850 | NV44 | 0x80000000 then 0x00008000 at GART init; 0x80000000 at FB init; unnamed in every source (section 19). Write the values in that order |
| 0x10008c | PBUS PCIe | Bit 8 enables the NV41 GART, bit 9 the NV44 GART |
| 0x100914 | NV49 RAM type | [1:0] 0 DDR1, 1 DDR2, 2 GDDR3 |
| 0x001218 | NV20/NV40 RAM type | [9:8] 0 SDRAM, 1 DDR1, 2 GDDR3, 3 GDDR2 (NV20) or DDR2 (NV40) |
| 0x001540 | PBUS units | NV40: [15:8] vertex units (popcount); NV50+: [23:16] memory partition mask |

### 5.2 PFB and MMU (NV50 and later)

| Offset | Name | Fields and use | Chips |
|---|---|---|---|
| 0x100714 | RAM type | [2:0] 0 DDR1, 1 DDR2 (or DDR3 if the VBIOS memory table says so), 2 GDDR3, 3 GDDR4, 4 GDDR5 | NV50-GT21x |
| 0x100c08 | Sysmem flush page | Address >> 8 (40-bit address) | NV50-GT21x |
| 0x100c10 | Sysmem flush page | Address >> 8 (40-bit address) | GF100-AD10x |
| 0x100c14 | Address remapper | Bit 18 cleared to disable the remapper | GP100+ |
| 0x100c80 | MMU control | GF100: bit 0 = big page 64 KiB (else 128 KiB). GM200+: bits 12:11 and 0: 0x1001 64 KiB, 0x0000 128 KiB, 0x1800 "per instance" (big page chosen per instance block). Also busy/flush status (below). TU104 field list [hwref TU104 pri_mmu_both]: bit 2 COMP_FAULT; [4:3] MISS_GRAN (0 full, 1 half, 2 quarter, 3 no PTE compression); [6:5] CACHE_MODE and [8:7] PDE_CACHE_MODE (0 on, 1 evict small-page partials, 2 evict all partials, 3 off); bit 9 L2_SEND_MODE (0 whole cache line, 1 one PTE); bit 10 WORK_CREATION_DISABLE; bit 11 USE_PDB_BIG_PAGE_SIZE (the "per instance" big page); bit 12 USE_FULL_COMP_TAG_LINE; bit 13 PRI_FIFO_ERROR_CLEAR (write); bit 14 PRI_FIFO_ERROR; bit 15 PRI_FIFO_EMPTY; [23:16] PRI_FIFO_SPACE (reset 32); [25:24] ATOMIC_CAPABILITY_MODE (0 L2, 1 atomic, 2 RMW, 3 power); bit 26 STRONG_BIT_OVERRIDE_ATOMIC_DISABLE; bit 27 ATOMIC_CAPABILITY_SYS_NCOH_MODE (reset 1: follow coherent) | GF100+ |
| 0x100c80 | VM flush (NV50) | Write (engine << 16) \| 1; bit 0 clears when done | NV50-GT21x |
| 0x100c90 | VM trap index/status | NV50: bit 31 trap pending; [23:0] trap index. Write index \| (i << 24) to select word i of 6; write index \| 0x80000000 to acknowledge. FB init writes a chip constant (NV50 0x000707ff, G84 0x001d07ff, GT215 0x000d0fff, MCP77 0x001d07ff, MCP89 0x089d1fff) | NV50-GT21x |
| 0x100c94 | VM trap data | Selected trap word | NV50-GT21x |
| 0x100cb8 | TLB invalidate PDB | nouveau: aperture [1:0] (0 VRAM, 2 sys coherent, 3 sys non-coherent) \| (PD address >> 12) << 4. The hwref field is only bit 1 APERTURE (0 VRAM, 1 system memory) with ADDR [31:4] = PD address >> 12 [hwref TU104 pri_mmu_hub; GM107/GP100 dev_fb.h in open-rm]; bit 0 is not a field, so nouveau's 2 and 3 both select system memory | GF100-GV100 |
| 0x100cbc | TLB invalidate trigger | 0x80000000 \| type (section 6.4) | GF100-GV100 |
| 0x100cec | TLB invalidate PDB high | Upper 32 bits of the 64-bit value (((PD address >> 12) << 4) \| aperture), i.e. PD address >> 40; hwref field [19:0] | GP100-GV100 |
| 0x100cc4 | MMU debug control | [18:17] = min(debug buffer size >> 16, 2). TU104 [hwref pri_mmu_hub]: [7:0] WR_KIND, [15:8] RD_KIND, bit 16 DEBUG enable, [18:17] PAGE_SIZE (0 4 KiB, 1 64 KiB) | GM200+ |
| 0x100cc8 | MMU debug write buffer | Address >> 8 of a buffer written by faulting writes. TU104 [hwref pri_mmu_hub]: [1:0] aperture (0 VRAM, 1 peer, 2 sys coherent, 3 sys non-coherent), bit 2 volatile, [31:4] address >> 12 (so the register value is address >> 8 with the aperture in the low bits) | GM200+ |
| 0x100ccc | MMU debug read buffer | Address >> 8 of a buffer read by faulting reads; same fields as 0x100cc8 | GM200+ |
| 0x100cd0 | VPR status | Write 2, then bit 4 = VPR scrub required | GP102-GV100 |
| 0x100ce0 | Local memory range | [9:4] magnitude, [3:0] scale: size = mag << (scale + 20); bit 30 set means 15/16 of it is usable | GP102-TU10x, GA100 |
| 0x100a20 / 0x100a2c / 0x100a34 | MMU interrupt status / enable set / enable clear | Bit 31 info fault, bit 29 buffer 0 (non-replayable), bit 27 buffer 1 (replayable) | GV100 |
| 0x100e24 + 0x14b | Fault buffer b LO | Bit 0 ADDR_MODE (0 virtual, 1 physical); [2:1] physical aperture; bit 3 physical volatile; [31:12] address bits 31:12 (hwref). nouveau gives the buffer's BAR2 virtual address (mode 0) | GV100 |
| 0x100e28 + 0x14b | Fault buffer b HI | Address bits 63:32 | GV100 |
| 0x100e2c + 0x14b | Fault buffer b GET | [19:0] entry index (host writes); bit 30 GETPTR_CORRUPTED, bit 31 OVERFLOW (write 1 to clear) (hwref) | GV100 |
| 0x100e30 + 0x14b | Fault buffer b PUT | [19:0] entry index (hardware writes); bit 30 GETPTR_CORRUPTED, bit 31 OVERFLOW (read-only) (hwref) | GV100 |
| 0x100e34 + 0x14b | Fault buffer b SIZE | [19:0] number of entries; bit 29 overflow interrupt enable; bit 30 SET_DEFAULT (writing 1 loads the hardware's default size into [19:0]); bit 31 ENABLE (hwref) | GV100 |
| 0x100e4c / 0x100e50 | Info fault address low / high | Low: [1:0] aperture, [31:12] faulting VA bits 31:12 (hwref); high: VA bits 63:32 | GV100 |
| 0x100e54 | Info fault info0 | [31:12] instance block address low; [11:10] instance aperture; [8:0] MMU engine id (hwref; nouveau masks [7:0]) | GV100 |
| 0x100e58 | Info fault instance high | | GV100 |
| 0x100e5c | Info fault info1 | Same fields as fault-buffer info1 (section 14.5) | GV100 |
| 0x100e60 | Info fault clear | Write 0x80000000 | GV100 |
| 0x100e10 / 0x100e14 | Stolen VRAM base / size | Value << 12 | MCP77-MCP89 |
| 0x100c14 | NISO poller enable | Bit 0 DNISO, bit 1 HOSTNB, bit 16 FLUSH poller (section 9.1) | MCP77-MCP89 |
| 0x100c18 / 0x100c1c / 0x100c24 | NISO poller offsets | DNISO / HOSTNB / FLUSH: ((size - (poller base + 0x00 / 0x20 / 0x40)) >> 5) - 1, i.e. the distance of each 32-byte poller slot from the end of stolen memory in 32-byte units, minus 1 | MCP77-MCP89 |
| 0x1183a4 | Local memory size | Size in MiB | GA102+ |
| 0x1fa80c | VPR status | Bit 4 = VPR scrub required | TU102+ |
| 0x1fac80 / 0x1facc4-0x1faccc | HSMMU copies of MMU_CTRL / MMU_DEBUG_CTRL / MMU_DEBUG_WR / MMU_DEBUG_RD | The MMU of the high-speed hub (NVLink and peer traffic), a second MMU instance. Its debug registers have the 0x100cc4-0x100ccc layout; its MMU_CTRL has only a subset of the 0x100c80 fields at the same positions (bit 1 VOL_FAULT, which the hub copy lacks, 2 COMP_FAULT, [4:3] MISS_GRAN, [6:5] CACHE_MODE, 9 L2_SEND_MODE, 12 USE_FULL_COMP_TAG_LINE, 26 STRONG_BIT_OVERRIDE_ATOMIC_DISABLE). nouveau copies the four hub values into it unchanged at FB init [hwref GV100/TU104 pri_mmu_hshub] | GP100+ (nouveau), GV100/TU104 (hwref) |
| 0x100a34 / 0x100a38 | Sysmem flush page low/high | (address >> 8), split; high [19:0] | GH100 |
| 0x870e50 / 0x870e54 | HSHUB0 sysmem flush page low/high | Full address (low 8 bits zero) | GB100 |
| 0x8706c0 / 0x8706c4 | HSHUB0 EG sysmem flush page low/high | Full address | GB100 |
| 0x8a1d58 / 0x8a1d5c | FBHUB0 sysmem flush page low/high | Full address | GB10B, GB202 |
| 0x101000 | Strap | [5:2] RAM configuration index into the VBIOS memory-type table (M0203) | NV50+ |

TU102 and later (non-GSP) moved the MMU invalidate and fault registers:

| Offset | Name | Fields and use |
|---|---|---|
| 0xb830a0 | Invalidate PDB | Bit 1 APERTURE (0 VRAM, 1 system memory), [31:4] PD address >> 12 [hwref TU104 dev_vm, NV_VIRTUAL_FUNCTION_PRIV_MMU_INVALIDATE_PDB at VF offset 0x30a0]. nouveau writes the raw PD address >> 8 (or, on GSP-RM systems, the BAR2 PDB >> 8 that GSP-RM reports): since the address is 4 KiB aligned, bits 3:0 of that value are 0, which selects the VRAM aperture. A page directory in system memory needs bit 1 set |
| 0xb830a4 | Invalidate PDB high | [19:0] PD address bits 59:40 [hwref]; nouveau writes 0 |
| 0xb830b0 | Invalidate trigger | 0x80000000 \| type; bit 31 clears when done. Fields as 0x100cbc (section 6.4 lists them) [hwref TU104 dev_vm] |
| 0xb83000 + 0x20b | Fault buffer b | +0x00 LO, +0x04 HI, +0x08 GET, +0x0c PUT, +0x10 SIZE, with exactly the GV100 0x100e24-0x100e34 fields (the TU104 hwref, dev_vm VF offsets 0x3000 + 32b, lists the same fields and values). b = 0 non-replayable, 1 replayable |
| 0xb83080 / 0xb83084 / 0xb83088 / 0xb8308c / 0xb83090 | Info fault | Address low, address high, info0, instance high, info1 (as GV100 0x100e4c-0x100e5c) |
| 0xb83094 | MMU fault status | [hwref TU104 dev_vm] bits 0-7 dropped faults (0 BAR1 physical, 1 BAR1 virtual, 2 BAR2 physical, 3 BAR2 virtual, 4 IFB physical, 5 IFB virtual, 6 other physical, 7 other virtual); 8 REPLAYABLE pending; 9 NON_REPLAYABLE pending; 10 / 11 replayable / non-replayable error; 12 / 13 replayable / non-replayable overflow; 14 / 15 replayable / non-replayable GETPTR corrupted; [29:28] BUSY_TYPE; bit 30 BUSY; bit 31 VALID (info fault valid). Bits 8-15 and 28-30 are read-only. Write 0x80000000 to clear the info fault (VALID); the dropped bits 0-7 also clear by writing 1 |
| 0x100ee0 / 0x100ee4 + 4i | Fault interrupt vectors | 0x100ee0 [15:0]: vector of the info fault; 0x100ee4 + 4i [31:16]: vector of fault buffer i (TU102 interrupt tree) |

### 5.3 BAR and instance-memory control (NV50 and later)

| Offset | Name | Fields and use | Chips |
|---|---|---|---|
| 0x001700 | PRAMIN window | Base >> 16 of the 1 MiB BAR0 window at 0x700000. Fields: [23:0] base >> 16 (so the base is 64 KiB granular, 40-bit address), [25:24] target (0 VRAM, 2 system coherent, 3 system non-coherent; the window can point at system memory) [envytools rnndb/bus/pbus.xml HOST_MEM.PMEM; hwref TU104 dev_bus NV_PBUS_BAR0_WINDOW] | NV50-AD10x |
| 0x001704 | Instance block (NV50) / BAR1 binding (GF100+) | NV50: [29:0] channel descriptor of the BAR channel (instance memory base >> 12 with target [29:28]), bit 30 WHICH: 0 binds it for the peephole (PRAMIN), 1 for the BARs; nouveau writes base >> 12, then 0x40000000 \| base >> 12, binding both [envytools pbus.xml]. GF100+: [27:0] PTR = instance block >> 12, [29:28] TARGET (0 VRAM, 2 coherent, 3 non-coherent), bit 31 MODE (1 virtual); nouveau writes 0x80000000 \| BAR1 instance block >> 12 [hwref TU104/GM107 dev_bus NV_PBUS_BAR1_BLOCK] | NV50+ |
| 0x001708 | BAR1 DMA object | 0x80000000 \| (DMA object offset in instance memory >> 4): [15:0] object offset >> 4, bit 31 MODE (0 = BAR1 maps VRAM directly, 1 = through the DMA object) [envytools pbus.xml] | NV50-GT21x |
| 0x00170c | BAR3 ("BAR2") DMA object | 0x80000000 \| (DMA object offset >> 4), same fields as 0x001708. 0x001710 on NV50-GT21x is the same for the peephole [envytools pbus.xml] | NV50-GT21x |
| 0x001710 | BAR bind status | Bits 1:0 BAR1 pending, bits 3:2 BAR2 pending; poll until 0. hwref names: bit 0 BAR1_PENDING, bit 1 BAR1_OUTSTANDING, bit 2 BAR2_PENDING, bit 3 BAR2_OUTSTANDING, bit 4 IFB_PENDING, bit 5 IFB_OUTSTANDING [hwref TU104 dev_bus] | GM107+ |
| 0x001714 | BAR2 binding | 0x80000000 \| instance block >> 12. Fields as 0x001704 plus bit 30 DEBUG_CYA, whose reset value is 1 ("off") and 0 is "on" [open-rm swref gm107/tu102 dev_bus.h; the TU104 manual in nvidia-open-gpu-doc calls the same bit RESERVED with default 1, and open-rm never writes it]. nouveau's normal value therefore turns the CYA on; with "NvBar2Halve" it ORs 0x40000000, leaving the CYA at its reset value. What the CYA switches is not documented beyond its name | GF100-GV100 |
| 0x001718 | Peephole (IFB) binding | [29:0] channel descriptor, bit 30 unknown, bit 31 MODE (1 VM) [envytools pbus.xml HOST_MEM.PEEPHOLE, GF100+]; the binding of the indirect frame-buffer (peephole) path, rewritten unchanged by nouveau's IFB fault recovery to restart it | GF100 |
| 0x001900 + 4i | BAR1 remap | Part of the BAR1 REMAP block 0x001900-0x00197f (G80:GF100) [envytools docs/hw/bus/pbus.rst, docs/hw/memory/g80-remap.rst]; nouveau clears 0x001900-0x00191c at BAR init, which leaves remapping off. The field layout is not documented (section 19) | NV50-GT21x |
| 0x00330c | NV50 BAR flush | Write 1, poll bit 1 until clear | NV50 |
| 0x070000 | BAR flush | Write 1, poll bit 1 until clear | G84-AD10x |
| 0xb80f40 | BAR1 binding | As 0x001704 | TU102+ |
| 0xb80f48 | BAR2 binding | As 0x001714 | TU102+ |
| 0xb80f50 | BAR bind status | As 0x001710 | TU102+ |
| 0x10fd40 | PRAMIN window (XAL) | [21:0] base >> 16 | GH100+ |
| 0x10f800 | XAL UFLUSH_FB_FLUSH | [30:0] token of the flush that reading it starts | GH100+ |
| 0x10f804 | XAL UFLUSH_FB_FLUSH_COMPLETED | [30:0] last completed token; bit 31 status: 0 idle, 1 busy | GH100+ |

### 5.4 PFIFO, NV04 to NV4x

The NV04 PFIFO register file is listed in full in [NV30NV40.md](NV30NV40.md) section 5; the registers this document's
sequences use are:

| Offset | Name | Use |
|---|---|---|
| 0x002040 | DELAY_0 | 0xff at init |
| 0x002044 | DMA_TIMESLICE | NV04-NV3x 0x0101ffff; NV4x 0x2101ffff |
| 0x002058 | NV40 | 1 at init; bits 29:28 are saved with DMA_FETCH |
| 0x002100 / 0x002140 | INTR_0 / INTR_EN_0 | Bits: 0 CACHE_ERROR, 4 RUNOUT, 8 RUNOUT_OVERFLOW, 12 DMA_PUSHER, 16 DMA_PT, 20 SEMAPHORE, 24 ACQUIRE_TIMEOUT. Write 1 to clear |
| 0x002210 | RAMHT | [27:24] search depth (3 = 128 bytes), [23:16] log2(entries) - 9, low bits base >> 8 (the base is an offset in instance memory) |
| 0x002214 | RAMFC | NV04-NV3x: base >> 8; NV17+ also bit 16 (64-byte RAMFC) |
| 0x002218 | RAMRO | Base >> 8 |
| 0x002220 / 0x002230 | NV40 RAMFC / NV40 RAMFC mode | Section 7.3 |
| 0x002500 | CACHES | Bit 0: allow DMA pusher to fill caches; clear while editing channel state |
| 0x002504 | MODE | Bit n: channel n uses DMA mode |
| 0x003200 | CACHE1_PUSH0 | Bit 0 push enable |
| 0x003204 | CACHE1_PUSH1 | Current channel ([3:0] NV04, [4:0] NV10-NV4x); DMA flag bit 8 (NV04-NV3x) or bit 16 (NV4x) |
| 0x003210 / 0x003270 | CACHE1_PUT / CACHE1_GET | Byte offsets into CACHE1; entry index = (GET & 0x7ff) >> 2 (section 14.2) |
| 0x003220 | CACHE1_DMA_PUSH | Bit 0 enable the DMA pusher |
| 0x003224 | CACHE1_DMA_FETCH | [7:3] trigger, [15:13] size, [20:16] max requests, bit 31 big-endian |
| 0x003228 | CACHE1_DMA_STATE | [31:29] error code |
| 0x00322c | CACHE1_DMA_INSTANCE | Pushbuffer DMA object >> 4 |
| 0x003240 / 0x003244 | CACHE1_DMA_PUT / DMA_GET | Pushbuffer offsets |
| 0x003248 | CACHE1_REF_CNT | Reference counter (NV10+) |
| 0x00324c | CACHE1_DMA_SUBROUTINE | Return address of an active CALL (NV17+) |
| 0x003250 | CACHE1_PULL0 | Bit 0 pull enable; 0x10 HASH_FAILED; 0x1000 HASH_BUSY |
| 0x003254 | CACHE1_PULL1 | Current object/engine |
| 0x003258 | CACHE1_HASH | Last hashed handle |
| 0x003260-0x00326c | ACQUIRE_TIMEOUT, ACQUIRE_TIMESTAMP, ACQUIRE_VALUE, SEMAPHORE | NV17+ semaphore state; SEMAPHORE bit 0 releases a stalled acquire |
| 0x003280 | CACHE1_ENGINE | 4 bits per subchannel: engine of the bound object |
| 0x0032a0 | CACHE1_DMA_DCOUNT | |
| 0x0032e0 | NV40 GRCTX instance | |
| 0x00330c | NV40 MPEG context instance | |
| 0x003800 + 8i / 0x090000 + 8i | CACHE1 METHOD[i] / DATA[i] at +4 | NV04-NV3x / NV4x |

### 5.5 PFIFO, NV50 and G84 family

| Offset | Name | Fields and use |
|---|---|---|
| 0x002100 / 0x002140 | INTR / INTR_EN | Bits [envytools rnndb/fifo/g80_pfifo.xml]: 0 CACHE_ERROR, 4 (0x10) BAR_FAULT, 6 PEEPHOLE_FAULT, 8 PIO_ERROR, 9 and 10 unknown (GT215+), 11 MTHD_UNK2C (MCP89), 12 DMA_PUSHER, 20 SEMAPHORE, 30 NOTIFY (the G84+ non-stall interrupt); bits 16, 18, 19 and 21-29 exist but are unnamed (UNKn). nouveau names 0x40000000 non-stall and handles 0x10 as the BAR fault. Enable written 0xbfffffff (everything except the non-stall bit, which is enabled on demand). GT215+: 0x002104/0x002144 (INTR_NRHOST / INTR_EN_NRHOST) hold only bit 30 NOTIFY, routed to the non-stall PMC tree [envytools g80_pfifo.xml] |
| 0x002044 | Timeslice | 0x01003fff at init |
| 0x00250c | CHSW_DEBUG_1 | 0x6f3cfc34 at init; envytools names the register (channel-switch debug 1) and records the same value, but no source gives its bits (section 19) [envytools g80_pfifo.xml] |
| 0x002520 | Engine context unload (G84+) | BIT(engine - 1) selects the engine whose context to unload |
| 0x002600 + 4c | Channel table entry c | Bit 31 enable; [27:0] (NV50) or [23:0] (G84+) RAMFC address >> 12 (NV50) or >> 8 (G84). envytools: NV50 [29:0] channel descriptor ([27:0] address >> 12, [29:28] target), G84+ [23:0] RAMFC address >> 8 and [25:24] target; bit 30 PENDING (work pending), bit 31 ENABLE [envytools g80_pfifo.xml CHAN_TABLE] |
| 0x0032ec | Runlist count | Number of entries; bit 8 (0x100) = update pending |
| 0x0032f4 | Runlist address | Runlist base >> 12 |
| 0x0032fc | Context unload | Write instance >> 12; reads 0xffffffff while busy |
| 0x003320 / 0x003328 | HO PUT / HO GET | Pushbuffer PUT/GET high and low (DMA pusher error reporting) |
| 0x003330 / 0x003334 | IB PUT / IB GET | GPFIFO pointers |
| 0x003364 | Method count | Written 0 when skipping a faulting segment |
| 0x00b860 | NV50 context unload | Bit 0 set around an unload (NV50 only) |

### 5.6 PFIFO, GF100 (Fermi)

| Offset | Name | Fields and use |
|---|---|---|
| 0x000204 | PMC PBDMA enable | One bit per PBDMA; write all-ones and read back to count PBDMAs, then write the mask of PBDMAs in use |
| 0x002100 / 0x002140 | INTR / INTR_EN | Bit 0 BIND_ERROR (status 0x00252c), 8 SCHED_ERROR (0x00254c), 16 CHSW_ERROR (0x00256c), 24 FB_FLUSH (0x00258c), 28 MMU_FAULT (units in 0x00259c), 29 PBDMA (mask 0x0025a0), 30 RUNLIST (0x002a00), 31 ENGINE (0x0025a4) |
| 0x002200 | PFIFO enable | Bit 0 set at init |
| 0x002204 | SUBFIFO_ENABLE | One enable bit per PBDMA ("subfifo"); written with the same mask as 0x000204 at init so that exactly the powered PBDMAs take work [envytools rnndb/fifo/gf100_pfifo.xml]. 0x002208 + 4e is the per-engine ENG_SUBFIFO_MASK: bit x set means PBDMA x cannot serve engine e, which is why nouveau writes inverted one-hot values |
| 0x002208 + 4e | Engine e PBDMA selection | One register per engine, not per PBDMA: e = 0 GR, 1 PVP (MSPDEC), 2 PMSPP, 3 PMSVLD, 4 PCE0, 5 PCE1. nouveau writes the inverted one-hot of the serving PBDMA when PBDMAs 0-2 all exist: ~1 (GR on PBDMA 0), ~2 (PVP, PMSPP, PMSVLD, PCE1 on PBDMA 1), ~4 (PCE0 on PBDMA 2) |
| 0x002254 | USERD BAR1 base | 0x10000000 \| BAR1 offset >> 12 of the USERD array |
| 0x002270 | Runlist base | Target [29:28] (0 VRAM, 3 NCOH) \| address >> 12 |
| 0x002274 | Runlist submit | 0x01f00000 \| entry count |
| 0x00227c | Runlist status | Bit 20 (0x100000) update pending |
| 0x002628 | Engine interrupt enable | Written 1 at init |
| 0x00262c | Runlist fault clear | |
| 0x002630 | Runlist block | Bit per runlist (GF100: one) |
| 0x002634 | Preempt | Channel id; bit 20 pending |
| 0x002640 + 4e | Engine status e | nouveau: bit 28 busy, bit 20 (0x100000) saving, bits 14 and 12 tested during recovery without a name, [6:0] channel id. envytools (ENG_STATE, GF100) names only bit 24 FAULTED, which nouveau does not use; the two sources do not overlap, and mainline follows its own bits. Bits 14 and 12 remain unnamed (section 19) |
| 0x002800 + 0x10u | MMU fault unit u | +0 instance >> 12, +4 VA low, +8 VA high, +0xc type: [28:24] GPC, [12:8] client, bit 7 write, bit 6 hub client, [3:0] reason |
| 0x002a00 | Runlist interrupt | GF100: bit 28 is the runlist-update event (write it back to acknowledge); any other set bit is reported as an error and also written back. GK104+: one bit per runlist |
| 0x002a04 | FB_TIMEOUT | [29:0] period, bit 31 detection enable; reset value 0x8001ffff, writable mask 0xbfffffff (bit 30 is read-only); so nouveau's write sets the maximum period with detection on [envytools gf100_pfifo.xml; nvgpu hw_fifo_gk20a.h: period [29:0], max 0x3fffffff; GV11B init 0x3c00]. Neighbours: 0x002a08 PB_TIMEOUT (bit 31 detection), 0x002a0c ENG_TIMEOUT / ENG_CTXSW_TIMEOUT ([30:0] period, bit 31 detection; TU104 reset 0x003fffff, enabled) [hwref TU104 dev_fifo], 0x002a18 CHSW_TIMEOUT, 0x002a20 PRI_TIMEOUT |
| 0x002a30 + 4e | MMU fault trigger | 0x100 \| fault id forces an MMU fault on engine e (used for recovery); bit 8 reads back as triggered |
| 0x003000 + 8c | Channel table | 0xc0000000 \| instance >> 12: [29:0] channel descriptor, bit 30 POLL_ENABLE, bit 31 VALID [envytools gf100_pfifo.xml CHAN_TABLE] |
| 0x003004 + 8c | Channel control | 0x001f0001 starts (bit 0 = enabled), clear bit 0 to stop. envytools: bit 0 RUNNABLE, bit 4 ACQUIRE_PENDING, bit 8 unknown, bit 12 LOADED, [20:16] ENGINE (0x1f = none), bit 28 PENDING; so 0x001f0001 = runnable with no engine selected yet. 0x00252c CHAN_TABLE_ERROR codes: 1 channel in use, 2 no poll, 3 channel active, 4 channel pending, 5 no engine, 6 invalid target, 0xb channel runnable |
| 0x040000 + 0x2000p | PBDMA p | Section 5.8 |

### 5.7 PFIFO, GK104 to TU10x

| Offset | Name | Fields and use |
|---|---|---|
| 0x002004 | PBDMA count | [7:0] (GM200+) |
| 0x002008 | Channel count | GM200+ |
| 0x002100 / 0x002140 | INTR / INTR_EN | GF100 bits plus 4 PIO_ERROR, 16 CHSW_ERROR, 23 FB_FLUSH_TIMEOUT, 24 LB_ERROR, 27 DROPPED_MMU_FAULT, 31 non-stall (nvgpu GK20A: CHANNEL_INTR) [nvgpu hw_fifo_gk20a.h]; TU102 [hwref TU104 dev_fifo]: 0 BIND_ERROR, 1 CTXSW_TIMEOUT, 4 RUNLIST_IDLE, 5 RUNLIST_AND_ENG_IDLE, 6 RUNLIST_ACQUIRE, 7 RUNLIST_ACQUIRE_AND_ENG_IDLE, 8 SCHED_ERROR, 16 CHSW_ERROR, 23 MEMOP_TIMEOUT, 24 LB_ERROR, 28 TSG_PREEMPT_COMPLETE, 29 PBDMA_INTR, 30 RUNLIST_EVENT, 31 CHANNEL_INTR; bits 0, 8, 16, 23, 24, 28 and 31 clear by writing 1, the others clear at their source |
| 0x002254 | USERD BAR1 base | 0x10000000 \| BAR1 offset >> 12 (GK104-GP10x) |
| 0x002270 | Runlist base | Target [29:28] \| address >> 12 |
| 0x002274 | Runlist submit | Runlist id << 20 \| entry count |
| 0x002284 + 8r | Runlist r status | Bit 20 pending |
| 0x002390 + 4p | PBDMA p runlist | Mask of runlists PBDMA p serves |
| 0x002630 | Runlist block | Bit per runlist (TU104 hwref NV_PFIFO_SCHED_DISABLE: [10:0]) |
| 0x002634 | Preempt | Channel id, or 0x01000000 \| TSG id; bit 20 pending |
| 0x002638 | Runlist preempt | Bit per runlist (GV100+) |
| 0x00262c | Fault clear | Bit per runlist |
| 0x002640 + 8e | Engine status e | 31 busy, 30 faulted, 28 next is TSG, [27:16] next id, 15 channel switch, 14 save, 13 load, 12 previous is TSG, [11:0] previous id |
| 0x002a30 | CTXSW timeout engines | Mask of engines that timed out, one bit per engine, write 1 to clear (TU102) [hwref TU104 NV_PFIFO_INTR_CTXSW_TIMEOUT] |
| 0x002b00 + 0x10r | Runlist r base low | TU102: [1:0] TARGET (0 VRAM, 2 system coherent, 3 system non-coherent), [31:12] address bits 31:12; r = 0..10 [hwref TU104 dev_fifo NV_PFIFO_RUNLIST_BASE_LO]. nouveau writes the low 32 bits of the 4 KiB aligned VRAM address, which leaves TARGET at 0 = VRAM |
| 0x002b04 + 0x10r | Runlist r base high | TU102: [7:0] address bits 39:32 [hwref] |
| 0x002b08 + 0x10r | Runlist r submit | TU102: [15:0] LENGTH (entry count), [31:16] OFFSET; writing it submits the runlist [hwref] |
| 0x002b0c + 0x10r | Runlist r status | Bit 15 (0x8000) PENDING; [11:0] PREEMPTED_TSGID with bit 14 PREEMPTED_TSGID_VALID, [31:16] PREEMPTED_OFFSET (where a preempted runlist stopped) [hwref TU104 NV_PFIFO_RUNLIST_SUBMIT_INFO] |
| 0x003080 + 4p | PBDMA p status | Idle when (value & 0xe000) == 0 |
| 0x003200 + 4e | CTXSW timeout info e | TU102: [13:0] previous TSG id; [15:14] context state: 1 LOAD (the next TSG is the one involved), 2 SAVE, 3 SWITCH (previous TSG); [29:16] next TSG id; [31:30] status: 0 awaiting acknowledgement, 1 engine was reset, 2 acknowledgement received, 3 timeout dropped (the TU104 hwref gives exactly this layout for NV_PFIFO_INTR_CTXSW_TIMEOUT_INFO, 13 entries; it equals the GA100 +0x224 register) |
| 0x800000 + 8c | Channel RAM c | Instance >> 12 \| bit 31 bind. TU104 [hwref dev_fifo NV_PCCSR_CHANNEL_INST]: [27:0] PTR, [29:28] TARGET (0 VRAM, 2 coherent, 3 non-coherent), bit 31 BIND |
| 0x800004 + 8c | Channel control c | nouveau (GK104+): [19:16] runlist; bit 10 (0x400) enable; bit 11 (0x800) disable (clear); write-to-set bits. TU104 [hwref dev_fifo NV_PCCSR_CHANNEL]: bit 0 ENABLE (read), 1 NEXT, 8 FORCE_CTX_RELOAD, 10 ENABLE_SET, 11 ENABLE_CLR, 20 / 21 FORCE_PBDMA_FAULTED / FORCE_ENG_FAULTED, 22 / 23 PBDMA_FAULTED / ENG_FAULTED, [27:24] STATUS (0 idle, 1 pending, 2 pending with context reload, 3 pending acquire, 4 pending acquire with reload, 5 on PBDMA, 6 on PBDMA and engine, 7 on engine, 8 on engine pending acquire, 9 on engine pending, 0xa-0xe the same states with context reload), bit 28 BUSY; the TU104 manual has no runlist field here (nouveau's write of [19:16] is kept on every chip through TU10x) |
| 0x022700 + 4i | PTOP device info (GK104-TU10x) | Section 5.10 |

### 5.8 PBDMA (GF100 and later)

Stride 0x2000 per PBDMA up to TU10x, 0x800 from GA100 (the PBDMA id there is ((cfg & 0x03fffc00) - 0x40000) / 0x800 from the
runlist PBDMA configuration).

| Offset | Name | Fields and use |
|---|---|---|
| 0x0400c0 | METHOD0 | Faulting method: bit 0 INCR, [13:2] method >> 2, [18:16] subchannel, bit 22 FIRST, bit 31 VALID [hwref TU104 dev_pbdma]. nouveau writes 0x80600008 before acknowledging: VALID \| FIRST \| bit 21 \| method 0x008, and 0x008 is the host NOP method (NV_UDMA_NOP), so the stuck method is replaced by a NOP that the PBDMA executes harmlessly when it resumes. nvgpu does the same with VALID \| FIRST \| (0x008 >> 2) << 2, i.e. 0x80400008, without bit 21 [nvgpu gk20a/fifo_gk20a.c]; bit 21 is not a named field in the hwref, so 0x80400008 is the documented form |
| 0x0400c4 | DATA0 | Data of the faulting method |
| 0x040108 | INTR_0 | Interrupt status; names in the Tables companion (gf100/gk104_runq_intr_0_names). Device-fatal mask: GF100-TU10x 0xc67fe000 (any of these errors the channel), GA100+ 0xc6afe000 |
| 0x04010c | INTR_0_EN | Written 0xfffffeff at init (GF100) |
| 0x040120 | CHANNEL | Channel id currently on the PBDMA |
| 0x04012c | TIMEOUT | [31:0] PERIOD in microseconds, used for the PBDMA's memory-request (GPFIFO fetch, method fetch) and LB-connection timeouts; not context switched. Reset 0x00010000 (65.5 ms) on TU104, maximum 0xffffffff [hwref TU104 dev_pbdma; nvgpu hw_pbdma_gk20a.h/gv11b.h]. nouveau writes 0x000f4240 = 1,000,000 us = 1 s (GK208+) |
| 0x04013c | INTR_STALL | Per-interrupt choice whether an INTR_0 condition also stalls the PBDMA (1 = stall, the reset value for every bit); the hwref intends it for verification and says to leave it at reset [hwref TU104 dev_pbdma]. The bits follow INTR_0. Bit 8 is LBREQ [nvgpu hw_pbdma_gk20a.h]; TU104 defines no bit 8, 28 or 29 in INTR_STALL; bit 28 is unnamed in GK20A and TU104 (in both INTR_0 and INTR_STALL). nouveau clears 0x10000100 on GF100, so LBREQ and bit 28 report without stalling. 0x040140 is INTR_STALL_1, the same control for INTR_1: bits 0 HCE_RE_ILLEGAL_OP, 1 HCE_RE_ALIGNB, 2 HCE_PRIV, 3 HCE_ILLEGAL_MTHD, 4 HCE_ILLEGAL_CLASS, 31 CTXNOTVALID, all reset to stall [hwref TU104 dev_pbdma] |
| 0x040148 / 0x04014c | INTR_1 / INTR_1_EN | HCE interrupts (GK104+); bit 31 CTXNOTVALID on GV100+ |
| 0x040150 / 0x040154 | HCE info | GK104+ |
| 0x04015c | Idle | GA100+ |
| 0x040170 / 0x040180 | INTR_0 / INTR_1 enable set | GA100+ |
| 0x040190 / 0x0401a0 | INTR_0 / INTR_1 enable clear | GA100+ |
| 0x0400ac | Context valid | GV100: bits 17:16 set to mark the engine and CE contexts valid after CTXNOTVALID |

### 5.9 Per-runlist register block (GA100 and later, non-GSP)

The block address of each runlist comes from PTOP (section 5.10). Field names marked hwref are from the GA100 `dev_runlist.h`;
the others are from nouveau's use.

| Offset | Name | Fields and use |
|---|---|---|
| +0x000 | CONFIG | Bit 0 semaphore acquire strength (0 weak, 1 strong), bit 4 semaphore release strength, [9:8] L2_EVICT (0 first, 1 normal, 2 last: the L2 class of the runlist's own memory requests), bit 10 SUBCH4 (0 inactive, 1 active) (hwref; nouveau leaves it). SUBCH4 says whether subchannel 4 (the copy engine on the GR runlist) is served: while it is inactive, a RAMFC CE_CTX_VALID bit is not loaded and cannot be written, and any engine method on subchannel 4 raises PBDMA INTR_1 CTXNOTVALID; while it is active, software sets CE_CTX_VALID once the TSG's copy-engine method buffer (instance block 0x220, 9.4) exists [hwref GA100 dev_pbdma, TARGET CE_CTX_VALID]. No manual gives prose for the two strength bits |
| +0x004 | CHANNEL_CONFIG | [3:0] log2(number of channels); [31:4] BAR0 offset of the channel RAM >> 4 (so channel RAM = value & 0xfffffff0) |
| +0x008 | DOORBELL_CONFIG | [31:16] doorbell id of this runlist |
| +0x00c | FB_CONFIG | [7:0] FB thread id, [15:8] ESC id (hwref) |
| +0x010 / +0x014 | PBDMA_CONFIG(0/1) | [7:0] PBDMA id; [25:10] BAR0 offset of the PBDMA registers >> 10; bit 31 valid (see 5.8) |
| +0x020 / +0x024 / +0x028 / +0x02c | ACQ_PRETEST / IDLE_FILTER / USERD_WRITEBACK / ESCHED_CONFIG | ACQ_PRETEST: [7:0] TIMEOUT (reset 8), [15:12] TIMESCALE (reset 0; 10 also defined); it throttles the runlist search when channels have switched out on a failed semaphore acquire with ACQUIRE_SWITCH_TSG, lengthening the delay before such a TSG is retried (Host does not apply it between channels of one TSG) [hwref TU104/GA100 dev_pbdma, acquire section, where it is called NV_PFIFO_ACQ_PRETEST]. IDLE_FILTER: [7:0] PERIOD (reset 0x50, production value 0x64; 8 and 0x20 defined) [hwref GA100 dev_runlist]. USERD_WRITEBACK: [7:0] TIMER (0 disabled, 3 short, reset 0x64 = 100 us), [15:12] TIMESCALE (reset 0): how often a channel whose RAMFC CONFIG has USERD_WRITEBACK enabled writes USERD back to memory while it runs [hwref TU104 dev_fifo 0x00225c and dev_pbdma CONFIG]. ESCHED_CONFIG [15:0] is the read-only host class id of the runlist's engine scheduler (0xc56f on GA100): the class the PBDMAs implement, which software can read at run time and which a RAMFC SIGNATURE other than 0xface must equal (10.5) [hwref GA100 dev_runlist, dev_pbdma SIGNATURE]. The TU102 equivalents are PFIFO 0x002250 (ACQ_PRETEST), 0x00225c (USERD_WRITEBACK) and 0x002200 (CONFIG). IDLE_FILTER and the strength bits have fields and reset values but no prose in any manual; nouveau leaves all of these registers at reset |
| +0x080 | SUBMIT_BASE_LO | [1:0] target (0 VRAM, 2 system coherent, 3 system non-coherent); [31:12] address bits 31:12 (hwref). nouveau writes the low address word of a VRAM runlist |
| +0x084 | SUBMIT_BASE_HI | [7:0] address bits 39:32 |
| +0x088 | SUBMIT | [15:0] length (entries); [31:16] offset (hwref; nouveau writes count only). Writing it submits |
| +0x08c | SUBMIT_INFO | [13:0] TSG id of a preempted TSG; bit 14 that id is valid; bit 15 PENDING (update in progress); [31:16] offset reached when preempted (hwref) |
| +0x090 | INTERNAL_DOORBELL | Write-only: [10:0] channel id, [21:16] GFID (0 without virtualization); nouveau writes it when starting a channel |
| +0x094 | SCHED_DISABLE | Bit 0: set to stop scheduling the runlist (recovery "block"), clear to allow |
| +0x098 | PREEMPT | [10:0] TSG id; [25:24] type (0 runlist, 1 TSG); bit 20 TSG preempt pending, bit 21 runlist preempt pending (hwref). nouveau writes 0 to preempt the runlist and 0x01000000 \| TSG id to preempt a TSG, and polls bit 20 |
| +0x100 | INTR_0 | Bits 0-2 CTXSW timeout of runlist engine 0-2; 4 RUNLIST_IDLE; 5 RUNLIST_AND_ENG_IDLE; 6 RUNLIST_ACQUIRE; 7 RUNLIST_ACQUIRE_AND_ENG_IDLE; 8 TSG_PREEMPT_COMPLETE; 9 RUNLIST_PREEMPT_COMPLETE; 12 BAD_TSG; 16/17 PBDMA 0/1 interrupt on tree 0; 18/19 PBDMA 0/1 on tree 1 (hwref). Write 1 to clear |
| +0x108 | INFO | Read-only status: bits 0/1/4/5 whether the RUNLIST_IDLE / ACQUIRE / AND_ENG_IDLE / ACQUIRE_AND_ENG_IDLE interrupts are armed; 8 engine idle; 9 runlist idle; 10 runlist fetch busy; 12 acquire still pending; 13 runlist fetch NACKed (hwref) |
| +0x110 / +0x118 | INTR_0 mask set / clear | hwref; nouveau does not use them |
| +0x174 | INTR_BAD_TSG | [3:0] code for INTR_0 bit 12: 1 zero-length TSG, 2 maximum length exceeded, 3 runlist overflow, 4 expected a channel entry, 5 expected a TSG header, 6 invalid runqueue (hwref) |
| +0x120 + 8t / +0x140 + 8t | INTR_0_EN_SET_TREE(t) / INTR_0_EN_CLEAR_TREE(t) | Enable / disable the INTR_0 bits on interrupt tree t (t = 0, 1; +0x128 and +0x148 are tree 1) |
| +0x160 + 4t | INTR_VECTORID(t) | [11:0] vector in the TU102-style interrupt tree; bit 30 GSP, bit 31 CPU delivery (hwref) |
| +0x180 + 4t | INTR_RETRIGGER(t) | Write 1 after handling to re-raise any still-pending interrupt |
| +0x200 + 0x40e | ENGINE_STATUS0(e) | [10:0] current TSG id; [15:13] context status: 0 invalid, 1 valid, 5 saving, 6 loading, 7 switching; [26:16] next TSG id; bit 29 engine reload; bit 30 faulted; bit 31 busy (hwref; e = 0..2) |
| +0x204 + 0x40e | ENGINE_STATUS1(e) | [5:0] GFID, [13:8] next GFID, [20:16] interrupt id, bit 30 / 31 GFID / next GFID valid (hwref) |
| +0x220 + 0x40e | ENGINE_CTXSW_TIMEOUT_CONFIG(e) | [30:0] timeout period (maximum 0x7fffffff), bit 31 DETECTION (reset: enabled) (hwref; nouveau leaves the reset value). TU102 has one global copy at 0x002a0c ENG_CTXSW_TIMEOUT, reset period 0x003fffff [hwref TU104 dev_fifo] |
| +0x224 + 0x40e | ENGINE_CTXSW_TIMEOUT_INFO(e) | As 5.7 0x003200 (hwref field layout) |
| +0x300 + 4i | VIRTUAL_CHANNEL_CFG(i) | [10:0] MASK_HW, [26:16] SET_HW, bit 31 PENDING_ENABLE (hwref, i = 0..63). nouveau sets bit 31 of entry 0 at init and calls it "enable doorbell" |

**Channel RAM** (one 32-bit word per channel at the BAR0 offset from +0x004). Reads return state; writes are commands:
bit 0 WRITE_CONTROL selects whether the 1 bits of the written value set (0) or clear (1) the corresponding state bits. State
bits: 1 ENABLE, 2 NEXT, 3 BUSY (read-only), 4 PBDMA_FAULTED, 5 ENG_FAULTED, 6 ON_PBDMA (ro), 7 ON_ENG (ro), 8 PENDING,
9 CTX_RELOAD, 10 PBDMA_BUSY (ro), 11 ENG_BUSY (ro), 12 ACQUIRE_FAIL (hwref). The values used: 0x2 enable, 0x3 disable,
0x200 force context reload, 0x11 clear PBDMA_FAULTED, 0x21 clear ENG_FAULTED, 0xffffffff clear every state bit (nouveau uses
it to unbind). nouveau writes 2 to start, 3 to stop and 0xffffffff to unbind.

### 5.10 PTOP device information

GK104-TU10x: 64 words at 0x022700. Each record is several words; bit 31 set means another word of the same record follows.
Bits 1:0 give the word type:

| Type | Fields |
|---|---|
| 0 | Invalid (skip) |
| 1 DATA | Bit 2 set: fault id in [9:3]; instance [29:26]; MMIO base in [23:12] (<< 12) |
| 2 ENUM | Bit 5: engine id in [29:26]; bit 4: runlist in [24:21]; bit 3: interrupt in [19:15]; bit 2: reset bit in [13:9] |
| 3 TYPE | Engine type in [30:2] |

Engine types: 0 GR, 1-3 CE0-CE2, 8 MSPDEC, 9 MSPPP, 0xa MSVLD, 0xb MSENC, 0xc VIC, 0xd SEC2, 0xe NVENC0, 0xf NVENC1,
0x10 NVDEC, 0x12 IOCTRL, 0x13 CE (logical), 0x14 GSP, 0x15 NVJPG; GA100 adds 0x16 OFA and 0x17 FLA.

GA100 and later: the number of words is 0x0224fc >> 20 and the table starts at 0x022800. A record is a chain of words, each
with bit 31 set when another word of the same record follows; a zero word where a record would start is skipped. Word 0: type
[29:24], instance [19:16], fault id [6:0]; word 1: MMIO base [23:12], reset id [4:0]; word 2: runlist register block [23:10]
(the value masked with 0x00fffc00 is the BAR0 address), engine id within the runlist [1:0]; further words are ignored. GA100
nouveau recognizes only types 0 GR, 0xd SEC2, 0xe NVENC, 0x10 NVDEC, 0x12 IOCTRL, 0x13 CE, 0x14 GSP, 0x15 NVJPG, 0x16 OFA
and 0x17 FLA.

### 5.11 USERMODE (GV100 and later)

| Offset | Name | Use |
|---|---|---|
| +0x080 / +0x084 | PTIMER low / high | Read high, low, high again until the highs match |
| +0x090 | NOTIFY_CHANNEL_PENDING (doorbell) | Write the channel's doorbell token |

Base: GV100 0x810000; TU102 and GA100 (non-GSP) 0xbb0000 (vfn base 0xb80000 + 0x30000); on GSP-RM systems the USERMODE object
is given by GSP-RM. Token: TU102 runlist << 16 \| channel; GA100 runlist doorbell id (+0x008 [31:16]) << 16 \| channel;
GB20x BIT(30) \| runlist << 16 \| channel.

## 6. Access patterns

### 6.1 PRAMIN window

To read or write instance memory without a BAR mapping:

1. NV04-NV4x: PRAMIN at BAR0 0x700000 maps instance memory (the top of VRAM) directly; offset 0 is the start of instance memory.
2. NV50-AD10x: write the VRAM address >> 16 to 0x001700; BAR0 0x700000-0x7fffff then shows that 1 MiB. Address A is reached at
   0x700000 + (A & 0xfffff) after writing (A >> 16) & ~0xf. nouveau keeps the window 1 MiB aligned; the hardware field is
   [23:0] = base >> 16, so any 64 KiB aligned base is accepted and A is then at 0x700000 + (A - base) for A - base < 1 MiB.
   [25:24] selects the target (0 VRAM, 2 system coherent, 3 system non-coherent) [envytools pbus.xml; hwref TU104 dev_bus].
3. GH100+: the same through 0x10fd40 ([21:0] = A >> 16).

Save and restore the window register around use if anything else may use it. nouveau uses the window only before BAR2 is up
and for suspend/resume copies; normal access goes through BAR2 mappings.

### 6.2 BAR flushes

After the CPU writes instance memory through BAR2 (or BAR1), and before telling the GPU to use it, flush the BAR write path:

- NV50: write 1 to 0x00330c; poll until bit 1 clears (2000 ms).
- G84-AD10x: the same with 0x070000.
- GF100-GM10x additionally flush twice when waiting for BAR changes; GM107+ poll 0x001710 (BAR1 bits 1:0, BAR2 bits 3:2) until
  zero after changing a BAR binding.
- GH100+: read the start token from 0x10f800 [30:0]. Poll 0x10f804 (2000 ms) until the flush is done, which is when either
  ((start token - completed token [30:0]) & 0x7fffffff) > 140, meaning the completed token has moved past the start token
  (140 is the XAL's maximum number of outstanding memory operations, `NV_XAL_EP_MEMOP_MAX_OUTSTANDING` in the Linux GH100
  reference header), or bit 31 reads 0 (idle).

### 6.3 Polling and timeouts

nouveau uses 2000 ms for every hardware poll in this document (BAR flush, MMU invalidate, preempt, runlist update, PBDMA
idle) and 10000 ms as the channel watchdog. A poll that expires means the unit is wedged; treat it as a reason for recovery
(section 14.6), not as success.

### 6.4 MMU TLB invalidation

NV50 family: for each engine that uses the address space, write (engine id << 16) | 1 to 0x100c80 and poll bit 0 clear
(2000 ms). Engine ids: GR 0x00, VP/MSPDEC 0x01, BAR 0x06, MPEG/MSPPP 0x08, BSP/MSVLD 0x09, CIPHER/SEC 0x0a, CE 0x0d.
PGRAPH needs its own TLB-flush workaround first on some NV50-family chips (see [NV50Tesla.md](NV50Tesla.md)).

GF100-GV100:

1. Wait until (0x100c80 & 0x00ff0000) != 0 (free space in the invalidate queue), 2000 ms.
2. Unless invalidating all address spaces, write the page-directory base: form the 64-bit value ((PD address >> 12) << 4) |
   aperture; 0x100cb8 = its low 32 bits; GP100+ also 0x100cec = its high 32 bits (PD address >> 40).
3. Write 0x100cbc = 0x80000000 | type.
4. Poll until 0x100c80 & 0x00008000 is set (invalidate done), 2000 ms.

Step 1 waits for PRI_FIFO_SPACE ([23:16] of MMU_CTRL, reset 32) and step 4 for PRI_FIFO_EMPTY (bit 15) [hwref TU104
pri_mmu_both]. The trigger register's fields [hwref TU104 pri_mmu_hub NV_PFB_PRI_MMU_INVALIDATE and dev_vm; open-rm GM107/GP100
dev_fb.h, where GM107 has only bits 0, 1, 2 and 31]:

| Bits | Field | Values |
|---|---|---|
| 0 | ALL_VA | 1 = every VA of the selected PDB(s) |
| 1 | ALL_PDB | 1 = every PDB (ignore 0x100cb8) |
| 2 | HUBTLB_ONLY | 1 = only the hub TLB (the BARs, host and CE) |
| 5:3 | REPLAY | 0 none, 1 START, 2 START_ACK_ALL, 3 CANCEL_TARGETED, 4 CANCEL_GLOBAL, 5 CANCEL_VA_GLOBAL (GP100+) |
| 6 | SYS_MEMBAR | 1 = also order system-memory writes |
| 8:7 | ACK | 0 none, 1 globally, 2 intranode |
| 14:9 | CANCEL_CLIENT_ID | Client of a targeted cancel |
| 19:15 | CANCEL_GPC_ID | GPC of a targeted cancel |
| 20 | CANCEL_CLIENT_TYPE | 0 GPC, 1 hub |
| 21 / 22 / 23 | USE_PASID / USE_SIZE / PROP_FLUSH | TU104 hwref fields; nouveau leaves them 0 |
| 26:24 | CACHE_LEVEL (invalidate) or CANCEL_ACCESS_TYPE (cancel) | Levels: 0 all, 1 PTE only, 2-7 up to PDE0-PDE5. Access types: 0 read, 1 write, 2 atomic strong, 3 reserved, 4 atomic weak, 5 atomic all, 6 write and atomic, 7 all |
| 31 | TRIGGER | Write 1 to start (nouveau polls it clear on TU102+) |

A targeted invalidate (ALL_VA = 0) takes its virtual address from 0x100cb4 INVALIDATE_VADDR ([31:4] = VA >> 12) and
0x100ce8 INVALIDATE_UPPER_VADDR ([19:0] = VA bits 59:40); with USE_PASID the PASID from 0x100e64 [19:0], and with USE_SIZE
the range size from 0x100e68 [5:0] (GFID in [31:26]) [hwref TU104 pri_mmu_hub]. nouveau never issues a targeted invalidate.

nouveau's type values decode as: 1 = ALL_VA (all pages of this PDB); 5 = ALL_VA \| HUBTLB_ONLY (BAR address spaces); 7 = ALL_VA
\| ALL_PDB \| HUBTLB_ONLY; 0x0b = ALL_VA \| ALL_PDB \| REPLAY START (GP100+: replay all faulted accesses); 0x1b = ALL_VA \|
ALL_PDB \| REPLAY CANCEL_TARGETED, combined with client type << 20, GPC << 15 and client << 9 (cancel the faulted accesses of
one client).

TU102+ (non-GSP):

1. Write 0xb830a0 = PD address >> 8, which is ADDR [31:4] = PD address >> 12 with APERTURE (bit 1) 0 = VRAM; for a page
   directory in system memory also set bit 1 [hwref TU104 dev_vm]. On GSP-RM systems use the BAR2 PDB that GSP-RM reports.
   0xb830a4 = PD address bits 59:40 ([19:0]; nouveau writes 0).
2. Write 0xb830b0 = 0x80000000 | type (1 ALL_VA, or 1 | 6 = 7 for a BAR address space; same fields as the table above).
3. Poll until bit 31 clears, 2000 ms.

From GV100 the invalidate can also be pushed by any channel with the host MEM_OP_A..D methods (section 10.8).

### 6.5 Reading and writing USERD

- USERD is little-endian 32-bit words. Write GP_PUT (or PUT) with a single 32-bit store after the GPFIFO entries and pushbuffer
  data are visible to the GPU: issue a CPU write barrier first; if the data are in VRAM written through BAR1, read any word of
  USERD back (or flush the BAR, 6.2) so the BAR1 writes reach memory before the doorbell.
- GET pointers in USERD are written by the GPU and may be stale by any amount; treat them as lower bounds.
- NV04-NV4x PIO channels also expose method submission through USERD (the "PIO" path at 0x800000 + chid * 0x10000 + method
  offset). nouveau does not use PIO submission. envytools gives the user-area layout (NV04-NV3x: 0x800000 + chid × 0x10000 +
  subchannel × 0x2000, with FREE at +0x10, DMA_PUT +0x40, DMA_GET +0x44 and REF +0x48 from NV10; NV40: 0xc00000 + chid × 0x1000
  with DMA_CGET at +0x54) and which channels support PIO (all on NV1:NV40, the first 32 on NV40:G80, only channel 0 on G80:GF100)
  [envytools rnndb/fifo/nv4_pfifo.xml, docs/hw/fifo/intro.rst], but its PIO chapter (`pio.rst`) is empty, so the PIO method
  protocol stays undocumented (section 19). Use DMA mode.

### 6.6 Ordering between the CPU and the GPU

- The pushbuffer, GPFIFO ring and USERD of a channel may be in VRAM or in coherent system memory. Non-coherent system memory
  needs a CPU cache flush before PUT is written.
- When the GPU writes a fence or semaphore to system memory, it is visible to the CPU only after the write has been flushed out
  of the GPU's caches. nouveau requests the system-memory flush by giving the hardware the address of a "flush page"
  (0x100c08, 0x100c10, or the GH100/GB registers in 5.2). NVIDIA's driver describes the mechanism: a system-memory membar
  (flush) makes the GPU issue a zero-byte read of that page if any system-memory write happened since the last flush, and since
  the read pushes the earlier writes ahead of it, completion of the read means they are visible. The page must stay allocated and
  valid at all times, because some chips (GF108 was observed) issue a real read. It allocates one 4 KiB uncached page below
  2^40 (preferring below 4 GiB), aligned to 256 bytes, and writes its address >> 8 to the ADR_39_08 field of
  NV_PFB_NISO_FLUSH_SYSMEM_ADDR [open-rm src/nvidia/src/kernel/gpu/mem_sys/arch/maxwell/kern_mem_sys_gm107.c; nvgpu
  fb_niso_flush_sysmem_addr_r = 0x100c10]. A semaphore release with RELEASE_WFI (wait for idle) and, from Volta, a SYS_MEMBAR (section 10.8) make the
  release ordered after prior work.

## 7. Initialization

### 7.1 Order

1. PMC: enable PFB, PFIFO and the engines in PMC_ENABLE ([NV30NV40.md](NV30NV40.md), [NV50Tesla.md](NV50Tesla.md) and later
   chip documents).
2. Determine VRAM size and type (section 9.1) and set up the VRAM allocator, reserving the first 256 KiB (VGA memory) and the
   last 1 MiB (VBIOS and firmware images) on NV50 and later.
3. Program the system-memory flush page (5.2).
4. GF100+: select the big-page size (0x100c80), GM200+ program the MMU debug buffers (0x100cc8/0x100ccc/0x100cc4), GP100+
   disable the address remapper (0x100c14 bit 18) and copy the MMU control registers to 0x1fac80/0x1facc4-0x1faccc.
5. Instance memory: NV04-NV4x carve RAMHT/RAMFC/RAMRO out of PRAMIN (7.2); NV50+ allocate instance memory from VRAM through
   the PRAMIN window until BAR2 is up.
6. BARs: build the BAR2 address space and bind it, then BAR1 (7.5, 7.6).
7. PFIFO (7.3, 7.4, 7.7-7.9).
8. Create the kernel's own channel(s) and the fence infrastructure (section 10.9).

### 7.2 NV04-NV3x instance memory and PFIFO

Instance memory layout (the first 512 KiB of PRAMIN):

| Offset | Size | Content |
|---|---|---|
| 0x00000 | 0x10000 | VBIOS image (keep; the VBIOS lives at the start of PRAMIN on these chips) |
| 0x10000 | 0x8000 | RAMHT (4096 entries) |
| 0x18000 | 0x800 | RAMFC (NV04: 16 channels × 32 B; NV10: 32 × 32 B; NV17+: 32 × 64 B fits in 0x800) |
| 0x18800 | 0x200 | RAMRO |
| 0x18a00 | rest | Objects (DMA objects, PGRAPH contexts) |

PFIFO initialization:

1. 0x002040 = 0x000000ff.
2. 0x002044 = 0x0101ffff.
3. 0x002210 = (3 << 24) | ((log2(RAMHT entries) - 9) << 16) | (RAMHT offset >> 8).
4. 0x002218 = RAMRO offset >> 8.
5. 0x002214 = RAMFC offset >> 8 (NV17+: | 0x00010000).
6. 0x003204 = the "no channel" id (channel count - 1: 0xf on NV04, 0x1f on NV10+).
7. 0x002100 = 0xffffffff; 0x002140 = 0xffffffff.
8. 0x003200 = 1; 0x003250 = 1; 0x002500 = 1.

The last channel id is reserved as the invalid marker; usable channels are 0 to count - 2. On NV50-GT21x the last id (127) is
the invalid marker and channel 0 is also excluded, because on G80:GF100 channel 0 is the only channel that supports PIO mode
and has special channel control [envytools docs/hw/fifo/intro.rst and dma-pusher.rst]: usable channels are 1 to 126. From GF100
every channel id is usable.

### 7.3 NV40 instance memory and PFIFO

Instance memory on NV40 is reached through the PRAMIN BAR. The reserved area is sized from the number of vertex units
vs = popcount((0x001540 >> 8) & 0xff):

- per-VS context size: NV40 0x6aa0; chips 0x41-0x42 0x4f00; NV44-class chips (0x44, 0x46, 0x4a, 0x4c, 0x4e, C51/C61/C67/C68/
  C73 IGPs) 0x4980; the others 0x4a40 (the exact chip lists per value are in [NV30NV40.md](NV30NV40.md));
- reserved = per-VS size × vs, + 16 KiB, × 32 channels, + 512 KiB for the GART, + 512 KiB for objects, rounded up to 4 KiB.

Layout: RAMHT at 0x10000 (0x8000 bytes), RAMRO at 0x18000 (0x200 bytes), RAMFC at 0x20000 (nouveau reserves 0x20000 bytes;
32 channels × 128 bytes use the first 4 KiB).

PFIFO initialization differs from NV04 in:

1. 0x002044 = 0x2101ffff; 0x002058 = 1.
2. RAMFC location:
   - chipsets 0x47, 0x49, 0x4b: 0x002230 = 1, then 0x002220 = 0x00030002;
   - chipsets 0x40-0x45 and 0x48: 0x002220 = 0x00030002;
   - all others (NV44 class): 0x002230 = 0, 0x002220 = ((VRAM size - 512 KiB + RAMFC offset) >> 16) | 0x00030000.
   The "2" in 0x00030002 is RAMFC offset 0x20000 >> 16. envytools lists 0x002220 only as an unknown NV40 register with fields
   [7:0] (NV40) or [12:0] (NV44 class) and [23:16], and 0x002230 as an unknown NV44 register with field [1:0]
   [envytools rnndb/fifo/nv4_pfifo.xml]; neither source says what 0x002230 = 1 selects on chipsets 0x47/0x49/0x4b, so write
   the values exactly as listed (section 19).

### 7.4 NV50 / G84 PFIFO

1. Reset PFIFO: clear and set PMC_ENABLE bit 8 (0x000200 mask 0x100).
2. 0x00250c = 0x6f3cfc34.
3. 0x002044 = 0x01003fff.
4. 0x002100 = 0xffffffff; 0x002140 = 0xbfffffff.
5. Clear the channel table: 0x002600 + 4c = 0 for c = 0..127.
6. Write an empty runlist (7.10).
7. 0x003200 = 1; 0x003250 = 1; 0x002500 = 1.
8. G84+: enable the non-stall interrupt by setting 0x002140 bit 30 when fences need it.

### 7.5 NV50 BARs

The BAR instance area is a 0x20000-byte block of VRAM. It holds an instance block whose page directory is at 0x1400 (NV50) or
0x200 (G84+), and two DMA objects.

1. 0x001900 + 4i = 0 for i = 0..7.
2. Build the BAR2 ("BAR3" in PCI) address space: start 0x0100000000 (4 GiB), size = the PCI BAR size; allocate all its page
   tables up front (the BAR2 space must never need page-table allocation, since page tables are themselves mapped through it).
3. Build a DMA object for BAR2 (24 bytes, section 9.7): 0x00 = 0x7fc00000; 0x04 = limit low; 0x08 = start low;
   0x0c = (limit high << 24) | start high; 0x10 = 0; 0x14 = 0.
4. 0x001704 = instance base >> 12; then 0x001704 = 0x40000000 | instance base >> 12.
5. 0x00170c = 0x80000000 | (BAR2 DMA object offset >> 4).
6. Build the BAR1 address space (start 0, size = the BAR1 size), its DMA object the same way, and write
   0x001708 = 0x80000000 | (BAR1 DMA object offset >> 4).
7. Flush (6.2). Disabling: 0x00170c = 0, 0x001708 = 0.

### 7.6 GF100 and later BARs (non-GSP)

1. For each BAR, allocate a 4 KiB instance block and an address space starting at 0 with the size of the PCI BAR (BAR2 halved
   when "NvBar2Halve" is set: the upper half is then not mapped, and 0x40000000 is ORed into the binding). Bit 30 of the BAR2
   binding is DEBUG_CYA with reset value 1 ("off") [open-rm swref gm107/tu102 dev_bus.h; RESERVED, default 1, in the TU104 manual], so the option leaves that CYA at its reset
   value while the normal path clears it; no source says what the CYA changes.
2. Join the instance block to its address space (write the PDB, 9.4).
3. Bind: BAR1 0x001704 (TU102+: 0xb80f40) = 0x80000000 | instance >> 12; BAR2 0x001714 (TU102+: 0xb80f48) = 0x80000000 |
   instance >> 12 (| 0x40000000 if halved).
4. Wait: GF100-GM10x flush twice; GM107+ poll 0x001710 (TU102+: 0xb80f50) until clear.
5. To unbind clear bit 31.

GK20A and GM20B have no BAR2: their instance memory is ordinary system memory the CPU maps directly (uncached).

### 7.7 GF100 PFIFO

1. 0x000204 = 0xffffffff; the number of PBDMAs is popcount(read back 0x000204); restore the old value. Then write the mask of
   PBDMAs in use to both 0x000204 and 0x002204.
2. If PBDMAs 0, 1 and 2 all exist (mask & 7 == 7), assign engines to PBDMAs with the per-engine registers of 5.6:
   0x002208 (GR) = ~1, 0x00220c (PVP) = ~2, 0x002210 (PMSPP) = ~2, 0x002214 (PMSVLD) = ~2, 0x002218 (PCE0) = ~4,
   0x00221c (PCE1) = ~2.
3. Set 0x002a04 bits 0xbfffffff.
4. For each PBDMA p (base 0x40000 + 0x2000p): clear 0x04013c bits 0x10000100; 0x040108 = 0xffffffff; 0x04010c = 0xfffffeff.
5. Set 0x002200 bit 0.
6. 0x002254 = 0x10000000 | (BAR1 offset of the USERD array >> 12). The USERD array is 128 × 0x1000 bytes in VRAM, mapped in
   BAR1.
7. 0x002100 = 0xffffffff; 0x002140 = 0x7fffffff (non-stall bit 31 is enabled when needed).
8. 0x002628 = 1.

### 7.8 GK104 to TU10x PFIFO

1. GK104-GV100: 0x000204 = PBDMA mask (count by the 0x000204 probe of 7.7 up to GM10x; GM200+ from 0x002004 [7:0]).
   TU102 writes neither 0x000204 nor 0x002a04: its only PBDMA-stage write is setting 0xb65000 bit 31 (which nouveau notes is
   needed for doorbells to work). 0xb65000 is NV_CTRL_VIRTUAL_CHANNEL_CFG(0) and bit 31 its PENDING_ENABLE [hwref TU104
   dev_ctrl], the TU102 location of GA100's runlist +0x300 register.
2. GK104-GV100: set 0x002a04 bits 0xbfffffff.
3. Per PBDMA (stride 0x2000): clear the 0x04013c bits and INTR_0 as on GF100 (7.7 step 4), then clear INTR_1 (0x040148) and
   enable it (0x04014c) with all-ones; GK208+ also write 0x04012c = 0x000f4240.
4. Read PTOP (5.10) to find engines, their runlists, fault ids and reset bits; read 0x002390 + 4p to map PBDMAs to runlists.
5. GK104-GP10x: 0x002254 = 0x10000000 | USERD BAR1 offset >> 12. The USERD array is channels × 0x200 bytes. GV100+ have no
   global USERD array: each channel's USERD is a 0x200-byte area anywhere in memory, named in its runlist entry and RAMFC.
6. 0x002100 = 0xffffffff; 0x002140 = 0x7fffffff (plus the bits the platform needs).

### 7.9 GA100 and later PFIFO (non-GSP)

For each runlist block found in PTOP:

1. Read +0x004 (channel count and channel RAM), +0x008 (doorbell id), +0x010/+0x014 (PBDMAs), +0x160 (interrupt vector).
2. Write an empty runlist: +0x088 = 0, then preempt the runlist (+0x098 = 0).
3. Set +0x300 bit 31 (VIRTUAL_CHANNEL_CFG(0) PENDING_ENABLE; nouveau's "doorbell enable").
4. Interrupts: +0x100 = 0xffffffff (clear all); tree 0: +0x140 = 0xffffffff (disable all), then +0x120 = 0x000f1307; tree 1:
   +0x148 = 0xffffffff, +0x128 = 0 (nothing on tree 1). 0x000f1307 is bits 0-2, 8, 9, 12 and 16-19 of INTR_0 (5.9): the CTXSW
   timeouts, TSG and runlist preempt complete, BAD_TSG, and the PBDMA 0/1 bits of both trees.
5. For each PBDMA (stride 0x800): 0x040108 = 0xffffffff, 0x040148 = 0xffffffff (clear INTR_0/INTR_1), 0x040170 = 0xffffffff,
   0x040180 = 0xffffffff (enable both on tree 0).
6. Find each engine's non-stall vector (for example CE: 0x104424 + 0x80 × instance, [11:0]) and route it.

### 7.10 Runlist update (all generations with runlists)

Runlists are double-buffered: build the new list in the buffer not currently submitted, then:

1. NV50/G84: 0x0032f4 = address >> 12; 0x0032ec = entry count; poll until 0x0032ec bit 8 clears.
2. GF100: 0x002270 = target << 28 | address >> 12; 0x002274 = 0x01f00000 | count; poll 0x00227c bit 20 clear.
3. GK104-GV100: 0x002270 as above; 0x002274 = runlist << 20 | count; poll 0x002284 + 8 × runlist bit 20 clear.
4. TU102: 0x002b00 + 0x10r = address low (nouveau keeps runlists in VRAM and writes no target bits; see 5.7);
   0x002b04 + 0x10r = address high; 0x002b08 + 0x10r = count; poll 0x002b0c + 0x10r bit 15 clear.
5. GA100+: +0x080 = address low | target ([1:0], 0 for VRAM); +0x084 = address high; +0x088 = count (offset 0); poll +0x08c
   bit 15 (PENDING) clear.

The runlist and the instance blocks it names must be in VRAM or non-coherent system memory (targets 0 and 3).

## 8. Firmware

Nothing in the memory and FIFO blocks needs firmware up to TU10x when the host drives the hardware itself, except:

- **VPR scrubber** (GP102-GA10x): if the protected-video region needs scrubbing (0x100cd0 after writing 2 on GP102-GV100,
  0x1fa80c on TU102+, bit 4), the NVDEC "mem-unlock"/scrubber ucode (`nvidia/<chip>/nvdec/scrubber.bin`) must run before VRAM
  in that region can be used. See [Falcon.md](Falcon.md).
- **GSP-RM**: on GH100 and later always, and on TU102-AD10x optionally, GSP-RM owns PFIFO, the BAR bindings, the MMU
  invalidate path and fault buffers. The host allocates channels, address spaces and memory through GSP-RM RPCs and only
  writes page tables, GPFIFO entries and doorbells. See [GspRm.md](GspRm.md).

## 9. Memory management

### 9.1 VRAM size and type detection

**NV04/NV05** (PFB_BOOT_0, 0x100000):

- If bit 8 (UMA) is set: size = (((BOOT_0 >> 12) & 0xf) × 2 + 2) MiB.
- Otherwise from [1:0]: 0 → 32 MiB, 1 → 4 MiB, 2 → 8 MiB, 3 → 16 MiB.
- Type: SGRAM if (BOOT_0 & 0x38) <= 0x10, else SDRAM.

**NV10-NV4x**: size = 0x10020c & 0xff000000. Type:

- NV10/NV11/NV15/NV17/NV18: 0x100200 bit 0 → DDR1, else SDRAM.
- NV20-NV3x and NV40/NV45/NV47 class: 0x001218 [9:8] → 0 SDRAM, 1 DDR1, 2 GDDR3, 3 GDDR2 (NV20 class) or DDR2 (NV40 class).
- NV41/NV42/NV43/NV44 class: 0x100474 bit 2 GDDR3, bit 1 DDR2, bit 0 DDR1.
- NV49/NV4B: 0x100914 [1:0] → 0 DDR1, 1 DDR2, 2 GDDR3.
- NV4E (C51): size from 0x10020c as above; nouveau sets the type to unknown (the memory is stolen system memory). Other NV4x
  IGPs (C61/C67/C68/C73) take the NV44-class path above. No source gives an IGP-specific rule (envytools' NV44 memory chapters
  are empty); the individual IGPs were not checked (section 19, hardware tests).
- Partitions (for tiling and compression arithmetic) = (0x100200 & 3) + 1.

**NV1A/NV1F IGPs**: read the stolen size from the host bridge function 0:0.1 PCI configuration space: NV1A register 0x7c,
size = (((value >> 6) & 31) + 1) MiB; NV1F register 0x84, size = (((value >> 4) & 127) + 1) MiB.

**NV50-GT21x**:

1. size = 0x10020c; size = ((size & 0xff) << 32) | (size & 0xffffff00).
2. Type from 0x100714 (5.2).
3. Partition mask = (0x001540 >> 16) & 0xff; partitions = popcount; ranks = (0x100200 bit 2) ? 2 : 1.
4. Row block ("rblock") for the allocator: from 0x100204 (5.1), rowsize = partitions × banks × 2^colbits × 8;
   predicted = rowsize << rowbitsA (+ rowsize << rowbitsB if 0x100200 bit 2); if 0x100250 bit 0, rblock = rowsize × 3, else
   rowsize. Allocations of different bank-swizzle classes (kind table value 1 or 2, Tables companion) must not share an rblock.
5. Usable range: from 256 KiB (VGA memory) to size - 1 MiB (VBIOS etc.).

**MCP77/MCP79/MCP89**: base = 0x100e10 << 12, size = 0x100e14 << 12 (stolen system memory). Reserve 256 KiB at the start and
1 MiB + 4 KiB at the end. The NISO pollers use the 4 KiB at poller base = size - (1 MiB + 4 KiB) (offsets relative to the start
of stolen memory). Program them at FB init:

1. 0x100c18 = ((size - poller base) >> 5) - 1; set 0x100c14 bit 0 (DNISO).
2. 0x100c1c = ((size - (poller base + 0x20)) >> 5) - 1; set 0x100c14 bit 1 (HOSTNB).
3. 0x100c24 = ((size - (poller base + 0x40)) >> 5) - 1; set 0x100c14 bit 16 (FLUSH).

envytools names the registers (0x100c14 POLLER_CFG with DNISO_ENABLE bit 0, HOSTNB_ENABLE bit 1, FLUSH_ENABLE bit 16; 0x100c18
POLLER_DNISO_BASE_ADDR; 0x100c1c POLLER_HOSTNB_BASE_ADDR; 0x100c24 FLUSH_CARVEOUT_ADDR, all MCP77/MCP79) [envytools
rnndb/memory/g80_pfb.xml], but neither it nor any other source says what the pollers do; the names point at display
non-isochronous traffic (DNISO), the host north bridge and the flush carve-out (section 19).

**GF100-GP100** (per frame-buffer partition, FBP):

1. FBPs = 0x022438. Disabled-FBP mask: GF100-GK1xx 0x022554 (bit per FBP); GM107+ 0x021c14.
2. For each enabled FBP, its size in MiB:
   - GF100: 0x11020c + 0x1000 × fbp (one FBPA per FBP, one LTC).
   - GF108-GK1xx: FBPAs per FBP = 0x02243c / 0x022438; sum 0x11020c + 0x1000 × fbpa over the FBPAs of this FBP whose bit is
     clear in the disabled mask; one LTC.
   - GM200: skip the FBP if 0x021d38 bit fbp is set; FBPAs per FBP = 0x022458; LTCs per FBP = 0x022450; disabled-LTC mask
     = 0x021d70 + 4 × fbp; LTCs = popcount(~mask & ((1 << ltcs) - 1)); sum the FBPA sizes as before.
   - GP100: as GM200 with FBPA size registers 0x90020c + 0x4000 × fbpa.
3. total = sum; per-LTC common amount lcomm = min(size / ltcs); lower = lcomm × (number of LTCs).
4. If lower == total: one heap from 256 KiB to total - 1 MiB.
5. Otherwise the board is "mixed memory" (unequal FBPs or disabled LTCs): the first `lower` bytes are addressed normally
   (from 256 KiB), and the remaining total - lower bytes appear at physical address lcomm + upper, where upper = 0x0200000000
   (GF100-GK1xx) or 0x1000000000 (GM107-GP100); that range (minus 1 MiB) is a separate heap that cannot be used for
   compression or display.
6. Memory type from the VBIOS memory table indexed by 0x101000 [5:2] ([VideoBios.md](VideoBios.md)).

**GP102-TU10x and GA100**: size from 0x100ce0 (5.2). **GA102 and later**: size = 0x1183a4 << 20. The physical layout (which
ranges are usable, what the firmware reserves at the top) comes from the VBIOS and, with GSP-RM, from GSP-RM.

### 9.2 VRAM allocation rules

- Allocate in 4 KiB units (nouveau's allocator granularity) with the alignment of the page size the buffer will be mapped with
  (64/128 KiB or 2 MiB for big pages).
- NV50 family: tiled (non-zero kind) and linear allocations of different bank-swizzle class must be separated by rblock
  boundaries.
- Compressed allocations on GF100+ need compression tags from the L2 (LTC) tag allocator; one tag line covers 128 KiB on
  GF100-GM10x (64 KiB with 64 KiB big pages before GM20x), see [NVC0Fermi.md](NVC0Fermi.md). On NV50 family one tag covers 64
  KiB × comp. The NV20-NV4x Z-compression tags come from 0x100320.
- Contiguous allocations are needed for anything the hardware reads physically: NV04-NV4x instance memory and pushbuffers
  addressed by DMA objects, the NV50 runlist and RAMFC, the GF100+ runlist, instance blocks and page tables (each table must be
  physically contiguous).
- Heaps in nouveau's preference order: non-mappable VRAM, normal VRAM, mixed (no compression, no scanout), host memory,
  CPU-mappable VRAM. BAR1 mappings of system memory with a block-linear kind need write-combined CPU mappings.

### 9.3 Pre-NV50 GART

**NV04-NV3x PCI GART**: a DMA object of class "page list" whose body is the page table. Layout (32-bit words):

| Word | Content |
|---|---|
| 0 | 0x0002103d (PCI target, read-write, page-table present, not linear) |
| 1 | limit (size - 1) |
| 2 + i | Page i: physical address \| 3 (present, read-write); pages are 4 KiB |

It covers up to 2^15 pages of 4 KiB (128 MiB) with nouveau; other DMA objects targeting the GART are copied from it
(section 9.7). DMA addresses are 32-bit.

**NV41 PCIe GART** (used on every board that is not AGP; nouveau's "NvPCIE" option, on by default, can turn it off, and AGP
boards always use the NV04 scheme):

- Page table in instance memory, one 32-bit entry per 4 KiB page: (address >> 7) | 1. DMA addresses up to 39 bits.
- Init: 0x100800 = 0x00000002 | page-table address; set 0x10008c bit 8; 0x100820 = 0.
- Flush after edits: 0x100810 = 0x22; poll 0x100810 bit 5 clear (2000 ms); 0x100810 = 0.

**NV44 PCIe GART** (NV44 class and the NV4x IGPs; the same AGP / "NvPCIE" rule as NV41; DMA addresses up to 39 bits):

- Page table in VRAM, 512 KiB aligned. Pages are packed four per 16 bytes, each as a 27-bit page number p = address >> 12:
  word 0 = p0 | p1 << 27; word 1 = p1 >> 5 | p2 << 22; word 2 = p2 >> 10 | p3 << 17; word 3 = p3 >> 15 | 0x40000000.
  Slots without a page point at a 16 KiB dummy page.
- Init:
  1. addr = 0x10020c (VRAM size) - (((table VRAM address >> 19) + 1) << 19) (the table's offset from the end of VRAM).
  2. 0x100850 = 0x80000000.
  3. 0x100818 = dummy page address.
  4. 0x100804 = (pages / 4) × 4096.
  5. 0x100850 = 0x00008000.
  6. Set 0x10008c bit 9.
  7. 0x100820 = 0.
  8. 0x10082c = 1.
  9. 0x100800 = addr | 0x10.
- Flush after edits: 0x100814 = limit - 4096; 0x100808 = 0x20; poll 0x100808 bit 0 clear (2000 ms); 0x100808 = 0.

### 9.4 Instance block and page-directory binding (NV50 and later)

**NV50/G84 channel instance block** (64 KiB, 4 KiB aligned, allocated per channel). nouveau sub-allocates the pieces from the
start of the block in this order. envytools gives the hardware's fixed part of the "channel structure" [envytools
docs/hw/memory/g80-vm.rst]: on G80, 0x000-0x200 RAMFC, 0x200-0x400 engine context DMA objects, 0x400-0x1400 the PFIFO CACHE
save area, 0x1400-0x5400 the page directory; on G84 and later, 0x000-0x200 engine context DMA objects and 0x200-0x4200 the page
directory. Everything after the page directory (G84 cache area, RAMFC, RAMHT; NV50 RAMHT) is placed by software and only
referenced through pointers (the channel-table entry for RAMFC, the RAMFC's RAMHT word), so the offsets below are nouveau's
choice there and fixed by hardware before it. Objects inside the channel structure are addressed by a 16-bit selector × 16,
so the maximum object offset is 0xffff0:

| NV50 piece | Size, alignment | Offset | G84-family piece | Size, alignment | Offset |
|---|---|---|---|---|---|
| RAMFC | 0x200, 4 KiB | 0x0000 | Engine context pointers | 0x200 | 0x0000 |
| Engine context pointers and CACHE area | 0x1200 | 0x0200 | Page directory | 0x4000 | 0x0200 |
| Page directory | 0x4000 | 0x1400 | Cache area | 0x1000, 0x400 | 0x4400 |
| RAMHT | 0x8000, 16 B | 0x5400 | RAMFC | 0x100, 0x100 | 0x5400 |
| | | | RAMHT | 0x8000, 16 B | 0x5500 |

Engine context pointer records inside the engine area: NV50 GR at +0x00, MPEG at +0x60; G84 family GR +0x20, VP/MSPDEC +0x40,
MPEG/MSPPP +0x60, BSP/MSVLD +0x80, CIPHER/SEC +0xa0, CE +0xc0. envytools agrees and adds the NV50 slots PVP1 +0x20 and PME +0x40
(absolute 0x200, 0x220, 0x240, 0x260 on G80) [envytools g80-vm.rst].

The NV50 MMU reads the page directory at a fixed offset of the instance block: 0x1400 on NV50 and 0x0200 on G84 and later.
When the address space changes a PDE, nouveau writes it into every instance block joined to that address space, at
pd_offset + 8 × PDE index (the "page directory" area is a per-instance copy, not a pointer).

The engine-context pointer is a 24-byte record:

- Bind: word 0 = 0x00190000; word 1 = lower 32 bits of the context limit (start + size - 1); word 2 = lower 32 bits of the
  start; word 3 = (upper bits of the limit << 24) | lower 32 bits of the start (as nouveau writes it); words 4 and 5 = 0. The
  record is a G80 DMA object [envytools g80-vm.rst, which lists these "engine context DMA objects"]: 0x00190000 is class 0,
  target [17:16] = 1 (VRAM), access [19:18] = 2 (read-write), privilege [21:20] = 1 (user and supervisor), storage type 0,
  no compression. In the DMA-object layout word 3 holds base bits 39:32 in [7:0] and limit bits 39:32 in [31:24] (9.7).
  nouveau's OR of the start's low 32 bits differs: it is correct in [7:0] only for a start below 4 GiB (bits 7:0 of a 4 KiB
  aligned start are 0), and it also writes start bits 23:8 into [23:8], which the envytools layout leaves undefined. The two sources disagree; mainline writes its form and works on hardware, which suggests
  [23:8] are ignored. A new driver should write the envytools form, (limit >> 32) << 24 | (start >> 32), which equals mainline's
  for every context below 4 GiB except in the undefined bits (section 19, hardware tests).
- Unbind: first make the engines save the context: NV50: set 0x00b860 bit 0 (nouveau's workaround so that every connected
  engine answers the switch request); G84: 0x002520 = (0x002520 & ~0x3f) | BIT(engine - 1). Write the instance block address
  >> 12 to 0x0032fc and poll until 0x0032fc no longer reads 0xffffffff (2000 ms; nouveau continues silently on timeout);
  restore 0x00b860 (NV50) or 0x002520 (G84). Then write zeros to the six words.

**NV50 BAR instance block**: one 0x20000-byte block, starting with pd_offset bytes of padding (0x1400 on NV50, 0x200 on G84
and MCP77), then the 0x4000-byte page directory at pd_offset; BAR1 and BAR2 are both joined to that same block (so both
address spaces' PDEs are written into the one page directory), and their 24-byte DMA objects (7.5) are allocated after it.

**GF100 and later instance block** (4 KiB, 4 KiB aligned):

| Offset | Content |
|---|---|
| 0x000-0x1ff | RAMFC (section 10.5) |
| 0x200 | PDB low: page directory address \| aperture (0 VRAM, 2 system coherent \| VOL bit 2, 3 system non-coherent); GM200+: bit 11 = 64 KiB big pages; GP100+: bit 10 = VER2 format; with replayable faults bit 4 (FAULT_REPLAY_TEX) and bit 5 (FAULT_REPLAY_GCC). hwref: [1:0] TARGET (0 VRAM, 1 invalid, 2 coherent, 3 non-coherent), bit 2 VOL, bit 4, bit 5, bit 10 USE_VER2_PT_FORMAT, bit 11 BIG_PAGE_SIZE (1 = 64 KiB, 0 = 128 KiB), [31:12] address bits 31:12 [hwref TU104 dev_ram] |
| 0x204 | PDB high |
| 0x208 / 0x20c | Address-space limit - 1 (low / high) |
| 0x210-0x2ff | Engine context pointers (10.5) |
| 0x210 / 0x214 | Engine WFI pointer (GV100+ hwref name ENGINE_WFI): 0x210 [1:0] WFI_TARGET (0 VRAM, 2 system coherent, 3 system non-coherent), bit 2 WFI_MODE (0 physical, 1 virtual), bit 3 WFI_CS (0 WFI, 1 FG; deprecated, must be 0), [31:12] context address bits 31:12; 0x214 the high bits [hwref TU104 dev_ram; nvgpu hw_ram_gk20a.h has the same word 132/133 layout] |
| 0x218 | GV100+: [5:0] ENGINE_WFI_VEID, the subcontext (VEID) whose state the WFI context pointer refers to [hwref TU104 dev_ram] |
| 0x21c | GV100+: bit 31 ENABLE_ATS, [19:0] PASID [hwref TU104/GA100 dev_ram]; nouveau writes 0 (ATS off, PASID 0) |
| 0x220 / 0x224 | GV100+: ENG_METHOD_BUFFER_ADDR low / high (GA100: high holds address bits 48:32) [hwref TU104/GA100 dev_ram]. nouveau writes the BAR2 virtual address of the copy engine's context buffer here (and sets RAMFC 0xac bit 17, CE_CTX_VALID): the CE "context" of GV100+ is this method buffer |
| 0x298 / 0x29c | GV100+: subcontext valid mask (64 bits; hwref SC_PDB_VALID(i), bit i of word 166 onward) |
| 0x2a0 + 0x10i | GV100+: subcontext i PDB low / high (+0x2a4), +0x2a8 = 0; set to the address-space PDB for valid subcontexts, 1/1 otherwise. Same fields as 0x200/0x204 (so "1" is TARGET 1 = invalid); +0x2a8 holds that subcontext's ENABLE_ATS (bit 31) and PASID [19:0] [hwref TU104 dev_ram] |

nouveau enables only subcontext 0 (mask = 1). Unbinding clears 0x200 and 0x208.

### 9.5 Page-table formats

All entries are little-endian. "Address" fields hold a physical address in the indicated aperture.

#### 9.5.1 NV50 family (NV50-GT21x, MCP7x/MCP89)

- 40-bit VA. The page directory has 2^11 entries of 8 bytes, each covering 512 MiB (VA bits 39:29).
- A page table covers 512 MiB: 2^17 4 KiB pages or 2^13 64 KiB pages, 8-byte entries. The page size is chosen per PDE.

PDE (64 bits):

| Bits | Field |
|---|---|
| 0 | Present |
| 1 | Small (4 KiB) pages; with bit 0: value 0x3; 64 KiB pages: 0x1 |
| 3:2 | Target: 0 VRAM, 2 (value 0x8) system coherent, 3 (0xc) system non-coherent |
| 6:5 | Page-table size for 4 KiB tables: 0 full 1 MiB table (0x00), 1 (0x20) 256 KiB, 2 (0x40) 128 KiB, 3 (0x60) 64 KiB. envytools: 0x20000, 0x8000, 0x4000, 0x2000 entries; [1:0] page size 0 absent, 1 64 KiB, 2 16 KiB (GT215+), 3 4 KiB [envytools g80-vm.rst] |
| 39:12 | Page-table address (the PDE value is address \| flags) |

An unused PDE in nouveau is 0xdeadcafe00000000 (not present).

PTE (64 bits):

| Bits | Field |
|---|---|
| 0 | Valid |
| 3 | Read-only |
| 5:4 | Aperture: 0 VRAM, 2 system coherent, 3 system non-coherent (also used for MCP7x stolen memory) |
| 6 | Privileged |
| 9:7 | Contiguous block: log2 of the number of following PTEs (up to 128, aligned) that map a physically contiguous range; all of them must hold the same value |
| 39:12 | Address |
| 46:40 | Kind (storage type; Tables companion) |
| 48:47 | Compression mode |
| 63:49 | Compression tag (first tag; one tag per 64 KiB × compression mode). envytools splits this: [60:49] tag, bit 61 partition cycle (0 short, 1 long), bit 62 encryption (G84+); tag cells are 0x200 bits, one cell per 64 KiB in single mode and two in double mode [envytools g80-vm.rst]. Tag numbers below 4096 fit the 12-bit envytools field, where the two layouts agree |

Page sizes per chip (nouveau's page-type flags: V = may map VRAM, H = may map host memory, C = may be compressed):

| Chips | 64 KiB pages | 4 KiB pages |
|---|---|---|
| NV50-GT21x | VRAM, compressible (xVxC) | VRAM or host (xVHx) |
| MCP77/MCP79/MCP89 | VRAM only, no compression (xVxx) | VRAM or host (xVHx) |

On MCP7x/MCP89 "VRAM" is stolen system memory: nouveau maps it with aperture 3 (system non-coherent) and adds the stolen base
(0x100e10 << 12) to the address in the PTE. A compressed mapping is refused unless the aperture is 0 and the page size allows
compression. G84, MCP77 and later accept kinds in system-memory mappings ("kind_sys").

#### 9.5.2 GF100 family (GF100-GM20x)

Two-level with a dual page directory: each PDE points at both a big-page table (LPT) and a small-page table (SPT).

| Big page | PD entries | Coverage per PDE | SPT entries (4 KiB) | LPT entries |
|---|---|---|---|---|
| 128 KiB | 2^13 | 128 MiB | 2^15 | 2^10 |
| 64 KiB | 2^14 | 64 MiB | 2^14 | 2^10 |

VA is 40 bits. All entries are 8 bytes, tables 4 KiB aligned. The big-page size is global on GF100-GM10x (0x100c80 bit 0)
and per instance block on GM200+ (instance bit 11, 0x100c80 = "per instance").

PDE (64 bits; field names from the GM107 hwref, which matches what nouveau writes on GF100-GM20x):

| Bits | Field |
|---|---|
| 1:0 | APERTURE_BIG: big-page table aperture: 0 invalid, 1 VRAM, 2 system coherent, 3 system non-coherent |
| 3:2 | SIZE: 0 full, 1 half, 2 quarter, 3 eighth (of the big-page table; nouveau writes 0) |
| 31:4 | Big-page table address >> 12 (the value written is address >> 8); for VRAM the field is [27:4] with a peer id in [31:28] (hwref) |
| 33:32 | APERTURE_SMALL, same encoding |
| 34 | VOL_SMALL: small-page table volatile (nouveau sets it with system coherent) |
| 35 | VOL_BIG: big-page table volatile; GM200+: nouveau's sparse marker when no table is present |
| 63:36 | Small-page table address >> 12 (address >> 8 placed at bit 32) |

PTE (64 bits):

| Bits | Field |
|---|---|
| 0 | Valid |
| 1 | Privileged |
| 2 | Read-only |
| 3 | Encrypted (hwref; nouveau writes 0) |
| 31:4 | Address >> 12 (the low word holds address >> 8). VRAM: [28:4] address, [31:29] peer id (hwref) |
| 32 | Volatile (uncached; set for system memory); GM200+: sparse marker when bit 0 is clear |
| 34:33 | Aperture: 0 VRAM, 1 peer, 2 system coherent, 3 system non-coherent. Tegra: GK20A uses this encoding (3 for its non-coherent memory); GM20B and GP10B accept only non-coherent memory and nouveau encodes it as 0 |
| 35 | Lock (hwref; nouveau writes 0) |
| 43:36 | Kind |
| 60:44 | COMPTAGLINE: compression tag line (128 KiB pages, and 64 KiB pages before GM20x) |
| 62 | Read disable (hwref) |
| 63 | Write disable (hwref) |

GM20x with 64 KiB pages: tags are allocated per 128 KiB of VRAM (first tag t = tag-block base + (offset >> 17)). nouveau
numbers the 64 KiB pages of a mapping with a counter c that starts at 2t + 1: for each page it writes c >> 1 into COMPTAGLINE
(bit 44 up), sets bit 60 (the top bit of the COMPTAGLINE field) when c is even, and increments c. The pages therefore get
(t, -), (t + 1, bit 60), (t + 1, -), (t + 2, bit 60), ... Meaning of bit 60: when MMU_CTRL (0x100c80) bit 12
USE_FULL_COMP_TAG_LINE is set [hwref TU104 pri_mmu_both; nouveau's GM200+ value 0x1001 for 64 KiB big pages sets it], the top
bit of COMPTAGLINE selects which 64 KiB half of the 128 KiB compression unit named by the remaining bits the page is. NVIDIA's
Tegra driver sets it exactly when physical address bit 16 is set and gives the other bits the tag line of the 128 KiB unit
[nvgpu gk20a/mm_gk20a.c, `use_full_comp_tag_line`; field COMPTAGLINE = 17 bits at PTE bit 44 in hw_gmmu_gm20b.h and the GM107
hwref]. The two drivers assign the bit differently: nvgpu from the physical address (bit 16 of the page's VRAM address),
nouveau from the page's position in the mapping (the counter above), and the two numberings do not give the same tag line
and half for every page. Mainline follows its counter; the hwref field definition and nvgpu support the physical-address
rule, which a new driver should use (section 19, hardware tests, to confirm on a GM20x board).

Tegra page sizes: GK20A 128 or 64 KiB big pages and 4 KiB pages may map host memory (types xxHC and xxHx); GM20B adds sparse
entries (SxHC, SxHx); GP10B uses the VER2 format with every page size host-capable and no compression (SxHx).

An LPT entry with valid = 0 and privileged = 1 (value 0x2) tells the MMU to ignore the LPT and use the SPT for that range
(GK104+): nouveau writes it into every LPT entry whose range is mapped with small pages.

#### 9.5.3 GP100 "VER2" (GP100-AD10x)

Five levels, 49-bit VA:

| Level | Index bits | VA bits | Entry size | Entry may also be |
|---|---|---|---|---|
| PD3 | 2 | 48:47 | 8 B | sparse |
| PD2 | 9 | 46:38 | 8 B | sparse |
| PD1 | 9 | 37:29 | 8 B | sparse |
| PD0 | 8 | 28:21 | 16 B (dual: big + small table) | 2 MiB PTE |
| SPT | 9 | 20:12 | 8 B | 4 KiB PTE |
| LPT | 5 | 20:16 | 8 B (tables 0x100 aligned) | 64 KiB PTE |

PDE (64 bits; field positions from the GP100 hwref):

| Bits | Field |
|---|---|
| 0 | Is PTE (PD0 2 MiB entries) / valid |
| 2:1 | Aperture: 0 invalid, 1 VRAM, 2 system coherent, 3 system non-coherent |
| 3 | Volatile (with system coherent); sparse marker in PD0/PD1-PD3 when aperture = 0 |
| 53:8 | System memory: table address >> 12 (so the 64-bit value is address >> 4). VRAM: address in [32:8], peer id in [35:33] |

Dual PDE (PD0, 128 bits): the low quadword describes the big-page table and the high quadword the small-page table.

| Bits | Field |
|---|---|
| 0 | Is PTE (2 MiB page) / valid |
| 2:1 | APERTURE_BIG |
| 3 | VOL_BIG |
| 53:4 | System memory: big-page table address >> 8 (so the 64-bit value is address >> 4; the LPT may be 256-byte aligned). VRAM: [32:4] address, [35:33] peer |
| 66:65 | APERTURE_SMALL |
| 67 | VOL_SMALL |
| 117:72 | System memory: small-page table address >> 12. VRAM: [96:72] address |

PTE (64 bits):

| Bits | Field |
|---|---|
| 0 | Valid |
| 2:1 | Aperture: 0 VRAM, 1 peer, 2 system coherent, 3 system non-coherent |
| 3 | Volatile; sparse marker when valid = 0 |
| 4 | Encrypted (hwref; nouveau writes 0) |
| 5 | Privileged; with valid = 0 in an LPT, "use the small-page table" |
| 6 | Read-only |
| 7 | Atomic disable |
| 53:8 | System memory: address >> 12 (the 64-bit value holds address >> 4) |
| 32:8 / 35:33 | VRAM: address >> 12 (25 bits, so VRAM addresses below 2^37) / peer id |
| 53:36 | VRAM: COMPTAGLINE (18 bits) |
| 63:56 | Kind |

The compression tag line is used by nouveau only on GSP-RM systems before GA100, where GSP-RM has reserved tags for all of
VRAM so the tag line is 1 + (VRAM address >> 16) (a 1:1 mapping); successive 64 KiB pages add 1. Without GSP-RM nouveau does
not set up compression on GP100+ and maps compressible kinds as their uncompressed equivalent.

#### 9.5.4 GH100 "VER3" (GH100 and later)

Six levels, 57-bit VA: PD4 (1 index bit, VA bit 56), PD3 (9, 55:47), PD2 (9, 46:38), PD1 (9, 37:29), PD0 (8, 28:21, 16-byte
dual entries, may be a 2 MiB PTE), SPT (9, 20:12) / LPT (5, 20:16). The format replaces the volatile and privilege bits by a
PCF (page control field). Every field and value is in the Tables companion, section 3; summary:

PDE (64 bits): bit 0 is-PTE; [2:1] aperture (0 invalid, 1 VRAM, 2 system coherent, 3 system non-coherent); [5:3] PCF;
[51:12] address >> 12. PDE PCF: 0 valid cached / invalid with ATS allowed; 1 valid uncached / sparse with ATS allowed; 2 and 3
the same with ATS not allowed. nouveau writes PCF 2 for VRAM tables, 1 for system coherent, 0 for non-coherent.

Dual PDE (128 bits): big table aperture [2:1], PCF [5:3], address [51:8] (address >> 8); small table aperture [66:65], PCF
[69:67], address [115:76] (address >> 12). A sparse PD0 entry has PCF_BIG = 1 and no table.

PTE (64 bits): bit 0 valid; [2:1] aperture (0 VRAM, 1 peer, 2 system coherent, 3 system non-coherent); [7:3] PCF; [11:8] kind;
[51:12] address >> 12 (VRAM: [39:12]); [63:61] peer id. With valid = 0 the PCF is 0 invalid, 1 sparse, 2 mapped nowhere, 3 no
valid 4 KiB page (the LPT "use the small table" marker). With valid = 1 it is 0x00-0x1f, a bit set: bit 0 uncached, bit 1
privileged, bit 2 read-only, bit 3 atomics disabled, bit 4 ACD (access counting disabled; 0x00-0x0f are the "ACE",
access-counting-enabled, versions). nouveau always sets ACD and leaves atomics enabled, so it uses 0x10-0x17: it sets bit 0
for system-coherent memory, bit 1 for privileged mappings and bit 2 for read-only mappings (full names in the Tables companion).
Kinds are the 16 TU102 values; VER3 kind numbers are listed in the companion.

#### 9.5.5 Kinds and compression

The kind (storage type) tells the memory controller how the page is laid out (pitch, block-linear generic, depth/stencil
formats) and whether it is compressed. Tables of valid kinds and their uncompressed fallbacks are in the Tables companion,
section 1. Rules:

- A kind outside the table, or whose entry is the invalid marker, must not be mapped.
- On GF100+ a kind whose table entry differs from itself is compressed; it may be mapped only in VRAM, with a big page size
  that supports compression, and with compression tags allocated. Otherwise map it as the entry's kind (the uncompressed
  equivalent).
- On NV50 the table value (1/2) is the bank-swizzle class that the VRAM allocation must have.
- System memory may carry non-pitch kinds only where the MMU allows it (NV50 family from G84, GF100+).

### 9.6 BAR1 and BAR2 address spaces

- NV50 family: BAR1 is an address space of the BAR1 size starting at 0; BAR2 starts at 4 GiB. Both are described by NV50
  page tables in the BAR instance block and selected by DMA objects (7.5).
- GF100+: each BAR has its own instance block and address space starting at 0. Invalidate BAR address spaces with type
  1 | 4 = 5 (PAGE_ALL | HUB_ONLY, GF100-GV100) or 1 | 6 = 7 (TU102+).
- Mappings into BAR1 are what the CPU uses to write VRAM buffers (and on GF100-GP10x, USERD). Map with the buffer's kind so
  the CPU sees the linear (de-swizzled) view of block-linear surfaces. This is nouveau's practice; no source lists, kind by
  kind, which kinds the BAR path de-swizzles (section 19, hardware tests).
- GV100+: the copy engine's context is a BAR2 address in the instance block (10.5).

### 9.7 DMA objects (context DMAs)

**NV04-NV4x** (16 bytes, in instance memory, 16-byte aligned):

| Word | Content |
|---|---|
| 0 | Class (bits 11:0: 0x002 from memory, 0x003 to memory, 0x03d in memory) \| target (0x00003000 VRAM, 0x00023000 PCI, 0x00033000 PCI non-snooped) \| access (0x00004000 read-only, 0x00008000 write-only, 0 read-write) \| (offset & 0xfff) << 20 ("adjust") |
| 1 | Limit = end - start (the byte length minus 1) |
| 2 | Bit 1 writable (set for read-write and for write-only) \| (start & 0xfffff000) (the first page frame) |
| 3 | Same as word 2 |

A DMA object asked for with the "VM" target on NV04-NV4x becomes a PCI-target, read-write object. With the NV04 GART (no
NV41/NV44 table) it is made by copying: a range starting at 0 is the GART page list itself (9.3), otherwise word 2/3 take the
page frame from GART entry (start >> 12) (word 2 + (start >> 12) of the list) instead of the start address.

**NV50 and GF100** (24 bytes, 16-byte aligned, allocated in the channel's instance block):

| Word | Content |
|---|---|
| 0 | NV50: (comp << 29) \| (kind << 22) \| (priv << 20) \| class \| target \| access. GF100: (kind << 22) \| (priv << 20) \| class \| target \| access (no comp field). Target: 0 VM, 0x10000 VRAM, 0x20000 PCI, 0x30000 PCI non-snooped. Access: 0 VM (as the page tables say), 0x40000 read-only, 0x80000 read-write (also used for write-only) |
| 1 | Limit low 32 bits |
| 2 | Start low 32 bits |
| 3 | (limit high << 24) \| start high: [7:0] start bits 39:32, [31:24] limit bits 39:32 |
| 4 | 0. NV50: [11:0] base compression tag, [27:16] limit compression tag [envytools g80-vm.rst] |
| 5 | NV50: [15:0] compression base address bits 31:16; [17:16] partition cycle (0 from the page tables, 1 short, 2 long); [19:18] encryption on G84+ (0 no, 1 yes, 2 from the page tables) [envytools g80-vm.rst]. nouveau writes part << 16. GF100: an unnamed field << 16 (nouveau's default 2 for physical targets, 0 for VM); if GF100 kept the G80 layout this is "long partition cycle", but no source describes GF100 DMA objects (section 19) |

Field values (NV50 / GF100): priv 0 "VM" (take it from the PTE), 1 user, 2 supervisor-only; part (NV50) 0 VM, 1 256-byte, 2
1 KiB partition stride; comp (NV50) 0 none, 1, 2, 3 VM; kind 0 pitch, 0x7f (NV50) or 0xff (GF100) "VM" (take it from the
PTE). nouveau's defaults: physical targets get priv 1, part 1 (256), comp 0, kind 0; VM targets get every field "VM".

**GF119 (display DMA objects)**: word 0 = (kind << 20) | (page << 6), plus 9 for VRAM; for the VM and system targets
nouveau adds no target bits (it only uses such objects to name pushbuffers to classes that handle the target themselves).
No source documents the target encoding of these objects: the published v02_04 display header [open-rm
src/common/inc/swref/published/disp/v02_04/dev_disp.h] has no DMA-object fields, and v03_00 (GV100) is the first that does
(section 19). page: 0 big pages, 1 small pages (default 1 for physical targets,
0 for VM). kind: 0 pitch, 0xff VM. Word 1 = start >> 8; word 2 = limit >> 8; words 3-5 = 0.

**GV100 (display DMA objects)**: word 0 = 0x00100000 if a kind was requested | 0x40 if the small-page flag is set (default) |
4 (read-write) | target (1 VRAM, 2 system coherent, 3 system non-coherent); words 1-2 = start >> 8 low/high; words 3-4 = limit
>> 8 low/high. The published v03 display header [open-rm src/common/inc/swref/published/disp/v03_00/dev_disp.h] names word 0
[1:0] TARGET_NODE (1 physical NVM = VRAM, 2 physical PCI, 3 physical PCI coherent), bit 2 ACCESS (1 read-write), bit 20 KIND
(1 block-linear); word 1 [31:0] and word 2 [6:0] the start >> 8; words 3/4 the limit >> 8; 20 bytes in all. It does not name
bit 6. NVIDIA's driver writes 3 for snooped (coherent) and 2 for non-snooped system memory [open-rm
src/nvidia/src/kernel/gpu/disp/inst_mem/arch/v03/disp_inst_mem_0300.c]; nouveau does the opposite (2 coherent, 3 non-coherent).
Mainline nouveau follows its own encoding; the published header and NVIDIA's driver agree on 3 = coherent, so a new driver
should use that.

### 9.8 RAMHT (NV04-G9x)

The object hash table maps (channel, handle) to an object. Entries are 8 bytes: word 0 = handle, word 1 = context. The table
has 2^bits entries (bits = 12 for the 0x8000-byte table).

Hash: XOR together the handle in `bits`-wide pieces (h ^= handle & mask; handle >>= bits; repeat while handle != 0), then XOR
channel << (bits - 4), and multiply by 8 for the byte offset. On NV04-NV4x there is one table for all channels and the real
channel id is used; NV50-G9x tables are per channel (in the instance block) and nouveau hashes with channel 0. Collisions are
resolved by linear probing (next entry, wrapping); the hardware searches up to the configured depth (0x002210 [27:24] = 3,
"search 128" bytes = 16 entries on NV04-NV4x; RAMFC 0x80 [26:24] = 4, "search full", on NV50-G9x). The table size is
programmed as log2(entries) - 9 (0x002210 [23:16] on NV04-NV4x, RAMFC 0x80 [31:27] on NV50).

Context word:

| Chips | Context |
|---|---|
| NV04-NV3x | 0x80000000 (valid) \| channel << 24 \| engine << 16 \| instance offset >> 4 |
| NV40 family | channel << 23 \| engine << 20 \| instance offset >> 4 |
| NV50-G9x | engine << 20 \| instance offset >> 4 (relative to the channel's instance block) |

"Instance" is the object's address in instance memory (NV04-NV4x) or its offset in the channel's instance block (NV50-G9x).
Engines: 0 software, 1 PGRAPH, 2 MPEG (NV04-NV4x); NV50 numbering in 3.5. An object with no instance of its own (a software
class handled by the driver) gets the placeholder instance 0x40. The puller forwards the instance address only to
hardware engines: SET_OBJECT (method 0) on an object of engine 0 (software) itself raises CACHE_ERROR (EMPTY_SUBCHANNEL)
for the driver, and so does every later method on a subchannel whose engine (CACHE1_ENGINE) is software; the instance
is never handed to an engine [envytools docs/hw/fifo/puller.rst]. Any value works; nouveau's non-zero value keeps the context word from being all zero, but no
source says that a zero context word marks an empty slot (lookup ends on a handle match or after the search depth), so do not
rely on it either way.

RAMHT configuration register 0x002210 [envytools rnndb/fifo/nv4_pfifo.xml, g80_pfifo.xml]: NV04-NV4x: [8:4] base address >> 12
(within PRAMIN), [17:16] size (0 4 KiB, 1 8 KiB, 2 16 KiB, 3 32 KiB), [25:24] search depth (0 16, 1 32, 2 64, 3 128 bytes),
bit 26 SEARCH_FULL (NV34+). G80: [15:0] instance, [25:24] search, bit 26 SEARCH_FULL, [28:27] size; the per-channel value lives
in RAMFC 0x80.

RAMRO (NV04-NV4x) is the runout area where PFIFO stores methods it could not deliver; nouveau allocates 0x200 bytes and does
not read it.

## 10. Command submission

### 10.1 Overview by generation

| Chips | Submission | Kick | Progress |
|---|---|---|---|
| NV04-NV4x | Ring pushbuffer addressed through a DMA object; JUMP back to the start; from NV25 CALL/RETURN into other buffers | Write USERD DMA_PUT (+0x40) | USERD DMA_GET (+0x44); NV10+ REFERENCE (+0x48) |
| NV50-GP10x | GPFIFO ring of 8-byte entries pointing at pushbuffer segments | Write USERD GP_PUT (+0x8c) | USERD GP_GET (+0x88), TOP_LEVEL_GET (+0x58/+0x5c), REFERENCE (+0x48), semaphores |
| GV100+ | GPFIFO | Write USERD GP_PUT, then the doorbell token to USERMODE +0x90 | As above; Blackwell USERD documents only GP_PUT |

### 10.2 USERD

USERD is the channel's control page. The GPFIFO-era layout (every class from 0x506f to 0xc86f; the HostClasses companion
gives each class):

| Offset | Field | Direction |
|---|---|---|
| 0x40 | Put (pushbuffer PUT, DMA mode) | Host writes (unused with GPFIFO) |
| 0x44 | Get | GPU writes |
| 0x48 | Reference | GPU writes the value of the last SET_REFERENCE method |
| 0x4c | PutHi | Host |
| 0x50 | SetReference (NV50-G9x) / SetReferenceThreshold (GF100) | |
| 0x58 / 0x5c | TopLevelGet / TopLevelGetHi | GPU; TopLevelGetHi bit 31 = valid; [7:0] address bits 39:32 |
| 0x60 | GetHi | GPU |
| 0x80 | Yield (NV50-G9x), ignored later | |
| 0x88 | GPGet | GPU: index of the next GPFIFO entry to fetch |
| 0x8c | GPPut | Host: index one past the last valid entry |

NV04-NV3x: the DMA control is at BAR0 0x800000 + chid × 0x10000: +0x40 DMA PUT (byte offset in the pushbuffer DMA object,
bits 31:2), +0x44 DMA GET; NV10+ +0x48 REFERENCE. NV40 uses 0xc00000 + chid × 0x1000 and NV50 0xc00000 + chid × 0x2000.

GF100-GP10x: USERD is an array in VRAM (GF100: 128 × 0x1000; GK104+: channels × 0x200) that PFIFO finds through 0x002254 and
the host maps through BAR1. GV100+: USERD is 0x200 bytes anywhere (VRAM or system memory), given per channel in RAMFC
0x008/0x00c (GV100-TU10x) and in the runlist entry; the host maps it however it likes. Clear words 0x40-0x5c, 0x60, 0x88 and
0x8c before starting a channel.

### 10.3 Pushbuffer method headers

Every command is a 32-bit header followed by data words. Methods are byte offsets (multiples of 4) within the class; headers
carry method >> 2.

**NV04-NV4x (classes 0x006b, 0x006e, 0x176e, 0x406e) and the "old" format still accepted by later channels:**

| Bits | Field |
|---|---|
| 31:29 | Opcode: 0 increasing method, 1 JUMP, 2 non-increasing method |
| 28:18 | Count (data words that follow, 0-2047) |
| 17:16 | 0 for methods (see the NV50 tertiary opcodes below) |
| 15:13 | Subchannel |
| 12:2 | Method address >> 2 (method 0x0000-0x1ffc) |
| 1:0 | 0 |

- Increasing (opcode 0): data word i goes to method + 4i. Header = (count << 18) | (subchannel << 13) | method.
- Non-increasing (opcode 2): every data word goes to the same method. Header = 0x40000000 | (count << 18) | (subchannel << 13)
  | method.
- JUMP (opcode 1): 0x20000000 | (offset & 0x1ffffffc); continue fetching at that byte offset of the pushbuffer DMA object.
- NV17+/NV25+ second-level opcodes in bits 1:0 (class 0x206e definitions): 1 JUMP_LONG, header = offset | 1 with the offset in
  bits 31:2; 2 CALL, header = offset | 2 (call a subroutine at that offset; one level only, the return address is kept in
  CACHE1_DMA_SUBROUTINE). RETURN is the word 0x00020000 (bits 17:16 = 2, the value nouveau gives userspace as the suffix that
  ends a called buffer on chipsets 0x25 and later).
- NOP: the word 0x00000000 (an increasing method header with count 0).

**NV50-GT21x GPFIFO channels (0x506f, 0x826f, 0x866f):**

| Bits | Field |
|---|---|
| 31:29 | Secondary opcode: 0 group 0 (use bits 17:16), 2 group 2 (use bits 17:16), 1 and 3-7 reserved |
| 28:18 | Count |
| 17:16 | Tertiary opcode. Group 0: 0 increasing method, 1 SET_SUBDEVICE_MASK, 3 double header. Group 2: 0 non-increasing method |
| 15:13 | Subchannel |
| 12:2 | Method >> 2 |
| 1:0 | Primary opcode: 0 = use the secondary opcode; 3 reserved |

- Double header (group 0, tertiary 3): word 0 = (subchannel << 13) | method | 0x00030000; word 1 = count ([23:0]); then the
  data. Allows counts above 2047.
- SET_SUBDEVICE_MASK: 0x00010000 | (mask << 4) (bits 15:4), selecting which GPUs of an SLI group execute the following methods.
- NOP: 0x00000000. JUMP and CALL do not exist in GPFIFO channels: control flow is in the GPFIFO entries.

**GF100 and later GPFIFO channels (0x906f-0xca6f):**

| Bits | Field |
|---|---|
| 31:29 | SEC_OP: 0 group 0 (bits 17:16 tertiary), 1 INC_METHOD, 2 group 2 (old non-increasing), 3 NON_INC_METHOD, 4 IMMD_DATA_METHOD, 5 ONE_INC, 6 reserved, 7 END_PB_SEGMENT |
| 28:16 | Count (13 bits, 0-8191), or the immediate data for IMMD_DATA_METHOD |
| 15:13 | Subchannel |
| 11:0 | Method >> 2 (method 0x0000-0x3ffc) |
| 15:4 | Subdevice mask (for the group 0 tertiary mask operations) |
| 17:16 | Tertiary (group 0 only): 0 old-format increasing method, 1 SET_SUB_DEV_MASK, 2 STORE_SUB_DEV_MASK, 3 USE_SUB_DEV_MASK |

- INC_METHOD (1): header = 0x20000000 | (count << 16) | (subchannel << 13) | (method >> 2). Data i to method + 4i.
- NON_INC_METHOD (3): 0x60000000 | ...; all data to one method.
- ONE_INC (5): 0xa0000000 | ...; the first data word goes to method, all following ones to method + 4.
- IMMD_DATA_METHOD (4): 0x80000000 | (data << 16) | (subchannel << 13) | (method >> 2); a single method with a 13-bit value
  (0-0x1fff) and no data words.
- END_PB_SEGMENT (7): 0xe0000000; ends the current GPFIFO segment early. Only the type field [31:29] matters; Host decodes no
  further entries of that segment, although it may already have fetched them (the pushbuffer CRC of the segment then becomes
  indeterminate). It is meant for engines or software that write pushbuffer segments of unknown final length [hwref TU104
  dev_ram, NV_FIFO_DMA_ENDSEG].
- Old format (SEC_OP 0 or 2 with tertiary 0): fields as on NV04 (count [28:18], method [12:2]); still accepted.
- Subdevice-mask operations: SET (0x00010000 | mask << 4), STORE (0x00020000 | mask << 4), USE (0x00030000).
- NOP: 0x00000000.

Mesa and nouveau assign subchannels by convention (no hardware meaning): 0 3D (and the channel class itself), 1 compute, 2
M2MF/inline-to-memory, 3 2D, 4 copy engine (and on NV04-NV4x: 0 3D/NV_SW object 1, 2 memory-to-memory, 3 2D surfaces).
The first method sent to each subchannel is SET_OBJECT (0x0000): on NV04-G9x with an object handle (looked up in RAMHT), on
GF100+ with the class number ([15:0]; [20:16] engine, 0x1f = software).

### 10.4 GPFIFO entries

Each entry is 8 bytes (two little-endian words):

| Word | Bits | NV50-GT21x (0x506f-0x866f) | GF100+ (0x906f-0xca6f) |
|---|---|---|---|
| 0 | 0 | DISABLE (1 = skip this entry) | FETCH: 0 unconditional; 1 conditional: the segment is fetched only if the PBDMA's SUBDEVICE_STATUS (RAMFC 0x94 bit 28) is active, otherwise the entry acts as a NOP. After re-enabling a subdevice, set SYNC on the next entry so a conditional fetch does not race ahead [hwref TU104 dev_pbdma GP_ENTRY0_FETCH and PB_FETCH_CONDITIONAL] |
| 0 | 1 | NO_CONTEXT_SWITCH | NO_CONTEXT_SWITCH (0x906f only; not in later headers) |
| 0 | 31:2 | Segment address bits 31:2 | Segment address bits 31:2 |
| 1 | 7:0 | Address bits 39:32 | Address bits 39:32; for control entries the opcode |
| 1 | 8 | PRIV (kernel) | PRIV (0x906f-0xc36f; not in later headers) |
| 1 | 9 | LEVEL: 0 main, 1 subroutine | LEVEL |
| 1 | 30:10 | LENGTH in 32-bit words (31:10 on NV50) | LENGTH in words |
| 1 | 31 | (part of LENGTH) | SYNC: 1 = do not fetch this segment until Host has finished processing the preceding segment (processed by Host, not necessarily completed by the engine) [hwref TU104 dev_pbdma GP_ENTRY1_SYNC]; nouveau's "no prefetch" |

An entry with LENGTH = 0 is a control entry; word 1 [7:0] is its opcode: 0 NOP, 1 ILLEGAL, 2 GP_CRC, 3 PB_CRC,
4 SET_PB_SEGMENT_EXTENDED_BASE (word 0 [24:8] = upper address bits for following entries, Volta+). An invalid entry, or a
segment that would cross the top of the 40-bit address space, raises PBDMA INTR_0 GPENTRY; a GPFIFO base that would cross it
raises GPFIFO [hwref TU104 dev_pbdma]. Maximum segment length
nouveau accepts: 0x7fffff bytes (NV50_DMA_PUSH_MAX_LENGTH).

nouveau writes: word 0 = address low (4-byte aligned), word 1 = address high | (subroutine ? 0x200 : 0) | (bytes / 4) << 10
| (no_prefetch ? 0x80000000 : 0).

### 10.5 RAMFC (saved FIFO state)

**NV04** (32 bytes per channel, at RAMFC + 32 × chid). Field: offset, bits saved, register.

| Offset | Content |
|---|---|
| 0x00 | DMA_PUT (0x003240) |
| 0x04 | DMA_GET (0x003244) |
| 0x08 | [15:0] DMA_INSTANCE (0x00322c), [31:16] DMA_DCOUNT (0x0032a0) |
| 0x0c | DMA_STATE (0x003228) |
| 0x10 | DMA_FETCH (0x003224) |
| 0x14 | ENGINE (0x003280) |
| 0x18 | PULL1 (0x003254) |

New channel: 0x00 = 0x04 = pushbuffer start offset; 0x08 = pushbuffer DMA object >> 4; 0x10 = 0x00000078 (trigger 128 bytes)
| 0x00006000 (size 128 bytes) | 0x00080000 (8 requests), | 0x80000000 on big-endian hosts.

**NV10** (32 bytes): 0x00 PUT, 0x04 GET, 0x08 REF_CNT, 0x0c [15:0] INSTANCE + [31:16] DCOUNT, 0x10 STATE, 0x14 FETCH,
0x18 ENGINE, 0x1c PULL1. New channel: 0x0c = DMA object >> 4, 0x14 = the NV04 fetch value.

**NV17-NV3x** (64 bytes): NV10 layout plus 0x20 ACQUIRE_VALUE (0x003268), 0x24 ACQUIRE_TIMESTAMP (0x003264), 0x28
ACQUIRE_TIMEOUT (0x003260), 0x2c SEMAPHORE (0x00326c), 0x30 DMA_SUBROUTINE (0x00324c).

**NV40 family** (128 bytes):

| Offset | Content |
|---|---|
| 0x00 / 0x04 / 0x08 | DMA_PUT / DMA_GET / REF_CNT |
| 0x0c | DMA_INSTANCE |
| 0x10 | DMA_DCOUNT |
| 0x14 | DMA_STATE |
| 0x18 | [27:0] DMA_FETCH; [29:28] from 0x002058 |
| 0x1c | ENGINE |
| 0x20 | PULL1 |
| 0x24 / 0x28 / 0x2c / 0x30 | ACQUIRE_VALUE / ACQUIRE_TIMESTAMP / ACQUIRE_TIMEOUT / SEMAPHORE |
| 0x34 | DMA_SUBROUTINE |
| 0x38 | GRCTX instance (0x0032e0) |
| 0x3c | [16:0] DMA_TIMESLICE (0x002044) |
| 0x40 / 0x44 | 0x0032e4 / 0x0032e8 |
| 0x4c | 0x002088 |
| 0x50 | 0x003300 |
| 0x54 | MPEG context instance (0x00330c) |

New channel: 0x00 = 0x04 = start offset; 0x0c = DMA object >> 4; 0x18 = 0x30000000 | fetch value; 0x3c = 0x0001ffff.

**NV50 / G84** (in the instance block; values written for a new channel; names from [envytools rnndb/fifo/g80_pfifo.xml,
RAMFC]):

| Offset | Name | Value |
|---|---|---|
| 0x3c | DMA_FETCH | 0x403f6078: [7:3] TRIG = 15, [15:13] SIZE = 3, [22:16] MAX_REQS = 0x3f, bit 30 IB_ENABLE (GPFIFO mode) |
| 0x44 | DMA_TIMESLICE | 0x01003fff |
| 0x48 | DMA_INSTANCE | Pushbuffer DMA object offset >> 4 |
| 0x50 | IB_ADDRESS_LOW | GPFIFO address low |
| 0x54 | IB_CONFIG | GPFIFO address high [7:0] \| ORDER = log2(entries) << 16 |
| 0x60 | ACQUIRE_TIMEOUT | 0x7fffffff |
| 0x78 | UNK88 (a copy of PFIFO debug 2) | 0 |
| 0x7c | SLI | 0x30000000 \| 0xfff: [11:0] subdevice mask, bit 28 ACTIVE, bit 29 ENABLE |
| 0x80 | RAMHT | (log2(RAMHT entries) - 9) << 27 \| 4 << 24 (search full) \| RAMHT offset in the instance block >> 4 |
| 0x88 | CACHE_INST | G84: cache area >> 10 |
| 0x98 | CHAN_INST | G84: instance block address >> 12 |

The other G80 RAMFC words (saved by hardware, not initialized by nouveau) are [envytools g80_pfifo.xml]: 0x00 IB_PUT, 0x04
IB_GET, 0x08/0x0c DMA_PUT/high, 0x10/0x14 DMA_GET/high, 0x18/0x1c DMA_MGET/high, 0x20-0x2c shadows, 0x30 DMA_STATE, 0x34
METHOD_COUNT, 0x38 DCOUNT shadow, 0x40 SUBROUTINE, 0x4c DMA_LIMIT, 0x58 ENGINE, 0x5c PULL1, 0x64 ACQUIRE_TIMESTAMP, 0x68
ACQUIRE_VALUE, 0x6c SEMAPHORE, 0x70 unknown, 0x74 REF, 0x84 CACHE_CNT, 0x8c/0x90 SEMAPHORE_ADDRESS high/low, 0x94
SEMAPHORE_SEQUENCE, 0x9c/0xa0 MCP89 only.

Bind: 0x002600 + 4 × chid = RAMFC address >> 12 (NV50) or >> 8 (G84), with bit 31 set to enable.

**GF100** (instance block offsets 0x000-0x1ff):

| Offset | Value |
|---|---|
| 0x08 / 0x0c | USERD address low / high |
| 0x10 | 0x0000face |
| 0x30 | 0xfffff902 |
| 0x48 | GPFIFO address low |
| 0x4c | GPFIFO address high \| log2(entries) << 16 |
| 0x54 | 0x00000002 |
| 0x84 | 0x20400000 |
| 0x94 | 0x30000000 \| 0xfff |
| 0x9c | 0x00000100 |
| 0xa4 / 0xa8 | 0x1f1f1f1f |
| 0xac | 0x0000001f |
| 0xb8 | 0xf8000000 |
| 0xf8 | 0x10003080 |
| 0xfc | 0x10000010 |

**GK104-GP10x**: as GF100 without 0x54, 0xa4 and 0xa8, plus 0xe4 = (privileged ? 0x20 : 0) and 0xe8 = channel id.

**GV100-TU10x**: 0x08/0x0c USERD, 0x10 0xface, 0x30 0x7ffff902, 0x48/0x4c GPFIFO, 0x84 0x20400000, 0x94 0x30000000 | 0xfff,
0xe4 privileged ? 0x20 : 0, 0xe8 channel id, 0xf4 0x00001000 | (privileged ? 0x100 : 0), 0xf8 0x10003080, and 0x218
(masked with 0, i.e. a read-modify-write that keeps it). 0x218 is outside RAMFC: it is the instance block's ENGINE_WFI_VEID
[5:0] (9.4), so nouveau leaves the WFI subcontext at the zero the block was cleared to, i.e. VEID 0.

**GA100+**: as GV100 without 0x08/0x0c (USERD comes from the runlist entry) and with 0xf8 = 0x80000000 | the runlist's
non-stall interrupt vector. 0xf8 is INTR_NOTIFY on GA100: [11:0] VECTOR used when the channel executes NON_STALL_INTERRUPT,
bit 30 CTRL_GSP (deliver to GSP), bit 31 CTRL_CPU (deliver to the CPU) [hwref GA100 dev_pbdma].

Field meanings of the RAMFC words written above. RAMFC word n mirrors PBDMA register 0x040000 + 4n; the names are the TU104
hwref ones [hwref TU104 dev_ram, dev_pbdma]; GF100 names from envytools [rnndb/fifo/gf100_pfifo.xml, PSUBFIFO]; GK20A
from nvgpu [hw_pbdma_gk20a.h, hw_ram_gk20a.h]:

| Offset | Name | Value written and meaning |
|---|---|---|
| 0x00 | GP_PUT | |
| 0x08 / 0x0c | USERD / USERD_HI | USERD address \| target in [1:0] |
| 0x10 | SIGNATURE | [15:0] 0xface = HW_VALID (accepted whatever the host class); any other value must equal the host class id (NV_PFIFO_CFG2 0x00200c [15:0]) or the restore raises INTR_0 SIGNATURE and Host freezes; [31:16] free for software |
| 0x30 | ACQUIRE | [6:0] RETRY_MAN, [10:7] RETRY_EXP: wait MAN × 2^EXP host clocks between failed acquire attempts; [14:11] TIMEOUT_EXP, [30:15] TIMEOUT_MAN: raise INTR_0 ACQUIRE after 1024 × MAN × 2^EXP ns of failed attempts (at most 0x7fff8000); bit 31 TIMEOUT_EN. 0x7ffff902 = retry 2 × 2^2, longest timeout, disabled; GF100's 0xfffff902 is the same with the timeout enabled. envytools' GF100 names: [10:0] unknown (2), [14:11] TIMEOUT_SHIFT, [30:15] TIMEOUT, bit 31 TIMEOUT_ENABLE |
| 0x48 / 0x4c | GP_BASE / GP_BASE_HI | GPFIFO address [31:3]; HI [7:0] address bits 39:32 and [20:16] LIMIT2 = log2(entries) |
| 0x54 | PB_FETCH (TU104) / IB_ENTRY_LOW (envytools GF100) | GF100 only: nouveau writes 2. No source names a field with that value (section 19) |
| 0x84 | PB_HEADER | 0x20400000 = TYPE (bits 31:29) 1 INC \| FIRST (bit 22): the decoder starts in the "expect an increasing header" state. Fields: [13:2] method, [18:16] subchannel, bit 20 LEVEL, bit 22 FIRST, bit 23 CONDITIONAL, bit 24 FINAL, [31:29] type (0 SSDM, 1 INC, 2 STORE_SDM, 3 NON_INC, 4 IMMD, 5 INC_ONCE, 6 USE_SDM, 7 END_SEG). envytools: DMA_STATE_0 with MODE [31:29] |
| 0x94 | SUBDEVICE | 0x30000fff: [11:0] ID mask = 0xfff, bit 28 STATUS = active, bit 29 CHANNEL_DMA = enabled; [27:16] STORED_MASK. envytools: SLI MASK/ACTIVE/ENABLE |
| 0x9c | FORMATS (GK20A) / FEATURE_ENABLE (envytools) | GF100: 0x100 = command formats [9:8] = 1, the new (Fermi) header formats only [nvgpu pbdma_formats_pb_fermi1_f = 0x100; envytools CMD_TYPES 1 NEW] |
| 0xa4 / 0xa8 | ENGINE (GF100) | 0x1f1f1f1f twice: one 5-bit engine field per subchannel (8 subchannels), 0x1f = none/software, so no subchannel is bound [envytools ENGINE[2]]. Reserved from GK104 (GK20A: SYNCPOINTA/B) |
| 0xac | TARGET | [4:0] ENGINE (0x1f = software / none), bit 16 ENG_CTX_VALID, bit 17 CE_CTX_VALID (GV100+, 9.4 / 10.5), [25:24] HOST_TSG_EVENT_REASON. envytools GF100: CUR_ENGINE |
| 0xb8 | (GF100 UNKB8) | 0xf8000000 is the register's reset value (writable mask 0xf800007f); meaning unknown [envytools] |
| 0xe4 | HCE_CTRL | bit 5 HCE_PRIV_MODE (0x20): the channel may run privileged host copy-engine operations; bit 0 SP_AWAITS_HCEH, bit 2 HCE_RENDER_DISABLED, bit 4 HCE_SUBCHSW |
| 0xe8 | CHID (GK104-GP10x) | [11:0] channel id |
| 0xf4 | CONFIG (GP10x+) | bit 0 L2_EVICT (0 first, 1 normal), bit 4 CE_SPLIT (0 enable), bit 5 CE_THROTTLE_MODE (0 throttle, 1 no throttle), bit 8 AUTH_LEVEL (1 privileged: may execute privileged host methods, else they raise INTR_0 METHOD), bit 12 USERD_WRITEBACK (1: also write USERD back when the PBDMA idles or the USERD_WRITEBACK timer fires; it is always written back on channel switch, and GP_PUT is never written back) |
| 0xf8 | RUNLIST_TIMESLICE (GF100-GV100) | 0x10003080 = TIMEOUT [7:0] 128, TIMESCALE [15:12] 3, ENABLE bit 28 [nvgpu pbdma_runlist_timeslice / fifo_runlist_timeslice]. The PFIFO registers 0x002310 + 4e hold the same default per engine [envytools ENG_RAMFC_UNKF8]. TU104: reserved; GA100: INTR_NOTIFY (above) |
| 0xfc | PB_TIMESLICE (GF100-GP10x) / SET_CHANNEL_INFO (GV100+) | GF100: 0x10000010 = TIMEOUT 16, TIMESCALE 0, ENABLE [nvgpu fifo_pb_timeslice; PFIFO default 0x002350 + 4e]. GV100+: bit 0 SCG type, [13:8] VEID, [27:16] channel id (filled in by Host); the low 16 bits are sent to the engine as SET_CHANNEL_INFO after each switch |

Engine context pointers (GF100+ instance block), each value = context VA | 4 as low/high words. The low word's fields
[nvgpu hw_ram_gk20a.h ram_in_engine_wfi_*; hwref TU104 dev_ram]: [1:0] target (0 VRAM, 2 system coherent, 3 system
non-coherent; ignored in virtual mode), bit 2 mode (1 = virtual: the pointer is a VA in the channel's address space, 0 =
physical), bit 3 must be 0 (WFI context switch; FG is deprecated), [31:12] address bits 31:12; the high word holds the upper
address bits. So nouveau's 4 means "virtual address", not "valid":

| Offset | GF100 | GK104-TU10x |
|---|---|---|
| 0x210 | GR | GR; also NVDEC and every NVENC (the same value is written to 0x210 and to their second slot below) |
| 0x220 | | SEC (GK104); GV100+: copy engine context, a BAR2 address, with 0x0ac bit 17 |
| 0x230 + 0x10i | CE i | |
| 0x250 | MSPDEC | MSPDEC |
| 0x260 | MSPPP | MSPPP |
| 0x270 | MSVLD | MSVLD; NVDEC (second copy) |
| 0x280 | | VIC |
| 0x290 | | MSENC; NVENC instance 0 (second copy; other NVENC instances write only 0x210) |

GV100+: the GR context pointer is at 0x210/0x214 and 0x0ac bit 16 marks it valid. Engine contexts are mapped into the channel's
address space with 4 KiB pages; video falcon contexts must be mapped non-privileged.

### 10.6 Runlist formats

| Chips | Entry | Channel entry | TSG entry |
|---|---|---|---|
| NV50/G84 | 4 B | channel id | |
| GF100 | 8 B | word 0 channel id, word 1 0x00000004 | |
| GK104/GK208 | 8 B | word 0 channel id, word 1 0 | |
| GK110 | 8 B | as GK104 | word 0 (channels in group << 26) \| (128 << 18) \| (3 << 14) \| 0x2000 \| TSG id, word 1 0 |
| GM107-GM20x | 8 B | word 0 channel id, word 1 instance >> 12 | as GK110 |
| GP100-GP10x | 8 B | word 0 channel id \| PBDMA (runqueue) << 14, word 1 instance >> 12 | as GK110 |
| GV100+ | 16 B | 0: USERD low \| runqueue << 1; 4: USERD high; 8: instance low \| channel id; 12: instance high | 0: (128 << 24) \| (3 << 16) \| 1; 4: channels in group; 8: TSG id; 12: 0 |

In the GK110 TSG word, 0x2000 marks the entry as a TSG, 128 << 18 and 3 << 14 are the timeslice timeout and scale (128 × 2^3
units), and the channels of the group follow the TSG entry. The timeslice is (TIMEOUT << SCALE) × 1024 ns, so 128 << 3
gives 1,048,576 ns (about 1.05 ms); a zero period is treated as a period of one (the manual names TIMEOUT 0 "1US") and
should not be used [hwref TU104 dev_ram NV_RAMRL_ENTRY_TSG_TIMESLICE; the formula is from the TU104 manual, and nouveau writes
the same 128/3 pair on every generation]. GV100's TSG word 0 carries the same timeslice values at different positions and bit 0
= TSG; TU104 fields: word 0 [11:4] GFID, [19:16] TIMESLICE_SCALE, [31:24] TIMESLICE_TIMEOUT; word 1 [7:0] LENGTH (1-128
channel entries follow); word 2 [11:0] TSGID. A TSG of length 0, or a runlist that ends or reaches another TSG header before
LENGTH channel entries, raises SCHED_ERROR with code BAD_TSG [hwref TU104 dev_ram].

### 10.7 Channel life cycle

Creation (all generations; skip what a generation lacks):

1. Allocate or join a channel group (GK110+), which fixes the runlist.
2. Allocate the instance block (NV50/G84: 64 KiB; GF100+: 4 KiB, 4 KiB aligned) and join it to the address space (write the
   PDB, 9.4).
3. NV04-GF100: create the pushbuffer DMA object.
4. Allocate a channel id (per device up to TU10x; per runlist on GA100+).
5. Set up USERD (assigned slot, or the client's memory on GV100+) and clear it.
6. Write RAMFC (10.5) and bind the engine contexts as engines are used.
7. Bind the channel: NV04-NV4x write nothing (RAMFC is indexed by channel id); NV50/G84 write the channel table; GF100
   0x003000 + 8c = 0xc0000000 | instance >> 12; GK104-TU10x 0x800000 + 8c = 0x80000000 | instance >> 12 and set the runlist
   in 0x800004 [19:16].
8. Enable and schedule: NV04-NV4x set the channel's bit in MODE (0x002504); NV50+ add the channel to the runlist and commit it
   (7.10); GF100 0x003004 + 8c = 0x001f0001; GK104-TU10x set 0x800004 + 8c bit 10; GA100+ write 2 to the channel RAM entry
   and ring the internal doorbell (+0x090).

Stopping and destruction:

1. NV04-NV4x: CACHES = 0; if the channel is the one loaded (CACHE1_PUSH1 & mask == chid): clear DMA_PUSH bit 0, PUSH0 = 0,
   clear PULL0 bit 0, save the registers into RAMFC, zero them, GET = PUT = 0, PUSH1 = the invalid channel, PUSH0 = 1, PULL0 =
   1. Then clear the MODE bit and CACHES = 1.
2. GF100: clear 0x003004 + 8c bit 0. GK104-TU10x: set 0x800004 + 8c bit 11. GA100+: write 3 to the channel RAM entry.
3. Preempt (GF100+): write the channel id (or 0x01000000 | TSG id) to 0x002634 (GA100+: runlist +0x098) and poll bit 20
   clear (2000 ms). A preempt that does not finish means the engine is hung: recover (14.6).
4. Remove the channel from the runlist and commit.
5. NV50/G84: unbind the engine contexts that still reference it (9.4: 0x00b860 or 0x002520, 0x0032fc poll, then zero the
   pointer record).
6. Unbind: NV50 clear 0x002600 + 4c; GF100 0x003000 + 8c = 0; GK104-TU10x 0x800000 + 8c = 0; GA100+ write 0xffffffff to the
   channel RAM entry (clears every state bit, 5.9).

### 10.8 Host methods for synchronization

Methods 0x0000-0x00fc of the channel class, usable on any subchannel (offsets per class in the HostClasses companion):

| Method | Classes | Use |
|---|---|---|
| 0x0000 SET_OBJECT | all | Bind an object (handle before GF100, class from GF100) to the subchannel |
| 0x0010-0x001c SEMAPHOREA-D | 0x826f+ | A [7:0] address bits 39:32 (GH100: wider); B address low (bits 31:2 on 0x906f+); C payload; D operation |
| 0x0020 NON_STALL_INTERRUPT | 0x826f+ | Raise the non-stall interrupt when reached (G84-GT21x: 0x002100 bit 30; GF100: the ENGINE interrupt nibble, 14.4; GK104-TU10x: 0x002100 bit 31; GA100+: the runlist's non-stall vector) |
| 0x0024 FB_FLUSH | 0x826f-0xc86f | Flush the frame-buffer write path (deprecated from Volta: use MEM_OP with SYS_MEMBAR) |
| 0x0028-0x002c MEM_OP_A/B | 0x866f-0xc06f | TLB invalidate (A [29:2] PDB address >> 12, [31:30] target; B [31:27] operation: 5 SYSMEMBAR_FLUSH, 6 SOFT_FLUSH, 9 MMU_TLB_INVALIDATE, 0xd L2 peer invalidate, 0xe L2 sysmem invalidate, 0xf L2 clean comptags, 0x10 L2 flush dirty; B bit 0 all PDBs, bit 1 disable GPC) |
| 0x0028-0x0034 MEM_OP_A-D | 0xc36f+ | D [31:27] operation: 5 MEMBAR, 9 TLB invalidate, 0xa targeted invalidate, 0xd-0x10 L2 operations, 0x15 wait for sysmem reads, 0x16 access-counter clear; C [2:0] membar type (0 SYS_MEMBAR, 1 MEMBAR), C invalidate fields (PDB one/all, GPC, replay, ack type, page-table level, PDB aperture [11:10], PDB address [31:12]), D [26:0] PDB address high, A/B target address for targeted invalidates |
| 0x0050 SET_REFERENCE | 0x006e+ | Write the value to the channel's REF_CNT, readable at USERD +0x48 |
| 0x005c-0x006c SEM_ADDR_LO/HI, SEM_PAYLOAD_LO/HI, SEM_EXECUTE | 0xc36f+ | New semaphore interface (below) |
| 0x0060-0x006c SET_CONTEXT_DMA_SEMAPHORE, SEMAPHORE_OFFSET, SEMAPHORE_ACQUIRE, SEMAPHORE_RELEASE | 0x176e-0x826f | DMA-object semaphores |
| 0x0078 WFI | 0xc36f+ | Wait for idle; bit 0 scope (0 current subcontext, 1 all) |
| 0x0080 YIELD | 0x506f+ | Yield the timeslice ([1:0] 0 NOP, 3 TSG on later classes) |
| 0x0084 CLEAR_FAULTED | 0xc36f+ | [30:0] handle, bit 31 type (0 PBDMA faulted, 1 engine faulted): clear the PBDMA_FAULTED (bit 22) or ENG_FAULTED (bit 23) state bit of the channel's NV_PCCSR_CHANNEL / channel RAM word after a replayable fault. The handle has the same fields as the doorbell token on TU102: [11:0] channel id, [22:16] runlist id [hwref TU104 dev_usermode NOTIFY_CHANNEL_PENDING, which says its fields match CLEAR_FAULTED's, but warns that the formats may diverge on later chips]. If the channel has not faulted yet, Host retries about every microsecond until NV_PFIFO_CLEAR_FAULTED_TIMEOUT (0x002a14: [29:0] period, reset 0x3ff; bit 31 detection) expires, then raises INTR_0 CLEAR_FAULTED_ERROR (bit 20); SEM_EXECUTE bit 19 ACQUIRE_FAIL records a failed attempt [hwref TU104 dev_pbdma, dev_fifo] |

**SEMAPHORED (0x906f-0xc86f):** [3:0] (Volta+ [4:0]) operation: 1 ACQUIRE (wait until the word equals the payload),
2 RELEASE (write the payload), 4 ACQ_GEQ (wait until word >= payload), 8 ACQ_AND (wait until word & payload != 0), 0x10
REDUCTION (Volta+); bit 12 ACQUIRE_SWITCH (1: allow a channel switch while waiting); bit 20 RELEASE_WFI (**0 = wait for idle,
1 = do not wait**, in this older interface); bit 24 RELEASE_SIZE (0 = 16-byte release: payload plus a timestamp, 1 = 4-byte);
Volta+ [30:27] reduction op, bit 31 signed/unsigned. NV84 (0x826f) supports only operations 1, 2, 4 ([2:0]).

**SEM_EXECUTE (0xc36f+):** [2:0] operation: 0 ACQUIRE, 1 RELEASE, 2 ACQ_STRICT_GEQ, 3 ACQ_CIRC_GEQ (wrapping compare), 4
ACQ_AND, 5 ACQ_NOR, 6 REDUCTION; bit 12 ACQUIRE_SWITCH_TSG; bit 20 RELEASE_WFI (**1 = enabled** here); bit 24 PAYLOAD_SIZE (0
32-bit, 1 64-bit); bit 25 RELEASE_TIMESTAMP; [30:27] reduction (0 IMIN, 1 IMAX, 2 IXOR, 3 IAND, 4 IOR, 5 IADD, 6 INC, 7 DEC);
bit 31 reduction format (0 signed, 1 unsigned). Address: SEM_ADDR_LO [31:2], SEM_ADDR_HI [7:0] (GH100+ [24:0]); payload in
SEM_PAYLOAD_LO/HI. Blackwell (0xc96f/0xca6f) keep only ACQUIRE/RELEASE, RELEASE_WFI and PAYLOAD_SIZE in the headers.

**DMA-object semaphores (0x176e, also 0x506f/0x826f):** 0x60 = DMA object handle covering the semaphore memory; 0x64 = byte
offset in it; 0x68 ACQUIRE = value (wait until the 32-bit word equals it); 0x6c RELEASE = value (write it). The compare is an
equality test [envytools docs/hw/fifo/puller.rst]; the offset is 12 bits on NV1A:G80 and 16 bits on G80:GF100, and before G80
the DMA_SEMAPHORE method accepts only a DMA object of class 0x0002 whose access rights are write-only and whose page table is
present (a hardware bug: envytools says a driver must build such an object specially, or bind it from the error handler);
G80:GF100 does not check the object. Errors raise the puller's SEMAPHORE
interrupt with subcodes (NV1A-G80: 1 invalid operand, 2 invalid state; G80:GF100: 1 unaligned, 2 invalid state, 3 too large,
4 memory fault) [envytools puller.rst].

### 10.9 Fences

A fence is a sequence number per channel, written by the GPU when it reaches a point and read by the CPU. What nouveau uses:

| Chips | Emit | Read | Cross-channel wait |
|---|---|---|---|
| NV04/NV05 | Software method 0x0150 (data = sequence) on subchannel 1, bound with SET_OBJECT to the driver's software object (handle 0x006e, reported to userspace as class 0x506e); the CACHE_ERROR handler stores the value | From the software object | None |
| NV10-NV1x | SET_REFERENCE (0x50) = sequence | USERD +0x48 | None |
| NV17-NV4x, NV50 | SET_REFERENCE | USERD +0x48 | Semaphore in a shared 4 KiB VRAM buffer through a DMA object: previous channel ACQUIRE v, RELEASE v + 1; waiting channel ACQUIRE v + 1, RELEASE v + 2 (v advances by 2 per wait, the buffer word starts at 0) |
| G84-GT21x | SET_CONTEXT_DMA_SEMAPHORE (VM DMA object), SEMAPHOREA-D with the fence slot's VA, RELEASE, then NON_STALLED_INTERRUPT | CPU reads the slot | SEMAPHOREA-D with ACQ_GEQ |
| GF100-GP10x | SEMAPHOREA-D, D = RELEASE \| WFI (bit 20 = 0) \| 16-byte release, then NON_STALL_INTERRUPT | CPU reads the slot | D = ACQ_GEQ \| ACQUIRE_SWITCH |
| GV100+ | SEM_ADDR_LO/HI, SEM_PAYLOAD_LO, SEM_EXECUTE = RELEASE \| RELEASE_WFI (bit 20 = 1) \| 32-bit, then MEM_OP_A-D = SYS_MEMBAR / MEMBAR, then NON_STALL_INTERRUPT | CPU reads the slot | SEM_EXECUTE = ACQ_CIRC_GEQ \| ACQUIRE_SWITCH_TSG |

G84 and later use one buffer of 16 bytes × total channels (in VRAM, or in uncached coherent system memory when there is no
VRAM), mapped into every channel's address space; channel c's slot is at 16 × (runlist channel base + c). The release writes
the 32-bit sequence at offset 0 of the slot. A 16-byte ("long") release, used by nouveau on GF100-GP10x, writes the payload
at +0x00, zero at +0x04 and the 64-bit PTIMER time at +0x08 [envytools puller.rst, G84 and later]; the slot is 16 bytes so
this fits. The non-stall interrupt wakes the CPU waiter.

GPFIFO progress tracking (GF100+, nouveau's kernel channels): after each submission the kernel appends a semaphore release
(no WFI) of the value (GPFIFO index of the next entry << 15) | (pushbuffer word index after this submission) to a per-channel
4-byte location; reading it back tells which GPFIFO entries and pushbuffer space are free, avoiding reliance on USERD GET.

### 10.10 Pushbuffer ring management (NV04-NV4x)

- nouveau's kernel channel uses a 64 KiB ring (0x10000 bytes; max = 0x10000 / 4 - 2 words).
- Because jumping to the PUT position races with the fetcher, the first 32 words (NOUVEAU_DMA_SKIPS = 128 bytes, one fetch of
  the configured size) of the ring are filled with zeros (NOPs) and never jumped into: on wrap-around, write JUMP to the ring
  start, wait until GET leaves the skip area, then set PUT = 32 words and continue from there.
- When GET <= current position the free space is up to the end of the ring; otherwise up to GET - 1 (never let PUT reach GET).
- GET values outside the ring (while the fetcher is in a called buffer or in the skip area) are ignored.
- Userspace pushbuffers (ABI16 pushbuf ioctl) are entered with CALL + 0 on chipsets 0x25 and later (the user buffer must end
  with RETURN, 0x00020000), and with JUMP + 0 + 32 NOP words on older chips (the user buffer must end with a JUMP back to the
  ring position the kernel predicted; section 17.3).

### 10.11 GPFIFO ring management (NV50 and later)

- nouveau's kernel channel: one buffer with a 64 KiB pushbuffer followed by the GPFIFO at +0x10000 (0x2000 bytes, 1024 entries;
  NV50_DMA_IB_MAX = 0x2000 / 8 - 1 = 1023 usable).
- Free GPFIFO entries = GP_GET - cur - 1 (modulo the ring size); never fill the last entry.
- Kick: write the entries, CPU write barrier, write GP_PUT = cur to USERD +0x8c; on GV100+ also read USERD back (flushes BAR1
  writes to VRAM) and write the doorbell token to USERMODE +0x90.
- Pushbuffer reuse: GET for the pushbuffer is TOP_LEVEL_GET (USERD +0x58/+0x5c, valid when +0x5c bit 31 is set) on NV50-GP10x,
  or the progress semaphore of 10.9 on GF100+.

## 11. Rendering and compute state

Not covered here; see the per-generation chip documents.

## 14. Interrupts, faults and recovery

### 14.1 PFIFO interrupt dispatch

Read INTR (0x002100) & INTR_EN (0x002140), handle each set bit, write the bit back to INTR to clear it. A bit that keeps
firing and is not understood should be masked in INTR_EN and reported. On NV04-NV4x, wrap the handler in: save CACHES, CACHES =
0, handle, restore CACHES.

### 14.2 NV04-NV4x

**CACHE_ERROR (bit 0)**: a method the puller could not deliver.

1. index = (CACHE1_GET & 0x7ff) >> 2; method word = CACHE1 METHOD[index] (0x003800 + 8 × index, NV4x 0x090000 + 8 × index),
   data = DATA[index]; subchannel = (method >> 13) & 7, method = method & 0x1ffc.
2. Software methods: method 0 (SET_OBJECT) on a subchannel bound to a software object switches CACHE1_ENGINE's nibble for the
   subchannel to 0 (software); methods 0x180-0x1fc are object-handle arguments and must be translated through RAMHT
   (CACHE1_HASH, 0x003258, holds the hashed handle) by software; other methods go to the software-object handler (for example
   the NV04 fence method 0x150).
3. If not handled, report and discard.
4. Recover: CACHE1_DMA_PUSH = 0 (bit 0 clear); acknowledge INTR bit 0; PUSH0 = 0; CACHE1_GET += 4; PUSH0 = 1; CACHE1_HASH = 0;
   CACHE1_DMA_PUSH bit 0 = 1; PULL0 = 1.

**DMA_PUSHER (bit 12)**: the pushbuffer contained an invalid command or the fetch faulted. CACHE1_DMA_STATE [31:29] gives the
error: 0 none, 1 CALL_SUBR_ACTIVE (CALL while a call is active), 2 INVALID_MTHD, 3 RET_SUBR_INACTIVE, 4 INVALID_CMD, 5
IB_EMPTY (NV50), 6 MEM_FAULT. Recover by skipping to PUT: NV04-NV4x: if DMA_GET != DMA_PUT, set DMA_GET (0x003244) = DMA_PUT (0x003240).
NV50: write 0x003364 (METHOD_COUNT) = 0; if DMA_GET != DMA_PUT or HO_GET (0x003328) != HO_PUT (0x003320), set DMA_GET =
DMA_PUT and HO_GET = HO_PUT; otherwise, if IB_GET (0x003334) != IB_PUT (0x003330), set IB_GET = IB_PUT. Then 0x003228 = 0,
0x003220 = 1, acknowledge bit 12.

**SEMAPHORE (bit 20)**: an invalid semaphore operation: set SEMAPHORE (0x00326c) bit 0, CACHE1_GET += 4, PULL0 = 1, acknowledge.

**Pausing PFIFO** (for example to edit RAMHT safely): CACHES = 0; clear PULL0 bit 0; poll until PULL0 bit 12 (HASH_BUSY)
clears (2000 ms); if PULL0 bit 4 (HASH_FAILED) is set acknowledge CACHE_ERROR; CACHE1_HASH = 0. Resume with PULL0 bit 0 and
CACHES = 1.

**Engine context switching on NV40**: to change the GR or MPEG context of a channel, under CACHES = 0 write the context address
>> 4 to 0x0032e0 (GR) or 0x00330c (MPEG) if the channel is the loaded one, and to RAMFC +0x38 / +0x54.

### 14.3 NV50 family

PFIFO uses the NV04 bits plus bit 30 (non-stall, G84+). Memory faults are reported by PFB, not PFIFO:

1. Read 0x100c90; if bit 31 is clear there is no trap.
2. idx = value & 0x00ffffff; for i = 0..5 write 0x100c90 = idx | (i << 24) and read trap[i] from 0x100c94.
3. Acknowledge with 0x100c90 = idx | 0x80000000.
4. Decode: on chipsets below 0xa3 and on 0xaa/0xac, trap[0] holds four 4-bit fields (engine [3:0], reason [7:4], client
   [11:8], subclient [15:12]); on the others four 8-bit fields in the same order. Instance = ((trap[2] << 16) | trap[1]) << 12.
   Address = (trap[5] & 0xff) << 32 | (trap[4] & 0xffff) << 16 | (trap[3] & 0xffff). Access: trap[5] bit 8 = read, else write.
5. Names for engine, client, subclient and reason are in the Tables companion (vm_engine, vm_client, vm_fault and the
   subclient tables).

### 14.4 GF100-GP10x MMU faults and PFIFO errors

- **MMU_FAULT (bit 28)**: 0x00259c is a mask of fault units with a pending fault (one per engine fault id). For each unit u read
  0x002800 + 0x10u (instance >> 12), +4 VA low, +8 VA high, +0xc type, then write BIT(u) to 0x00259c. Type fields:
  - GF100-GK2xx: [28:24] GPC, [12:8] client, bit 7 access (1 write), bit 6 hub client, [3:0] reason.
  - GM107-GM20x: client [13:8], otherwise as GF100.
  - GP100-GP10x: [28:24] GPC, bit 20 hub client, [18:16] access, [14:8] client, [4:0] reason.
  The engine is the unit number (fault id; names per generation in the Tables companion). The faulting channel is the one whose
  instance block matches.
- **BAR faults**: if the fault engine is BAR1 re-bind BAR1, if it is BAR2/instance memory (fault id of "BAR3") re-bind BAR2, if
  it is IFB touch 0x001718; then continue.
- **PBDMA (bit 29)**: 0x0025a0 is a mask of PBDMAs with pending interrupts; for each, read INTR_0 (0x040108) & enable; bit 23
  (0x00800000) is a software method (method/data in 0x0400c0/0x0400c4, subchannel [18:16], method [13:2]); report the rest
  (names in the Tables companion); if any bit of 0xc67fe000 is set the channel (0x040120) is in error and must be recovered;
  write 0x0400c0 = 0x80600008 and write the status back to INTR_0. GK104+: INTR_1 (0x040148) holds HCE errors (bits 0-4) and,
  on GV100+, bit 31 CTXNOTVALID: set 0x0400ac bits 17:16 for that channel and acknowledge.
- **SCHED_ERROR (bit 8)**: code = 0x00254c [7:0]; 0x0a is CTXSW_TIMEOUT (an engine did not finish a context switch): recover the
  engines involved (14.6).
- **BIND_ERROR (bit 0)**: code = 0x00252c [7:0] (GK104 names: 1 BIND_NOT_UNBOUND, 2 SNOOP_WITHOUT_BAR1, 3 UNBIND_WHILE_RUNNING,
  5 INVALID_RUNLIST, 6 INVALID_CTX_TGT, 0xb UNBIND_WHILE_PARKED).
- **CHSW_ERROR (bit 16)**: status 0x00256c, write back to clear.
- **ENGINE (bit 31 on GF100)**: 0x0025a4 mask of engines; per engine 0x0025a8 + 4e holds 8 nibbles (one per sub-unit); write the
  value back to clear. Each nibble is ANDed with the enable 0x002628 (init writes 1); bit 0 is the non-stall notification,
  other bits are unknown errors and are masked off in 0x002628. GK104+: bit 31 of 0x002100 is the non-stall interrupt.
- **RUNLIST (bit 30)**: 0x002a00 bit per runlist; write back to clear (signals a completed runlist update).
- **DROPPED_MMU_FAULT (bit 27, GK104+)**: a fault was lost; 0x00259c shows the units.

### 14.5 GV100 and later fault buffers (non-GSP)

The MMU writes faults into ring buffers in memory instead of the PFIFO fault units:

- Buffer 0: non-replayable faults (always enabled by nouveau). Buffer 1: replayable faults (used for shared virtual memory).
- Sizing (once): set SIZE (0x100e34 + 0x14 × b; TU102 0xb83010 + 0x20 × b) bit 30 SET_DEFAULT, which loads the hardware's
  default entry count into SIZE [19:0]; read that count. Allocate entries × 32 bytes, 4 KiB aligned, and map it into BAR2.
- Enable (GV100; TU102 the same order at its offsets): change SIZE from ENABLE to SET_DEFAULT (clear bit 31, set bit 30:
  mask 0xc0000000 → 0x40000000); write HI (address bits 63:32), then LO (address bits 31:12 with ADDR_MODE 0 = virtual,
  since nouveau gives the BAR2 virtual address); set SIZE bit 31 (ENABLE). Disable by clearing bit 31. GV100 has two buffers,
  GP100 one. GP10B (no BAR2) programs the physical address with the GP100 scheme instead. GP100's single replayable buffer is
  at 0x002a70 (address low | 1 = enable), 0x002a74 (high), 0x002a78 (entries), 0x002a7c (GET), 0x002a80 (PUT).
- Interrupt: GV100 0x100a20 bit 29 (buffer 0), bit 27 (buffer 1), bit 31 (info fault); enable with 0x100a2c, disable with
  0x100a34. TU102 routes them to the vectors in 0x100ee0/0x100ee4.
- Processing: read GET and PUT; for each entry from GET to PUT, read it, advance GET (wrapping at entries) and write GET back;
  clear the entry's valid bit if the buffer is reused before the hardware rewrites it.

Fault buffer entry (32 bytes; the same format in both buffers) [hwref TU104 dev_mmu_fault, NV_MMU_FAULT_BUF_ENTRY]:

| Offset | Bits | Field |
|---|---|---|
| 0x00 | 9:8 | INST_APERTURE: aperture of the faulting context's instance block (0 VRAM, 2 system coherent, 3 system non-coherent) |
| 0x00 | 31:12 | INST_LO: instance block address bits 31:12 (bits 7:0 and 11:10 are not defined) |
| 0x04 | 31:0 | INST_HI: instance block address bits 63:32 |
| 0x08 | 1:0 | ADDR_PHYS_APERTURE: aperture of the faulting address when the access was physical |
| 0x08 | 31:12 | ADDR_LO: faulting address bits 31:12 (virtual or physical, by ACCESS_TYPE) |
| 0x0c | 31:0 | ADDR_HI: faulting address bits 63:32 |
| 0x10 / 0x14 | 31:0 | TIMESTAMP low / high |
| 0x18 | 8:0 | ENGINE_ID (MMU engine id; nouveau reads [7:0]) |
| 0x1c | 4:0 | FAULT_TYPE (values below) |
| 0x1c | 7 | REPLAYABLE_FAULT: 1 replayable; 0 for non-replayable faults and for replayable faults that were cancelled |
| 0x1c | 14:8 | CLIENT (interpreted per MMU_CLIENT_TYPE) |
| 0x1c | 19:16 | ACCESS_TYPE: virtual 0 read, 1 write, 2 atomic (strong), 3 prefetch, 4 atomic weak; physical 8 read, 9 write, 0xa atomic, 0xb prefetch [hwref TU104 dev_vm] |
| 0x1c | 20 | MMU_CLIENT_TYPE: 0 GPC client (GPC_ID valid), 1 hub client |
| 0x1c | 28:24 | GPC_ID (ignore for hub clients) |
| 0x1c | 30 | REPLAYABLE_FAULT_EN: replayable faults are enabled for some client in this instance block (not whether this fault is replayable) |
| 0x1c | 31 | VALID |

When a buffer is full it overflows: the MMU sets the overflow status and drops new entries (replayable faults are kept in the MMU's replay
buffer and fault again on the next replay; non-replayable faults are lost) until software clears the overflow status, normally
after consuming entries. Writing SIZE bit 30 SET_DEFAULT makes the MMU compute a size suited to the chip [hwref TU104
dev_mmu_fault].

Replayable faults: after the faulting pages have been made valid, invalidate with type REPLAY_GLOBAL (0x0b) so the GPU retries
the accesses; for a fault that cannot be resolved, invalidate with CANCEL_TARGETED (0x1b | hub << 20 | GPC << 15 | client << 9)
for the faulting instance. On GP100 the cancel needs the faulting context to be the one loaded in GR: pause GR context
switching, compare the FECS current context with (instance >> 12) | (aperture << 28) | 0x80000000, send the cancel only if
they match, then resume (see [MaxwellPascal.md](MaxwellPascal.md) for FECS).

Engine ids in fault reports are MMU engine ids from PTOP (word "fault id"); TU102 uses 0x80 for BAR1 and 0xc0 for BAR2. The
GV100 hwref (`dev_fault.h`) gives the fixed ids: 1 display, 2 GSP, 3 PTP, 4 BAR1, 5 BAR2, 6 PMU, 8 IFB, 9 perf, 10 NVDEC,
11-13 NVENC0-2, 14 SEC, 15-23 CE0-CE8 (15 is also GRCOPY), 31 physical, 32-45 HOST0-13, 64 graphics. The same header gives
the fault types of info1 [4:0]: 0 PDE, 1 PDE size, 2 PTE, 3 VA limit violation, 4 unbound instance block, 5 privilege
violation, 6 read-only violation, 7 write-only violation, 8 pitch mask violation, 9 work creation, 0xa unsupported aperture,
0xb compression failure, 0xc unsupported kind, 0xd region violation, 0xe poisoned, 0xf atomic violation.

### 14.6 Channel recovery ("RC")

When a channel faults, a PBDMA reports a fatal error, a preempt or context switch times out, or the 10-second watchdog sees
no progress:

1. Block the runlist (set bits in 0x002630: GF100 one bit per engine of the runlist, GK104+ one bit per runlist; GA100+:
   set runlist +0x094 bit 0) and, where the hardware has
   runlist preempt (GV100+: 0x002638 bit; GA100+: +0x098 = 0), preempt it.
2. Mark the faulting channel groups as killed: disable their channels (10.7 step 2) and remove them from the runlist.
3. Wait up to 2000 ms for the PBDMAs of the runlist to go idle (GK104+: 0x003080 + 4p & 0xe000 == 0; GA100+:
   0x04015c + 0x800p & 0xe000 == 0).
4. For each engine of the runlist whose status (GF100 0x002640 + 4e, GK104+ 0x002640 + 8e, or the GA100 block) shows a
   killed channel or group loaded, reset the engine (PMC_ENABLE bit or the PTOP reset id).
5. Commit the new runlist and clear the runlist fault state (GK104+: write BIT(runlist) to 0x00262c).
6. Unblock the runlist and wait for the runlist update to finish.
7. Report the error to the channel's owner (nouveau marks the channel dead; userspace sees -ENODEV on later submissions).

CTXSW timeout on GF100-GP10x: block the runlist; for each engine find its loaded channel (engine status), and force an MMU
fault on every engine running that channel (0x002a30 + 4e = 0x100 | fault id, with SCHED interrupts 0x002140 bit 8 masked while
doing so); the resulting MMU fault interrupts identify the engines (0x002a30 + 4e bit 8 set means "triggered by us") and are
recovered by resetting the engine; then unblock. TU102: the timed-out engines are in 0x002a30; each engine's info register
(0x003200 + 4e) gives the context state and the TSG ids (5.7): for LOAD the TSG involved is the next one ([29:16]), for SAVE
and SWITCH the previous one ([13:0]). Status [31:30] says whether the timeout is still waiting for acknowledgement (0), the
engine was already reset (1), the acknowledgement was received (2) or the timeout was dropped (3); nouveau recovers the TSG
only when the status is 0 and ignores the record otherwise. (nouveau's LOAD case masks [29:16] without shifting it down, so
it looks up a wrong TSG id; shift by 16.) GA100+ read the same record at runlist +0x224 + 0x40e and acknowledge INTR_0 bit e.

## 15. Power, clocks, thermal and reset

- The memory and FIFO blocks have no power states of their own in the sources; they are reset with PFIFO (PMC_ENABLE bit 8) and
  must be fully re-initialized after a reset or resume (instance memory contents must be saved to system memory before suspend
  on chips where VRAM is lost).
- Engine resets used by recovery are listed in 14.6.
- GK104 has block-level clock gating tables for the FB/MMU registers (0x100d10, 0x100d30, 0x100d3c, 0x100d48, 0x100d1c,
  0x100c98, 0x10f000, 0x17e030, 0x17e040, 0x17ea60 + 4 entries); they belong to the therm block ([NVE0Kepler.md](NVE0Kepler.md)).

## 16. Quirks

- **Reserved channel ids**: the last channel id is the "none" marker on NV04-NV4x and NV50 (NV50-GT21x also cannot use channel
  0, the only channel with PIO mode there [envytools]; nouveau never allocates it).
- **NV04 jump race**: never jump to the current PUT; use the skip area (10.10).
- **NV40 RAMFC location** differs per chip (7.3).
- **NV44 GART** needs a 512 KiB aligned table and a dummy page for empty slots.
- **NV50 PGRAPH TLB flush** must be preceded by the PGRAPH workaround on some chips ([NV50Tesla.md](NV50Tesla.md)).
- **NV50 bank swizzle**: VRAM allocations of different kind classes must not share an rblock (9.1).
- **Mixed-memory boards (GF100-GP100)**: VRAM above the common amount is at a different physical address and unsuitable for
  compression and scanout.
- **GF100 three-PBDMA layout** needs the per-engine PBDMA selection of 7.7 (only written when PBDMAs 0-2 all exist).
- **TU102 doorbells** only work after 0xb65000 bit 31 is set (7.8).
- **GH100 BAR0 flush status** bit 31 is busy, not idle (6.2).
- **GK104 LPT invalid marker**: an LPT entry of 0x2 (privileged, not valid) is required where the small-page table is used,
  otherwise the MMU may use stale big-page translations. nouveau always writes it; no hardware reference describes the
  marker or what happens without it (the published dev_mmu manuals list fields only), so treat the consequence as unknown and
  always write it (section 19, hardware tests).
- **GK20A/GM20B/GP10B**: no BAR2, no VRAM; all GPU mappings non-coherent, with aperture value 3 on GK20A but 0 on GM20B and
  GP10B (9.5.2).
- **MCP7x/MCP89 stolen memory**: "VRAM" PTEs use aperture 3 plus the stolen base, and the NISO pollers must be programmed (9.1).
- **Semaphore WFI polarity** flips between the SEMAPHORED (0 = wait) and SEM_EXECUTE (1 = wait) interfaces.
- **Volta CE context**: CE contexts are BAR2 addresses in the instance block (10.5).
- **GV100 subcontexts**: all 64 subcontext PDBs must be written; invalid ones get 1/1.
- **Turing/Ampere kernel workaround**: userspace written for Fermi used copy-engine classes on the 3D channel without
  allocating them; nouveau creates a copy-engine object on Volta and Turing GR channels for compatibility (not a hardware
  requirement).
- **GH100 BAR0 flush** uses tokens instead of a busy bit (6.2).
- **CPU access to BAR1 USERD**: on GV100+ read USERD back after writing GP_PUT before ringing the doorbell, or the GPU may
  fetch a stale GP_PUT.

## 17. Kernel-to-user interface (nouveau)

All ioctls are DRM driver ioctls at DRM_COMMAND_BASE (0x40) + number. Structures are little-endian with natural alignment and
the sizes below (no implicit padding beyond what is shown).

### 17.1 Ioctl numbers

| Nr | Name | Direction / structure |
|---|---|---|
| 0x00 | GETPARAM | IOWR, drm_nouveau_getparam (16 B) |
| 0x01 | SETPARAM | deprecated |
| 0x02 | CHANNEL_ALLOC | IOWR, drm_nouveau_channel_alloc |
| 0x03 | CHANNEL_FREE | IOW, drm_nouveau_channel_free (4 B) |
| 0x04 | GROBJ_ALLOC | deprecated |
| 0x05 | NOTIFIEROBJ_ALLOC | deprecated (structure kept: channel, handle, size, offset, 16 B) |
| 0x06 | GPUOBJ_FREE | deprecated |
| 0x07 | NVIF | nouveau's internal object interface (not a stable uAPI for new drivers) |
| 0x08 | SVM_INIT | IOWR, drm_nouveau_svm_init (16 B) |
| 0x09 | SVM_BIND | IOWR, drm_nouveau_svm_bind (64 B) |
| 0x10 | VM_INIT | IOWR, drm_nouveau_vm_init (16 B) |
| 0x11 | VM_BIND | IOWR, drm_nouveau_vm_bind (40 B) |
| 0x12 | EXEC | IOWR, drm_nouveau_exec (40 B) |
| 0x13 | GET_ZCULL_INFO | IOR, drm_nouveau_get_zcull_info (48 B) |
| 0x40 | GEM_NEW | IOWR, drm_nouveau_gem_new (48 B) |
| 0x41 | GEM_PUSHBUF | IOWR, drm_nouveau_gem_pushbuf (64 B) |
| 0x42 | GEM_CPU_PREP | IOW, drm_nouveau_gem_cpu_prep (8 B) |
| 0x43 | GEM_CPU_FINI | IOW, drm_nouveau_gem_cpu_fini (4 B) |
| 0x44 | GEM_INFO | IOWR, drm_nouveau_gem_info (40 B) |

Event type DRM_NOUVEAU_EVENT_NVIF = 0x80000000 is used on the DRM event queue for NVIF notifications.

### 17.2 GETPARAM

drm_nouveau_getparam: u64 param, u64 value (out).

| Param | Value returned |
|---|---|
| 3 PCI_VENDOR | PCI vendor id (0 on SoC) |
| 4 PCI_DEVICE | PCI device id (0 on SoC) |
| 5 BUS_TYPE | 0 AGP, 1 PCI, 2 PCIe, 3 SoC; IGPs report 1 or 2 by their bus |
| 8 FB_SIZE | VRAM available to buffers |
| 9 AGP_SIZE | GART (system memory) available |
| 11 CHIPSET_ID | Chipset number (1.1) |
| 12 VM_VRAM_BASE | 0 (deprecated) |
| 13 GRAPH_UNITS | GPC/TPC unit information from PGRAPH (format per generation, see the chip documents) |
| 14 PTIMER_TIME | Current GPU timer (ns) |
| 15 HAS_BO_USAGE | 1 |
| 16 HAS_PAGEFLIP | 1 |
| 17 EXEC_PUSH_MAX | Maximum push_count for EXEC: ib_max / 2 - 1, where ib_max is 1023 for GPFIFO channels, 0 for pre-NV50 |
| 18 VRAM_BAR_SIZE | Size of BAR1 |
| 19 VRAM_USED | VRAM currently allocated |
| 20 HAS_VMA_TILEMODE | 1 |

Unknown parameters fail with -EINVAL.

### 17.3 Legacy interface (ABI16)

**CHANNEL_ALLOC** (drm_nouveau_channel_alloc, 88 bytes): in fb_ctxdma_handle, tt_ctxdma_handle; out channel (s32),
pushbuf_domains; out notifier_handle; out subchan[8] {handle, grclass}; out nr_subchan.

- On Kepler and later, fb_ctxdma_handle = ~0 selects the engine by tt_ctxdma_handle: 0x01 GR, 0x02 VP (MSPDEC), 0x04 PPP
  (MSPPP), 0x08 BSP (MSVLD), 0x30 CE, 0x300 NVDEC; anything else fails with -ENOSYS. Otherwise the channel is on the GR runlist.
  Handles of ~0 otherwise, or an engine with no runlist, give -EINVAL.
- channel = the hardware channel id; pushbuf_domains = VRAM | GART on NV50+, else the domain of the kernel's ring.
- NV04-class (before Celsius): subchan[0] = {0, 0}, subchan[1] = {software object handle, 0x506e}, nr_subchan = 2.
- notifier_handle: a GEM handle of a 4 KiB GART buffer for notifiers (mapped into the channel VM on NV50+).
- If the client has not called VM_INIT before its first CHANNEL_ALLOC, VM_BIND/EXEC are disabled for that client for good.

**GEM_NEW** (drm_nouveau_gem_new): info {u32 handle (out), u32 domain, u64 size, u64 offset (out), u64 map_handle (out), u32
tile_mode, u32 tile_flags}, u32 channel_hint, u32 align.

- domain bits: 1 CPU, 2 VRAM, 4 GART, 8 MAPPABLE (CPU-visible VRAM), 0x10 COHERENT (uncached CPU mapping if the platform is
  not coherent), 0x20 NO_SHARE (may not be exported).
- tile_flags: 0x8 NONCONTIG (may be physically scattered); GF100+: kind in [15:8] (validated against the kind table; a
  compressed kind falls back to its uncompressed kind if no compression-capable page size fits); NV50 family: kind in [14:8]
  and compression in [17:16]; NV04-NV4x: [2:0] = 16-bpp, 32-bpp, zeta flags for tiling regions. tile_mode is the block-linear
  tiling mode on NV50+ (opaque to the kernel, returned by GEM_INFO).
- The kernel picks the GPU page size: the largest page size that supports all requested domains (VRAM-capable for VRAM,
  4 KiB-host-capable for GART) and the requested compression, and is not larger than the buffer.

**GEM_INFO**: returns the same info structure; offset = the buffer's GPU VA in the client's default address space (0 if none),
map_handle = the mmap offset for the DRM device file, tile_flags rebuilt from the kind (and compression on NV50).

**GEM_CPU_PREP**: wait for the GPU to finish with the buffer; flags 1 NOWAIT (return -EBUSY instead), 4 WRITE (wait for readers
too). **GEM_CPU_FINI**: end of CPU access (no-op for coherent memory).

**GEM_PUSHBUF** (drm_nouveau_gem_pushbuf, 64 bytes): u32 channel, u32 nr_buffers, u64 buffers, u32 nr_relocs, u32 nr_push,
u64 relocs, u64 push, u32 suffix0 (out), u32 suffix1 (out), u64 vram_available, u64 gart_available (out). On input, bit 0
of vram_available is NOUVEAU_GEM_PUSHBUF_SYNC (wait for completion before returning); on output the field holds the VRAM
available.

- buffers: up to 1024 drm_nouveau_gem_pushbuf_bo (40 B): u64 user_priv, u32 handle, u32 read_domains, u32 write_domains, u32
  valid_domains, presumed {u32 valid, u32 domain, u64 offset}. The kernel validates (places) each buffer in an allowed domain;
  if the placement differs from presumed, it updates presumed (copied back) and applies relocations.
- relocs: up to 1024 drm_nouveau_gem_pushbuf_reloc (28 B): reloc_bo_index (buffer containing the word to patch),
  reloc_bo_offset (byte offset of the word), bo_index (buffer whose address is used), flags (1 LOW: low 32 bits of address +
  data; 2 HIGH: high 32 bits; 4 OR: OR in tor if the buffer is in GART, vor if in VRAM), data, vor, tor. Relocations into
  buffers whose presumed.valid is set are skipped.
- push: up to 512 drm_nouveau_gem_pushbuf_push (24 B): u32 bo_index, u32 pad, u64 offset, u64 length (bit 23 =
  NO_PREFETCH on GPFIFO channels).
- Submission: NV50+ one GPFIFO entry per push (address = the buffer's VA + offset); NV25 to NV4x CALL to the push and the user
  buffer must end with suffix0 (RETURN 0x00020000); older: JUMP, and the kernel patches the last 8 bytes before the end of the
  push (offset + length - 8) with a JUMP back to its ring if suffix0 (0x20000000 | ring offset) was not already there.
- On return, suffix0/suffix1 give the words userspace must end its next pushbuffer with: 0/0 on NV50+; 0x00020000/0 on chipsets
  0x25-0x4x; 0x20000000 | (ring address + (current + 2) × 4)/0 on older.
- A fence is emitted after the pushes; with SYNC the ioctl waits for it.

### 17.4 VM_BIND / EXEC interface (NV50 and later GPFIFO channels)

**VM_INIT** (drm_nouveau_vm_init, 16 B): u64 kernel_managed_addr, u64 kernel_managed_size. Must be called before the client
creates any buffer or channel (otherwise -ENOSYS). The client's 47-bit VA space (0 to 2^47) is then managed by userspace,
except the given range, which the kernel uses for its own mappings (channel buffers, the fence buffer, notifiers). The range
must not overflow and must end at or below 2^47 (-EINVAL).

**VM_BIND** (drm_nouveau_vm_bind, 40 B): u32 op_count, u32 flags (1 RUN_ASYNC), u32 wait_count, u32 sig_count, u64 wait_ptr,
u64 sig_ptr, u64 op_ptr. Without RUN_ASYNC the operations run synchronously and no syncs are accepted.

drm_nouveau_vm_bind_op (40 B): u32 op (0 MAP, 1 UNMAP), u32 flags (0x100 SPARSE), u32 handle (GEM handle, MAP only), u32 pad
(must be 0), u64 addr, u64 bo_offset, u64 range.

- MAP with SPARSE and no handle creates a sparse region: unmapped pages in it read as zero and writes are dropped (the
  page-table sparse encodings of 9.5) instead of faulting. MAP with a handle maps [bo_offset, bo_offset + range) of the buffer
  at addr, inside or outside a sparse region.
- UNMAP removes mappings; inside a sparse region the range becomes sparse again; UNMAP with SPARSE removes the sparse region.
- addr, range and bo_offset must be multiples of the CPU page size; bo_offset < buffer size and range <= size - bo_offset;
  the range must be inside the VA space and outside the kernel range (-EINVAL otherwise).
- The kind used is the buffer's kind (GEM_NEW tile_flags). The GPU page size chosen is the buffer's page size when addr, range
  and bo_offset are aligned to it, otherwise the largest smaller page size that the memory supports and that they are aligned
  to (system memory only with 4 KiB pages).

drm_nouveau_sync (16 B): u32 flags ([3:0] type: 0 binary syncobj, 1 timeline syncobj), u32 handle (DRM syncobj), u64
timeline_value.

**EXEC** (drm_nouveau_exec, 40 B): u32 channel (the id returned by CHANNEL_ALLOC), u32 push_count, u32 wait_count, u32
sig_count, u64 wait_ptr, u64 sig_ptr, u64 push_ptr. drm_nouveau_exec_push (16 B): u64 va, u32 va_len (at most 0x7fffff,
NV50_DMA_PUSH_MAX_LENGTH), u32 flags (1 NO_PREFETCH). Each push becomes one GPFIFO entry. Errors: -ENOSYS if the client did not
VM_INIT or the channel is pre-NV50; -ENOENT for an unknown channel; -ENODEV if the channel was killed by recovery; -EINVAL if
push_count > EXEC_PUSH_MAX or a length is too large. Synchronization is entirely through the syncobjs: the kernel signals the
sig syncobjs with a fence emitted after the pushes.

**SVM_INIT / SVM_BIND** (shared virtual memory, Pascal+ with replayable faults): SVM_INIT gives the VA range not used for SVM
(unmanaged_addr, unmanaged_size). SVM_BIND header: [7:0] command (0 MIGRATE), [15:8] priority, [47:16] target
(0x80000000 GPU VRAM); va_start, va_end, npages, stride; result (out); two reserved u64 (must be 0).

### 17.5 GET_ZCULL_INFO

Returns the PGRAPH Z-cull geometry and context-switch buffer requirements (width/height alignment, aliquots, region header
sizes, subregion counts and alignment, ctxsw size and alignment); twelve u32 fields in the order of the header. Values come from
GSP-RM or the GR firmware ([TuringAndLater.md](TuringAndLater.md)).

## 18. Implementation checklist

1. Detect VRAM size, type and partitions (9.1); reserve the VGA and VBIOS areas; set up the allocator with the generation's
   alignment rules.
2. Program the system-memory flush page.
3. NV04-NV4x: lay out RAMHT/RAMFC/RAMRO in PRAMIN; build the GART (NV04 list, NV41 or NV44 table).
4. NV50+: implement the page-table format of the generation (NV50, GF100, GP100 VER2, GH100 VER3), including sparse and the LPT
   "use small pages" marker; implement TLB invalidation and test it.
5. Bring up BAR2 then BAR1; implement the BAR flush.
6. Implement DMA objects (NV04-GF100) and RAMHT (NV04-G9x).
7. Initialize PFIFO for the generation; read PTOP on GK104+.
8. Implement channel creation, RAMFC, USERD, runlist update, start/stop/preempt and destruction.
9. Implement the pushbuffer encoder (all header forms) and the GPFIFO ring with progress tracking.
10. Implement fences: SET_REFERENCE or semaphores, the non-stall interrupt, cross-channel waits.
11. Implement the interrupt handlers: CACHE_ERROR/software methods and DMA_PUSHER (pre-NV50), NV50 VM traps, GF100+ MMU fault
    units, PBDMA errors, SCHED/CTXSW timeouts, GV100+ fault buffers.
12. Implement channel recovery and engine reset.
13. Expose the uAPI (ABI16 and/or VM_BIND/EXEC) if Linux compatibility is the goal.
14. Test: submit NOP pushbuffers, a semaphore release, a fence round trip, a deliberately faulting access (expect a fault report
    with the right instance and address, followed by recovery), runlist add/remove under load, and a wrap of both rings.

## 19. Open gaps

Searched for every entry: the nouveau and Mesa trees, NVIDIA's published manuals (nvidia-open-gpu-doc: TU104, GA100, GV100),
NVIDIA's open kernel modules (published swref headers and RM sources), nvgpu, envytools (rnndb and docs), mesa-amber,
xf86-video-nouveau, xf86-video-nv, libdrm and igt-gpu-tools. "Not found" below means none of these has it. Each gap is in one
of four groups; nothing in this document is marked (unverified).

### Not needed by a driver (hardware internals)

A driver works without knowing these: it writes the listed values, or leaves the register at reset, exactly as stated.

- **NV50 0x00250c (CHSW_DEBUG_1).** envytools names the register and records nouveau's value 0x6f3cfc34; no source gives a
  bit. Write 0x6f3cfc34 at PFIFO init (7.4). Experiment if wanted: toggle single bits during a channel-switch stress test
  (two channels ping-ponging semaphores) on an NV50/G84 and watch PFIFO INTR and CHSW errors.
- **NV40 0x10033c bit 15, NV44 0x10082c and 0x100850.** Not found (envytools' NV44 memory chapters are empty stubs). Write
  the values of 5.1 in the order given.
- **NV40 0x002220 / 0x002230 on chipsets 0x47, 0x49, 0x4b.** envytools lists both as unknown (0x2220 [7:0]/[12:0] and
  [23:16]; 0x2230 [1:0]). Write the per-chip values of 7.3.
- **GF100 RAMFC 0x54 = 2 and 0xb8 = 0xf8000000.** envytools names 0x54 IB_ENTRY_LOW and gives only 0xb8's reset value and
  writable mask; 0xb8 = 0xf8000000 is that reset value. Write both as 10.5 lists.
- **GF100 DMA-object word 5** (nouveau's 2 for physical targets). envytools documents the word only for G80:GF100 (there
  [17:16] is the partition cycle, 2 = long). Write nouveau's values (9.7).
- **NV50 BAR1 remapper (0x001900-0x00197f).** envytools names the block, but its chapter is empty. Clearing 0x001900-0x00191c
  (7.5) leaves remapping off, which is all a driver needs.
- **BAR2 binding bit 30.** open-rm's published gm107/tu102 dev_bus.h names it DEBUG_CYA (reset 1, "off"), the TU104 manual
  calls it RESERVED (default 1), and no driver source writes it except nouveau's NvBar2Halve option. Bind BAR2 with
  0x80000000 | instance >> 12 (7.6).
- **PIO method submission** (NV04-NV4x, and channel 0 on G80:GF100). envytools gives the user-area layout and which channels
  support PIO (6.5), but its PIO chapter is empty; no driver uses PIO. Use DMA mode.
- **MCP77-MCP89 NISO pollers.** envytools names the registers (DNISO, HOSTNB, flush carve-out); no source says what the
  pollers do. Program them exactly as 9.1 says.
- **GA100 runlist IDLE_FILTER and the CONFIG strength bits.** Fields and reset values are known (5.9) but no manual has prose
  for them (CONFIG L2_EVICT and SUBCH4, ACQ_PRETEST, USERD_WRITEBACK and ESCHED_CONFIG are described in 5.9). Leave them at
  reset, as nouveau does.
- **PBDMA INTR_STALL bit 28** (cleared by nouveau on GF100). Unnamed in GK20A and TU104, and TU104 defines no bit 28 at all.
  Clear 0x10000100 as 7.7 says.
- **RAMHT empty-slot rule.** No source says whether an all-zero context word ends a lookup. Keep unused slots zero and give
  every object a non-zero context word (9.8); a driver never depends on the rule.

### No public source

Nothing public answers these; the document records what the drivers do.

- **GF100 engine status 0x002640 bits 14 and 12.** nouveau tests them unnamed during recovery; envytools names only bit 24
  (FAULTED); nvgpu and the published manuals start at GK20A/GV100, whose layout (bit 12 previous-is-TSG, bits 13/14 load/save)
  does not necessarily apply. Use them as nouveau does (14.6). Experiment: sample the register during forced context loads and
  saves on a GF100.
- **GF119-GP10x display DMA-object target encoding for system memory.** The published display headers have DMA-object fields
  only from v03 (GV100), open-rm has instance-memory code only for v03, and nouveau writes no target bits for non-VRAM
  objects. Experiment: scan out a system-memory buffer with candidate values in word 0 [1:0] (the v03 encoding) and check the
  picture.
- **AMPERE_CHANNEL_GPFIFO_B (0xc76f).** NVIDIA publishes the class header, but no source says which chips accept it; nouveau
  and its GSP-RM paths use 0xc56f on every Ampere and Ada chip. Experiment: allocate 0xc76f through GSP-RM on a GA10x and an
  AD10x and see which one accepts it.

### Covered by another document

- **GH100 and later host programming.** GSP-RM allocates channels and runlists and issues invalidates on these chips; the host
  reaches them only through RM objects and RPCs, which [GspRm.md](GspRm.md) describes (section 10.6 "Channels through RM",
  the VA-space and memory-descriptor objects). This document covers what the host still writes itself: page tables, GPFIFO
  entries, USERD GP_PUT and the doorbell.

### Needs a hardware test

Each of these has an expected behaviour from a source, but only hardware can confirm it:

1. **NV50 engine-context word 3.** envytools: [7:0] start bits 39:32, [31:24] limit bits 39:32, so write
   (limit >> 32) << 24 | (start >> 32); nouveau ORs the start's low 32 bits there. Test: bind a GR context whose start has
   bits 23:8 non-zero with both forms on an NV50/G84 and run a 3D clear.
2. **GM20x 64 KiB compression, PTE bit 60.** Expected (nvgpu, GM107 hwref): with MMU_CTRL bit 12 set, bit 60 selects the
   upper 64 KiB half of a 128 KiB compression unit, chosen by physical address bit 16. nouveau numbers by mapping position.
   Test: render a compressed surface on a GM204 with each numbering and read it back uncompressed through a pitch mapping.
3. **GK104+ LPT "use the small-page table" marker (0x2).** Expected (nouveau): without it the MMU may use stale big-page
   translations. Test: map a range with small pages, leave the LPT entries 0, unmap and remap with different pages, and look
   for reads of the old pages.
4. **BAR1 de-swizzling per kind.** Expected (nouveau): mapping a block-linear buffer into BAR1 with its kind makes the CPU see
   a linear view. Test: for each kind in the Tables companion, write a pattern through BAR1 and compare with a copy-engine
   pitch copy.
5. **METHOD0 recovery value.** nouveau writes 0x80600008 (bit 21 set), nvgpu 0x80400008; bit 21 is unnamed in the hwref.
   Test: trigger a PBDMA METHOD interrupt and resume with each value.
6. **GV100+ display DMA-object target.** The v03 header and NVIDIA's driver use 3 = coherent, 2 = non-coherent; nouveau the
   reverse. Test: scan out from snooped and non-snooped system memory with each value on a cache-dirty buffer.
7. **NV1A/NV1F stolen memory and NV4x IGP (C51-C73) VRAM sizing.** Expected: the host-bridge registers in 9.1 and 0x10020c.
   Test: compare with the BIOS-reported UMA size on each IGP.
8. **Everything else.** Nothing in this document was run on hardware by its author. The values come from nouveau and Mesa and,
   where tagged, from NVIDIA's manuals and drivers and from envytools. The first bring-up on each generation should run the
   tests of step 14 in section 18.
