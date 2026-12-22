# NVIDIA NV50 family (Tesla: G80 to GT21x, MCP7x, MCP89)

This document describes the NV50 ("Tesla") family of NVIDIA GPUs well enough to write a driver for them: identification, the MMIO
blocks, the command FIFO (PFIFO), the graphics engine (PGRAPH) with its context program, the 3D, 2D, M2MF and compute classes, the
virtual memory system, the video and copy engines, interrupts, clocks and thermal control. The display engine (EVO), the video BIOS
and the shader instruction set are shared with neighbouring generations and are described in their own documents; this one links to
them.

Companion files:

- [NV50Tesla.Methods.md](NV50Tesla.Methods.md): every method of the 3D, 2D, M2MF and compute classes, with bit fields.
- [NV50Tesla.Formats.md](NV50Tesla.Formats.md): surface, depth and texture formats, blend factors, TIC and TSC descriptor layouts.
- [NV50Tesla.Context.md](NV50Tesla.Context.md): the PGRAPH context program and the per-chip context image layout and initial values.
- [NV50Tesla.PciIds.md](NV50Tesla.PciIds.md): PCI device IDs and marketing names in the NV50-family ID ranges.
- [NV50Tesla.Video.md](NV50Tesla.Video.md): VP2 xtensa host interface, the VP2 and VP3/VP4 decode methods, the PCIPHER class.
- [NV50Tesla.Pcounter.md](NV50Tesla.Pcounter.md): performance counters: registers, modes, record format and signal tables.

Shared documents: [DisplayEvo.md](DisplayEvo.md) (display engine), [MemoryAndFifo.md](MemoryAndFifo.md) (general FIFO and memory
concepts across generations), [Falcon.md](Falcon.md) (the falcon microcontroller used by the GT215 PMU, copy engine and VP3/VP4 video
engines), [VideoBios.md](VideoBios.md) (VBIOS tables and init scripts, PLL limits, thermal and GPIO tables), [ShaderIsa.md](ShaderIsa.md)
(shader instruction encoding), [NV30NV40.md](NV30NV40.md) (the previous generation, whose PFIFO cache and PTIMER this family
inherits), [NVC0Fermi.md](NVC0Fermi.md) (the next generation).

## 1. Scope and identification

### 1.1 Chips covered

The family is identified by bits 28:20 of `PMC.BOOT_0` (MMIO `0x000000`). The driver reads the chipset number from there, not from
the PCI device ID. Families `0x050`, `0x080`, `0x090` and `0x0a0` (chipset & 0x1f0) are all NV50.

| Chipset | Code name | Marketing generation | 3D class | GR variant | FIFO variant | Video and copy engines | MMU / FB | Notes |
|---|---|---|---|---|---|---|---|---|
| 0x50 | G80 | GeForce 8800 GTX/GTS/Ultra | 5097 | nv50 | nv50 | MPEG (PMPEG) | nv50 | Bar page directory at 0x1400; GPFIFO class 506f; NVIO display chip |
| 0x84 | G84 | GeForce 8600 | 8297 | g84 | g84 | MPEG, VP2, BSP, CIPHER (VP2 generation) | g84 | |
| 0x86 | G86 | GeForce 8400/8500 | 8297 | g84 | g84 | as G84 | g84 | |
| 0x92 | G92 | GeForce 8800 GT/GTS 512, 9800 | 8297 | g84 | g84 | as G84 (BSP disabled by default on 0x92) | g84 | |
| 0x94 | G94 | GeForce 9600 | 8297 | g84 | g84 | as G84 | g84 | g94 bus, GPIO, I2C and display |
| 0x96 | G96 | GeForce 9400/9500 | 8297 | g84 | g84 | as G84 | g84 | g94 bus, GPIO, I2C and display |
| 0x98 | G98 | GeForce 8400 GS (later), 9300 | 8297 | g84 | g98 | MSVLD, MSPDEC, MSPPP, SEC (VP3 generation); no MPEG | g84 | first falcon video engines |
| 0xa0 | GT200 | GeForce GTX 260/280/285/295 | 8397 | gt200 | g84 | MPEG, VP2, BSP, CIPHER | g84 | up to 10 TPs |
| 0xa3 | GT215 | GeForce GT 240 | 8597 | gt215 | g98 | MSVLD, MSPDEC, MSPPP (VP4), CE; MPEG | gt215 | PMU, new clock tree, compute class 85c0 |
| 0xa5 | GT216 | GeForce GT 220 | 8597 | gt215 | g98 | MSVLD, MSPDEC, MSPPP (VP4), CE | gt215 | as GT215 without MPEG |
| 0xa8 | GT218 | GeForce 210, ION 2 | 8597 | gt215 | g98 | MSVLD, MSPDEC, MSPPP (VP4), CE | gt215 | as GT215 without MPEG |
| 0xaa | MCP77/MCP78 | GeForce 8200/8300 IGP | 8397 | gt200 | g98 | MSVLD, MSPDEC, MSPPP, SEC (VP3) | mcp77 | integrated: VRAM is stolen system RAM |
| 0xac | MCP79/MCP7A | GeForce 9300/9400 IGP, ION | 8397 | mcp79 | g98 | MSVLD, MSPDEC, MSPPP, SEC (VP3) | mcp77 | integrated; PGRAPH has no TLB-flush hook |
| 0xaf | MCP89 | GeForce 320M IGP | 8697 | mcp89 | g98 | MSVLD (mcp89), MSPDEC, MSPPP (VP4), CE | mcp89 | integrated; PMU; GT215-style clocks |

The other PGRAPH classes are the same on every chip: `0030` (null object), `502d` (2D), `5039` (M2MF), `50c0` (compute). Chips
0xa3, 0xa5, 0xa8 and 0xaf also have `85c0` (compute, GT214 variant). The channel class is `506f` (NV50 GPFIFO) on G80 and `826f`
(G82 GPFIFO) on every other chip. The display classes are listed in [DisplayEvo.md](DisplayEvo.md) (core `5070`, `8270`, `8370`,
`8570`, `8870` with the matching base, overlay, cursor and overlay-immediate channels).

Engine class numbers:

| Class | Engine | Chips |
|---|---|---|
| 3174 (NV31_MPEG) | PMPEG | G80 |
| 8274 (G82_MPEG) | PMPEG | G84, G86, G92, G94, G96, GT200, GT215 |
| 7476 (VP2) | PVP (xtensa) | G84, G86, G92, G94, G96, GT200 |
| 74b0 (BSP) | PBSP (xtensa) | same |
| 74c1 (CIPHER) | PCRYPT | same |
| 88b1 / 85b1 / 86b1 | MSVLD (falcon) | G98 and MCP77/79 / GT215-GT218 / MCP89 |
| 88b2 / 85b2 | MSPDEC (falcon) | G98 and MCP77/79 / GT215-GT218 and MCP89 |
| 88b3 / 85b3 | MSPPP (falcon) | G98 and MCP77/79 / GT215-GT218 and MCP89 |
| 88b4 | SEC (falcon) | G98, MCP77/79 |
| 85b5 | CE, copy engine (falcon) | GT215, GT216, GT218, MCP89 |

The class names for MSVLD/MSPDEC/MSPPP on G98 are `G98_*` (0x88b1..0x88b4); the `85b_` numbers are the GT212 (`GT212_*`) variants
and `86b1` is `IGT21A_MSVLD` on MCP89.

### 1.2 Identification sequence

1. Map PCI BAR0 (see Bus resources).
2. Read `PMC.BOOT_1` (`0x000004`). 0 means the registers are little-endian, 0x01000001 means big-endian; any other value means the
   endian switch does not work and the GPU must be treated as little-endian. If the state does not match the CPU, write 0x01000001
   to `0x000004`, read `0x000000` to flush the write, and read `0x000004` back: it must now be 0x01000001 on a big-endian CPU or 0
   on a little-endian CPU, otherwise treat the GPU as little-endian.
3. Read `PMC.BOOT_0` (`0x000000`): chipset = bits 28:20, revision = bits 7:0. Family NV50 when (chipset & 0x1f0) is 0x050, 0x080,
   0x090 or 0x0a0.
4. Read the crystal (reference clock) frequency from the strap register `0x101000`: (strap & 0x00400040) = 0 → 13.5 MHz,
   0x40 → 14.318 MHz, 0x00400000 → 27 MHz, 0x00400040 → 25 MHz. PTIMER, the PLL calculations and the PWM clock depend on it.
5. Read `0x001540` (GRAPH_UNITS) for the enabled units: bits 15:0 one bit per TP (texture processor cluster), bits 23:16 one bit per
   ROP / memory partition, bits 27:24 one bit per MP (multiprocessor) inside each TP, bit 30 set when the video engines are present.
6. Read `0x00154c` for the other fuse-disabled engines: bit 2 = display present, bit 5 = BSP / MSVLD present, bit 6 = CIPHER / SEC
   present (MCP89: VIC), bit 9 = copy engine present (GT215 and later). An engine whose bit is clear must not be initialised.

The PCI vendor ID is 0x10de. Device IDs and names: [NV50Tesla.PciIds.md](NV50Tesla.PciIds.md).

## 2. Sources

All facts were taken from these trees. Nothing was checked on hardware.

- Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/nouveau/nvkm/`:
  - `engine/device/base.c` (chip table, identification), `engine/device/pci.c` (PCI BAR mapping, device names).
  - `engine/gr/nv50.c`, `g84.c`, `gt200.c`, `gt215.c`, `mcp79.c`, `mcp89.c`, `ctxnv50.c` (PGRAPH, context program generator).
  - `engine/fifo/nv04.c`, `nv50.c`, `g84.c`, `g98.c` (PFIFO), `core/ramht.c` (hash table), `engine/dma/usernv50.c` (DMA objects).
  - `subdev/mmu/vmmnv50.c`, `mmu/nv50.c` (page tables, kinds), `subdev/bar/nv50.c`, `g84.c`, `subdev/instmem/nv50.c`.
  - `subdev/fb/nv50.c`, `g84.c`, `gt215.c`, `mcp77.c`, `mcp89.c`, `ramnv50.c`, `ramgt215.c`, `rammcp77.c` (memory size, faults).
  - `subdev/mc/nv50.c`, `g84.c`, `g98.c`, `gt215.c` (interrupts and resets), `subdev/bus/nv50.c`, `g94.c`, `hwsq.c`.
  - `subdev/clk/nv50.c`, `g84.c`, `gt215.c`, `mcp77.c`, `pllnv04.c`, `subdev/therm/nv50.c`, `g84.c`, `gt215.c`, `subdev/gpio/nv50.c`,
    `g94.c`, `subdev/fuse/nv50.c`, `subdev/timer/nv04.c`, `nv41.c`, `subdev/devinit/nv50.c`, `g84.c`, `g98.c`, `gt215.c`, `mcp89.c`,
    `subdev/pci/nv46.c`, `g84.c`, `g94.c`.
  - `engine/mpeg/nv50.c`, `g84.c`, `nv31.c`; `engine/xtensa.c`, `vp/g84.c`, `bsp/g84.c`; `engine/cipher/g84.c`; `engine/falcon.c`,
    `msvld/`, `mspdec/`, `msppp/`, `sec/g98.c`, `ce/gt215.c`, `ce/fuc/com.fuc`; `engine/sw/nv50.c`.
  - `include/uapi/drm/nouveau_drm.h` (kernel-to-user interface).
- Mesa 27.0.0-devel (commit 3a97c266), `src/gallium/drivers/nouveau/`:
  - `nv50/nv50_screen.c` (3D, 2D, M2MF and compute object setup, the full initial state), `nv50_miptree.c`, `nv50_tex.c`,
    `nv50_transfer.c`, `nv50_query_hw.c`, `nv50_compute.c`, `nv50_vbo.c`, `nv50_state_validate.c`, `nv50_shader_state.c`.
  - rnndb headers `nv50/nv50_3d.xml.h`, `nv50_2d.xml.h`, `nv50_compute.xml.h`, `nv_m2mf.xml.h`, `g80_defs.xml.h`,
    `g80_texture.xml.h`, `nv_3ddefs.xml.h`, `nv_object.xml.h` (method and format tables in the companions).
  - `nv50/nv84_video*.c`, `nv50/nv98_video*.c`, `nouveau_vp3_video*.c` (video decoding), `nv50/nv50_query_hw.c` (report layouts).
- Linux nouveau, further files read to close gaps: `subdev/fb/ramnv50.c`, `ramgt215.c`, `gddr3.c`, `subdev/clk/mcp77.c`,
  `subdev/pmu/memx.c`, `pmu/fuc/memx.fuc`, `idle.fuc`, `perf.fuc`, `i2c_.fuc`, `os.h`, `subdev/instmem/base.c`,
  `subdev/devinit/base.c`, `nouveau_drm.c` (suspend, resume, runtime power management).
- envytools (git tree under `reference/envytools`; facts marked "envytools" come from here; it is reverse-engineered documentation
  that nouveau was written from):
  - `docs/hw/fifo/dma-pusher.rst`, `fifo/puller.rst`, `fifo/intro.rst`, `rnndb/fifo/g80_pfifo.xml` (IB entries, USERD, RAMFC, puller
    methods, PFIFO registers).
  - `docs/hw/memory/g80-vm.rst`, `g80-surface.rst`, `g80-vram.rst`, `rnndb/memory/g80_vm.xml`, `g80_pfb.xml` (page tables, DMA objects,
    storage kinds, surface layout, memory controller).
  - `docs/hw/bus/pmc.rst`, `bus/pbus.rst`, `bus/hwsq.rst`, `bus/bars.rst` (interrupts, PBUS, HWSQ, the I/O BAR).
  - `rnndb/graph/g80_pgraph/*.xml`, `rnndb/graph/g80_3d.xml`, `g80_compute.xml`, `g80_texture.xml`, `rnndb/g80_defs.xml`,
    `envydis/ctx.c` (PGRAPH registers, ctxprog, TIC fields, compute methods).
  - `docs/hw/pm/ptherm.rst`, `hwtest/nv84_ptherm.cc` (thermal), `docs/hw/pcounter/intro.rst`, `pcounter/tesla.rst` (performance
    counters, [NV50Tesla.Pcounter.md](NV50Tesla.Pcounter.md)).
  - `rnndb/vdec/vp2/xtensa.xml`, `pvp2.xml`, `pbsp.xml`, `pcipher.xml`, `cipher_fifo.xml`, `docs/hw/vdec/vp2/xtensa.rst`,
    `docs/hw/falcon/intr.rst` (video engines, [NV50Tesla.Video.md](NV50Tesla.Video.md)).
  - `docs/hw/pciid.rst` (per-device chip mapping in [NV50Tesla.PciIds.md](NV50Tesla.PciIds.md)).
  - `rnndb/bus/pbus.xml` (the P2P block at `0x1980`), `docs/hw/falcon/perf.rst`.
- Linux nouveau `engine/sec/fuc/g98.fuc0s` (nvkm's open SEC microcode: the class 88b4 method interface in
  [NV50Tesla.Video.md](NV50Tesla.Video.md) section 6), `subdev/mc/gt215.c` (PTHERM interrupt bit), `subdev/therm/gt215.c`.
- Web: the nouveau project wiki page "VideoAcceleration" (nouveau.freedesktop.org), for where users get the video microcode (8).

## 3. Hardware overview

An NV50 GPU is a set of MMIO-addressed units behind one PCI function. The ones a driver touches:

| Unit | MMIO range | Purpose |
|---|---|---|
| PMC | 0x000000-0x000fff | Identification, engine enable/reset (`0x200`), top-level interrupt status and enable (`0x100`, `0x140`). |
| PBUS | 0x001000-0x001fff | Bus interface: MMIO fault interrupt, HWSQ sequencer, instance window base (`0x1700`), BAR control (`0x1704`-`0x1710`), unit fuses (`0x1540`, `0x154c`). |
| PFIFO | 0x002000-0x003fff | Channel scheduler and command fetcher (DMA pusher, CACHE1, method dispatch to engines). |
| USERD | 0xc00000-0xcfffff | Per-channel control page: PUT/GET pointers for the pushbuffer, 0x2000 bytes per channel. |
| PTIMER | 0x009000-0x009fff | 64-bit nanosecond timer and alarm. |
| PCOUNTER | 0x00a000-0x00afff | Performance counters, see [NV50Tesla.Pcounter.md](NV50Tesla.Pcounter.md). |
| PMPEG | 0x00b000-0x00bfff | MPEG-2 IDCT/MC engine (G80 to GT215 except G98/MCP7x/GT216/GT218). |
| PCLOCK, PTHERM, GPIO | 0x004000-0x004fff, 0x00c000-0x00cfff, 0x00e000-0x00efff, 0x020000-0x020fff | PLLs and clock source selection; GPIO lines, PWM fan control; thermal sensor and alarms. |
| PVP (G84 xtensa) / PMSPDEC | 0x00f000 / 0x085000 | Video processor. |
| PFUSE | 0x021000-0x021fff | Fuse values (read with `0x1084` bit 11 set). |
| PMSVLD, PMSPDEC, PMSPPP, PSEC | 0x084000, 0x085000, 0x086000, 0x087000 | VP3/VP4 video engines and the security engine (falcon). |
| PRAMIN window | 0x700000-0x7fffff | 1 MiB window onto VRAM, base set by `0x1700`. |
| PBSP (G84 xtensa) / PCRYPT | 0x103000 / 0x102000 | Bitstream processor / crypto engine. |
| PCE0 | 0x104000 | Copy engine (falcon), GT215 and later. |
| PFB | 0x100000-0x100fff | Memory controller: VRAM size and type, MMU fault trap, TLB flush, compression tags. |
| PMU (PDAEMON) | 0x10a000 | Power management falcon, GT215 and later. |
| PGRAPH | 0x400000-0x40ffff | Graphics and compute engine, with its TP/MP sub-units at 0x408000+. |
| PDISPLAY | 0x610000-0x61ffff | Display (EVO), see [DisplayEvo.md](DisplayEvo.md). |
| PCI config mirror | 0x088000-0x088fff | The PCI configuration space, readable and writable through BAR0 (`0x088000 + config offset`). |

PGRAPH is organised as:

- A front end that takes methods from PFIFO (DISPATCH), a data mover for M2MF, a vertex fetcher (VFETCH), a stream-out unit
  (STRMOUT), a constant cache (CCACHE), zcull and clip-ID units, the 2D engine.
- Up to 8 TPs (G80 to G98) or 10 TPs (GT200), each with a texture unit, a PROP unit and 2 (G8x/G9x) or 3 (GT200) MPs. An MP runs
  warps of 32 threads; the shader ISA is in [ShaderIsa.md](ShaderIsa.md).
- Up to 6 (pre-GT200) or 8 ROP groups, one per memory partition, enabled by `0x1540` bits 23:16.

PGRAPH state belongs to channels. PFIFO switches channels; when it does, PGRAPH runs its context program (ctxprog, a microcode
program the driver uploads) to save the old channel's state into its context image and load the new one. Each other engine has a
context area too (see Video and other engines).

Memory: VRAM attached to the GPU (or a region of system RAM on the IGPs) is reached through per-channel 40-bit virtual address
spaces (page tables in VRAM, 4 KiB and 64 KiB pages). All objects the hardware reads (instance blocks, RAMFC, RAMHT, DMA objects,
page tables, context images) live in VRAM and are written by the CPU through BAR3 (the "instance" BAR) or the PRAMIN window.

## 4. Bus resources

PCI function 0, class 0x0300 (VGA) or 0x0302 (3D controller).

| Resource | PCI BAR | Size | Contents |
|---|---|---|---|
| MMIO ("BAR0") | BAR 0, 32-bit | 16 MiB (registers up to 0xffffff; USERD ends at 0xcfffff) | All registers listed in this document. |
| Framebuffer aperture ("BAR1") | BAR 1 (64-bit on most boards, so it takes BARs 1-2) | 256 MiB typical, board dependent | A window into the BAR1 virtual address space. Pages must be mapped by the driver through the BAR1 page tables. |
| Instance aperture ("BAR3", called BAR2 in nvkm) | the next BAR after BAR1 (index 3 when BAR1 is 64-bit, index 2 otherwise) | 16 MiB or 32 MiB typical | A window into the BAR3 virtual address space at VM address 0x0100000000, used to write instance memory. |
| I/O ports | BAR 5 | 0x80 bytes of I/O space (only the first 0x20 used) | Indirect access to BAR0, BAR1 and BAR3 for real-mode code (envytools `bus/bars.rst`); can be disabled by straps. Not needed by a native driver. Layout below. |
| Expansion ROM | ROM BAR | board dependent | Video BIOS image, see [VideoBios.md](VideoBios.md). |

BAR 5 ports (all 32-bit; envytools `bus/bars.rst`):

| Port | Meaning |
|---|---|
| +0x00 | Read: signature 0x2469fdb9. Write: bit 0 = master enable of the other ports (disabled ports read 0xffffffff). |
| +0x04 | Bit 0 = data ports active (otherwise they only store the value written). |
| +0x08 / +0x0c | BAR0 address (bits 1:0 and 31:24 ignored, so 16 MiB) / BAR0 data. |
| +0x10 / +0x14 | BAR1 address (bits 1:0 ignored; not masked, so up to 4 GiB of the BAR1 space is reachable) / BAR1 data. |
| +0x18 / +0x1c | BAR3 address (bits 1:0 and 31:24 ignored) / BAR3 data. |

BAR3 is byte-swapped like BAR0 when the big-endian switch is on; BAR1 is not. BAR3 is non-prefetchable up to GT200 and prefetchable
on MCP77 and later (envytools).

The BAR index is found by walking the PCI BARs: BAR1 is the first BAR after BAR0 (skipping the upper half of BAR0 if it were
64-bit), and BAR3 the first after BAR1, again skipping an upper half.

Interrupts: one interrupt (INTx or MSI). MSI works on every chip except MCP77/78 (0xaa), where it is reported broken and must stay
off; it is also left off on big-endian hosts, and for boards behind the BR02 bridge chip (PCI device IDs with `(id & 0x0ff0)` equal to
0x00f0 or 0x02e0). After servicing an MSI, write 0xff to PCI config byte 0x68 to re-arm it. On G80, G84, G86, G92 and MCP79/7A the
write must go through the real PCI configuration space (re-arming through the BAR0 mirror is reported broken there); on G94, G96, G98,
GT200, MCP77/78, GT215, GT216, GT218 and MCP89 it is written through the BAR0 mirror at `0x088068`.

PCIe link control (G84 and later; config offsets below are accessed through the BAR0 mirror at `0x088000`):

- Current link speed: config `0x88` bits 17:16 (1 = 2.5 GT/s, 2 = 5 GT/s, 3 = 8 GT/s).
- Maximum speed: config `0x460` bits 13:12 and 9:8; 0x2200 means 5 GT/s capable, otherwise 2.5 GT/s.
- Set speed: config `0x460` bits 5:4 = 2 for 5 GT/s, 1 for 2.5 GT/s, then set bit 0 to retrain. Also set `0x00154c` bit 7 for a
  full-speed (5 GT/s) capability, clear it otherwise.
- PCIe version: `0x00154c` bit 0 (0 = 1.x, 1 = 2.0); write it to select the version. Highest version supported: G84 and G86
  report wrong information and must be treated as 1.x only; on G92 and later (and MCP79/7A) version 2.0 is supported when config
  `0x460` bit 9 is set.
- At PCIe init, set `0x00154c` bit 7 when the current link speed (config `0x88`) is 5 GT/s and clear it otherwise.
- Extended tags: if config `0x7c` bit 5 (extended tag capable) is set, set config `0x80` bit 8 (enable). Otherwise clear bits 6:5
  of config `0x41c` so that no more than 32 requests are outstanding.

## 5. Register reference

Only registers a driver writes or decodes are listed. Bit fields follow the register name; "W1C" means write 1 to clear.

### 5.1 PMC

| Address | Name | Fields |
|---|---|---|
| 0x000000 | BOOT_0 | 28:20 chipset, 7:0 revision. |
| 0x000004 | BOOT_1 | Endian switch: write 0x01000001 to swap register byte order. |
| 0x000100 | INTR_0 | Pending interrupt summary (bits below). Read only; cleared by the units. |
| 0x000140 | INTR_EN_0 | Bit 0 = hardware interrupts enabled, bit 1 = software interrupt enabled (envytools). nvkm writes 1 to arm and 0 to disarm (disarm while the handler runs, then read back to post the write). |
| 0x000104 / 0x000144, 0x000108 / 0x000148 | INTR_NRHOST / INTR_EN_NRHOST, INTR_DAEMON / INTR_EN_DAEMON (GT215+) | Status and enable of the two extra output lines, same layout as `0x100`/`0x140`: NRHOST goes to the PCI interrupt without the PMU's redirection, DAEMON to the PMU's falcon interrupt line 10. Before GF100 only input 8 (PFIFO) can reach NRHOST (envytools `bus/pmc.rst`). nvkm leaves them at 0. |
| 0x000160-0x000168 | INTR_LINE_HOST / NRHOST / DAEMON | Read-only state of the output lines; on this family 0 = line active, 1 = inactive (envytools). NRHOST and DAEMON GT215+. |
| 0x000640, 0x000644, 0x000648 | INTR_MASK_HOST / NRHOST / DAEMON (GT215+) | Per-input mask for each output line, same bit layout as INTR_0: a bit set to 1 connects that input, 0 forces it to read 0 in the status register (envytools `bus/pmc.rst`). nvkm does not use them on this family (its GT215 MC code relies on `0x140` and each unit's own enable register; the helper that sets and clears bits of `0x640` is used only from GF100); they exist on GT215, GT216, GT218 and MCP89, not before. |
| 0x000200 | ENABLE | One bit per unit; 0 holds the unit in reset. |

`INTR_0` bits:

| Bit(s) | Unit |
|---|---|
| 0x00000001 | PMPEG (G80-GT200) / PMSPPP (G98+) |
| 0x00000100 | PFIFO |
| 0x00001000 | PGRAPH |
| 0x00004000 | PCRYPT (G84) / PSEC (G98, MCP7x) / PVCOMP (MCP89, envytools) |
| 0x00008000 | PBSP (G84) / PMSVLD (G98+) |
| 0x00020000 | PVP (G84) / PMSPDEC (G98+) |
| 0x00040000 | PMU (GT215+) |
| 0x00080000 | PTHERM (GT215+) |
| 0x00100000 | PTIMER |
| 0x00200000 | GPIO / I2C |
| 0x00400000 | PCE0 (GT215+) |
| 0x04000000 | PDISPLAY |
| 0x10000000 | PBUS |
| 0x80000000 | Software interrupt (set by writing INTR_0 bit 31; envytools) |
| 0x00001101 / 0x0002d101 / 0x00429101 | PFB fault (MMU trap) on G80 / G84 and G98 / GT215. There is no dedicated MMU-fault line: these masks are simply the union of the interrupt bits of the units that are VM clients on that chip (G80: PMPEG, PFIFO, PGRAPH = bits 0, 8, 12; G84 and G98: plus PCRYPT/PSEC, PBSP/PMSVLD, PVP/PMSPDEC = bits 14, 15, 17; GT215: bits 0, 8, 12, 15, 17 and PCE0 bit 22, no PSEC). nvkm runs the FB trap check whenever any of them is pending, because the faulting client then also raises its own interrupt. |

Other INTR_0 inputs listed by envytools `bus/pmc.rst` that nvkm does not handle on this family: bit 4 PMEDIA, bit 29 PPCI (G84+),
and bits 9, 11, 13, 16 and 27 (present on GT215, purpose unknown). On GT215 and later every HOST interrupt passes through the PMU's
interrupt redirection (IREDIR), so powering the PMU off stops host interrupt delivery (envytools).

`ENABLE` (reset) bits per engine:

| Engine | G80 | G84 family | G98, MCP7x | GT215 family, MCP89 |
|---|---|---|---|---|
| PFIFO | 0x00000100 | 0x00000100 | 0x00000100 | 0x00000100 |
| PGRAPH | 0x00001000 | 0x00201000 | 0x00201000 | 0x00201000 |
| PMPEG / PMSPPP | 0x00000002 | 0x00400002 | 0x00400002 | 0x00400002 |
| PVP / PMSPDEC | — | 0x01020000 | 0x01020000 | 0x01020000 |
| PBSP / PMSVLD | — | 0x04008000 | 0x04008000 | 0x04008000 |
| PCRYPT / PSEC | — | 0x02004000 | 0x02004000 | — |
| PCE0 | — | — | — | 0x00802000 |

Reset an engine by clearing its bits in `0x200`, setting them again, and reading `0x200` back. At start-up write 0xffffffff to
`0x200` to enable everything.

### 5.2 PBUS

| Address | Name | Fields |
|---|---|---|
| 0x001084 | DEBUG_1 | Bit 11 = fuse read enable (set before reading `0x021000+`). |
| 0x001098 | DEBUG_6 | Bit 3 HWSQ_ENABLE (flag overrides and script MMIO writes take effect; while clear, script writes stall), bit 4 HWSQ_OVERRIDE_MODE (1 = MMIO reads of an overridden bit return the override value). nvkm clears bit 3 before an upload and sets bits 4:3 before the trigger (15.2; envytools `bus/hwsq.rst`). |
| 0x001100 | INTR | W1C. Bit 3 = MMIO access fault, bit 16 = PTHERM alarm (G84-GT200, routed through PBUS), bit 26 = USER0 (G80+, raised by writing `0x1150`). |
| 0x001140 | INTR_EN | Same bits. nvkm writes 0x00010008 at init. |
| 0x001150, 0x001154-0x001160 | USER0 trigger, scratch words | Software-triggered PBUS interrupt and four scratch registers (envytools). |
| 0x001304 | HWSQ_ENTRY_POINT | Four 8-bit entry points (byte offsets into the code RAM), entry e in bits 8e+7:8e. nvkm writes 0 (all four at offset 0). |
| 0x001308 | HWSQ_STATUS | Bits 7:0 = current byte position (IP bits 7:0), bit 8 = running, bit 9 = illegal opcode hit (NV41-G92), bit 10 = IP bit 8 (G92+). |
| 0x00130c | HWSQ_TRIGGER | Bit 0: write 1 to start, 0 to abort. Bit 1 (before G92, which have two 0x100-byte code slots): 1 = slot A. Bits 3:2: which of the four entry points to start at. G80 writes 3 (start, slot A, entry 0), G94+ writes 1. |
| 0x001310, 0x001314 | HWSQ_FLAGS | Current state of the 32 sequencer flags (envytools). |
| 0x001318 | HWSQ_ENTRY_POINT_HIGH (G92+) | Bit 8 of each entry point (entry e at bit 8e), needed because the code RAM is 0x200 bytes. Writing 0 puts all entry points in the first 256 bytes, which is why nvkm writes 0 before an upload. |
| 0x001400 | HWSQ_CODE (G80-G92) | 0x100 bytes (64 words) of sequencer code. |
| 0x001578 | HWSQ_EVENTS | Current state of the event inputs the `0x5f` wait opcode tests (15.2). |
| 0x001a14 | IBUS_TIMEOUT (GT215+) | Timeout for register reads that go unanswered; a timed-out read returns 0 and raises PBUS INTR bit 3 (envytools). |
| 0x080000 | HWSQ_CODE (G92+ per envytools; nvkm uses it from G94) | 0x200 bytes (128 words) of sequencer code. |
| 0x001540 | GRAPH_UNITS | 15:0 TP enable, 23:16 ROP/partition enable, 27:24 MP-per-TP enable, 30 video engines present. |
| 0x00154c | UNIT_FUSE2 | 0 PCIe version, 2 display present, 5 BSP/MSVLD present, 6 CIPHER/SEC/VIC present, 7 PCIe 5 GT/s, 9 CE present. |
| 0x001570, 0x001574 | SEMA_OFFSET, SEMA_VALUE (G80) | CPU-side semaphore release through a DMA object (see 10.7). |
| 0x001700 | PRAMIN_BASE | VRAM address >> 16 of the 1 MiB window at BAR0 `0x700000`. |
| 0x001704 | BAR_INST | Instance block of the BAR virtual spaces: address >> 12; bit 30 = valid (write once without, once with). |
| 0x001708 | BAR1_DMA | 0x80000000 \| (DMA object offset in that instance block >> 4). |
| 0x00170c | BAR3_DMA | 0x80000000 \| (DMA object offset >> 4). |
| 0x001710 | SEMA_DMA | 0x80000000 \| DMA object handle offset for the CPU-side semaphore release. |
| 0x001900 + i*4, i<8 | BAR1 remapper | envytools names `0x1900`-`0x197f` the "BAR1 remapper" and documents nothing else about it; nvkm zeroes the first eight words at BAR init, which leaves it inactive. `0x1980`-`0x19ff` is the G80-GT218 peer-to-peer slave block (P2P in envytools `rnndb/bus/pbus.xml`; its `g80-p2p.rst` page is empty): three write-setup pairs at `0x1980 + 8i` (word 0 bits 31:16 address >> 16; word 1 bits 6:0 storage type, 8:7 compression, 20:9 tag, bit 21 partition cycle 0 short / 1 long), three read-request pairs at `0x19a0 + 8i` (same layout plus bits 28:22 length in words, apparently a multiple of 16 bytes) and three WRITE_WINDOW words at `0x19e0 + 4i` (bit 0 disable, bits 31:16 offset). How these combine into a peer transfer is not described, and neither nvkm nor Mesa uses them; a single-GPU driver leaves the block alone. |
| 0x009084, 0x009088 | MMIO_FAULT_ADDR, DATA | Faulting address (23:2) with bit 1 = write; data. |
| 0x060010, 0x060014 | SEMA_OFFSET, SEMA_VALUE (G84+) | As `0x1570`/`0x1574`. |

### 5.3 PFIFO

| Address | Name | Fields |
|---|---|---|
| 0x002040 | DELAY | Bits 9:0 WAIT_RETRY (envytools; nvkm leaves it). |
| 0x002044 | DMA_TIMESLICE | Write 0x01003fff at init (same value as RAMFC word 0x44). |
| 0x002058 | SLI | Bits 11:0 device MASK, bit 28 ACTIVE, bit 29 ENABLE (envytools); the per-channel copy is RAMFC word 0x7c. |
| 0x002100 | INTR | W1C. 0 CACHE_ERROR, 4 BAR_FAULT, 6 PEEPHOLE_FAULT, 8 PIO_ERROR, 12 DMA_PUSHER, 20 SEMAPHORE, 30 NOTIFY (the non-stall interrupt, G84+). Names from envytools `g80_pfifo.xml`; nvkm handles only 0, 4 (acknowledge only), 12, 20 and 30. |
| 0x002104, 0x002144 | INTR_NRHOST, INTR_EN_NRHOST (GT215+) | Bit 30 NOTIFY only: the non-stall interrupt routed to the PMC NRHOST line (envytools). |
| 0x002140 | INTR_EN | Write 0xbfffffff at init (non-stall disabled until a waiter asks for it). |
| 0x002500 | CACHES | Bit 0 = REASSIGN (channel switching enabled); bit 4 DMA_SUSPEND_BUSY (envytools marks the name as a guess). |
| 0x002504 | FREEZE | Bit 0 = freeze PFIFO (stop fetching and dispatching; used around reclocks), bit 4 reads 1 once it is frozen. |
| 0x00250c | CHSW_DEBUG_1 | Channel-switch debug register (envytools name). nvkm and the NVIDIA driver write 0x6f3cfc34 at init; the bit meanings are not documented anywhere. |
| 0x002510, 0x002514 | CUR_CTX_MAP, OLD_CTX_MAP | Engine context maps of the current and previous channel (envytools). |
| 0x00251c | ENGINE_IDLE | One bit per engine, set when that engine is idle (envytools; nvkm waits for bits 5:0 before a reclock, 15.3). |
| 0x002520 | ENGINE_CTRL (G84+) | Bits 15:0 KICK_MASK: engines (bit id-1) that take part in a context kick; nvkm limits it to one engine during a kick (10.8). |
| 0x002600 + id*4, id<128 | CHAN_TABLE | G80: bits 29:0 = channel descriptor (instance address >> 12 in 27:0, target in 29:28). G84+: bits 23:0 = RAMFC address >> 8, bits 25:24 = target. Bit 30 = PENDING, bit 31 = ENABLE. 0 = unbound (envytools). |
| 0x003200 | CACHE1_PUSH0 | Bit 0 = push enabled. |
| 0x003204 | CACHE1_PUSH1 | Bits 6:0 = current channel id. |
| 0x003220 | CACHE1_DMA_PUSH | Bit 0 = DMA pusher enabled. |
| 0x003228 | CACHE1_DMA_STATE | Bits 31:29 = error: 0 none, 1 CALL_SUBR_ACTIVE, 2 INVALID_MTHD, 3 RET_SUBR_INACTIVE, 4 INVALID_CMD, 5 IB_EMPTY, 6 MEM_FAULT. Bit 18 = the segment being fetched is a non-main one (IB entry bit 9); bit 16 = a long non-increasing header is waiting for its count word. |
| 0x003240, 0x003244 | DMA_PUT, DMA_GET | Low 32 bits of the pushbuffer PUT/GET. |
| 0x003250 | CACHE1_PULL0 | Bit 0 = puller enabled; bit 4 HASH_FAILED; bit 8 = the current method goes to software (engine 0); bit 12 HASH_BUSY; bit 16 ACQUIRE_BUSY (a semaphore acquire is waiting); bits 23:20 = semaphore error (G80-GT21x: 1 ADDRESS_UNALIGNED, 2 INVALID_STATE, 3 ADDRESS_TOO_LARGE, 4 MEM_FAULT); bit 24 INVALID_ENGINE (envytools). |
| 0x003254 | CACHE1_PULL1 | Bits 3:0 engine of the current method, bit 4 ACQUIRE_ACTIVE, bit 5 ACQUIRE_SOURCE (G84+: 0 old-style DMA semaphore, 1 new-style), bit 7 ACQUIRE_MODE (G84+: 0 EQUAL, 1 GEQUAL) (envytools). |
| 0x003260 | ACQUIRE_TIMEOUT | Semaphore acquire timeout, also saved in RAMFC 0x60 (envytools). |
| 0x003258 | CACHE1_HASH | Bits 15:0 = instance of the last RAMHT lookup. |
| 0x00326c | CACHE1_SEMAPHORE | Bit 0 set to release a waiting acquire after a SEMAPHORE interrupt. |
| 0x003270 | CACHE1_GET | Read position in CACHE1 (byte offset, wraps at 0x800). |
| 0x003280 | CACHE1_ENGINE | 4 bits per subchannel: engine id of the object bound there (0 = software). |
| 0x0032ec | PLAYLIST_LEN | Write the entry count to submit. nvkm treats bit 8 as "update pending" and polls it on every chip. envytools: on G80 the count is bits 7:0 and bit 8 an unnamed status bit; on G84 and later the count is bits 11:0 and the same unnamed bit sits at 12, which would make nvkm's bit 8 part of the count there (Open gaps: needs a hardware test). Mainline follows bit 8. |
| 0x0032f4 | PLAYLIST_ADDR | Bits 27:0 = runlist address >> 12, bits 29:28 = target (0 VRAM). |
| 0x00330c | FLUSH_CTRL (G80) | BAR write-path flush: bit 0 trigger, bit 1 busy (6). G84+ use `0x070000` with the same bits. |
| 0x003314 | FIFO_ENDIAN | Bit 0 = override the PMC byte order for command fetches, bit 1 = the order to use (0 little, 1 big) (envytools). |
| 0x003324 | DMA_FETCH | Fetch tuning, also RAMFC 0x3c: bits 7:3 trigger, 15:13 size, 22:16 maximum outstanding requests, bit 30 = IB mode enable. |
| 0x0032fc | CTX_KICK | Write channel instance >> 12 to make the engines save that channel's context; reads 0xffffffff while busy. |
| 0x003320, 0x003328 | DMA_PUT_HI, DMA_GET_HI | Upper 8 bits of PUT/GET. |
| 0x003330, 0x003334 | IB_PUT, IB_GET | Indirect-buffer ring PUT/GET (entry index). |
| 0x003364 | METHOD_COUNT | Remaining count of the current method header; write 0 to drop it. |
| 0x090000 + i*8 | CACHE1_METHOD(i) | Bits 15:13 subchannel, 12:2 method. |
| 0x090004 + i*8 | CACHE1_DATA(i) | Data word. |
| 0x00b860 | PMPEG_CTXSW_ACK (G80) | Bit 0 set during a context kick so that a missing PMPEG does not hang PFIFO (see Quirks). |

### 5.4 PGRAPH

| Address | Name | Fields |
|---|---|---|
| 0x400040 | DISABLE (unit reset) | One bit per unit, bits 0-22 (DISPATCH, M2MF, ... TPC_CTRL in envytools `pgraph.xml`); a set bit holds the unit in reset. Write a unit bit then 0 to reset a unit after a trap: 0x2 M2MF, 0x80 STRMOUT. The ctxprog's DISABLE instructions OR into it (8.1). |
| 0x400080 | DEBUG_0 | Error-check enables (envytools). |
| 0x40008c | DEBUG_3 | Bit 2 = HW_CONTEXT_SWITCH (nvkm writes 4 to enable hardware context switching), bit 8 = ctxprog single step. |
| 0x400100 | INTR | W1C. 0 NOTIFY, 1 COMPUTE_QUERY (envytools: QUERY), 2 SYNC, 4 ILLEGAL_MTHD, 5 ILLEGAL_CLASS, 6 DOUBLE_NOTIFY, 12 CONTEXT_SWITCH, 16 BUFFER_NOTIFY, 20 DATA_ERROR, 21 TRAP, 22 unknown, 24 SINGLE_STEP, 25 CTXPROG_SINGLE_STEP. |
| 0x400108 | TRAP | W1C. One bit per trapping unit (table in 14.3). |
| 0x400110 | DATA_ERROR_CODE | Reason for DATA_ERROR (table in 14.3). |
| 0x400138, 0x40013c | TRAP_EN, INTR_EN | Write 0xffffffff at init. |
| 0x400300 | CTXCTL_STATUS | Context-control status (envytools). |
| 0x400304 | CTXCTL_CONTROL | Bit 0 RUN (start the ctxprog), reset bits, single-step control (envytools). |
| 0x400308, 0x400310 | CTXCTL_OPCODE, CTXCTL_PC | Last ctxprog word and its position (debugging). |
| 0x40031c | CTXCTL_SCRATCH | The ctxprog's 20-bit scratch register (LOAD_SR target). |
| 0x400320 | CTXCTL_CMD | Write a command number (the 0x0060000n instructions of 8.1) to run it from the host. |
| 0x400324 | CTXPROG_ADDR | Upload position for the ctxprog (write 0). |
| 0x400328 | CTXPROG_DATA | Ctxprog words, written in sequence (at most 512). |
| 0x40032c | CTX_CUR | Bits 27:0 = current channel instance >> 12; bit 31 = valid. |
| 0x400330 | CTX_NEXT | Next channel instance; zeroed at init. |
| 0x400334, 0x40033c | CTXCTL_PTR_REG, CTXCTL_PTR_XFER | Current context-image position (SET_CONTEXT_POINTER) and transfer base (SET_XFER_POINTER). |
| 0x400338 | CTXCTL_SCRATCH2 | GT200: TPC selector the ctxprog loads with a `0x3xxxxx` word (envytools). |
| 0x400400 + i | STRAND registers | Strand control (count, index, area, direction, trigger) and address (seek point in bits 29:16) used by XFER/SEEK (envytools). |
| 0x400380, 0x400384, 0x400388 | STATUS_UNITS | 3-bit status fields, value 1 = unit busy (used by the TLB flush wait). |
| 0x400500 | FIFO_CONTROL | Bit 0 = accept methods from PFIFO (PULL); bit 16 is also written at init (0x00010001; envytools names it but not its effect); bits 28:20 = FIFO limit (G84+). `0x400504` = FIFO status. |
| 0x400700 | STATUS | Bit 0 busy; per-unit busy bits (names in the TLB-flush paragraph). |
| 0x400704 | TRAPPED_ADDR | 18:16 subchannel, 12:2 method. |
| 0x400708 | TRAPPED_DATA | Data word of the trapped method. |
| 0x400804 / 0x400808..0x400848 | DISPATCH trap status / fault data | See 14.3. |
| 0x400814 | TRAPPED_CLASS | Class of the object at the trapped subchannel. |
| 0x400784 | CTXCTL_SWAP | Instance of the context being swapped (the BIND_CHANNEL command copies `0x400330` here). |
| 0x400824..0x400830 | CTXCTL_FLAGS_0..3 | The ctxprog flag words 0-3 (flags 0x00-0x7f of 8.1, 32 per word). Zeroed at init; nvkm clears bit 31 of `0x400824` (flag 0x1f, PM3) after each interrupt. |
| 0x4008e8 | DISPATCH COND | Bit 0 = 3D, bit 1 = 2D; bit 6 is set by conditional-rendering (COND) traps and blocks context switching until cleared, which is why the DISPATCH trap handler masks the register with 3 (envytools). |
| 0x4008fc | UNITS | Unit presence mirror (envytools). |
| 0x400c04 | VFETCH trap status | |
| 0x401800 | STRMOUT trap status | |
| 0x402000 | CLIPID trap status (bit 0x20 of TRAP; envytools) | |
| 0x402c20 + i*0x10, i<8 | ZCULL region | Four words per region, zeroed at init. |
| 0x402ca8, 0x402cc0 | ZCULL control | Init values in 7.4. |
| 0x405018 | CCACHE trap status | |
| 0x406800 | M2MF trap status | |
| 0x408000-0x40ffff | Per-TP / per-MP units | TP stride 0x1000 (G80-G98, 8 slots) or 0x800 (GT200+, 16 slots); MP stride 0x80. |

### 5.5 PFB and MMU

| Address | Name | Fields |
|---|---|---|
| 0x100200 | CFG0 | Bit 2 = two ranks (A and B). Bit 11: cleared for the duration of a memory reclock and set again afterwards when the VBIOS memory map entry asks for it; bit 12: written from a VBIOS ramcfg bit during reclock (15.6; meanings of bits 11 and 12 not documented). No other field is documented in nvkm or envytools. |
| 0x100204 | CFG1 | 15:12 column address bits; 19:16 row address bits of rank A, minus 8; 23:20 row address bits of rank B, minus 8; bank bits - 2: bit 24 only on G80-GT200 and MCP7x, bits 25:24 on GT215+ (envytools; nvkm reads 25:24 on every chip, which is harmless if bit 25 reads 0 before GT215). Used for the row-block size (7.2). |
| 0x100208 | DBI | Data bus inversion: bit 0 write enable, bit 1 write mode (0 minimise zeros, 1 minimise transitions), bit 8 read enable, bits 17:16 unknown (GT215+) (envytools). |
| 0x10020c | VRAM_SIZE | (v & 0xff) << 32 \| (v & 0xffffff00) = VRAM bytes. On MCP77+ it counts the stolen memory too. |
| 0x100210 | REFCTRL | Bits 7:0 PUT, 15:8 GET, bit 31 = auto-refresh enable (envytools); cleared and set again around a reclock (15.6). |
| 0x100220-0x100240 | MEM_TIMINGS_0-8 | Memory timings, written by the VBIOS init scripts and by a reclock (field layout in 15.6). |
| 0x100244 | MEM_TIMINGS_REFRESH | Bits 4:0 and 15:5; set by the VBIOS init scripts (meaning not documented). |
| 0x100250 | BANKCFG | Bit 0: 0 = REORDER_SIMPLE, 1 = REORDER_TIMES3 (partitions interleave in threes; row block ×3). |
| 0x100268 | SUBPART_CONFIG (GT215+) | Bits 10:8 SELECT_MASK, 17:16 unknown, 29:28 ENABLE_MASK (subpartition selection; envytools `g80-vram.rst`). |
| 0x1002c0, 0x1002c4, 0x1002e0, 0x1002e4 | MR0, MR1, MR2, MR3 (rank A) | DRAM mode registers; writing one issues a mode-register-set command. Rank B copies at `0x1002c8`, `0x1002cc`, `0x1002e8`, `0x1002ec`. |
| 0x1002d0, 0x1002d4, 0x1002dc | REFRESH, PRECHARGE, SELF_REFRESH | Write 1 to issue a refresh / precharge-all; `0x1002dc` = 1 enters self-refresh, 0 leaves it (15.6). |
| 0x100320 | COMP_TAGS | Tag count - 1; 0 means no compression tags at all. |
| 0x100714 | MEM_TYPE | Bits 2:0: 0 DDR1, 1 DDR2 or DDR3 (decided from the VBIOS), 2 GDDR3, 3 GDDR4, 4 GDDR5. Other bits (5, 8, 31:28) are adjusted during a reclock (15.6). |
| 0x100c08 | SYSMEM_FLUSH_PAGE | System-memory page address >> 8 that the GPU uses to flush writes to the host. |
| 0x100c14, 0x100c18, 0x100c1c, 0x100c24 | NISO poller (MCP7x) | See 7.2 step 4. |
| 0x100c80 | MMU_FLUSH | Write (client id << 16) \| 1 to flush that client's TLB; bit 0 reads 1 until done. |
| 0x100c90 | TRAP_CTRL | At init: trap enable mask (per chip, 7.2). When bit 31 reads set, a fault is latched. Write index \| (i << 24) to select trap word i, then write bit 31 to re-arm. |
| 0x100c94 | TRAP_DATA | Selected trap word. |
| 0x100e10, 0x100e14 | STOLEN_BASE, STOLEN_SIZE (MCP7x) | Address >> 12 and size >> 12 of the stolen system RAM. |

### 5.6 Other units

| Address | Name | Fields |
|---|---|---|
| 0x004008/0x00400c | MPLL (memory PLL) ctrl / coef | ctrl bit 9 = bypass, bits 18:16 post-divider P. |
| 0x004020/0x004024 | SPLL (shader) ctrl / coef | ctrl bits 18:16 P; coef 15:8 N, 7:0 M. |
| 0x004028/0x00402c | NVPLL (core) ctrl / coef | ctrl bit 31 enabled; bits 18:16 P (and 21:19 a second P); coef N2 31:24, M2 23:16, N1 15:8, M1 7:0. |
| 0x004030 | XPLL (vdec source) | Same layout. |
| 0x004700 or 0x004800 | CLK_DIVS | vdec divider 10:8, dom6 divider 2:0; 0x4800 on G92/G94/G96, 0x4700 otherwise. |
| 0x00c040 | CLK_MASTER | Source selection for each clock domain (table in 15.1). |
| 0x00c050 | PLL_REFSEL (G94-G98) | Reference source per PLL. |
| 0x00e050 / 0x00e054 | GPIO_INTR_EN / GPIO_INTR (lines 0-15) | Bits 15:0 = interrupt on the line going high, bits 31:16 = going low; INTR is W1C. |
| 0x00e070 / 0x00e074 | GPIO_INTR_EN / GPIO_INTR (lines 16-31, G94+) | Same layout for lines 16-31. |
| 0x00e100, 0x00e28c | GPIO_PWM / GPIO_CTRL | Bits per line: 0x00010001 << line = PWM / special function enable. |
| 0x00e104, 0x00e108, 0x00e280, 0x00e284 | GPIO state | 8 lines per register, 4 bits per line: bit 0 output value, bit 1 output disable (input mode), bit 2 sensed input. |
| 0x00e114 + id*8, 0x00e118 + id*8 | PWM_DIVISOR, PWM_DUTY | Duty bit 31 = latch new value. |
| 0x00e18c | PLL_REFSEL (G80, GT200) | Bit 2 SPLL/NVPLL ref, bit 3 MPLL ref. |
| 0x00e810, 0x00e81c+ | Reference PLLs | See 15.1. |
| 0x009100 / 0x009140 | PTIMER_INTR / INTR_EN | Bit 0 = alarm. |
| 0x009200 / 0x009210 | PTIMER_NUMERATOR / DENOMINATOR | Timer rate = crystal × m × denominator / numerator (both at most 0xffff). |
| 0x009220 | PTIMER_INPUT_MULT (NV41+) | Input multiplier m - 1 (see 7.7). |
| 0x009400 / 0x009410 | PTIMER_TIME_0 / TIME_1 | Low (bits 31:5 valid) and high words of the ns clock. |
| 0x009420 | PTIMER_ALARM_0 | Alarm time, low word. |
| 0x020000 | THERM_INTR_DIR (G84+) | Two bits per threshold: 1 = interrupt when the temperature rises past it, 2 = when it falls past it, 3 = both. Threshold ids: 0 = `0x20480` (shutdown), 1 = `0x204c4`, 2 = `0x204c0`, 3 = `0x20418`, 4 = `0x20414`. Bits 24:20 read the current "above threshold" state of ids 0-4. nvkm writes 0x3ff (both directions for all five). (envytools `hwtest/nv84_ptherm.cc`) |
| 0x020008, 0x02000c | THERM_SENSOR_CFG (G84+) | Sensor enable: mask 0x80008000 to 0x80000000 and 0x80000003 to 0, if fuse 0x1a8 reads 1. |
| 0x020010 | THERM_SENSOR_CFG (G80) | Clear bit 30 to enable the sensor. |
| 0x020014 | THERM_RAW (G80) | Bits 13:0 raw reading. |
| 0x020100 | THERM_INTR (G84+) | W1C. Bit 0 = `0x20418`, 1 = `0x20414` (down-clock), 2 = `0x20480` (shutdown), 3 = `0x204c4` (fan boost), 4 = `0x204c0` (critical). nvkm clears bits 9:0. |
| 0x020008 | THERM_SENSOR (G84+) | Bit 31 = ADC enable; bits 14:0 raw reading. Forcing a temperature (test use, G94+): write 0x80008000 \| (t & 0x3f) << 22 (envytools). |
| 0x020010, 0x020014, 0x02001c | Calibration (G84+) | Software calibration, hardware calibration (offset << 16 \| slope) and base calibration; `0x2000c` bits 1:0 select the software slope and offset (envytools; details in 15.4). |
| 0x020078 | THERM_FILTER | Bits 31:24 clock divider, 23:16 cycles: how long a threshold crossing must persist before it counts (envytools). |
| 0x020400 | THERM_TEMP (G84+) | Calibrated temperature in °C. |
| 0x020414, 0x020418, 0x020480, 0x020484, 0x0204c0, 0x0204c4 | THERM thresholds | Down-clock, a fifth threshold nvkm does not program, shutdown temperature and its hysteresis, critical, fan boost. |
| 0x00e720, 0x00e724, 0x00e728 | FAN_TACH (GT215+) | Control (bits 20:16 GPIO line, bit 0 enable, bits 1:0 mode), period (crystal Hz), count (15:0). |

## 6. Access patterns

- **Register access.** All registers are 32 bits wide and are accessed with 32-bit loads and stores through BAR0. Byte writes are used
  only for the PCI configuration mirror (`0x088000+`). There is no indirect register window for normal registers.
- **Posting.** Writes are posted. Read any register of the same unit back when an ordering point matters (after the interrupt-disarm
  write to `0x140`, after an engine reset through `0x200`).
- **Polling.** Every wait in this document uses a 2-second timeout measured with PTIMER (`0x9400`/`0x9410`). Read TIME_1, then
  TIME_0, then TIME_1 again, and retry if the high word changed.
- **Instance memory writes.** Objects in VRAM (RAMFC, RAMHT, DMA objects, page tables, context images) are written either through the
  PRAMIN window or through BAR3:
  - PRAMIN: write the 64 KiB-aligned VRAM address >> 16 to `0x1700`, then access BAR0 `0x700000 + (address & 0xfffff)`. The window
    covers 1 MiB. Use it before BAR3 exists (during BAR setup) and for single words.
  - BAR3: after the BAR virtual space is set up (9.4), map the object into the BAR3 page tables and access it through the BAR3 PCI
    aperture. Afterwards flush the BAR write path: G80 writes `0x00330c = 1` and polls until bit 1 is clear; G84 and later write
    `0x070000 = 1` and poll until bit 1 is clear (2 s).
- **VRAM through BAR1.** Buffers the CPU reads or writes in bulk are mapped into the BAR1 virtual space and accessed through the BAR1
  aperture with write-combining. Tiled ("block linear") buffers are mapped with their storage kind. The kind makes the MMU undo the
  low-level, kind-specific reordering (bank and partition swizzles), so through BAR1 the buffer looks like the block-linear layout
  of 9.6; the CPU still has to apply the GOB and block formula itself (envytools `g80-surface.rst`).
- **System memory.** The GPU reads system memory through PTEs with aperture 2 (snooped) or 3 (not snooped). Snooped mappings are
  coherent with the CPU caches. For non-snooped mappings the CPU must write back its caches before the GPU reads.
- **Big-endian hosts.** After the BOOT_1 switch (1.2) registers read in host order. Memory contents (pushbuffers, objects) stay little-
  endian.
- **TLB flushes.** After changing PTEs of a live address space, flush the TLB of each engine that uses it (9.3).

## 7. Initialization

The sequence below brings a card from power-on (or from a state left by the VBIOS) to accepting commands. Steps marked "IGP" apply to
MCP77/79/89 only.

### 7.1 Order

1. Identify the chip (1.2), choose the per-chip tables in this document.
2. Map BAR0. Read the VBIOS image (ROM BAR, or the PRAMIN copy at `0x700000` when the ROM BAR is not usable; see
   [VideoBios.md](VideoBios.md)).
3. **Devinit (POST).** Decide whether the board was initialised by its VBIOS: on a primary display adapter whose x86 VBIOS ran, the
   VGA CRTC registers 0x00 and 0x1a read non-zero. If both read zero, or the GPU has no display engine (`0x154c` bit 2 clear, a
   secondary GPU), the driver must run the VBIOS init scripts itself (the "init tables" of the BIT 'I' table; script interpreter in
   [VideoBios.md](VideoBios.md)). When the scripts were run by the driver, also run script 0 of the output-device table entry of
   each DCB output, with the output's OR index and link set, so that every encoder is initialised.
4. Read the unit fuses `0x1540` and `0x154c` and drop the engines that are absent:
   - `0x1540` bit 30 clear: no PMPEG, VP, BSP, CIPHER (G80-GT200) or no MSPDEC, MSPPP (and on G98/MCP7x MSVLD) (G98 and later).
   - `0x154c` bit 2 clear: no display. Bit 5 clear: no BSP / MSVLD. Bit 6 clear: no CIPHER (G84-GT200) / SEC (G98, MCP7x) /
     VIC (MCP89). Bit 9 clear: no copy engine (GT215 and later).
   - On G92 the BSP engine is left disabled by default; on MCP89 the copy engine is left disabled by default.
5. **PMC.** Write 0xffffffff to `0x200`. Write `0x140 = 0` while setting up.
6. **PBUS.** Write `0x1100 = 0xffffffff`, `0x1140 = 0x00010008`.
7. **PTIMER** (7.7).
8. **PFB** (7.2): trap mask, VRAM size and type, IGP stolen memory and poller, system-memory flush page.
9. **Instance memory.** Reserve VRAM for instance objects (nvkm reserves the first 256 KiB and the last 1 MiB of VRAM for itself; the
   VBIOS and display use the top of VRAM). Point PRAMIN at it with `0x1700`.
10. **MMU and BAR** (9.4): build the BAR instance block, page directories and DMA objects; enable BAR1 and BAR3.
11. **PFIFO** (10.2).
12. **PGRAPH** (7.4), then the other engines (section 13), then the display (see [DisplayEvo.md](DisplayEvo.md)).
13. **Interrupts.** Enable the unit interrupt masks, then `0x140 = 1`.

### 7.2 PFB

1. Write the trap enable value to `0x100c90`:

   | Chips | Value |
   |---|---|
   | G80 | 0x000707ff |
   | G84-GT200, G98, MCP77/79 | 0x001d07ff |
   | GT215, GT216, GT218 | 0x000d0fff |
   | MCP89 | 0x089d1fff |

2. Allocate one page of system memory, map it for DMA, and write its bus address >> 8 to `0x100c08` (system-memory flush page).
3. Discrete chips: VRAM size = `(r10020c & 0xff) << 32 | (r10020c & 0xffffff00)`. Type from `0x100714 & 7` (5.5). Number of
   partitions = popcount(`0x1540` bits 23:16). Ranks = 2 when `0x100200` bit 2 is set, otherwise 1.
4. IGP: VRAM is stolen system RAM. Base = `0x100e10 << 12`, size = `0x100e14 << 12`. The NISO poller must be given a buffer at the
   end of that memory:
   - Reserve the first 256 KiB and the last 1 MiB + 0x1000 bytes of stolen memory for the driver. The poller buffer starts at the
     beginning of that tail: `poller = size - (0x100000 + 0x1000)`, an offset inside the stolen range, where `size` is the stolen
     size.
   - Write `0x100c18 = ((size - (poller + 0x00)) >> 5) - 1`, then set bit 0 of `0x100c14`; write
     `0x100c1c = ((size - (poller + 0x20)) >> 5) - 1`, then set bit 1 of `0x100c14`; write
     `0x100c24 = ((size - (poller + 0x40)) >> 5) - 1`, then set bit 16 of `0x100c14`. (The three slots are named DNISO, HOSTNB and
     FLUSH in nvkm.)
   - The memory type of stolen memory is "stolen"; no `0x100714` decode and no row-block constraint applies.
5. Row-block size (discrete chips; the VRAM allocator keeps bank-swizzled and non-swizzled kinds in different row blocks):
   - colbits = `0x100204` bits 15:12; rowbits0 = bits 19:16 + 8; rowbits1 = bits 23:20 + 8; banks = 1 << (bits 25:24 + 2).
   - rowsize = partitions × banks × 2^colbits × 8 bytes.
   - Expected VRAM size = rowsize << rowbits0, plus rowsize << rowbits1 when `0x100200` bit 2 (two ranks) is set. nvkm only warns
     when this differs from the `0x10020c` size.
   - Row block = rowsize, × 3 when `0x100250` bit 0 is set.
   - Allocate VRAM in units aligned to the row block whenever a buffer's swizzle type (9.5) differs from its neighbour's.
   - Reserve the first 256 KiB (VGA) and the last 1 MiB (VBIOS and display) of VRAM.

### 7.3 Interrupt and engine enable (PMC)

| Register | Value at init |
|---|---|
| `0x000200` | 0xffffffff |
| `0x000140` | 0 during init, 1 when done |

### 7.4 PGRAPH

1. Write `0x40008c = 4` (hardware context switching on).
2. Clear and enable the unit traps: write 0xc0000000 to `0x400804`, `0x406800`, `0x400c04`, `0x401800`, `0x405018`, `0x402000`.
3. For every TP i with bit i set in `0x1540` (bits 15:0), write 0xc0000000 to:
   - G80-G98: `0x408900 + (i << 12)`, `0x408e08 + (i << 12)`, `0x408314 + (i << 12)`.
   - GT200 and later: `0x408600 + (i << 11)`, `0x408708 + (i << 11)`, `0x40831c + (i << 11)`.
4. Write 0xffffffff to `0x400108` (clear traps), `0x400138` (trap enable), `0x400100` (clear interrupts), `0x40013c` (interrupt enable).
5. Write `0x400500 = 0x00010001` (accept methods).
6. Generate the context program for this chip and its `0x1540` value ([NV50Tesla.Context.md](NV50Tesla.Context.md)), write
   `0x400324 = 0`, then each program word to `0x400328` in order. Keep the context image size (final position × 4 bytes).
7. Write 0 to `0x400824`, `0x400828`, `0x40082c`, `0x400830`, `0x40032c`, `0x400330`.
8. Zcull setup:
   - G80, G84-G98: `0x402ca8 = 0x800`.
   - GT200, MCP77/78, MCP79/7A: `0x402ca8 = 0x802`.
   - GT215, GT216, GT218, MCP89: `0x402cc0 = 0`, then `0x402ca8 = 2`.
9. Zero the 8 zcull regions: `0x402c20 + i*0x10`, `+4`, `+8`, `+0xc` for i = 0..7.

### 7.5 Channel bring-up for 3D (what a user-mode driver sends first)

After the kernel creates a channel and binds the objects (10.3), the user-mode driver sends an initial state. The sequence Mesa uses
is the reference for a working state; method names are in [NV50Tesla.Methods.md](NV50Tesla.Methods.md):

1. M2MF (subchannel 5): bind the object; set `DMA_NOTIFY` to the notifier object; `DMA_BUFFER_IN` and `DMA_BUFFER_OUT` to the
   VRAM-or-GART ctxdma (on chips where addressing goes through the VM, the ctxdma covers the whole VM).
2. 2D (subchannel 4): bind; `DMA_NOTIFY`, `DMA_DST`, `DMA_SRC` to the VM ctxdma; `OPERATION = SRCCOPY`; `CLIP_ENABLE = 0`;
   `COLOR_KEY_ENABLE = 0`; `SET_PIXELS_FROM_MEMORY_SAFE_OVERLAP = 1`; `COND_MODE = ALWAYS`.
3. 3D (subchannel 3): bind; `COND_MODE = ALWAYS`; `DMA_NOTIFY`; set all 11 DMA methods from `DMA_ZETA` (0x0184) on, and the 8
   `DMA_COLOR(i)`, to the VM ctxdma; `REG_MODE = STRIPED`; `UNK1400_LANES = 0xf`; `WATCHDOG_TIMER = 0x18`.
   (envytools `g80_3d.xml` on UNK1400_LANES, values 0-0xffff: 0 means 4 lanes, 1 means 8 lanes, 2 or more 16 or 32 lanes depending
   on REG_MODE; what a "lane" is, is not stated.)
4. Render target defaults: `ZETA_COMP_ENABLE` and the 8 `RT_COMP_ENABLE(i)` = 1 if the kernel allocates compression tags for
   compressed kinds (Mesa checks the kernel interface version 1.0.1 or later), otherwise 0; `RT_CONTROL = 1`; `CSAA_ENABLE = 0`;
   `MULTISAMPLE_ENABLE = 0`;
   `MULTISAMPLE_MODE = MS1`; `MULTISAMPLE_CTRL = 0`; `PRIM_RESTART_WITH_DRAW_ARRAYS = 1`; `BLEND_SEPARATE_ALPHA = 1`;
   on 8397 and later `TEX_MISC = 0`.
5. `SCREEN_Y_CONTROL = 0`; `WINDOW_OFFSET_X/Y = 0`; `ZCULL_REGION = 0x3f`.
6. Code segments: allocate one buffer of `(3 << 19) + 0x1000` bytes and give each stage 512 KiB: `VP_ADDRESS` = base,
   `GP_ADDRESS` = base + (1 << 19), `FP_ADDRESS` = base + (2 << 19). Each stage's program offsets (`VP_START_ID` and so on) are
   relative to its segment. Mesa sets no code address on the compute class: compute programs are uploaded into the FP
   segment and started by offset (11.9).
7. Scratch memory: `LOCAL_ADDRESS_HIGH/LOW` = TLS buffer, then the third word (`LOCAL_SIZE_LOG`) = log2(per-thread TLS bytes / 8);
   `STACK_ADDRESS_HIGH/LOW` = stack buffer, third word = 4. Sizes in 11.6.
8. Constant buffers: a constant buffer slot (0-127) is defined with `CB_DEF_ADDRESS_HIGH`, `CB_DEF_ADDRESS_LOW` and
   `CB_DEF_SET = (slot << 16) | size` (size 0 = 64 KiB). Mesa defines slot 123 (VP uniforms) at uniform-area + 0, 124 (GP) at
   + (1 << 16), 125 (FP) at + (2 << 16), 126 (compute) at + (3 << 16), and 127 (driver auxiliary data, 64 KiB) at + (4 << 16).
   `SET_PROGRAM_CB` (sent as a non-incrementing method) links a slot to a stage's constant buffer index: Mesa sends
   `(127 << 12) | 0xf01`, `| 0xf21` and `| 0xf31`, which binds slot 127 as c[15] of VP, GP and FP (VALID bit 0, PROGRAM
   bits 7:4 with VERTEX 0, GEOMETRY 2, FRAGMENT 3, INDEX bits 11:8, BUFFER bits 18:12). Auxiliary buffer layout used by Mesa's compiler:
   user clip planes at 0x000,
   texture MS info at 0x080, MS sample positions at 0x280, sample offsets at 0x380, alpha-test reference at 0x3c0, buffer info from
   0x3c4, memory-barrier scratch at 0x6c4, and a 4-float zero vector near the end used as `VERTEX_RUNOUT_ADDRESS` (the value
   fetched for vertices outside a vertex buffer's limit). Data is written into a constant buffer with `CB_ADDR = (offset_in_words
   << 8) | slot` followed by `CB_DATA` words.
9. Textures: `TEX_LIMITS(stage) = 0x54` for each of the 3 stages (TEXTURES_LOG2 = 5, SAMPLERS_LOG2 = 4: 32 textures and 16
   samplers per stage). TIC table: `TIC_ADDRESS_HIGH/LOW`
   and `TIC_LIMIT = 2047` (2048 entries of 32 bytes). TSC table 64 KiB later: `TSC_ADDRESS_HIGH/LOW`, `TSC_LIMIT = 2047`.
   `LINKED_TSC = 0` (TIC and TSC are bound independently).
10. `CLIP_RECTS_EN = 0`, `CLIP_RECTS_MODE = INSIDE_ANY`, all 8 clip rectangles cleared; `CLIPID_ENABLE = 0`.
11. `VIEWPORT_TRANSFORM_EN = 1`; for all 16 viewports: `DEPTH_RANGE_NEAR = 0.0`, `DEPTH_RANGE_FAR = 1.0`,
    `VIEWPORT_HORIZ = VIEWPORT_VERT = 8192 << 16`.
12. `VIEW_VOLUME_CLIP_CTRL = 0x1080` (Mesa's value; the fields are in the method table); `CLEAR_FLAGS = CLEAR_RECT_VIEWPORT`;
    `SCISSOR_ENABLE(0) = 1` with horiz/vert 8192 << 16.
13. `RASTERIZE_ENABLE = 1`; `POINT_RASTER_RULES = OGL`; `FRAG_COLOR_CLAMP_EN = 0x11111111`; `EDGEFLAG = 1`;
    `VB_ELEMENT_BASE = 0`; on 8297+ `VERTEX_ID_BASE = 0`; `UNK0FDC = 1`; `UNK19C0 = 1` (booleans with Mesa's values; envytools `g80_3d.xml` says only that UNK0FDC is passed to PROP
    and UNK19C0 to PROP and ROP).
14. Query buffer: `QUERY_ADDRESS_HIGH/LOW` pointing at the fence buffer; the fence value is written with `QUERY_SEQUENCE`/`QUERY_GET`
    (11.8).

### 7.6 PFB faults and IGP setup

The PFB setup is in 7.2; the fault handling is in 14.4.

### 7.7 PTIMER

The timer counts in nanoseconds when the ratio is set so that the counter advances at 31.25 MHz with a fixed internal step of 32:

1. f = the crystal frequency in kHz as found in 1.2 (13500, 14318, 25000 or 27000); d = 1000000 / 32 = 31250; n = f; m = 1.
2. While n < 2 × d: n += n / m (integer division, with the old m); m += 1.
3. While both n and d are divisible by 5, divide both by 5; then while both are divisible by 2, divide both by 2; then shift both
   right by 1 while either exceeds 0xffff.
4. Write `0x009220 = m - 1`, `0x009200 = n`, `0x009210 = d`.
5. Load the current time (ns) if wanted: write the high word to `0x9410` first, then the low word to `0x9400`.
6. The alarm interrupt is off while `0x9140 = 0`.

Example (worked from the steps): a 27 MHz crystal gives m = 3 and n = 81000 after step 2; step 3 reduces n/d to 324/125, so the
writes are `0x9220 = 2`, `0x9200 = 324`, `0x9210 = 125`.

Read the time as described in section 6. An alarm is set by writing the low word to `0x9420` and `0x9140 = 1`; the interrupt
is bit 0 of `0x9100` (W1C).

## 8. Firmware

| Engine | Chips | Firmware | Where it comes from |
|---|---|---|---|
| PGRAPH ctxprog | all | Generated by the driver, at most 512 words | [NV50Tesla.Context.md](NV50Tesla.Context.md); encoding in 8.1 |
| PVP (VP2) | G84, G86, G92, G94, G96, GT200 | Xtensa image `nouveau/nv84_xuc00f`, at most 0x40000 bytes | NVIDIA microcode that is not in linux-firmware (its WHENCE lists no `nv84_xuc*`, `nvXX_fuc08*` or `vuc-*` file); nvkm and Mesa only request the file names. No reference tree says where a user gets the images. The nouveau project's VideoAcceleration wiki page (nouveau.freedesktop.org, "VideoAcceleration") says to extract them from NVIDIA's 325.15 Linux x86 driver with `extract_firmware.py` from the envytools firmware repository, or to install a distribution package. The files go in `/lib/firmware/nouveau`. That script is not in the reference trees, so which files it produces for which chip is not confirmed here |
| PBSP (VP2) | same | Xtensa image `nouveau/nv84_xuc103` | same |
| VP2 decoder kernels (user mode) | same | `nouveau/nv84_bsp-h264`, `nv84_vp-h264-1`, `nv84_vp-h264-2`, `nv84_vp-mpeg12` | Loaded by the user-mode driver into a buffer and pointed to by methods (13.3) |
| MSVLD, MSPDEC, MSPPP (VP3, VP4) | G98, MCP77/79, GT215-GT218, MCP89 | Falcon: `nouveau/nvXX_fuc084`, `_fuc085`, `_fuc086` (self-bootstrapping image), or `nvXX_fuc08Nd` + `nvXX_fuc08Nc` (data and code) | Same as the VP2 images (not in linux-firmware); XX = chipset in hex |
| VP3/VP4 decoder kernels (user mode) | same | `nouveau/vuc-vp3-{mpeg12,vc1,h264}-0` (G98, MCP77/79), `vuc-{mpeg12,vc1,h264}-0` (GT215+, MCP89) | loaded by the user-mode driver |
| SEC | G98, MCP77/79 | Falcon code and data built into the driver (nvkm `g98_sec` microcode) | open microcode shipped with nvkm |
| CE (PCE0) | GT215-GT218, MCP89 | Falcon code and data built into the driver (`gt215_ce` microcode, source `ce/fuc/com.fuc`) | open microcode; its method interface in 13.6 |
| PMU | GT215-GT218, MCP89 | Falcon code built into the driver (`pmu/fuc/gt215.fuc3`) | open microcode; see 15.3 |
| HWSQ scripts | all | Byte-code generated by the driver for clock changes | 15.2 |

### 8.1 Ctxprog encoding

The ctxprog is an array of 32-bit words uploaded to `0x400328`. PGRAPH runs it on every channel switch and on user save/load
requests. Encoding (bits 23:20 select the opcode group):

| Word | Instruction | Meaning |
|---|---|---|
| 0x00100000 \| (n << 16) \| ((reg - 0x400000) >> 2) | CTX | Transfer n (1..15) consecutive PGRAPH registers starting at reg between the registers and the context image at the current position. For n > 15, first emit LOAD_SR(n) then CTX with n = 0. |
| 0x00200000 \| v (v < 2^20) | LOAD_SR | Load the 20-bit scratch register (count, pointer or address operand of the next instruction). |
| 0x00400000 \| (mod << 18) \| (ip << 8) \| (0x80 if branch-on-clear) \| flag | BRA | Branch to word ip (bits 16:8) when the flag (bits 6:0) is set (or clear). mod (bits 19:18) 1 = call, 2 = return, 0 = jump. |
| 0x00500000 \| (0x80 if negated) \| flag | WAIT | Stall until a predicate is true. Without bit 7 the predicate is "the flag is 1"; bit 7 negates it ("the flag is 0") (envytools `envydis/ctx.c`). |
| 0x00700000 \| (0x80 if set) \| flag | SET | Set or clear a flag. |
| 0x00600004 | NEWCTX (command BIND_CTX_DMA) | Load the next channel's context pointer (the DMA object of its context image). |
| 0x00600005 | NEXT_TO_SWAP (command BIND_CHANNEL) | Copy the next channel (`0x400330`) into the swap register `0x400784`. |
| 0x00600006 | SET_CONTEXT_POINTER | Current position in the context image = scratch register (in words). The generator emits LOAD_SR(pos) + SET_CONTEXT_POINTER whenever it moves the position. |
| 0x00600007 | SET_XFER_POINTER | Transfer area base = scratch register (words; the hardware keeps bits 19:3, i.e. it ANDs with 0xffff8). |
| 0x00600008 | START_TIMER | Start the ctxprog timer (flag 0x4c reads 1 when it reaches zero). |
| 0x00600009 | ENABLE (command CLEAR_RESET) | Clear the unit-reset register `0x400040`, taking every PGRAPH unit out of reset. |
| 0x0060000a | HALT | Stop the program in place. |
| 0x0060000b | INTR | Raise the ctxprog interrupt to the host. |
| 0x0060000c | END | Stop the program and reset its position to 0. |
| 0x0060000d | NEXT_TO_CURRENT (command FINISH_CHSW) | Make the loaded channel current (next → current). |
| 0x009r_mmmm | DISABLE | OR mask m (bits 15:0) into unit-reset word r (bits 19:16) of `0x400040`; 0x0090ffff / 0x0091ffff (DISABLE1 / DISABLE2) put all units in reset so that ENABLE can bring them out cleanly. |
| 0x003xxxxx | load `$rb` | GT200: load the TPC selector (`0x400338`). |
| 0x00a0xxxx | LDSR | Copy the PGRAPH register at 0x400000 + ((bits 15:0) << 2) into flag word 3 (`0x400830`, flags 0x60-0x7f, the scratch flags that BRA/WAIT can then test) (envytools `envydis/ctx.c` `ldsr`; nvkm does not emit it). |
| 0x008000ff / 0x008800ff | XFER_1 / XFER_2 | Start the transfer of area 1 / area 2. Bit 19 selects the area (0 = main, 1 = the "mp" area), bits 7:0 the strand mask. |
| 0x00c000ff / 0x00c800ff | SEEK_1 / SEEK_2 | Move the transfer position of area 1 / area 2 inside every selected strand (bits 7:0) to the seek point in the scratch register (it lands in the STRAND address register bits 29:16). Bits 18:8 of the instruction are a start field (0 in every word nvkm emits). nvkm's own comment calls the unit of the seek offset unexplained. |

The commands in the 0x006000nn group can also be issued from the host by writing nn to `0x400320` (CTXCTL_CMD).

Flags:

The flag number is (word × 32) + bit; flag words 0-3 are the registers `0x400824`-`0x400830`. A state is the flag's bit value: BRA
branches when the flag equals 1, or equals 0 when bit 7 (branch-on-clear) is set; WAIT stalls until the flag equals 1, or equals 0
when bit 7 is set; SET writes 1 with bit 7 set and 0 without it. nvkm's listing names states rather than bit values ("wait NEWCTX,
BUSY" is `0x00500000 | 0x4a`, which waits until flag 0x4a reads 1, i.e. until the bind is done), which matches this. Names and
meanings from envytools `envydis/ctx.c` and `pgraph.xml`:

| Number | nvkm name | envytools meaning |
|---|---|---|
| 0x00 | SWAP_DIRECTION | 0 = load, 1 = save |
| 0x01 | UNK01 | Set by the program while a load or save is in progress |
| 0x03 | UNK03 | Context freeze (DISPATCH_DROP): PGRAPH ignores incoming methods while it is set |
| 0x05 | USER_SAVE | Software save request pending |
| 0x06 | USER_LOAD | Software load request pending |
| 0x09 | — | Software transfer request |
| 0x0b | UNK0B | Not described in envytools either (the program skips the load when it is set) |
| 0x0e | XFER_SWITCH | Transfers enabled |
| 0x1c | STATE | PM0: 0 stopped, 1 running |
| 0x1d-0x1f | UNK1D, — | PM1-PM3 (performance-monitor marker flags, also visible to PCOUNTER as CTXCTL.USER signals) |
| 0x20 | UNK20 | Flag word 1 bit 0, a general flag that is saved with the context |
| 0x40 | STATUS | 1 = PGRAPH idle (this and higher numbers are status inputs that can only be tested) |
| 0x44 | AUTO_SAVE | Hardware (PFIFO) save request pending |
| 0x45 | AUTO_LOAD | Hardware load request pending |
| 0x49 | — | Ctxprog error |
| 0x4a | NEWCTX | NEWCTX done (blinks briefly after BIND_CTX_DMA) |
| 0x4b | XFER | Transfer busy |
| 0x4c | — | Timer reached zero |
| 0x4d | ALWAYS | Always 1 |
| 0x4f | INTR | A PGRAPH interrupt is pending |

So nvkm's "wait X, S" stalls while flag X is in state S: "wait NEWCTX, BUSY" is `0x00500000 | 0x4a` (no bit 7: wait until the flag
reads 1), and "bra STATUS, BUSY, label" is a branch-on-clear of flag 0x40. A forward branch is emitted before its target is known; the generator patches the ip field once the
label is reached (a placeholder has bits 31:24 = 0xff, which must not remain in the uploaded program).

The program skeleton is the `generate` block of [NV50Tesla.Context.md](NV50Tesla.Context.md): on AUTO_SAVE or USER_SAVE it waits for
PGRAPH to go idle with no interrupt pending and sets SWAP_DIRECTION to save; on AUTO_LOAD it issues DISABLE1, DISABLE2, ENABLE,
NEXT_TO_SWAP; on load it issues NEWCTX, waits for it and skips the load entirely if UNK0B is set. In both directions it then runs the
register list (CTX instructions for the MMIO area) and the two transfer areas. After a save it branches back to the load check, so a
pending load of the next channel follows in the same run; after a load it sets UNK20, sets SWAP_DIRECTION to save, loads the last
transfer-area base (the start of area 1) into SET_XFER_POINTER, issues SEEK_1 with 4 and XFER_1 and waits on XFER: with the
direction now "save", this writes the strands of area 1 back out from seek point 4 immediately after loading them. nvkm's comment
says only that setting the direction to save there avoids a lockup. On exit it clears UNK01/UNK03/UNK1D (busy, freeze, PM1),
issues NEXT_TO_CURRENT unless a user save is pending, clears the user flags and XFER_SWITCH, sets STATE = stopped and ends. Before
the register list, the program sets UNK03 (freeze), so methods arriving during the switch are held off.

DISABLE1/2 followed by ENABLE resets every PGRAPH unit before a load (the DISABLE words set all bits of the unit-reset register and
ENABLE clears it), and SEEK sets the transfer start inside each strand, as described in the table. Still unknown (Open gaps): the
meaning of flag 0x0b, why the trailing save of area 1 is needed, and why nvkm leaves 0x400 words of padding after the image; a driver
reproduces the program as nvkm generates it.

### 8.2 Falcon firmware loading (VP3/VP4 engines, SEC, CE)

The falcon engines at `0x084000` (MSVLD), `0x085000` (MSPDEC), `0x086000` (MSPPP), `0x087000` (SEC) and `0x104000` (CE) are loaded
the same way. General falcon registers are in [Falcon.md](Falcon.md); the NV50-specific sequence:

1. Capabilities: on chips before GT215 (and on MCP77/79) the falcon is version 0 and only SEC (`0x087000`) is "secret" (level 1).
   On GT215 and later read `base + 0x12c`: bits 3:0 version, bits 5:4 secret level. Read `base + 0x108`: code limit = bits 8:0 << 8
   bytes, data limit = (bits 17:9) << 8 bytes (written as `(caps & 0x3fe00) >> 1`).
2. If secret and version < 4: wait (2 s) for the halt: version 0 polls `base + 0x008` bit 4; versions 1-3 poll `base + 0x180` bit 31
   clear. Then write `base + 0x004 = 0x10` to acknowledge.
3. Write `base + 0x014 = 0xffffffff` (disable all interrupts).
4. Load the image:
   - **Self-bootstrapping image** (one file): copy it into a 256-byte aligned VRAM buffer. Write `base + 0x618 = 0x04000000`,
     `base + 0x11c = 0`, `base + 0x110 = buffer >> 8`, `base + 0x114 = 0`, `base + 0x118 = 0x6610` (DMA the image in). The data segment
     is then zero-filled as below without data words.
   - **Code and data images**: they must fit the limits. Version < 3: write `base + 0xff8 = 0x00100000` and each code word to
     `base + 0xff4`; then `base + 0xff8 = 0` and each data word to `base + 0xff4`, then zeros up to the data limit. Version >= 3:
     write `base + 0x180 = 0x01000000`, then each code word to `base + 0x184`, writing `base + 0x188 = i >> 6` before every 64th
     word i; then `base + 0x1c0 = 0x01000000` and the data words to `base + 0x1c4`, then zeros up to data limit / 4 words.
5. Start: `base + 0x10c = 1` (block on FIFO), `base + 0x104 = 0` (entry point), `base + 0x100 = 2` (start), `base + 0x048 = 3`
   (accept FIFO methods and context switches).
6. Engine-specific registers after start, on G98 and later: MSVLD `0x084010 = 0xffd2`, `0x08401c = 0xfff2`; MSPDEC `0x085010 = 0xffd2`,
   `0x08501c = 0xfff2`; MSPPP `0x086010 = 0xffd2`, `0x08601c = 0xfff2`. `base + 0x010` is INTR_EN_SET: 0xffd2 enables falcon
   interrupt lines 1 (watchdog), 4 (halt), 6 and 7 (scratch, used by the microcode for method errors) and 8-15 (engine-specific),
   and does not enable 0 (periodic timer), 2 (FIFO data), 3 (channel switch) or 5 from the host (the microcode enables what it uses). `base + 0x01c` is INTR_ROUTING: bits 15:0
   are bit 0 and bits 31:16 bit 1 of a 2-bit destination per line (0 = falcon vector 0, 1 = PMC host line, 2 = falcon vector 1);
   0xfff2 sends lines 1 and 4-15 to the host and lines 0, 2 and 3 to the microcode's vector 0 (envytools `falcon/intr.rst`).
7. To stop: if the engine is enabled in `0x200`, clear bits 1:0 of `base + 0x048` and write `base + 0x014 = 0xffffffff`.

Firmware names tried in order: `nouveau/nvXX_fucYYY` (self-bootstrapping), then `nouveau/nvXX_fucYYYd` and `nvXX_fucYYYc`, where XX is
the chipset in two hex digits and YYY = base >> 12 in three hex digits (084, 085, 086). SEC and CE carry their microcode in the driver.

### 8.3 Xtensa firmware loading (VP2 PVP and PBSP)

PVP is at `0x00f000` and PBSP at `0x103000`. Let base be that address. The xtensa host interface is at `base + 0xc00` (envytools
`rnndb/vdec/vp2/xtensa.xml`, group g84_xtensa_common; the register names below are relative to it, e.g. `0xd28` = XTENSA + 0x128).

1. Load the file `nouveau/nv84_xucYYY` (YYY = base >> 12: `00f` for VP, `103` for BSP), at most 0x40000 bytes, into a 0x40000-byte VRAM
   buffer aligned to 0x1000.
2. Write `base + 0xd10 = 0x1fffffff`, `base + 0xd08 = 0x0fffffff`. These are XTENSA + 0x110 and + 0x108, which envytools does not
   name for the xtensa interface (the PBSP-specific map uses the same offsets in other blocks for MBRING positions); their meaning is
   not documented (Open gaps).
3. Write CG (`base + 0xd28`, clock gating, layout G80_CG): 0x9c544 (VP) or 0x90044 (BSP). G80_CG fields: bits 5:0 IDLE_TIMEOUT
   (the effective time is value + 1, or 0), bit 6 IDLE_TIMEOUT_ENABLE (gate the clock when idle), bits 19:16
   INTERFACE_REENABLE_TIME, 23:20 THROTTLE_DUTY_M1, 27:24 DELAY, bit 28 CLOCK_THROTTLE_ENABLE, bit 29 THROTTLE_MODE (0 auto, 1 manual),
   bit 30 INTERFACE_THROTTLE_ENABLE. Both values: idle timeout 4 with gating enabled, re-enable time 9; the VP value also sets bits 8,
   10, 14 and 15, which are in the undocumented range 15:7.
4. Write INTR (`base + 0xc20`) = 0x3f (clear) and INTR_EN (`base + 0xd84`) = 0x3f (enable). Bits: 2 X2H (the processor signalled
   the host), 3 VM_FAULT, 4 WATCHDOG, 5 LIMIT_FAULT (address beyond a region limit, address in `base + 0xd3c`).
5. Code region 12: XT_REGION_BASE[12] (`base + 0xcc0`) = buffer >> 8, XT_REGION_SETUP[12] (`base + 0xcc4`) = 0x1c, XT_REGION_LIMIT[12]
   (`base + 0xcc8`) = size >> 8. There are 16 regions at `base + 0xc30 + 0xc × r`; SETUP bits 3:0 DMA index, bit 4 mode (0 = through a
   DMA object, 1 = physical), bits 6:5 physical target (0 VRAM), bits 9:8 endian swap size (1, 2, 4, 8 bytes), bit 10 endian swap
   enable. 0x1c = physical VRAM.
6. Write SCRATCH_H2X (`base + 0xde0`) = the value of `PMC.BOOT_0` (a word the firmware reads; SCRATCH_X2H at `base + 0xddc` is the
   reverse direction).
7. Write XT_REGION_SETUP[15] (`base + 0xce8`) = 0xf (region 15 through DMA object slot 15), then again `base + 0xc20 = 0x3f` and
   `base + 0xd84 = 0x3f`.
8. The FIFO interface (FIFO_CTRL, `base + 0xd94`) is enabled later from the interrupt handler, once the firmware has booted:
   when `base + 0xd04` reads 0x10001, `base + 0xd0c` reads 0x200 (both undocumented status words), a channel is set in
   CHANNEL_CUR (`base + 0xc28`) and no interrupt is left pending, set FIFO_CTRL to 0x111 (VP: bit 0 UPARM_PULL_ENABLE, bit 4 unknown,
   bit 8 PFIFO_ACCESS) or 0x1111 (BSP: bit 0 UPARM_PULL_ENABLE, bits 4 and 8 unknown, bit 12 PFIFO_ACCESS; envytools `pvp2.xml` and `pbsp.xml`).
9. To stop: `base + 0xd84 = 0`, `base + 0xd94 = 0`.

Other xtensa host registers: UPARM_IDX/UPARM (`+0x00c`/`+0x010`), FIFO_MTHD/FIFO_DATA/FIFO_STATUS (`+0x014`-`+0x01c`, bit 0 = empty),
CHANNEL_CUR/CHANNEL_NEXT (`+0x028`/`+0x02c`), XT_INTR_TRIGGER (`+0x124`: bit 0 NMI, bit 1 H2X), XT_REG_ADDR/DATA (`+0x130`/`+0x134`),
XT_PC (`+0x138`), SCRATCH (`+0x148`, 5 words, stride 0xc), TIME_LOW/HIGH (`+0x18c`/`+0x190`). The processor itself is an Xtensa core
with windowed registers, 0x3000-byte instruction cache, 0x1000-byte write-back data cache, a 256 KiB XLMI window at 0xcffc0000 and
reset vector 0xc0000020 (envytools `vp2/xtensa.rst`).

## 9. Memory management

### 9.1 VRAM

- Discrete boards: size from `0x10020c` (7.2). Memory types DDR1, DDR2, DDR3, GDDR3, GDDR4, GDDR5 (GDDR5 on the GT215 family).
- IGPs (MCP77/78, MCP79/7A, MCP89): no dedicated memory; the BIOS reserves ("steals") a range of system RAM, base and size in
  `0x100e10` / `0x100e14`. Everything else treats it as VRAM, but PTEs pointing at it use aperture 3 and add the stolen base (9.2).
- Memory is split into partitions (ROPs), counted by `0x1540` bits 23:16. Addresses are interleaved across partitions by the memory
  controller; buffers with bank-swizzled kinds and non-swizzled kinds must not share a row block (the allocator keeps them apart;
  row-block size in 7.2 step 5).
- Reserve the first 256 KiB (VGA and VBIOS use) and the last 1 MiB (VBIOS scratch, display and the IGP poller) of VRAM.

### 9.2 Virtual memory

Every channel has a 40-bit virtual address space (1 TiB). The BAR apertures have their own address space.

**Page directory.** 2048 entries of 8 bytes (16 KiB), each covering 512 MiB. It lives inside the instance block that uses it: at
offset 0x1400 of the channel or BAR instance block on G80, at offset 0x200 on G84 and later (including MCP7x).

PDE (64 bits):

| Bits | Meaning |
|---|---|
| 1:0 | Presence and page size: 0 = no page table, 1 = 64 KiB pages, 2 = 16 KiB pages (GT215 and later only; envytools, not used by nvkm), 3 = 4 KiB pages |
| 3:2 | Page-table location: 0 = VRAM, 1 = invalid, 2 (0x8) = system memory snooped, 3 (0xc) = system memory not snooped |
| 4 | Unknown (envytools); written 0 |
| 6:5 | Page-table size, 4 KiB pages only: 0 = full (0x20000 entries, 1 MiB table, covering 512 MiB), 1 (0x20) = 0x8000 entries (256 KiB table, 128 MiB), 2 (0x40) = 0x4000 entries (128 KiB, 64 MiB), 3 (0x60) = 0x2000 entries (64 KiB, 32 MiB) |
| 39:12 | Page-table address (bits 39:12 of a 4 KiB-aligned address, stored in place) |

An unused PDE is written as 0xdeadcafe00000000 (present bits clear). 64 KiB-page and 16 KiB-page tables are always full: 8192 entries
(64 KiB) and 0x8000 entries respectively, covering 512 MiB.

PTE (64 bits):

| Bits | Meaning |
|---|---|
| 0 | Valid |
| 2:1 | Unknown (envytools); written 0 |
| 3 | Read only |
| 5:4 | Aperture: 0 = VRAM, 1 = invalid (envytools; the rnndb lists it as peer-to-peer, nvkm never uses it), 2 = system memory snooped, 3 = system memory not snooped, or stolen memory on IGPs |
| 6 | Supervisor only (only privileged clients may access) |
| 9:7 | log2 of the number of consecutive PTEs that form a contiguous block (0-7: 1 to 128 entries) |
| 39:12 | Physical address (page-aligned, stored in place; bits 13:12 ignored for 16 KiB pages and 15:12 for 64 KiB pages); on IGPs, stolen base + offset |
| 46:40 | Storage kind (memory type, 9.5) |
| 48:47 | Compression mode (0 none, 1 SINGLE, 2 DOUBLE; must be 0 unless the aperture is VRAM and the page is 64 KiB) |
| 60:49 | Compression tag address (12 bits) |
| 61 | Partition cycle: 0 = short, 1 = long (9.6) |
| 62 | Encrypted (G84 and later; content-protection path, not used by nvkm) |
| 63 | Unused |

Writing PTEs: group consecutive PTEs into the largest aligned power-of-two runs (up to 128) where the physical pages (and tags) are
contiguous and every other attribute is equal, and write the run length into bits 9:7. Every PTE of a run is identical: it holds
the address and tag of the *first* page of the run, and the hardware derives the others from the position inside the run (envytools
`g80-vm.rst`; nvkm `vmmnv50.c` writes the same value to all PTEs of a run). The virtual start of the run must be aligned to its
size; the physical start need not be. From one run to the next, the address advances by the run size and, for compressed
mappings, the tag by `comp` per 64 KiB page. Tags are allocated from a pool of `0x100320 + 1` tag cells; a cell is 0x200 hidden tag
bits, and every 64 KiB of compressed VRAM needs one cell in SINGLE mode and two in DOUBLE mode (envytools). The encryption flag
applies to system memory only: data is stored with a simple cipher.

### 9.3 TLB flush

After editing PTEs or PDEs that an engine may have cached, write `0x100c80 = (client << 16) | 1` (the VM engine number goes in
bits 19:16) and poll bit 0 clear (2 s). envytools warns that on G86 a PGRAPH TLB flush started while PGRAPH is running can lock the
chip up, which the idle wait below avoids.

| Client id | Engine |
|---|---|
| 0x0 | PGRAPH (see below) |
| 0x1 | PVP / PMSPDEC |
| 0x6 | BAR (BAR1 and BAR3 spaces) |
| 0x8 | PMPEG / PMSPPP |
| 0x9 | PBSP / PMSVLD |
| 0xa | PCRYPT / PSEC |
| 0xd | PCE0 |

The field takes the VM engine number, the same numbering as the "engine" of a fault (14.4); nvkm flushes only the engines listed.

PGRAPH needs more care on G84 and later (except MCP79/7A, where nvkm does a plain flush): PGRAPH must be idle while its TLB is
flushed.

1. Clear `0x400500` bit 0 (stop accepting methods).
2. Poll, up to 2 s, until no 3-bit field of `0x400380`, `0x400384` or `0x400388` equals 1. Field i of each register is one unit:
   - `0x400380`: VFETCH, CCACHE, PREGEOM, POSTGEOM, VATTR, STRMOUT, VCLIP.
   - `0x400384`: TPC_RAST, TPC_PROP, TPC_TEX, TPC_GEOM, TPC_MP.
   - `0x400388`: RATTR, APLANE, TRAST, CLIPID, ZCULL, ENG2D, RMASK, ROP.
3. Write `0x100c80 = 1` and poll bit 0 clear (2 s).
4. Set `0x400500` bit 0.

`0x400700` (PGRAPH_STATUS) bits for diagnostics: 0 BUSY, 1 DISPATCH, 6 M2MF, 8 CTXPROG, 9 VFETCH, 10 CCACHE_PREGEOM,
11 STRMOUT_VATTR_POSTGEOM, 12 VCLIP, 13 RATTR_APLANE, 14 TRAST, 15 CLIPID, 16 ZCULL, 17 ENG2D, 18 RMASK, 19 TPC_RAST, 20 TPC_PROP,
21 TPC_TEX, 22 TPC_GEOM, 23 TPC_MP, 24 ROP.

### 9.4 BAR1 and BAR3 setup

1. Allocate a 0x20000-byte BAR instance block in VRAM (through PRAMIN).
2. Inside it, put the page directory (16 KiB) at offset 0x1400 (G80) or 0x200 (G84+).
3. Both BAR address spaces use this one page directory; they do not overlap. BAR3 space: VM addresses 0x0100000000 up to
   0x0100000000 + BAR3 aperture size - 1. BAR1 space: 0 up to BAR1 aperture size - 1. Pre-allocate the BAR3 page tables so that mapping
   instance objects never needs memory.
4. Create two DMA objects (24 bytes each, in the BAR instance block) covering the two spaces: word 0 = 0x7fc00000 (target VM,
   access VM, kind VM, compression VM), word 1 = limit (last byte) low, word 2 = start low, word 3 = (limit bits 39:32) << 24 | (start bits
   39:32),
   words 4-5 = 0.
5. Write `0x1704 = instance >> 12`, then `0x1704 = 0x40000000 | instance >> 12`.
6. Write `0x170c = 0x80000000 | (BAR3 DMA object offset >> 4)`, `0x1708 = 0x80000000 | (BAR1 DMA object offset >> 4)`.
7. Write 0 to `0x1900 + i*4` for i = 0..7 (the "BAR1 remapper" of 5.2, left inactive).
8. Flush the BAR TLB (client 6).

### 9.5 Storage kinds

The PTE kind (7 bits) says how the memory is laid out and whether it may be compressed. The MMU accepts these kinds; using any other
value is invalid (nvkm rejects it):

| Kind class | Kinds |
|---|---|
| Pitch / not bank-swizzled | 0x00, 0x10-0x13, 0x20-0x26, 0x40-0x46, 0x54-0x56, 0x60-0x66, 0x68-0x6b, 0x70, 0x74, 0x78-0x79, 0x7c-0x7d |
| Bank-swizzled | 0x18-0x1b, 0x28-0x2e, 0x47-0x4d, 0x6c-0x6f, 0x72, 0x76, 0x7a-0x7b |
| Invalid | every other value up to 0x7f (0x7f itself means "use the kind of the DMA object" in DMA objects) |

The kinds Mesa picks for surfaces (the "memtype" also carries the compression mode in bits 8:7; clearing 0x180 gives the
uncompressed kind):

| Surface | Kind |
|---|---|
| Linear (pitch) | 0x00 |
| Colour, 8/16/32 bpp, tiled, no MSAA | 0x70 |
| Colour, 128 bpp | 0x74 |
| Colour, 64 bpp, MSAA | 0xfc (2x/4x), 0xfd (8x) as memtype, compression included |
| Colour, 32 bpp, MSAA | 0xf8 (2x/4x), 0xf9 (8x) as memtype |
| Scanout (displayable) | 0x7a |
| Z16 | 0x6c + MSAA index |
| S8Z24 | 0x18 + MSAA index |
| Z24S8 | 0x128 + MSAA index (memtype with compression bit) |
| Z32_FLOAT | 0x40 + MSAA index |
| Z32_FLOAT_S8X24 | 0x60 + MSAA index |

The MSAA index is log2 of the sample count (0 for 1x, 1 for 2x, 2 for 4x, 3 for 8x). Every kind these formulas produce is in nvkm's
list of valid kinds above, and each matches the kind envytools names for that format and sample count (table below). Compression
is available only for VRAM, 64 KiB pages, and only when tags are available.

Kind names (envytools `rnndb/memory/g80_vm.xml`, G80_STORAGE_TYPE). "LSR" ("large scale reordering") is the bank-swizzled variant
of the kind before it: memory inside a whole row block is reordered across banks; the plain kinds reorder only inside a 4 KiB page
("small scale reordering"). MS1/MS2/MS4/MS8 = samples; CS = coverage samples (CSAA):

| Kind | Name | Kind | Name |
|---|---|---|---|
| 0x00 | PITCH (linear, no reordering) | 0x54-0x56 | Z24_X8_S8_C8_X16 MS4_CS4 / MS4_CS12 / MS8_CS8 |
| 0x10-0x13 | S8_Z24 MS1, MS2, MS4, MS8 | 0x60-0x63 | Z32_S8_X24 MS1-MS8 |
| 0x18-0x1b | S8_Z24_LSR MS1-MS8 | 0x64-0x66 | Z32_S8_C8_X16 MS4_CS4 / MS4_CS12 / MS8_CS8 |
| 0x20-0x23 | Z24_S8 MS1-MS8 | 0x68-0x6b | Z16 MS1-MS8 (envytools: GT200 and later) |
| 0x24-0x26 | Z24_C8 MS4_CS4 / MS4_CS12 / MS8_CS8 | 0x6c-0x6f | Z16_LSR MS1-MS8 (envytools: GT200 and later) |
| 0x28-0x2e | the LSR versions of 0x20-0x26 | 0x70 | BLOCKLINEAR (colour) |
| 0x40-0x43 | Z32 MS1-MS8 | 0x72 | BLOCKLINEAR_LSR |
| 0x44-0x46 | BLOCKLINEAR_24, _MS4, _MS8 (GT200+) | 0x74 | BLOCKLINEAR_128 (16-byte elements) |
| 0x47-0x4a | Z32_LSR MS1-MS8 | 0x76 | BLOCKLINEAR_128_LSR |
| 0x4b-0x4d | BLOCKLINEAR_24 LSR versions (GT200+) | 0x78, 0x79 | BLOCKLINEAR_32 MS4, MS8 |
| | | 0x7a, 0x7b | BLOCKLINEAR_32_LSR MS4, MS8 |
| | | 0x7c, 0x7d | BLOCKLINEAR_64 MS4, MS8 |
| | | 0x7e | BLOCKLINEAR_128_MS4 (named by envytools only; nvkm's kind table rejects 0x7e, so mainline never maps it) |
| | | 0x7f | USEVM (in DMA objects: take the kind from the PTE) |

envytools also marks 0x44-0x46 and 0x4b-0x4d (BLOCKLINEAR_24) as GT200 and later, while nvkm's table accepts them on every chip; no
mainline user-space path creates them. Sources disagree on the Z16 kinds: envytools marks 0x68-0x6f as GT200 and later, while nvkm accepts them on every chip of the family
and Mesa uses 0x6c + index for Z16 on every chip. Whether a G80-G98 texture unit or ROP honours them is a hardware question (Open
gaps). The kind is enforced only by the texture units and the ROPs; other engines access the memory through the VM without checking
it. On G80, block-linear surfaces in system memory must use kind 0 (and then cannot be rendered to with the 2D or 3D engine); G84 and
later accept non-zero kinds in system memory (envytools `g80-surface.rst`).

### 9.6 Tiling (block linear)

A tiled surface is a grid of tiles. Each tile is 64 bytes wide; its height and depth come from the tile mode:

- Tile mode bits 7:4: height = 4 << n rows (n = 0..5: 4, 8, 16, 32, 64, 128 rows). Mesa picks n from the level's height in blocks
  ny: n = 4 if ny > 32, 3 if > 16, 2 if > 8, 1 if > 4, else 0 (written as tile_mode 0x40, 0x30, 0x20, 0x10, 0x00; Mesa doubles ny
  and compares the result against 64, 32, 16 and 8, which is the same rule). For 3D textures the height code is capped at 0x20.
- Tile mode bits 11:8: depth = 1 << n slices (0..5), used only for 3D textures. Mesa uses n = 5 if depth > 16 and the height code is
  below 0x20, else 4 if depth > 8, 3 if > 4, 2 if > 2, 1 if > 1.
- Tile size = 64 × height × depth bytes (at least 256 bytes).
- Pitch is aligned to 64 bytes. Level size = pitch × align(rows, tile height) × align(depth, tile depth).
- Layer stride of arrays: the sum of all level sizes, aligned to the size of the level-0 tile.
- The position of a byte (x bytes, y rows, z slices) inside the surface:
  `tile_x = x / 64`, `tile_y = y / th`, `tile_z = z / td`;
  `tiles_per_row = pitch / 64`, `tiles_per_slice = tiles_per_row × align(height, th) / th`;
  offset = ((tile_z × tiles_per_slice + tile_y × tiles_per_row + tile_x) × tile_size) + offset inside the tile, where the offset
  inside the tile is `(z % td) × 64 × th + (y % th) × 64 + (x % 64)` at the level of 64-byte tile rows. Mesa's z-slice offset of a
  3D level uses the same order: `(z % td) × (64 × th) + (z / td) × align(rows, th) × pitch × td`.
- Inside a tile the data is made of GOBs (groups of bytes): on this family a GOB is 64 bytes wide and 4 rows high (256 bytes), and
  a tile ("block" in envytools) is 2^bw × 2^bh × 2^bd GOBs, with bh and bd the tile-mode fields above and bw = 0 on every surface
  nvkm and Mesa create (render targets allow bw 0 or 1, textures 0-5; TIC word 2 bits 21:19 hold it and the texture unit ignores
  it). GOBs are stored in x, then y, then z order inside the block, blocks in x, then y, then z order inside the surface, and the
  bytes inside a GOB are plain row-major: offset = x + 64 × y. That is exactly the formula above at 64-byte row granularity
  (envytools `g80-surface.rst`).
- Auto-sizing (envytools `g80-surface.rst`): some binding points, the texture unit among them, shrink each block dimension of the
  surface they are given while half of it would still cover the whole surface in that dimension (block height n is reduced while
  4 << (n - 1) rows ≥ the level's height; the same with 64-byte columns and slices). This is why one TIC tile-mode field works for
  every mip level: small levels are laid out with the smaller blocks Mesa also computes per level (the rule above gives the same
  result). A surface whose block is at least twice its size in a dimension is therefore read with a different layout at such
  binding points; do not create one. Which binding points other than the texture unit auto-size is not listed by envytools.
- Under that view, the memory controller applies a further kind-dependent reordering (bank and partition swizzle, "LSR" kinds over
  whole row blocks). The VM undoes it for any access made with the right kind, so a CPU mapping through BAR1 with the surface's
  kind, or any engine using the kind, sees the GOB layout above. A CPU mapping without the kind (kind 0, or system memory) sees the
  raw reordered bytes, whose layout is only partly documented (partition interleave: envytools `g80-vram.rst`; bank and
  intra-GOB reordering: unknown, Open gaps). So: map tiled VRAM through BAR1 with its kind and apply the GOB formula in software, or
  copy with the 2D engine, M2MF or the copy engine. The copy engine microcode computes tile offsets with the same formula.
- Partition interleave (envytools `g80-vram.rst`, needed only to interpret raw VRAM): consecutive 256-byte units (short partition
  cycle) or 1 KiB units (long cycle, PTE bit 61) go to successive partitions, with an adjustment of the partition index for 3 and
  6 partitions (`0x100250` REORDER_TIMES3); on GT215 a subpartition bit is taken from the address according to `0x100268`.
- Linear surfaces (Mesa allows them only for single-level, single-layer, non-MSAA colour surfaces): pitch aligned to 64 bytes (the
  caller's pitch alignment); the allocation is pitch × next power of two of max(height, 8) rows, because the texture unit prefetches
  as generously as for a tiled surface (Mesa's reason). How far the texture unit actually reads past a linear surface is not
  documented anywhere (Open gaps).
- Video surfaces (decoder output): tile mode 0x20 (32-row tiles) regardless of size, pitch aligned to 64 bytes, height aligned to
  16 rows; array layers are spaced by the size aligned to one 0x20-mode tile (8 KiB).

MSAA surfaces are stored as a larger surface: 2x = 2 × 1 samples (ms_x 1, ms_y 0, in log2), 4x = 2 × 2, 8x = 4 × 2; width and
height are multiplied by those factors.

## 10. Command submission

### 10.1 Model

Work reaches the engines through channels. There are 128 channel ids; ids 0 and 127 are reserved (nvkm never allocates them), so
126 are usable. Each channel has:

- An **instance block** in VRAM (64 KiB, 4 KiB aligned) that holds the channel's RAMFC (FIFO state), the engine context pointers,
  the page directory of its address space, its RAMHT (object hash table), and its DMA objects.
- A **pushbuffer** in the channel's virtual address space and an **indirect buffer** (IB) ring of 8-byte entries that point into it.
- A **USERD** page at BAR0 `0xc00000 + id × 0x2000` with the PUT and GET pointers.
- A **context image** for each engine it uses (PGRAPH, video engines, copy engine).

PFIFO fetches IB entries, then the pushbuffer segments they point at, decodes method headers, looks objects up in RAMHT, and passes
methods to the engine that owns the subchannel's object. A runlist in VRAM lists the channels to schedule.

### 10.2 PFIFO initialisation

1. Reset PFIFO: clear bit 8 of `0x200`, then set it.
2. Write `0x250c = 0x6f3cfc34`.
3. Write `0x2044 = 0x01003fff`.
4. Write `0x2100 = 0xffffffff` (clear interrupts), `0x2140 = 0xbfffffff` (enable all except the non-stall interrupt).
5. Write 0 to `0x2600 + i × 4` for i = 0..127.
6. Submit an empty runlist (10.5).
7. Write `0x3200 = 1` (CACHE1 push on), `0x3250 = 1` (puller on), `0x2500 = 1` (channel switching on).

### 10.3 Channel creation

1. Allocate the 0x10000-byte instance block. Sub-objects are carved out of it from offset 0 upward, in the order of the column for
   the chip (the order differs between G80 and G84+):

   | Order | G80 | G84 and later |
   |---|---|---|
   | 1 | RAMFC: 0x200 bytes, aligned 0x1000 (offset 0x0000) | Engine context pointers: 0x200 bytes (offset 0x0000) |
   | 2 | Engine context pointers: 0x1200 bytes (offset 0x0200) | Page directory: 0x4000 bytes (offset 0x0200) |
   | 3 | Page directory: 0x4000 bytes (offset 0x1400) | CACHE (method cache save area): 0x1000 bytes, aligned 0x400 (offset 0x4400) |
   | 4 | RAMHT: 0x8000 bytes (4096 entries of 8 bytes), aligned 16 (offset 0x5400) | RAMFC: 0x100 bytes, aligned 0x100 (offset 0x5400) |
   | 5 | — | RAMHT: 0x8000 bytes, aligned 16 (offset 0x5500) |

   (Offsets assume nothing else was carved first; DMA objects created later follow the RAMHT.)

   The page directory offset is fixed (the hardware finds it at 0x1400 / 0x200 of the instance block). The others are found through
   pointers, so their placement is free within the block.
2. Create the pushbuffer DMA object (24 bytes, 10.6) in the instance block; on chips with a VM it is a VM-target object covering
   the whole address space.
3. Write RAMFC (offsets in bytes; everything not listed is 0):

   | Offset | Value |
   |---|---|
   | 0x3c | 0x403f6078 (the DMA_FETCH layout of `0x3324`: trigger field 15, size field 3, 63 outstanding requests, bit 30 = IB mode) |
   | 0x44 | 0x01003fff |
   | 0x48 | pushbuffer DMA object offset in the instance block >> 4 |
   | 0x50 | IB ring virtual address, bits 31:0 |
   | 0x54 | IB ring virtual address bits 39:32, \| (log2(IB size in bytes / 8) << 16) |
   | 0x60 | 0x7fffffff |
   | 0x78 | 0 |
   | 0x7c | 0x30000000 \| 0xfff. nvkm's name for the low bits is an engine mask; the value has the layout of the PFIFO SLI register (`0x2058`, envytools: bits 11:0 device mask, bit 28 active, bit 29 enable), so it reads as "SLI enabled and active for all 12 devices", which makes every method reach the single GPU (the SLI-conditional command of the pushbuffer selects by this mask) |
   | 0x80 | ((log2(RAMHT entries) - 9) << 27) \| (4 << 24) \| (RAMHT offset in the instance block >> 4) |
   | 0x88 (G84+) | CACHE address >> 10 |
   | 0x98 (G84+) | instance block address >> 12 |

   4 << 24 in word 0x80 selects a full search of the hash table (named SEARCH_FULL in nvkm).
4. Bind: write `0x2600 + id × 4` = RAMFC address >> 12 (G80) or >> 8 (G84+). Start: set bit 31 of the same register. Add the
   channel to the runlist and resubmit it.
5. Initialise USERD (10.4) so that PUT = GET = 0 and IB PUT = IB GET = 0.
6. Bind objects into RAMHT (10.7) and engine contexts into the context pointer table (10.8) as the channel first uses each engine.

Channel destruction: remove it from the runlist and resubmit; kick its contexts out of every engine (10.8); clear bit 31 of
`0x2600 + id × 4`, then write 0 to unbind.

### 10.4 Pushbuffer, IB and USERD

USERD fields (BAR0 `0xc00000 + id × 0x2000`, byte offsets):

| Offset | Name | Meaning |
|---|---|---|
| 0x40 | PUT | DMA-mode PUT, low 32 bits (not used in IB mode) |
| 0x44 | GET | DMA-mode GET (read only) |
| 0x48 | REF | Reference counter, set by the REF_CNT method (0x0050) once the channel's earlier work has finished (read only) |
| 0x4c | PUT_HIGH | DMA-mode PUT bits 39:32 (not used in IB mode) |
| 0x54 | CGET | NV40-style subroutine return position (DMA mode) |
| 0x60 | GET_HIGH | DMA GET bits 39:32 |
| 0x58 / 0x5c | MGET (nvkm: TOP_LEVEL_GET) | Low / high word of the position reached in the *main* pushbuffer (segments whose IB entry has bit 9 clear); bit 31 of the high word = valid, bits 7:0 = address bits 39:32 |
| 0x88 | IB_GET | Index of the next IB entry the GPU fetches (read only) |
| 0x8c | IB_PUT | Index of the next free IB entry; the CPU writes it to submit |

IB entry (8 bytes, little-endian):

| Word | Bits | Meaning |
|---|---|---|
| 0 | 31:2 | Segment address bits 31:2 (4-byte aligned) |
| 1 | 7:0 | Segment address bits 39:32 |
| 1 | 8 | Unknown (envytools); written 0 |
| 1 | 9 | NOT_MAIN: the segment is not part of the main command ring. Only segments with this bit clear update MGET (USERD 0x58/0x5c) as they are read, so MGET tracks the position in the main ring while the IB also points at other buffers (envytools `fifo/dma-pusher.rst`). nvkm clears it for its own ring and sets it for the buffers user space submits. |
| 1 | 30:10 | Segment length in 32-bit words |
| 1 | 31 | No prefetch: the segment may be modified by the GPU itself, do not prefetch. Sources disagree: envytools `fifo/dma-pusher.rst` names it NO_PREFETCH ("probably"), while envytools `rnndb/fifo/g80_pfifo.xml` (IB_ENTRY) lets SIZE run to bit 31 before GF100 and gives NO_PREFETCH only to GF100+. Mainline nvkm (`nvif/chan506f.c`) sets bit 31 for no-prefetch submissions on NV50 as well; user space never sends a segment of 2^20 words or more, so the two readings only differ for that flag |

An IB entry with length 0 raises a DMA_PUSHER interrupt of type IB_EMPTY.

nouveau uses an IB ring of 0x2000 bytes (1024 entries, of which 1023 are usable so that PUT never catches GET).

Submission: write the commands into the pushbuffer, write the IB entry at index PUT, make the writes visible (write barrier; for
write-combined BAR1 mappings, a read back), then write the new PUT to USERD 0x8c. The GPU reports progress through IB_GET; a fence
(10.9) tells when the work has finished executing, not only fetched.

Method header words inside a segment:

| Pattern | Meaning |
|---|---|
| `(count << 18) \| (subc << 13) \| method` | Increasing: the next count data words go to method, method + 4, ... (count 1..2047; bit 30:29 = 0). |
| `0x40000000 \| (count << 18) \| (subc << 13) \| method` | Non-increasing: all count words go to the same method (used for data uploads such as SIFC, CB_DATA, index arrays). |
| `0x00030000 \| (subc << 13) \| method`, followed by a count word | Long non-increasing (IB mode only): bits 31:16 = 0x0003 and bits 1:0 = 0 identify it; the low 24 bits of the next word are the count, so more than 2047 words can go to one method. Mesa uses it for index-buffer uploads (envytools `fifo/dma-pusher.rst` describes the form). |
| `0x20000000 \| address` | Old-style jump (DMA mode only). |
| `(address & 0x1ffffffc) \| 1` | Jump to address (bits 28:2) (DMA mode only). |

subc is 0-7, method is the byte offset 0x0000-0x1ffc. Method 0x0000 on a subchannel binds the object whose RAMHT handle is the data.

### 10.5 Runlist

The runlist is an array of 4-byte entries in VRAM, each holding a channel id (bits 6:0). Submit:

1. Write the entries of all started channels into a buffer. Keep two buffers and alternate between them, so the buffer the hardware
   is reading is never rewritten.
2. Write `0x32f4 = buffer address >> 12`.
3. Write `0x32ec = entry count`.
4. Bit 8 of `0x32ec` stays set while the update is pending; wait for it to clear (nvkm polls it for up to the channel timeout,
   and also runs its channel-recovery check while waiting).

### 10.6 DMA objects (ctxdma)

24 bytes, 16-byte aligned, in the channel instance block (or the BAR instance block):

| Word | Meaning |
|---|---|
| 0 | comp << 29 \| kind << 22 \| priv << 20 \| access \| target \| class |
| 1 | Limit (address of the last byte) bits 31:0 |
| 2 | Start bits 31:0 |
| 3 | (limit bits 39:32) << 24 \| (start bits 39:32) |
| 4 | 0 |
| 5 | part << 16 |

Fields:

| Field | Values |
|---|---|
| class (bits 15:0) | 0x0002 DMA_FROM_MEMORY, 0x0003 DMA_TO_MEMORY, 0x003d DMA_IN_MEMORY |
| target (bits 17:16) | 0 = through the channel VM (start/limit are virtual), 1 = VRAM physical, 2 = system memory (PCI) snooped, 3 = system memory not snooped |
| access (bits 19:18) | 0 = as the VM says, 1 (0x40000) = read only, 2 (0x80000) = read/write |
| priv (bits 21:20) | 0 = as the VM says, 1 = user, 2 = system (privileged) |
| kind (bits 28:22) | 0 = pitch, 0x7f = use the PTE kind |
| comp (bits 30:29) | 0 = none, 1 or 2 = compression mode, 3 = use the PTE |
| part (word 5, bits 17:16) | 0 = as the VM says, 1 = 256-byte partition interleave, 2 = 1 KiB interleave |

Default for a physical target: priv user, part 256 bytes, comp none, kind pitch. For a VM target: all "use the VM" values
(word 0 = 0x7fc00000 | class with access 0).

### 10.7 RAMHT

The hash table maps a 32-bit handle to an object. Entries are 8 bytes: word 0 = handle, word 1 = context.

- Context = (engine id << 20) \| (object offset in the channel instance block >> 4). Engine ids (envytools `g80_pfifo.xml`):
  0 = software (also used for DMA objects), 1 = PGRAPH, 2 = PMPEG (G80-G96, GT200) / MSPPP (G98, MCP77+), 3 = PME (G80 only; unused
  on G84-GT200) / PCE0 (GT215+), 4 = PVP1 (G80) / PVP2 (G84-G96, GT200) / MSPDEC (G98, MCP77+), 5 = PCIPHER (G84-G96, GT200) / PSEC
  (G98, MCP77, MCP79) / unused (GT215-GT218) / PVCOMP (MCP89; envytools only, nvkm creates no object for it), 6 = PBSP (G84-G96, GT200) / MSVLD (G98, MCP77+). nvkm's G84 engine list names id 3
  "ME", but no chip of the family instantiates such an engine, which agrees with envytools.
- Hash for a table of 2^bits entries: h = 0; while handle != 0 { h ^= handle & (2^bits - 1); handle >>= bits }. On NV50 every
  channel has its own table, so the channel id term (h ^= chid << (bits - 4)) is 0.
- Insert at h; if the slot is used, probe h + 1, h + 2, ... wrapping at the end, until a free slot is found (a full table is an error).
- Delete by zeroing both words.

Graphics object instance (16 bytes, 16-byte aligned): word 0 = class number, words 1-3 = 0. The same format is used for the PMPEG and
PCIPHER objects. For falcon and xtensa engine objects nvkm writes no instance: the RAMHT entry names the engine, and its
instance field holds the dummy offset 0x40 >> 4. nvkm's `core/ramht.c` uses that value for every object without an instance, on
every chip of the family, and its comment says only that the field must be non-zero for G8x-era PFIFO. In the documented PFIFO
puller model (envytools `fifo/puller.rst`) the instance field is passed to the engine with the object bind and is not read by
PFIFO, so the engine's microcode decides whether it is used; the VP2, VP3 and PCIPHER microcode is driven only by methods (13.3-13.5)
and works with the dummy value.

Software objects (engine 0): methods on a subchannel whose object belongs to engine 0 are not executed by hardware. PFIFO stops with a
CACHE_ERROR interrupt and the driver emulates them (14.2). The NV50 software class (nvkm "NVSW") has:

| Method | Meaning |
|---|---|
| 0x018c | DMA object handle for the vblank semaphore |
| 0x0400 | Semaphore offset inside it |
| 0x0404 | Release value |
| 0x0408 | Arm: on the next vblank of head n (data), release the semaphore |

The release is done by the CPU: write `0x1704` = channel instance >> 12, `0x1710 = 0x80000000 | DMA object` (handle offset), flush the
BAR, then write the offset and value to `0x1570`/`0x1574` (G80) or `0x060010`/`0x060014` (G84+).

### 10.8 Engine context pointers

For every engine the channel uses, write six words at the engine's slot of the context pointer table:

| Engine | G80 slot | G84+ slot |
|---|---|---|
| PGRAPH | 0x00 | 0x20 |
| PVP / MSPDEC | — | 0x40 |
| PMPEG / MSPPP | 0x60 | 0x60 |
| PBSP / MSVLD | — | 0x80 |
| PCRYPT / SEC | — | 0xa0 |
| PCE0 | — | 0xc0 |

Words: 0 = 0x00190000 (valid flags), 1 = limit (last byte) bits 31:0, 2 = start bits 31:0, 3 = (limit bits 39:32) << 24 \| start
bits 39:32, 4 = 0, 5 = 0. Start and limit are the VRAM address of the engine's context image. (nvkm writes `start bits 31:0` into
word 3 instead of bits 39:32; that only works because the context images live below 4 GiB. Use bits 39:32.)

Context image sizes: PGRAPH = generator output (typically tens of KiB, depending on the chip and units); PMPEG = 512 bytes with
word 0x70 = 0x00801ec1 and word 0x7c = 0x0000037c; PCRYPT, the falcon engines and the copy engine = 256 bytes, zero-filled; the xtensa
engines (PVP, PBSP) = 0x10000 bytes, zero-filled.

To detach a context (channel teardown or engine reset), first make the engines write back the channel's context, then clear the six
words (flags, start and limit all 0):

1. G80: set `0xb860` bit 0 (remember the old value), so that every connected engine answers the context-switch request (without it
   PFIFO can hang waiting for an engine). G84+: replace bits 5:0 of `0x2520` with `1 << (engine id - 1)` (remember the old value),
   which limits the request to that one engine.
2. Write `0x32fc = instance >> 12` and poll until `0x32fc` no longer reads 0xffffffff (2 s; a timeout is reported but not fatal).
3. Restore `0xb860` / `0x2520`.
4. Write the six zero words.

### 10.9 Synchronisation

- **Semaphores (G84+, channel methods 0x10-0x1c).** Write the 40-bit virtual address with SEMAPHORE_ADDRESS_HIGH/LOW, the payload
  with SEMAPHORE_SEQUENCE, then SEMAPHORE_TRIGGER: 1 = wait until memory == payload, 4 = wait until memory >= payload (unsigned),
  2 = write the payload. Used for fences between channels and with the CPU.
- **G80 semaphores** (methods 0x60-0x6c): a DMA object, an offset inside it, then ACQUIRE (wait for equal) or RELEASE (write).
- **Notifiers.** PGRAPH NOTIFY (0x104) before a method makes the engine write a 16-byte notification to the object's DMA_NOTIFY
  buffer when that method completes; with value 1 it also raises the NOTIFY interrupt.
- **Queries as fences.** The 3D class can write a sequence number when everything before has finished: QUERY_ADDRESS_HIGH/LOW, then
  QUERY_SEQUENCE = n, then QUERY_GET with a "write when finished" mode (11.8).
- **Non-stall interrupt.** Method 0x20 raises PFIFO interrupt bit 30 without stopping the channel; enable it in `0x2140` bit 30 only
  while someone waits.
- **Write-cache flush** (method 0x24) before releasing a semaphore that guards data written by an engine.

### 10.10 Pausing PFIFO

To change channel state safely (for example while editing RAMFC of an idle channel):

1. `0x2500 = 0` (stop channel switches).
2. Clear `0x3250` bit 0 (stop the puller).
3. Poll `0x3250` until bit 12 (HASH_BUSY) is clear (2 s).
4. If bit 4 (HASH_FAILED) is set, write `0x2100 = 1` (acknowledge the cache error).
5. `0x3258 = 0`.

Resume: `0x3250` bit 0 = 1, `0x2500 = 1`.

## 11. Rendering and compute state

The method tables are in [NV50Tesla.Methods.md](NV50Tesla.Methods.md) and the formats in [NV50Tesla.Formats.md](NV50Tesla.Formats.md).
This section explains how the pieces fit together. Mesa's NV50 driver is the reference for every sequence.

### 11.1 Render targets

1. `RT_CONTROL = count | (map << 4)`, where map holds a 3-bit render-target index for each colour output (Mesa uses the identity map
   076543210 in octal).
2. For each render target i: `RT_ADDRESS_HIGH(i)`, `RT_ADDRESS_LOW(i)`, `RT_FORMAT(i)` (a SURFACE_FORMAT value),
   `RT_TILE_MODE(i)` (the tile mode of the level, 9.6), `RT_LAYER_STRIDE(i)` = layer stride >> 2.
3. `RT_HORIZ(i)` = width in pixels, with bit 31 (LINEAR) set and the pitch in bytes for linear surfaces; `RT_VERT(i)` = height.
4. `RT_ARRAY_MODE` = number of layers (bits 15:0) with MODE (bit 16) = 0 for 2D arrays, 1 when the layers are slices of a 3D texture.
5. Depth: `ZETA_ADDRESS_HIGH/LOW`, `ZETA_FORMAT`, `ZETA_TILE_MODE`, `ZETA_LAYER_STRIDE` (>> 2), `ZETA_ENABLE = 1`, then
   `ZETA_HORIZ`, `ZETA_VERT` and `ZETA_ARRAY_MODE` = layers (bits 15:0) | bit 16. Mesa sets bit 16 when the depth resource is a 3D
   texture or the view has a single layer, and its clear path always sets it with one layer (`nv50_state_validate.c`,
   `nv50_surface.c`). Both envytools and Mesa name the bit only UNK; it sits where RT_ARRAY_MODE keeps its 3D-slices MODE bit, but
   no source says they mean the same (Open gaps). Follow Mesa's rule.
6. `MULTISAMPLE_MODE` = the MS mode of the surfaces; all render targets must share it.
7. `VIEWPORT_HORIZ/VERT`, `SCISSOR_HORIZ/VERT` and `SCREEN_SCISSOR` as needed.

Constraints reported as DATA_ERROR (14.3): a linear render target cannot be combined with a depth buffer (RT_LINEAR_WITH_ZETA) or
with MSAA (RT_LINEAR_WITH_MSAA); all render targets must have the same type (RT_TYPES_MISMATCH); 128-bit formats cannot be used
with 8x MSAA (RT_BPP128_WITH_MS8).

### 11.2 Shaders

- Programs are uploaded into the stage's code segment (7.5 step 6) at a 0x40-aligned offset, usually through the 2D class SIFC path
  (11.7), then `CODE_CB_FLUSH = 0` makes the GPU drop stale code.
- Vertex program: `VP_ADDRESS` (segment base), `VP_START_ID` (offset in the segment), `VP_ATTR_EN(0..1)` (enabled input
  attributes), `VP_REG_ALLOC_RESULT`, `VP_REG_ALLOC_TEMP`, `VP_RESULT_MAP_SIZE` and `VP_RESULT_MAP(i)` (output linking).
- Fragment program: `FP_START_ID`, `FP_REG_ALLOC_TEMP`, `FP_RESULT_COUNT`, `FP_CONTROL` (export depth, kill, multiple colour
  outputs), `FP_INTERPOLANT_CTRL`, `FP_MULTISAMPLE` (8597+).
- Geometry program (optional): `GP_ENABLE`, `GP_START_ID`, `GP_REG_ALLOC_TEMP`, `GP_REG_ALLOC_RESULT`, `GP_OUTPUT_PRIMITIVE_TYPE`,
  `GP_VERTEX_OUTPUT_COUNT`, `GP_RESULT_MAP*`.
- Constant buffers: see 7.5 step 8.
- The instruction encoding is in [ShaderIsa.md](ShaderIsa.md) (NV50 "tesla" ISA, 32-bit and 64-bit instructions).

### 11.3 Textures and samplers

1. Write the 32-byte TIC entry (image description) and TSC entry (sampler) into the TIC and TSC tables (7.5 step 9). The CPU can
   write them through a mapping, or the GPU through SIFC: Mesa uses the 2D class with DST_FORMAT = R8_UNORM, linear, pitch 262144,
   width 65536, height 1, and pushes the 32 bytes as pixel data at x = table offset.
2. After changing entries in use, send `TIC_FLUSH = 0` / `TSC_FLUSH = 0` (optionally with an entry index and the SPECIFIC bit) and
   `TEX_CACHE_CTL = 0x20` to invalidate the texture cache. Bits 5:4 are the only documented field (envytools `g80_3d.xml` method
   0x1338 and `g80_compute.xml` method 0x03d0): it accepts 0-2, and 2 (the value 0x20) flushes the texture caches; 0 and 1 are not
   described. Mesa sends
   it after SERIALIZE when a texture was written by the GPU, from both the 3D and the compute class.
3. Bind: `BIND_TIC(stage) = (tic index << 9) | (texture slot << 1) | 1`; `BIND_TSC(stage) = (tsc index << 12) | (sampler slot << 4)
   | 1`. Unbind with VALID = 0.

TIC entry as Mesa builds it for a tiled 2D texture (layout in [NV50Tesla.Formats.md](NV50Tesla.Formats.md)):

| Word | Contents |
|---|---|
| 0 | Component sizes, data types and the X/Y/Z/W swizzle sources |
| 1 | Address bits 31:0 |
| 2 | Address bits 39:32 \| TEXTURE_TYPE \| GOBS_PER_BLOCK_HEIGHT and DEPTH from the tile mode (tile bits 7:4 go to 24:22, bits 11:8 to 27:25) \| bit 12 (LOD_ANISO_QUALITY_2) \| BORDER_SOURCE_COLOR \| SRGB \| NORMALIZED_COORDS |
| 3 | 0x00300000: bit 20 LOD_ANISO_QUALITY and bit 21 LOD_ISO_QUALITY set to HIGH (use four vectors for the LOD computation). Instead of that, 0x20000000 for the view Mesa's blitter uses to filter-resolve an 8-sample surface: bit 29 USE_HEADER_OPT_CONTROL alone, which makes the sampler take MAX_ANISOTROPY, MIP_LOD_BIAS and TRILIN_OPT from word 6 of this header instead of from the TSC entry (envytools `g80_texture.xml`), so the word-6 values below apply |
| 4 | Bit 31 always set (named USE_TEXTURE_HEADER_V2 on G84+; Mesa sets it on G80 too) \| width (for MSAA: width << ms_x) |
| 5 | (Height << ms_y) & 0xffff \| depth << 16 \| last mip level << 28. On G84+ the last level of the whole resource; on G80 the last level of the view. Cleared for unnormalised-coordinate views of mipmapped resources |
| 6 | 0x03000000: ANISO_FINE_SPREAD_FUNC (bits 24:23) = 2 TWO and ANISO_COARSE_SPREAD_FUNC (bits 26:25) = 1 ONE, everything else 0. When ms_x > 1: 0x88000000 = MAX_ANISOTROPY (bits 29:27) = 1 (2:1) and ANISO_FINE_SPREAD_MODIFIER (bits 31:30) = 2 CONST_TWO, spread functions HALF. Mesa's comment calls these the sampling points: with the header controls in force (word 3 bit 29), the resolve view samples a 2:1 anisotropic footprint across the horizontally doubled sample grid. Other word-6 fields: TRILIN_OPT 4:0, MIP_LOD_BIAS 17:5 (signed 5.8), ANISO_BIAS 22:19 (0.4) (envytools `g80_texture.xml`) |
| 7 | G84+: (view last level << 4) \| view first level. G80: 0. Mesa writes no sample count field here |

Linear (pitch) textures use LAYOUT = PITCH with TEXTURE_TYPE TWO_D_NO_MIPMAP, word 3 = pitch, word 4 = width (no bit 31),
word 5 = (1 << 16) | height, words 6 and 7 = 0; buffer textures use ONE_D_BUFFER with LAYOUT = PITCH, word 3 = 0, word 4 = the
number of elements, word 5 = 0, and the buffer offset added to the address.

### 11.4 Vertex input and drawing

- Vertex arrays: `VERTEX_ARRAY_FETCH(i)` = bit 29 (enable) \| stride; `VERTEX_ARRAY_START_HIGH/LOW(i)`; `VERTEX_ARRAY_LIMIT_HIGH/LOW(i)` =
  start + size - 1; `VERTEX_ARRAY_DIVISOR(i)` for instancing; `VERTEX_ARRAY_ATTRIB(a)` = buffer \| offset \| format \| type.
  After changing them send `VERTEX_ARRAY_FLUSH = 0`.
- Constant attributes for disabled arrays use `VTX_ATTR_*` methods.
- Non-indexed draw: `VERTEX_BEGIN_GL = primitive` (bit 28 = INSTANCE_NEXT for the second and later instances), `VERTEX_BUFFER_FIRST`,
  `VERTEX_BUFFER_COUNT`, `VERTEX_END_GL = 0`.
- Indexed draw: the index buffer is not addressed by the 3D class; its contents are sent as method data. Either copy the indices into
  the pushbuffer (`VB_ELEMENT_U32`, `VB_ELEMENT_U16` with two indices per word, `VB_ELEMENT_U8` with four), or point an IB entry at
  the index buffer itself. For the second form Mesa writes, before the IB entry, `U16_SETUP = (odd start << 31) \| count` (or
  `U8_SETUP = (start & 3) << 30 \| count`), then a long non-increasing header (10.4) to the element method, then the IB entry for the
  index data, then resets the setup method to 0.
- Primitive restart: `PRIM_RESTART_ENABLE`, `PRIM_RESTART_INDEX`.
- Transform feedback (stream out): `STRMOUT_*` methods; the counters are read with queries (11.8).

### 11.5 Clears, blending and other fixed function

Clears use `CLEAR_COLOR(0..3)`, `CLEAR_DEPTH`, `CLEAR_STENCIL` and `CLEAR_BUFFERS` (Z bit 0, S bit 1, R/G/B/A bits 2-5, render
target index bits 9:6, layer bits 20:10) inside the area selected by `CLEAR_FLAGS`. Blending, depth/stencil, rasterisation,
polygon offset, point sprites and user clip planes are plain state methods in the table.

### 11.6 Shader scratch memory

- TLS (per-thread local memory): per-thread size = next power of two of (temporaries × 16) bytes. Total = per-thread size ×
  next power of two of (number of TPs) × MPs per TP × 32 warps × 32 threads. TPs = popcount(`0x1540` bits 15:0), MPs per TP =
  popcount(`0x1540` bits 27:24). Mesa grows the buffer when a program needs more.
- Stack (call and branch stack): next power of two of (TPs) × MPs per TP × 32 warps × 64 entries × 8 bytes.
- These sizes assume the hardware allocates 32 warps of local and stack memory per MP (LOCAL_WARPS_ALLOC / STACK_WARPS_ALLOC).

### 11.7 2D engine and M2MF copies

2D class (502d):

- Destination: `DST_FORMAT`, `DST_LINEAR` (1 = pitch, 0 = tiled), `DST_TILE_MODE`, `DST_DEPTH`, `DST_LAYER`, `DST_PITCH`, `DST_WIDTH`,
  `DST_HEIGHT`, `DST_ADDRESS_HIGH/LOW`. The same set exists for the source.
- Blits: `BLIT_CONTROL`, `BLIT_DST_X/Y/W/H`, `BLIT_DU_DX` and `BLIT_DV_DY` (32.32 fixed point), `BLIT_SRC_X/Y` (32.32); the blit runs on
  the write of `BLIT_SRC_Y_INT`.
- Solid fills: `DRAW_SHAPE`, `DRAW_COLOR_FORMAT`, `DRAW_COLOR`, then `DRAW_POINT32_X/Y` pairs.
- CPU-to-GPU upload (SIFC): `SIFC_BITMAP_ENABLE = 0`, `SIFC_FORMAT`, `SIFC_WIDTH`, `SIFC_HEIGHT`, `SIFC_DX_DU_*`, `SIFC_DY_DV_*`,
  `SIFC_DST_X/Y` (fraction and integer parts), then the pixel words through the non-increasing `SIFC_DATA` method. Mesa uploads
  shader code and descriptors this way in chunks of up to 0x8000 bytes, using an R8_UNORM linear destination (pitch 262144, width
  65536, height 1) whose address is the target offset rounded down to 256 bytes, with the remaining offset & 0xff as `SIFC_DST_X`
  (`nv50_transfer.c`). Mesa thus never gives the 2D engine a destination address that is not 256-byte aligned. The alignment the
  2D engine actually requires of `DST_ADDRESS` is not stated in any source. The DATA_ERROR list (14.3) has 0x0b
  INVALID_ADDRESS_ALIGNMENT, but no source says which addresses it checks, so keep Mesa's rule (Open gaps).
- Formats of source and destination must be compatible (ENG2D_FORMAT_MISMATCH otherwise).

M2MF (5039), a rectangle copy between any two surfaces:

1. Source side, tiled: `LINEAR_IN = 0`, `TILING_MODE_IN`, `TILING_PITCH_IN` (width × bytes per pixel), `TILING_HEIGHT_IN`,
   `TILING_DEPTH_IN`, `TILING_POSITION_IN_Z`, then per pass `TILING_POSITION_IN = (y << 16) | (x × cpp)`. Linear: `LINEAR_IN = 1`,
   `PITCH_IN`.
2. Destination side, the same with `_OUT`.
3. Per pass: `OFFSET_IN_HIGH`, `OFFSET_OUT_HIGH`, then `OFFSET_IN`, `OFFSET_OUT`, `LINE_LENGTH_IN` (bytes), `LINE_COUNT`
   (at most 2047 lines per pass), `FORMAT = 0x101` (1 byte in, 1 byte out), `BUFFER_NOTIFY = 0` (starts the copy).
4. A linear-to-linear copy of n bytes is done as passes of up to 128 KiB with line count 1, or as lines.
5. Mesa uses the 2D engine instead when the tiled surface's row is wider than 65536 bytes.
6. The NV50 M2MF class has no inline data path: its method list (envytools `rnndb/graph/nv_m2mf.xml`, Mesa's headers) has no
   DATA method and no "input from pushbuffer" mode; both appear only in the GF100 M2MF class (9039). The source is always memory
   reached through `DMA_BUFFER_IN`. To push CPU data from the command stream, use the 2D class SIFC path (above).

### 11.8 Queries and fences

`QUERY_ADDRESS_HIGH`, `QUERY_ADDRESS_LOW`, `QUERY_SEQUENCE` (value written by the short form), then `QUERY_GET` = a mode word.
The GET fields are MODE (bits 1:0: 0 = write, 1 = sync / wait, 2 = write variant), UNK4 (bit 4), UNIT (15:12: 0xf = CROP, the end
of the pipe), SYNC_COND (bit 16), TYPE (bit 23: query or counter), QUERY_SELECT or COUNTER_SELECT (bits 27:24), INTR (bit 20) and
SHORT (bit 28: write only the 4-byte sequence). Values Mesa uses:

| Purpose | QUERY_GET value | Result |
|---|---|---|
| Fence (sequence written when the pipe is idle) | WRITE_UNK0 \| UNK4 \| UNIT_CROP \| TYPE_QUERY \| SELECT_ZERO \| SHORT = 0x1000f010 (Mesa's "GPU finished") | 4 bytes: the sequence |
| Occlusion (samples passed) | 0x0100f002 | 16 bytes: sequence, value, 64-bit timestamp |
| Primitives generated | 0x06805002 | long form |
| Primitives emitted (stream out) | 0x05805002 | long form |
| Pipeline statistics | 0x00801002 ... 0x0980a002 (one per counter) | long form |
| Timestamp | 0x00005002 | long form, timestamp at +8 |
| End-of-query marker | 0x00005010 | short form |
| Stream-out buffer offset of buffer i (GT200 and later; Mesa uses it to resume transform feedback) | 0x0d005002 \| (i << 5) | long form, the current write offset as the value |

The long report is 16 bytes with a u64 nanosecond timestamp at +8. Its first 8 bytes depend on TYPE (bit 23): for a query
(bit 23 clear, e.g. occlusion) they are u32 sequence then u32 value; for a counter (bit 23 set: primitives generated or emitted,
pipeline statistics, stream-out offsets) they are one u64 counter value and no sequence is written. Mesa reads the reports this way
(layout comments and begin/end subtraction in `nv50_query_hw.c`), and so detects completion of counter queries with a separate
short fence report. Counter statistics must be enabled with `COUNTER_ENABLE` and reset with `COUNTER_RESET`.

Conditional rendering: `COND_ADDRESS_HIGH/LOW` and `COND_MODE` (ALWAYS, NEVER, RES_NON_ZERO, EQUAL, NOT_EQUAL) on the query result.

### 11.9 Compute

Classes 50c0 (all chips) and 85c0 (nvkm exposes it on GT215, GT216, GT218 and MCP89). Mesa creates 85c0 only on GT215, GT216 and
GT218 (0xa3, 0xa5, 0xa8) and uses 50c0 on every other chip, MCP89 included. One-time setup, in Mesa's order (every `DMA_*` method
gets the channel's VM ctxdma):

1. Bind the object. `UNK02A0 = 1`. `DMA_STACK`; `STACK_ADDRESS_HIGH/LOW` = stack buffer; `STACK_SIZE_LOG = 4`. `UNK0290 = 1`;
   `LANES32_ENABLE = 1`; `REG_MODE = STRIPED`; `UNK0384 = 0x100`.
2. `DMA_GLOBAL`. Global windows 0-14: `GLOBAL_ADDRESS_HIGH/LOW = 0`, `GLOBAL_LIMIT = 0`, `GLOBAL_MODE = LINEAR`. Window 15: address 0,
   `GLOBAL_LIMIT = 0xffffffff`, `LINEAR` (so g[15] spans the whole address space; Mesa rebinds windows for buffers at launch).
3. `LOCAL_WARPS_LOG_ALLOC = 7`, `LOCAL_WARPS_NO_CLAMP = 1`, `STACK_WARPS_LOG_ALLOC = 7`, `STACK_WARPS_NO_CLAMP = 1`,
   `USER_PARAM_COUNT = 0`.
4. `DMA_TEXTURE`; `TEX_LIMITS = 0x54`; `LINKED_TSC = 0`; `DMA_TIC` and `TIC_ADDRESS_HIGH/LOW/LIMIT`, `DMA_TSC` and
   `TSC_ADDRESS_HIGH/LOW/LIMIT`, the same tables as the 3D class (7.5).
5. `DMA_CODE_CB`; `DMA_LOCAL`; `LOCAL_ADDRESS_HIGH/LOW` = TLS buffer + 65536 (the first 64 KiB serve the 3D class);
   `LOCAL_SIZE_LOG` = log2(2 × the number of per-thread temporaries the TLS buffer holds).
6. `CB_DEF_ADDRESS_HIGH/LOW` = uniform buffer + 3 × 64 KiB, `CB_DEF_SET = (126 << 16) | 0` (constant buffer slot 126 holds the
   compute parameters; size field 0 = 64 KiB, as for the 3D slots).
7. `QUERY_ADDRESS_HIGH/LOW` = fence buffer + 16.

Program code: Mesa sets no compute code address. It uploads the compute program into the fragment program code segment (code buffer
+ 2 × 512 KiB, the address given to the 3D class's FP `CODE_ADDRESS`) at offset 0 and launches it with `CP_START_ID = 0`, and so marks
the fragment program as needing re-upload after every launch. The compute class therefore executes from the FP code segment that
the 3D class set up. The compute class does have its own code address methods, CP_ADDRESS_HIGH/LOW (0x0210/0x0214, envytools
`g80_compute.xml` and Mesa's header), but Mesa never writes them, and no source says whether they select a separate segment or
alias the 3D class's FP segment (both classes run on the same PGRAPH and share its context). A driver that follows Mesa needs no
answer; one that wants a separate compute segment must test CP_ADDRESS on hardware (Open gaps).

Launching a grid:

1. `CP_START_ID` = program offset in that segment; `SHARED_SIZE` = align(shared bytes + parameter bytes + 0x14, 0x40);
   `CP_REG_ALLOC_TEMP` = register count.
2. Parameters: `USER_PARAM_COUNT = (1 + n) << 8` for n 32-bit user words. `USER_PARAM(0)` is reserved for the grid z word (below);
   the user words go to `USER_PARAM(1)` .. `USER_PARAM(n)`.
3. `BLOCKDIM_XY = x | y << 16`, `BLOCKDIM_Z`, `BLOCK_ALLOC = (1 << 16) | (x × y × z threads)` (barriers in bits 23:16),
   `BLOCKDIM_LATCH = 1`, `GRIDDIM = gx | gy << 16`, `GRIDID = 1`.
4. For each z slice of the grid: write `USER_PARAM(0)` = (grid z count | slice << 16) and write `LAUNCH = 0` (the hardware
   grid is two-dimensional; Mesa loops over z).
5. `SERIALIZE` after the launches.

Errors in the launch parameters are reported as DATA_ERROR codes 0x27-0x2e (14.3).

## 12. Display

The NV50 family introduced the EVO display engine (core channel class 5070 on G80, 8270 on G84-G92, 8370 on GT200, 8570 on GT215
family, 8870 on G94-G98 and MCP7x), with two heads, DAC, SOR (TMDS, LVDS, DisplayPort from G94) and PIOR outputs. It is shared with the
GF1xx generation and is described in [DisplayEvo.md](DisplayEvo.md): channels, methods, modesetting, output routing, HDMI/DP, and
the VBIOS output scripts (see also [VideoBios.md](VideoBios.md)).

What this document adds:

- The display interrupt is `PMC INTR_0` bit 26.
- Scanout surfaces use storage kind 0x7a (tiled) or 0 (linear); the display DMA objects are created in the display's own instance
  memory, not in a channel's.
- The display reads VRAM through the VM in the same way as the engines.
- "NVIO" names two different things. PNVIO is the MMIO block at `0x00e000` (0x800 bytes on this family: GPIOs, I2C ports, PWM fan
  control, display clock helpers; envytools `mmio.rst` and `rnndb/io/pnvio.xml`, register use in [DisplayEvo.md](DisplayEvo.md)).
  Separately, G80 boards carry the display outputs (DACs and TMDS transmitters) on an external NVIO companion chip. No source
  describes any programming difference for it: nvkm drives G80 outputs through the same PDISPLAY DAC/SOR registers as on G84,
  and the VBIOS DCB lists I2C ports of type "NVIO bit-bang" (5) and "NVIO AUX" (6) like any other port. Whether the companion chip
  has registers of its own is unknown (Open gaps).
- Memory reclocking (nvkm `ramnv50.c` through the HWSQ, `ramgt215.c` through the PMU) waits for vblank so the change happens while
  the display is not fetching: the head with the largest mode (`0x610b40 + 0x540 × head`, width bits 15:0 and height bits 31:16) is
  chosen among those enabled in `0x610050` (bit 1 << (8 × head)); the script waits for its vblank flag (1 for head 0, 3 for head 1)
  to read 0 and then 1, i.e. for the start of the next vblank. With no active head there is no wait. Engine (core/shader) reclocking
  does not wait for vblank.

## 13. Video and other engines

### 13.1 Overview

| Generation | Chips | Engines (all reached through PFIFO channels) |
|---|---|---|
| VP1-era MPEG only | G80 | PMPEG (class 3174): MPEG-2 IDCT and motion compensation |
| VP2 | G84, G86, G92, G94, G96, GT200 | PMPEG (8274), PVP (7476, xtensa), PBSP (74b0, xtensa), PCRYPT (74c1) |
| VP3 | G98, MCP77/78, MCP79/7A | MSVLD (88b1), MSPDEC (88b2), MSPPP (88b3), SEC (88b4): all falcon |
| VP4 | GT215, GT216, GT218 (+ PMPEG on GT215 only), MCP89 | MSVLD (85b1 / 86b1), MSPDEC (85b2), MSPPP (85b3), plus CE (85b5) |

The decoders need non-free firmware (section 8). The user-mode drivers in Mesa implement H.264, MPEG-1/2 and VC-1 on VP2 and VP3/VP4
through these engines. Their method interfaces, as far as Mesa uses them, the VP2 xtensa host registers and the PCIPHER class are in
[NV50Tesla.Video.md](NV50Tesla.Video.md). The interfaces belong to NVIDIA's microcode, not to the hardware.

### 13.2 PMPEG

1. Init: `0xb32c = 0`, `0xb314 = 0x100`, `0xb0e0 = 0x1a`, `0xb220 = 0x44`, `0xb300 = 0x00801ec1`, `0xb390 = 0`, `0xb394 = 0`,
   `0xb398 = 0`; set bit 0 of `0xb32c`; `0xb100 = 0xffffffff` (clear interrupts); `0xb140 = 0xffffffff` (enable); poll until `0xb200`
   bit 0 is clear (2 s).
2. Context image: 512 bytes with word 0x70 = 0x00801ec1 and word 0x7c = 0x0000037c.
3. Object instance: 16 bytes, class in word 0.
4. Interrupt: `0xb100` status, `0xb230` type, `0xb234` method, `0xb238` data. Status bit 24 with type 0x20 and method 0 happens when
   an object is first bound: write `0xb308 = 0x100` and treat it as handled. Acknowledge with `0xb100 = status`, `0xb230 = 1`.

### 13.3 VP2 (PVP and PBSP)

Load and start as in 8.3. Interrupt at `base + 0xc20` (W1C, bit 4 = watchdog: engine hung). Context image 0x10000 bytes.

User-mode setup that Mesa sends on each engine's channel (subchannel any):

1. Bind the object (method 0, class 7476 or 74b0).
2. Methods 0x180-0x1a8 (11 words): the VRAM ctxdma handle for each of the engine's DMA slots; method 0x1b8: the same.
3. Methods 0x600, 0x604, 0x608: firmware kernel address bits 39:32, bits 31:0, and size in bytes (the files `nv84_bsp-h264`,
   `nv84_vp-h264-1` (+ `-2` placed at the next 256-byte boundary), `nv84_vp-mpeg12`).
4. Methods 0x628, 0x62c: scratch data buffer address >> 8 and its size.

The per-frame methods (fences, parameter words at 0x400, kernel entry 0x620/0x624, execute 0x300, engine semaphore 0x610-0x618 and
0x304) and the buffer sizes are in [NV50Tesla.Video.md](NV50Tesla.Video.md) section 3.

### 13.4 PCRYPT (G84-GT200)

- Init: `0x102130 = 0xffffffff`, `0x102140 = 0xffffffbf`, `0x10200c = 0x10`.
- Interrupt: status `0x102130` (bit 0 INVALID_STATE, 1 ILLEGAL_MTHD, 2 ILLEGAL_CLASS, 7 QUERY, 8 FAULT), method `0x102190`, data
  `0x102194`, channel instance `0x102188` bits 30:0 (<< 12). Acknowledge `0x102130 = status`, `0x10200c = 0x10`.
- Context image 256 bytes; object 16 bytes with the class in word 0.
- Class 74c1 methods (key, IV, mode, addresses, launch, query) and the register and context-image layouts:
  [NV50Tesla.Video.md](NV50Tesla.Video.md) section 5.

### 13.5 VP3/VP4 engines and SEC (falcon)

Loaded and started as in 8.2. Interrupt handling for all falcon engines (base = engine address):

1. dest = `base + 0x01c`; pending = `base + 0x008` & dest & ~(dest >> 16).
2. The channel is identified by `base + 0x050` bits 29:0 (instance >> 12).
3. Bit 6 (0x40): method error. SEC (`0x087040`) and CE (`0x104040`) report it as: bits 15:0 = error code, bits 26:16 = method >> 2,
   bits 29:27 = subchannel; `base + 0x044` = data. SEC codes: 0 ILLEGAL_MTHD, 1 INVALID_BITFIELD, 2 INVALID_ENUM, 3 QUERY. CE codes:
   1 ILLEGAL_MTHD, 2 INVALID_ENUM, 3 INVALID_BITFIELD. Acknowledge with `base + 0x004 = 0x40`.
4. Bit 4 (0x10): microcode halted. Acknowledge with `base + 0x004 = 0x10`.
5. Any other bit: acknowledge by writing it to `base + 0x004`.

Context images are 256 bytes. The VP3/VP4 methods that Mesa's `nouveau_vp3_video*.c` and `nv98_video*.c` send (codec select 0x200,
fence 0x240-0x248, per-frame 0x700-0x738 and 0x400-0x438, execute 0x300) are in [NV50Tesla.Video.md](NV50Tesla.Video.md) section 4.
The SEC (88b4) methods are those of nvkm's own open microcode; they are listed in [NV50Tesla.Video.md](NV50Tesla.Video.md) section 6.

### 13.6 Copy engine (PCE0, GT215+)

The CE microcode (8.2) implements class 85b5, a DMA copy engine for linear and tiled surfaces. Methods (byte offsets):

| Method | Name | Data |
|---|---|---|
| 0x000 | OBJECT | Bind |
| 0x100 | NOP | |
| 0x140 | PM_TRIGGER | Performance monitor trigger |
| 0x180, 0x184, 0x188 | DMA_QUERY, DMA_SRC, DMA_DST | Ctxdma handles (GT215 only) |
| 0x200 | SRC_TILE_MODE | Tile mode, bits 11:0 |
| 0x204 | SRC_XSIZE | Width in bytes, bits 18:0 |
| 0x208 | SRC_YSIZE | Height in rows, bits 12:0 |
| 0x20c | SRC_ZSIZE | Depth, bits 10:0 |
| 0x210 | SRC_ZOFF | z of the copy origin, bits 11:0 |
| 0x214 | SRC_XOFF | x in bytes, bits 18:0 |
| 0x218 | SRC_YOFF | y, bits 12:0 |
| 0x220-0x238 | DST_TILE_MODE ... DST_YOFF | Same as SRC |
| 0x300 | EXEC | Start the copy (bits below) |
| 0x304 | WRCACHE_FLUSH | Flush the engine's write cache |
| 0x30c, 0x310 | SRC_ADDRESS_HIGH (7:0), SRC_ADDRESS_LOW | |
| 0x314, 0x318 | DST_ADDRESS_HIGH, DST_ADDRESS_LOW | |
| 0x31c, 0x320 | SRC_PITCH, DST_PITCH | Bytes, bits 18:0 |
| 0x324 | XCNT | Bytes (or elements with FORMAT) per line, bits 15:0 |
| 0x328 | YCNT | Lines, bits 12:0 |
| 0x32c | FORMAT | Bits 17:16 = component size - 1 (bytes), 21:20 = source components - 1, 25:24 = destination components - 1, bits 15:0 = one 4-bit selector per destination component: 0-3 = source component, 4 = CONST0, 5 = CONST1, other = zero |
| 0x330, 0x334 | SWZ_CONST0, SWZ_CONST1 | Constant values for the selectors |
| 0x338, 0x33c | QUERY_ADDRESS_HIGH, QUERY_ADDRESS_LOW | |
| 0x340 | QUERY_COUNTER | Value written by the query |

EXEC bits: 0x1 = use FORMAT (component remap), 0x10 = source is linear, 0x100 = destination is linear, 0x1000 = write a query after
the copy, 0x2000 = short query (4 bytes: the counter; otherwise 16 bytes: counter, 0, 64-bit timestamp). A method value with bits
outside the listed field masks fails with INVALID_BITFIELD.

Tiled side: the microcode turns TILE_MODE into shifts Tp (x, 64 bytes), Th (y, `4 << bits 7:4` rows) and Td (z, `1 << bits 11:8`) and
computes the start offset of the copy as described in 9.6. Bits 3:0 of TILE_MODE select the tile width: 0xe gives Tp = 4 (16-byte
wide tiles), any other value Tp = 6 (64 bytes). That test is outside the microcode's `GT215` conditional sections, so the GT215 build
accepts 0xe exactly like the Fermi build (nvkm `engine/ce/fuc/com.fuc`); only the row shift differs (GT215 adds 2 to bits 7:4, i.e.
4-row GOBs; the Fermi build adds 3). Nothing else in the family produces tile mode 0xe (Mesa and nvkm only use bits 3:0 = 0), so a
GT215 driver never needs it.

## 14. Interrupts

### 14.1 Top level

1. Write `0x140 = 0` and read it back (disarm).
2. Read `0x100` (pending units).
3. Call the handler of every unit whose bit is set (5.1 table). The PFB fault handler (14.4) runs when any bit of the chip's FB mask
   is set, because many client units can raise an MMU fault.
4. Each unit acknowledges in its own registers; `0x100` has no write-to-clear.
5. Write `0x140 = 1` (re-arm). With MSI, re-arm the MSI (section 4).

### 14.2 PFIFO

Read status `0x2100` & enable `0x2140`. Save `0x2500` and write it 0 while handling (stop channel switches); restore at the end.
Channel id = `0x3204` & 0x7f; CACHE1 read position = `0x3270`.

- **CACHE_ERROR (bit 0).** A method could not be passed on: a software object, a missing object, or an invalid method.
  1. ptr = (get & 0x7ff) >> 2 (CACHE1 wraps at 0x800 on this family although GET counts to 0xffc). Method word =
     `0x090000 + ptr × 8` (subchannel bits 15:13, method bits 12:2), data = `0x090004 + ptr × 8`.
  2. If `0x3250` bit 8 is set (the method targets engine 0), emulate it: method 0x0000 means "object bound to a software object":
     clear that subchannel's nibble in `0x3280`; methods 0x0180-0x01fc carry object handles, replace the data with `0x3258` & 0xffff
     (the looked-up instance) before passing it on; methods 0x0100-0x017c and 0x0200-0x1ffc go to the software object if the
     subchannel's nibble is 0. Otherwise report the method as invalid.
  3. Recover: `0x3220 = 0` (DMA push off), `0x2100 = 1` (ack), clear bit 0 of `0x3200`, `0x3270 = get + 4` (skip the method), set
     bit 0 of `0x3200`, `0x3258 = 0`, set bit 0 of `0x3220`, `0x3250 = 1`.
- **DMA_PUSHER (bit 12).** The fetcher hit an invalid command or a fault. Read `0x3244` (GET), `0x3240` (PUT), `0x3328`/`0x3320`
  (high GET/PUT), `0x3334`/`0x3330` (IB GET/PUT), `0x3228` (state: error code in bits 31:29), `0x3220`. Then: `0x3364 = 0` (drop the
  pending method count); if GET != PUT or the high words differ, set GET = PUT (`0x3244 = PUT`, `0x3328 = high PUT`); else if IB GET !=
  IB PUT, set `0x3334 = IB PUT` (skip the bad IB entries). Write `0x3228 = 0`, `0x3220 = 1`, `0x2100 = 0x1000`. The channel's
  work is lost; the driver should mark the channel as faulted.
- **SEMAPHORE (bit 20).** Write `0x2100 = 0x100000`, set bit 0 of `0x326c`, `0x3270 = get + 4`, `0x3250 = 1`.
- **Bit 4 (BAR_FAULT, envytools name).** nvkm only acknowledges it by writing `0x2100 = 0x10`; the PFB fault registers (14.4,
  engine 6 BAR) hold the details of a faulting BAR access. Bits 6 (PEEPHOLE_FAULT) and 8 (PIO_ERROR) have no nvkm handling and fall
  under "anything else".
- **Bit 30 (G84+).** Non-stall interrupt from method 0x20: acknowledge with `0x2100 = 0x40000000` and wake waiters (fences).
- Anything else: report, then clear its bits in `0x2140` and write them to `0x2100`.

### 14.3 PGRAPH

1. Read `0x400100` (status), `0x40032c` & 0x0fffffff (channel instance >> 12), `0x400704` (subchannel bits 18:16, method bits 12:2),
   `0x400708` (data), `0x400814` (class).
2. **DATA_ERROR (bit 20):** the reason is in `0x400110`:

   | Code | Name | Code | Name |
   |---|---|---|---|
   | 0x03 | INVALID_OPERATION | 0x1b | SAMPLER_OVER_LIMIT |
   | 0x04 | INVALID_VALUE | 0x1c | TEXTURE_OVER_LIMIT |
   | 0x05 | INVALID_ENUM | 0x1e | GP_TOO_MANY_OUTPUTS |
   | 0x08 | INVALID_OBJECT | 0x1f | RT_BPP128_WITH_MS8 |
   | 0x09 | READ_ONLY_OBJECT | 0x21 | Z_OUT_OF_BOUNDS |
   | 0x0a | SUPERVISOR_OBJECT | 0x23 | XY_OUT_OF_BOUNDS |
   | 0x0b | INVALID_ADDRESS_ALIGNMENT | 0x24 | VP_ZERO_INPUTS |
   | 0x0c | INVALID_BITFIELD | 0x27 | CP_MORE_PARAMS_THAN_SHARED |
   | 0x0d | BEGIN_END_ACTIVE | 0x28 | CP_NO_REG_SPACE_STRIPED |
   | 0x0e | SEMANTIC_COLOR_BACK_OVER_LIMIT | 0x29 | CP_NO_REG_SPACE_PACKED |
   | 0x0f | VIEWPORT_ID_NEEDS_GP | 0x2a | CP_NOT_ENOUGH_WARPS |
   | 0x10 | RT_DOUBLE_BIND | 0x2b | CP_BLOCK_SIZE_MISMATCH |
   | 0x11 | RT_TYPES_MISMATCH | 0x2c | CP_NOT_ENOUGH_LOCAL_WARPS |
   | 0x12 | RT_LINEAR_WITH_ZETA | 0x2d | CP_NOT_ENOUGH_STACK_WARPS |
   | 0x15 | FP_TOO_FEW_REGS | 0x2e | CP_NO_BLOCKDIM_LATCH |
   | 0x16 | ZETA_FORMAT_CSAA_MISMATCH | 0x31 | ENG2D_FORMAT_MISMATCH |
   | 0x17 | RT_LINEAR_WITH_MSAA | 0x3f | PRIMITIVE_ID_NEEDS_GP |
   | 0x18 | FP_INTERPOLANT_START_OVER_LIMIT | 0x44 | SEMANTIC_VIEWPORT_OVER_LIMIT |
   | 0x19 | SEMANTIC_LAYER_OVER_LIMIT | 0x45 | SEMANTIC_COLOR_FRONT_OVER_LIMIT |
   | 0x1a | RT_INVALID_ALIGNMENT | 0x46 | LAYER_ID_NEEDS_GP |
   | | | 0x47 | SEMANTIC_CLIP_OVER_LIMIT |
   | | | 0x48 | SEMANTIC_PTSZ_OVER_LIMIT |

3. **TRAP (bit 21):** read `0x400108`; for each set bit, decode and clear the unit, then write the bit to `0x400108`:

   | TRAP bit | Unit | Status register | Handling |
   |---|---|---|---|
   | 0x001 | DISPATCH | `0x400804` (bits 30:0) | Write `0x400500 = 0` first. Bit 0: a method faulted: `0x400808` (bit 31 = valid, subchannel bits 18:16, method 12:2), data `0x40080c`/`0x400810`, `0x400848`; then write `0x400808 = 0`, `0x4008e8 &= 3`, `0x400848 = 0`. Bit 1: a query faulted: `0x40084c` (address, same layout), data `0x40085c`; write `0x40084c = 0`. Finally `0x400804 = 0xc0000000`. |
   | 0x002 | M2MF | `0x406800` | Bits: 0 NOTIFY, 1 IN, 2 OUT (fault on input / output); details in `0x406804`-`0x406810`. Reset the unit: `0x400040 = 2` then 0. `0x406800 = 0xc0000000`. |
   | 0x004 | VFETCH | `0x400c04` | Bit 0 FAULT; details `0x400c00`, `0x400c08`-`0x400c10`. `0x400c04 = 0xc0000000`. |
   | 0x008 | STRMOUT | `0x401800` | Bit 0 FAULT; details `0x401804`-`0x401810`. Reset: `0x400040 = 0x80` then 0. `0x401800 = 0xc0000000`. |
   | 0x010 | CCACHE | `0x405018` | Bit 0 FAULT; details `0x405000`-`0x40500c`. `0x405018 = 0xc0000000`. |
   | 0x020 | CLIPID (envytools name; nvkm prints it as UNK6800) | `0x402000` | `0x402000 = 0xc0000000`. The status bits are not decoded in any source. |
   | 0x040 | TEXTURE (per TP) | `0x408900 + tp × 0x1000` (G80-G98) / `0x408600 + tp × 0x800` | Bits: 1 FAULT, 2 STORAGE_TYPE_MISMATCH, 3 LINEAR_MISMATCH, 5 WRONG_MEMTYPE; details at +4..+0x10. Write 0xc0000000 to the TP's status. |
   | 0x080 | MP (per TP) | `0x408314 + tp × 0x1000` / `0x40831c + tp × 0x800` | Bits 16, 17, 26: MP0, MP1, MP2 raised an execution error (below). Other bits: 0 LOCAL_LIMIT_READ, 4 LOCAL_LIMIT_WRITE, 6 STACK_LIMIT, 8 GLOBAL_LIMIT_READ, 12 GLOBAL_LIMIT_WRITE, 18 GLOBAL_LIMIT_RED, 22 GLOBAL_LIMIT_ATOM. Write 0xc0000000. |
   | 0x100 | PROP (per TP) | `0x408e08 + tp × 0x1000` / `0x408708 + tp × 0x800` | Bits: 2 SURF_WIDTH_OVERRUN, 3 SURF_HEIGHT_OVERRUN, 4 DST2D_FAULT, 5 ZETA_FAULT, 6 RT_FAULT, 7 CUDA_FAULT, 8 DST2D_STORAGE_TYPE_MISMATCH, 9 ZETA_STORAGE_TYPE_MISMATCH, 10 RT_STORAGE_TYPE_MISMATCH, 11 DST2D_LINEAR_MISMATCH, 12 RT_LINEAR_MISMATCH. Details at +0x04..+0x1c: fault address bits 31:0 at +0x08, high bits at +0x0c. For CUDA_FAULT, +0x10 tells the access: bit 31 set = global read (low address bits in 28:24); bits 3:2 nonzero = global write (low address bits in 11:7). Write 0xc0000000. |

   Per-TP registers are visited only for TPs enabled in `0x1540` bits 15:0. MP execution errors: for each MP m enabled in `0x1540`
   bits 27:24, the MP block is at `0x408200 + (tp << 12) + (m << 7)` (G80-G98) or `0x408100 + (tp << 11) + (m << 7)` (GT200+). `+0x14`
   = error status (bit 0 STACK_UNDERFLOW, 1 STACK_MISMATCH, 2 QUADON_ACTIVE, 3 TIMEOUT, 4 INVALID_OPCODE, 5 PM_OVERFLOW,
   6 BREAKPOINT); `+0x24` = program counter (bits 23:0) and warp (bits 31:24); `+0x70`/`+0x74` = the failing instruction. Clear by
   writing `+0x10` back with the value read from it and `+0x14 = 0`.
4. Other bits: NOTIFY (0), COMPUTE_QUERY (1), ILLEGAL_MTHD (4), ILLEGAL_CLASS (5), DOUBLE_NOTIFY (6), CONTEXT_SWITCH (12),
   BUFFER_NOTIFY (16), SINGLE_STEP (24) are reported to the owner of the channel.
5. Acknowledge: `0x400100 = status`, `0x400500 = 0x00010001` (resume method processing), and if `0x400824` bit 31 is set, clear it.

### 14.4 PFB (MMU faults)

1. If `0x100c90` bit 31 is clear, nothing is latched. Otherwise idx = `0x100c90` & 0xffffff.
2. For i = 0..5: write `0x100c90 = idx | (i << 24)`, read `0x100c94` into t[i]. Then write `0x100c90 = idx | 0x80000000` (re-arm).
3. Decode. On G80-GT200 and MCP77/79: st0 = t0 bits 3:0, st1 = bits 7:4, st2 = bits 11:8, st3 = bits 15:12. On GT215+ and MCP89:
   8 bits each (7:0, 15:8, 23:16, 31:24). Channel instance = ((t2 << 16) | t1) << 12. Address = (t5 & 0xff) << 32 | (t4 & 0xffff) <<
   16 | (t3 & 0xffff). t5 bit 8 = read (else write).
4. st0 = engine, st1 = reason, st2 = client, st3 = subclient:

   | Engine (st0) | | Reason (st1) | | Client (st2) | |
   |---|---|---|---|---|---|
   | 0x00 | PGRAPH | 0x00 | PT_NOT_PRESENT | 0x00 | STRMOUT |
   | 0x01 | PVP1 (G80) / PVP2 / MSPDEC | 0x01 | PT_TOO_SHORT | 0x03 | DISPATCH |
   | 0x04 | PEEPHOLE | 0x02 | PAGE_NOT_PRESENT | 0x04 | PFIFO_WRITE |
   | 0x05 | PFIFO | 0x03 | PAGE_SUPERVISOR_ONLY (nvkm: PAGE_SYSTEM_ONLY) | 0x05 | CCACHE |
   | 0x06 | BAR | 0x04 | PAGE_READ_ONLY | 0x06 | PVPE (PMPEG, G80-G96 and GT200) / MSPPP |
   | 0x07 | PME (G80 only) / PVCOMP (MCP89) | 0x05 | NO_CHANNEL | 0x07 | CLIPID |
   | 0x08 | PMPEG / MSPPP | 0x06 | NULL_DMAOBJ | 0x08 | PFIFO_READ |
   | 0x09 | PBSP / MSVLD | 0x07 | WRONG_MEMTYPE | 0x09 | VFETCH |
   | 0x0a | PCIPHER / PSEC (G98, MCP77/79) | 0x0b | VRAM_LIMIT | 0x0a | TEXTURE |
   | 0x0b | PCOUNTER (G84+) | 0x0f | DMAOBJ_LIMIT | 0x0b | PROP |
   | 0x0c | SEMAPHORE_BG (G84+) | | | 0x0c | PVP2 / MSPDEC |
   | 0x0d | PCE0 (GT215+) | | | 0x0d | PBSP / MSVLD |
   | 0x0e | PMU (PDAEMON, GT215+) | | | 0x0e | PCIPHER / PSEC |
   | | | | | 0x0f | PCOUNTER (G84+) |
   | | | | | 0x11 | PDAEMON (GT215+) |
   | | | | | 0x13 | PCE0 (GT215+) |
   | | | | | 0x14 | PVCOMP (MCP89) |

   The engine, client and reason names are nvkm's, completed from envytools `rnndb/memory/g80_vm.xml` (reason 5 NO_CHANNEL, engine
   7, clients 0x13 and 0x14, and the chip ranges). The two disagree on one name: reason 3 is PAGE_SYSTEM_ONLY in nvkm and
   PAGE_SUPERVISOR_ONLY in envytools; both describe an access by a user client to a page whose PTE bit 6 (supervisor only) is set.

5. Subclient (st3): look it up in the table of the client (st2) if that client has one, otherwise in the table of the engine (st0):

   | Table (by) | Subclient values |
   |---|---|
   | DISPATCH (client 0x03) | 0 GRCTX (context save/load), 1 NOTIFY, 2 QUERY, 3 COND, 4 M2M_IN, 5 M2M_OUT, 6 M2M_NOTIFY |
   | CCACHE (client 0x05) | 0 CB, 1 TIC, 2 TSC |
   | PROP (client 0x0b) | 0-7 RT0-RT7, 8 ZETA, 9 LOCAL, 0x0a GLOBAL, 0x0b STACK, 0x0c DST2D |
   | PFIFO (engine 0x05) | 0 PUSHBUF, 1 SEMAPHORE |
   | BAR (engine 0x06) | 0 FB (BAR1), 1 IN (BAR3 / instance memory) |

The faulting engine usually also raises its own trap (PGRAPH TRAP, PFIFO DMA_PUSHER). The channel should be killed or the fault
reported to the owner.

### 14.5 Other units

- **PBUS:** `0x1100` & `0x1140`. Bit 3: an MMIO access faulted: address `0x9084` (bits 23:2, bit 1 = write), data `0x9088`; ack
  `0x1100 = 8`. Bit 16: thermal alarm, handled by PTHERM (15.4; only G84-GT200 and MCP7x have a handler); ack
  `0x1100 = 0x10000`. Unknown bits: clear them in `0x1140`.
- **PTIMER:** `0x9100` bit 0 = alarm; ack by writing 1.
- **GPIO:** `0x00e054` (and `0x00e074` on G94+) & the enables; write the bits back to acknowledge.
- **Engines:** sections 13.2-13.5. **Display:** [DisplayEvo.md](DisplayEvo.md).
- **PMU (GT215+):** dest = `0x10a01c`, pending = `0x10a008` & dest & ~(dest >> 16). Bit 5 with `0x10a16c` bit 31 set: the PMU took a
  fault (address in `0x10a168`, status bits 23:0); write `0x10a16c = 0`. Bit 6: a message is waiting in the PMU-to-host queue (15.3);
  ack `0x10a004 = 0x40`. Bit 7: a debug register-write report (`0x10a7a0` address, `0x10a7a4` value); ack `0x10a004 = 0x80`.

## 15. Power, clocks, thermal, reset

### 15.1 Clocks, G80 to GT200 and MCP7x

Domains: core (nvclk), shader (sclk), memory (mclk), vdec, and "dom6" (a host-derived clock of unknown use). The crystal is
13.5, 14.318, 25 or 27 MHz (1.2); `href` = 100 MHz (the PCIe reference); `hclk` = href × 27778 / 10000 (277.78 MHz); `hclkm3` = 3 ×
hclk; `hclkm3d2` = 1.5 × hclk.

PLL registers (ctrl at base, coefficients at base + 4): NVPLL `0x4028`, SPLL `0x4020`, MPLL `0x4008`, XPLL `0x4030`, reference PLLs
around `0x00e810`.

Reading a PLL output (base, ctrl, coef): if ctrl bit 31 is set and M1 = coef bits 7:0 is non-zero, out = ref × N1 / M1 with
N1 = coef bits 15:8; if additionally (ctrl & 0x40000100) == 0x40000000 the second stage is used: out = out × N2 / M2 (N2 = bits 31:24,
M2 = bits 23:16; 0 if M2 = 0). Special case: NVPLL with `0xc040` bit 20 set reads as the dom6 clock, except on GT200.

Reference of a PLL: from `0xc040` (CLK_MASTER): bit 21 for NVPLL, 22 for SPLL, 16 for MPLL, 25 for XPLL selects href; otherwise
the PLL's reference comes from a reference PLL:

- G80 and GT200: `0xe18c` bit 2 (SPLL, NVPLL) or bit 3 (MPLL) picks reference PLL id 0 or 1 (XPLL always 0); coef = `0xe81c + id ×
  0x0c`; ref = crystal × (2 if coef bit 24 else 4), P = bits 18:16, N = bits 15:8 + 1, M = bits 7:0 + 1.
- G84, G86, G92: coef = `0xe81c`; P = bits 18:16, N = bits 15:8, M = bits 7:0; base = crystal.
- G94, G96, G98: `0xc050` gives a 2-bit selector per PLL (SPLL bits 1:0, MPLL bits 3:2, NVPLL bits 12:11; XPLL always 3): 0 = ref PLL
  1, 1 = crystal, 2 = href, 3 = ref PLL 0. A ref PLL id uses coef = `0xe81c + id × 0x28`, P = (`0xe824 + id × 0x28` bits 18:16) + coef
  bits 18:16, N = bits 15:8, M = bits 7:0, from the crystal.
- In all cases ref = (base × N / M) >> P.

Domain sources from `0xc040`:

| Domain | Selection |
|---|---|
| core | P = `0x4028` bits 18:16 unless `0xc040` bit 20 is set; bits 1:0: 0 = crystal >> P, 1 = dom6, 2 = SPLL >> P, 3 = NVPLL >> P |
| shader | P = `0x4020` bits 18:16; bits 5:4: 0 = host (if bit 7) or crystal, >> P; 2 = NVPLL >> P; 3 = SPLL >> P |
| memory | P = `0x4008` bits 18:16; if `0x4008` bit 9 (bypass): bits 15:14 = 0 crystal, 2 or 3 href, >> P; else MPLL >> P |
| host | bits 29:28: 0 = href, 2 or 3 = hclk |
| vdec | divider P = CLK_DIVS bits 10:8; G84-GT200 (bits 11:10): 0 = crystal (core on GT200), 1 = off, 2 = NVPLL (if bit 24) or XPLL, 3 = core; G98: 0 = core, 1 = off, 2 = hclkm3d2, 3 = memory |
| dom6 | G80, GT200: reference PLL `0xe810` >> 2. G84-G98: bits 27:26: 0 = href, 2 = hclk, 3 = hclkm3 >> (CLK_DIVS bits 2:0) |

Changing core and shader clocks (nvkm allows it by default only on G94 and later of this clock family; G80, G84, G86 and G92 are
not reclocked by default): the change is
built as an HWSQ script (15.2) so that it runs while PFIFO and the memory are quiet:

1. `0x002504 = 1` (freeze PFIFO), wait 8 µs, pause memory (nvkm "set flag 0x10 to 0", byte 0xb0) and wait for event 0
   (FB_PAUSED) to read 1.
2. If vdec changes: choose between core and XPLL (G98: hclkm3d2) with a power-of-two divider (the closest result), select
   source bits in `0xc040` bits 11:10 and the divider in CLK_DIVS bits 10:8. dom6: href, hclk or hclkm3 with a divider in bits 2:0.
   Switch to the safe source first (clear the selection bits), set the dividers, then select the target.
3. Detach core and shader from their PLLs: G80-G86 mask `0xc040` with 0x001000b0 → 0x00100080; G92 and later mask 0x000000b3 →
   0x00000081.
4. Program NVPLL for the core clock with the single-stage PLL search (below): `0x4028` mask 0xc03f0100 = 0x80000000 | P << 19 | P << 16;
   `0x402c` low 16 bits = N << 8 | M.
5. Shader: if shader = 2 × core and P > 0, run it from NVPLL with P - 1 (`0x4020` mask 0xc03f0100 = (P-1) << 19 | (P-1) << 16, and
   `0xc040` mask 0x00100033 = 0x23); otherwise program SPLL from its own calculation and select it (`0xc040` mask 0x00100033 = 0x33).
   The shader clock must be at least twice the core clock on some chips.
6. Resume memory (nvkm "set flag 0x10 to 1", byte 0xd0), wait for event 0 to read 0, `0x002504 = 0` (unfreeze PFIFO).

PLL search (single stage): with the limits from the VBIOS PLL table (VCO min/max, input min/max, M/N/P ranges; see
[VideoBios.md](VideoBios.md); all frequencies in kHz, maxP = the table's "usable" P maximum):

1. If clk × 2^maxP is below the VCO minimum, lower the VCO range to [clk × maxP, 2 × clk × maxP] (nvkm multiplies by maxP here, not
   by 2^maxP). If clk + clk / 200 (0.5 %) is above the VCO maximum, raise the maximum to that.
2. For P = minP .. maxP: clkP = clk × 2^P; skip this P if clkP is below the VCO minimum; end the search if it is above the maximum.
3. For M = minM .. maxM: end the whole search when crystal / M is below the minimum input frequency; skip this M when it is above the
   maximum. N = (clkP × M + crystal / 2) / crystal. If N < minN try the next M; if N > maxN go on to the next P.
4. Actual clock = ((N × crystal + 2^P / 2) / 2^P + M / 2) / M (integer arithmetic). Keep the closest; return at once on an exact
   match. The result is the best clock found (0 if none).

#### MCP77 and MCP79 (nvkm `clk/mcp77.c`)

These IGPs have no memory clock of their own (system memory) and a different master register, `0xc054`. Fixed sources: href =
100 MHz, hclkm4 = 4 × href (400 MHz), hclkm2d3 = 2 × href / 3. Domains: core, shader, vdec (host is read only).

PLLs (ctrl at base, coefficient at base + 4; reference = href): NVPLL `0x4028` with an integer post-divider in `0x4040` bits 19:16;
SPLL `0x4020` with a post-divider of 2^(`0x4070` bits 19:16). Output = href × N1 / M1 / post-divider (N1 = coef bits 15:8, M1 = bits
7:0) when ctrl bit 31 is set and M1 is non-zero, else 0. `0x4080` = PLL lock status (bits 9:8 NVPLL, bits 13:12 SPLL). `0x4600` =
vdec divider (bits 10:8 when reading, bits 18:16 when nvkm writes it; it writes the divider shifted by 16).

| Domain | `0xc054` field | Selection |
|---|---|---|
| core | bits 1:0, P = `0x4028` bits 18:16 | 0 = crystal >> P, 1 = off, 2 = hclkm4 >> P, 3 = NVPLL >> P |
| shader | bits 5:4, P = `0x4020` bits 18:16 | 0 = href (bit 6 set) or crystal, >> P; 1 = off; 2 = NVPLL >> P; 3 = SPLL >> P |
| host | bits 19:18 | 0 = hclkm2d3, 1 = unknown, 2 = hclkm4, 3 = cclk |
| cclk | bits 25:24 = 3 and bit 9 set enable it, then bits 11:10 | 0 = href, 1 = hclkm4, 2 = hclkm2d3; otherwise cclk = core |
| vdec | bit 22 | 1 = core >> P, 0 = 500 MHz >> P (P from `0x4600`) |

Calculation: core runs from hclkm4 with a power-of-two divider when that lands at least as close as the PLL; otherwise NVPLL is
computed for twice the core clock (so the shader can share it) with the single-stage search of 15.1 and href as reference; a PLL
P above 2 is split into P2 = P - 2 in `0x4028` bits 18:16 (as P2 + 1) and a post-divider of 4 in `0x4040`. Shader: href if it
equals 100 MHz exactly; else the closer of a power-of-two division of 2 × core (only when the core uses NVPLL and the total shift is
at most 7) and SPLL. vdec: the closer of core >> P and 500 MHz >> P.

Programming (inside the same pre/post steps as the GT215 engine reclock, 15.3: engines halted, PFIFO paused):

1. Switch to safe sources: mask `0xc054` with 0x03400e70 → 0x03400640 (cclk from hclkm4 enabled, shader from href); build the new
   master value from the result with bits 22, 11:9, 6:4 and 1:0 cleared and bits 25:24 set.
2. Core: from hclkm4, write the divider into `0x4028` bits 18:16 and select 2; from NVPLL, write `0x402c` = N << 8 | M, `0x4028` =
   0x80000000 | (P2 + 1) << 16, `0x4040` = post-divider << 16, and select 3.
3. Shader: href → clear `0x4020` bits 18:16 (select 0); from NVPLL → divider in `0x4020` bits 18:16, select 2; from SPLL → `0x4024`
   = coefficient, `0x4020` = 0x80000000 | P << 16, `0x4070` = post-divider, select 3.
4. Wait (2 s) until `0x4080` shows lock for every PLL that was programmed; on time-out skip the switch.
5. Write `0x4600` = vdec divider (with bit 22 of the master value set when vdec runs from the core), then write `0xc054` = master.
6. Turn off what is not used: if the core does not use NVPLL, `0x4040 = 0` and clear `0x4028` bit 31; likewise `0x4070` and
   `0x4020` bit 31 for SPLL.

### 15.2 HWSQ (hardware sequencer)

A small sequencer in PBUS executes a byte-code script without CPU involvement, so that clock and memory changes complete with
precise timing. Script opcodes (bytes):

| Bytes | Meaning |
|---|---|
| `0xe2 d0 d1 d2 d3` | Load a 32-bit data value |
| `0x42 d0 d1` | Load the low 16 bits of the data value (high half unchanged) |
| `0xe0 a0 a1 a2 a3` | Set the 32-bit register address and write the data value to it |
| `0x40 a0 a1` | Set the low 16 bits of the address (high half unchanged) and write |
| `0x80 + flag` | UNSET: release the flag (0-31); the register bit it controls goes back to its normal value |
| `0xa0 + flag` | SET1 in envytools: override the flag to 1. nvkm's `hwsq_setf(flag, 0)` emits this |
| `0xc0 + flag` | SET0 in envytools: override the flag to 0. nvkm's `hwsq_setf(flag, 1)` emits this |
| `0x5f event value` | EWAIT: wait until the event (0-31) has the value (0 or 1) |
| `0x00 \| (shift << 2) \| len` | Wait len × 4^shift time units (len 0-3, shift 0-15); one unit is 0x20 PTIMER ticks, 1 µs with the standard PTIMER calibration |
| `0x7f` | End (padding fills the rest of the buffer) |

nvkm describes the flag opcodes by the value it passes ("set flag to 0 / 1"), envytools (`docs/hw/bus/hwsq.rst`) by the state the
flag takes; the two are inverted for the same byte: the byte nvkm emits for "set flag 0x10 to 0" is 0xb0, which envytools reads as
"override flag 16 to 1". Both sources agree on the effect. Flag 16 is FB_PAUSE: while it is overridden to 1 the memory controller
blocks every memory access and, on G80 and later, every host access to the GPU, MMIO included; that is why the reclock steps between
pause and resume must run inside an HWSQ script and not from the CPU. The other flags override GPIO and PBUS bits on pre-G80 chips
and are not used on this family.

Events (envytools): 0 FB_PAUSED (1 once a requested pause has taken effect), 1 head 0 vblank, 2 head 0 hblank, 3 head 1 vblank,
4 head 1 hblank. So nvkm's "disable fb" step is 0xb0 followed by `0x5f 00 01` (wait for FB_PAUSED), "enable fb" is 0xd0 followed by
`0x5f 00 00`, and its vblank wait is `0x5f 01 00`, `0x5f 01 01` (or event 3 for head 1). The vblank waits are used by the memory
reclock script (`ramnv50.c`, 15.6), not by the engine-clock script above.

`0x1098` (PBUS DEBUG_6) bit 3 = HWSQ_ENABLE: with it clear, scripts run but flag overrides are ignored and MMIO writes from the
script stall until it is set. Bit 4 = override read mode: 1 = an MMIO read of an overridden bit returns the overridden value, 0 =
the value before the override. FB_PAUSE works regardless of bit 3.

Script buffer: the bytes are packed little-endian into words, at most 512 bytes; the rest of the last word is padded with 0x7f, and
the word count uploaded is (bytes + 4) / 4 (so a script that ends on a word boundary gets one extra word of 0x7f padding).

Execution: G80-G92: clear `0x1098` bit 3 (HWSQ_ENABLE); `0x1304 = 0`; write the script words to `0x1400 + i × 4` (at most 64 words); set bits 4:3 of
`0x1098`; `0x130c = 3`; poll `0x1308` bit 8 clear (2 s). G94 and later: the same with `0x1318 = 0` before the upload, the script at
`0x080000` (at most 128 words) and `0x130c = 1`.

### 15.3 GT215 family and MCP89: clocks and PMU

GT215 introduced a new clock tree (`clk/gt215.c`): each domain has a source control at `0x4120 + idx × 4` and the main PLLs are at
`0x4200` (core), `0x4220` (shader) and `0x4000` (memory), with reference PLLs at `0xe820` and `0xe8a0`.

- Source control word (idx): bit 8 = enabled; bit 10 = 108 MHz alternative output; bits 13:12 select: 0 = crystal (if bit 9 clear),
  2 = 100 or 108 MHz (bit 6), 3 = VCO path: bit 0 = VCO enabled, bits 5:4 pick the VCO (0 = crystal, 2 = PLL `0xe820`, 3 = PLL
  `0xe8a0`), output = VCO × 2 / (bits 21:16 + 2).
- PLL read: if ctrl bit 3 is clear and bit 0 set: M = coef bits 7:0, N = bits 15:8, P = bits 21:16 (forced to 1 for the `0xe8xx` PLLs),
  input = source idx; if bit 3 is set the PLL is bypassed and the output is source idx + 0x10. out = input × N / (M × P).
- Domain indices: core 0x00 (PLL `0x4200`), shader 0x01 (`0x4220`), memory 0x02 (`0x4000`), display 0x20, vdec 0x21, PMU 0x25; host from
  `0xc040` bits 29:28 (0 = source 0x1d).
- The reference of the `0xe8xx` PLLs is the crystal; on MCP89 it is `0x471c` × 1000 kHz.

Engine reclocking on GT215 (core, shader, display, vdec, host; nvkm `gt215_clk_calc`/`gt215_clk_prog`):

1. Calculate each domain. Source word for a divider: 27 MHz = `0x00000100`, 100 MHz = `0x00002100`, 108 MHz = `0x00002140`;
   otherwise divide the domain's VCO: sdiv = min(2 × VCO / f, 65), out = 2 × VCO / sdiv, and if out exceeds f + 3 MHz use sdiv + 1
   (prefer a slower clock). Only sdiv > 4 is used: source word = ((sdiv - 2) << 16) | `0x3100`. Core (idx 0x10, PLL `0x4200`) and
   shader (idx 0x11, PLL `0x4220`) use the divider if it lands within -2 MHz .. +3 MHz of the target, else a PLL. For a PLL, first
   set the PLL's input source (idx - 0x10) to the PLL table's reference frequency (it must be one of the divider values), then
   search: P = VCO max / f clamped to [minP, maxP]; M from (ref + max input) / max input up to (ref + min input) / min input, within
   the table's M range; N = f × P × M / ref, rounded to nearest; skip N below min, stop above max; keep the smallest error.
   Coefficient = P << 16 | N << 8 | M. Host: 277 MHz means "use the fixed 277 MHz output", otherwise a divider on source 0x1d.
   fb_delay = max((core kHz + 7566) / 15133, 18).
2. Prepare: mask `0x020060` bits 18:16 to 0 and set `0x002504` bit 0 (halt the engines); wait until `0x000100` reads 0 (no pending
   interrupt; 2 s); pause PFIFO (10.10); wait for `0x002504` bit 4; wait until `0x00251c` bits 5:0 are all set.
3. Core: if the new fb_delay is larger than `0x10002c`, write it first; program the PLL (below) at `0x4200` with source idx 0; if the
   new fb_delay is smaller, write it after. If the core uses a PLL, an intermediate divider clock ("core_intm") is programmed first
   the same way.
4. Program a PLL (ctrl = PLL base, coef = base + 4, src0 = `0x4120 + idx × 4`, src1 = `0x4160 + idx × 4`):
   - With a PLL: if ctrl bit 3 (bypass) is clear, set bits 8 and 0 of src1, set ctrl bit 3 and wait 20 µs (run from src1 meanwhile).
     Mask src0 `0x003f3141` = `0x101` | input source word; write coef; set ctrl bits 0x15, clear bit 4; wait for ctrl bit 17 (lock;
     2 s; on timeout set bit 4 again, disable src0 and give up); set bit 4, clear bit 3, disable src1 (clear its bit 8, then bit 0).
   - With a divider: mask src1 `0x003f3141` = `0x101` | source word; set ctrl bits 3 and 4; wait 20 µs; clear ctrl bit 0; disable
     src0.
5. Shader: the same at PLL `0x4220`, idx 1. Display: mask `0x4120 + 0x20 × 4` with `0x003f3141` = `0x101` | word; vdec likewise at
   idx 0x21.
6. Host: for 277 MHz, if `0xc040` bits 29:28 are 0, set bit 29 and disable source `0x4194` (idx 0x1d); otherwise program idx 0x1d
   and, if bits 29:28 are 2 or 3, clear them. Then write `0xc044 = 0x3e` (nvkm's comment calls it an idle clock-gating factor).
7. Finish: resume PFIFO; clear `0x002504` bit 0; mask `0x020060` bits 18:16 to `0x00040000`.

Reclocking memory on GT215 uses the PMU's MEMX process (15.6).

PMU (falcon at `0x10a000`, microcode built into nvkm):

1. If the PMU is enabled (`0x022210` bit 0 set): `0x10a014 = 0xffff` (mask interrupts), wait until `0x10a04c` reads 0 (2 s).
2. Reset: toggle bit 0 of `0x022210` (clear, set, read back).
3. Wait until `0x10a10c` bits 2:1 are clear (memory scrubbing done).
4. Upload data: `0x10a1c0 = 0x01000000`, words to `0x10a1c4`. Upload code: `0x10a180 = 0x01000000`, words to `0x10a184` with
   `0x10a188 = i >> 6` before every 64th word.
5. Start: `0x10a10c = 0`, `0x10a104 = 0`, `0x10a100 = 2`.
6. Wait for `0x10a4d0` (host-to-PMU queue: base bits 15:0, size bits 31:16) and `0x10a4dc` (PMU-to-host queue) to become non-zero.
7. `0x10a010 = 0xe0` (enable interrupts 5, 6, 7).

Messages are 16 bytes (process, message, data0, data1). Process ids are four-character codes stored little-endian: kernel 0x52544e49
('INTR'),
'IDLE', 'HOST', 'MEMX', 'PERF', 'I2C_', 'TEST'. Send: put = `0x10a4a0`; the queue is full when `0x10a4b0` == put ^ 8; lock the data
port by writing `0x10a580 = 1` until it reads 1; `0x10a1c0 = 0x01000000 | (((put & 7) << 4) + send base)`; four words to
`0x10a1c4`; `0x10a4a0 = (put + 1) & 0xf`; `0x10a580 = 0`. Receive (on interrupt bit 6): get = `0x10a4cc`; empty when it equals
`0x10a4c8`; lock with `0x10a580 = 2`; `0x10a1c0 = 0x02000000 | (((get & 7) << 4) + recv base)`; read four words from `0x10a1c4`;
`0x10a4cc = (get + 1) & 0xf`; `0x10a580 = 0`. Stop: `0x10a014 = 0x60`.

`0x10a580` is the data-port lock: 1 = host sending, 2 = host receiving, 3 = MEMX script upload; the host writes its value until it
reads back, and writes 0 to release it. A send that expects a reply waits for the reply message of the same process.

PMU processes of nvkm's microcode (`pmu/fuc/*.fuc`, ids in `fuc/os.h`):

| Process | Id | Messages and behaviour |
|---|---|---|
| kernel | 'INTR' 0x52544e49 | Internal: KMSG_FIFO (0) delivers a host queue entry, KMSG_ALARM (1) a timer expiry to a process |
| IDLE | 'IDLE' 0x454c4449 | The scheduler's idle loop; no host messages |
| HOST | 'HOST' 0x54534f48 | Moves messages between the queues and the processes |
| MEMX | 'MEMX' 0x584d454d | Memory-reclock script engine (15.6). INFO (0) with data0 = DATA (0) returns the script area (base, size); with data0 = TRAIN (1) returns the training result area (base, size in bytes). EXEC (1) with data0 = script start, data1 = script end runs the script and replies with the time the memory was paused (ns) and the PMU input word |
| PERF | 'PERF' 0x46524550 | Present but does nothing in nvkm's microcode |
| I2C_ | 'I2C_' 0x5f433249 | RD08 (0): data0 = port (bits 31:24), device address (23:14), register (7:0); reply data1 bits 7:0 = value. WR08 (1): same fields, data0 bit 8 = sync (reply when done), data1 bits 7:0 = value |
| TEST | 'TEST' 0x54534554 | Self-test process |

### 15.4 Thermal and fan

- G80: enable the sensor by clearing `0x20010` bit 30, wait 20 ms. Raw value = `0x20014` bits 13:0. Temperature = raw × slope_mult /
  slope_div + offset_num / offset_den + offset_constant - 8, with the constants from the VBIOS thermal table; unusable if any is 0.
- G84 and later: if fuse `0x1a8` (read `0x021000 + 0x1a8` with `0x1084` bit 11 set) equals 1, enable the sensor (mask `0x20008`
  0x80008000 → 0x80000000, `0x2000c` 0x80000003 → 0) and wait 20 ms; temperature in °C = `0x20400`. Without that fuse the sensor is
  not usable.
- Alarms (G84+): `0x20000 = 0x3ff` (both directions for all five thresholds, 5.6); thresholds: shutdown `0x20480` (hysteresis
  `0x20484`), critical `0x204c0`, fan boost `0x204c4`, down-clock `0x20414`, and a fifth one at `0x20418` that nvkm does not program.
  Interrupt status `0x20100` bits 9:0, reaching the CPU through PBUS bit 16 (14.5) on G84-GT200 and MCP7x. Bits: 0x001 `0x20418`,
  0x002 down-clock (`0x20414`), 0x004 shutdown (`0x20480`), 0x008 fan boost (`0x204c4`), 0x010 critical (`0x204c0`).
- The hardware has no hysteresis for the down-clock, fan-boost and critical thresholds, so the driver emulates it on each interrupt:
  read the temperature; if the threshold register currently equals the alarm temperature (the alarm just fired going up), write
  temperature - hysteresis to it; otherwise (it fired going down) write the alarm temperature back. Then acknowledge with
  `0x20100 = 0xffffffff` and `0x1100 = 0x10000` (PBUS). The shutdown threshold has its own hysteresis register.
- GT215, GT216, GT218 and MCP89: nvkm's PTHERM code for these chips has no interrupt handler and does not program the threshold
  registers or `0x20000`; it compares the temperature with the VBIOS thresholds by polling in software (its fini still writes
  `0x20000 = 0` and acknowledges `0x20100`). nvkm's GT215 PMC table nevertheless assigns `INTR_0` bit 19 (0x00080000) to PTHERM,
  matching envytools (`docs/hw/bus/pmc.rst`: PTHERM has its own PMC line from GT215, instead of reaching the CPU through PBUS
  bit 16), and envytools' PTHERM hardware test skips the PBUS-routed alarm checks on chipset 0xa3 and later. A driver that wants
  hardware alarms on these chips programs the G84 registers and handles `0x20100` from a PMC bit 19 handler; polling, as mainline
  does, also works (Open gaps: the interrupt path needs a hardware test).
- The thresholds and `0x20000`/`0x20100` bit assignments above are those of nvkm, cross-checked against envytools'
  `hwtest/nv84_ptherm.cc`, which also documents the state bits 24:20 of `0x20000`, the filter register `0x20078` and the way to force
  a temperature for testing (5.6 table).
- Fan PWM (all chips): the fan GPIO line maps to a PWM: line 4 → control `0xe100` bit 4, PWM 0; line 9 → `0xe100` bit 9, PWM 1; line
  16 → `0xe28c` bit 0, PWM 0 (lines 4 and 16 both use PWM 0). Enable with `mask(ctrl, 0x00010001 << line, 1 << line)`.
  Divisor `0xe114 + pwm × 8`, duty `0xe118 + pwm × 8` written with bit 31 set. PWM clock: on chips after G80 and before G94,
  (100 MHz >> `0x410c`) × 10 / 24 if `0xc040` bit 23 is set, else (crystal Hz >> `0x410c`) / 20; otherwise crystal Hz / 20.
- Fan tachometer (GT215+): `0xe720` bits 1:0 = 2 to reset, `0xe724` = crystal × 1000 (one second), `0xe720` bits 20:16 = GPIO line,
  set bit 0, clear bit 1; count of pulses in `0xe728` bits 15:0.
- GPIO set (line < 32): register `0xe104`, `0xe108`, `0xe280`, `0xe284` for lines 0-7, 8-15, 16-23, 24-31; shift = (line & 7) × 4;
  write bits 1:0 = (input ? 1 : 0) << 1 | value; read the sensed level in bit 2. G80-G92 have 16 GPIO lines (`0xe104`, `0xe108`
  only); G94 and later have 32.
- GPIO reset at init, for each VBIOS GPIO table entry (except function 0xff, unused): line = entry bits 4:0, function = bits 15:8,
  default level = bit 24, unk0 = bit 25, unk1 = bit 26. Drive the line to its default (output). Then write
  `(unk1 << 16) | unk0`, shifted left by `line & 15`, into `0xe100` (lines 0-15) or `0xe28c` (lines 16-31) under the mask
  `0x00010001 << (line & 15)`. The meaning of the two control bits is unknown (the same bits enable the PWM output above).

### 15.5 Reset

- Engines: toggle their bits in `0x200` (5.1). After a PGRAPH reset the whole init sequence (7.4) must run again, including the
  ctxprog upload, and every channel's PGRAPH context is lost unless it was saved.
- PFIFO channel recovery after a fault: stop the channel (clear `0x2600` bit 31), remove it from the runlist, kick its contexts
  (10.8).
- Whole GPU: neither nvkm, envytools nor the PCI configuration space of these chips offers a function-level reset. What brings the
  chip back to a known state is a re-POST: run the VBIOS init scripts again (devinit, [VideoBios.md](VideoBios.md)). nvkm does this
  when the option NvForcePost is set and after every suspend (below); there is no other reset path in the sources (Open gaps).
- Suspend (nvkm `nouveau_drm.c` and the subdev `fini` hooks; the same on every chip of the family):
  1. Suspend the display (heads off, state saved).
  2. Evict every buffer from VRAM to system memory.
  3. Wait for the kernel's channels (copy channel, main channel) to go idle; then suspend the fences.
  4. Suspend the object tree: every engine and subdev runs its `fini`; instance memory copies each object (page tables, RAMFC,
     RAMHT, context images) into system memory; devinit marks that a re-POST is needed on resume unless the suspend is a power-off.
  5. Save the PCI configuration space, disable the device, enter D3hot, wait 200 µs.
- Resume: D0, restore the PCI configuration, enable bus mastering; resume the object tree, which first re-runs devinit (the VBIOS
  init scripts, so memory and clocks are set up again), then reinitialises every subdev and engine, writes the instance-memory
  copies back, reloads firmware and ctxprogs; then resume the fences and the display, and re-check hot-plug state.
- VRAM content is not relied on across suspend: everything that matters is copied out first. Runtime power management (switching
  the GPU off while idle) is only enabled by default on Optimus and older hybrid-graphics ("v1 DSM") laptops, with a 5-second autosuspend delay, and uses the same path.

### 15.6 Memory reclocking

nvkm reclocks memory only when user space selects a performance level through its pstate interface (the boot clocks stay
otherwise) and the VBIOS has the tables; the option NvMemExec=0 builds the script but does not run it. The VBIOS tables involved (performance,
memory map / ramcfg selected by the memory strap, timing) are described in [VideoBios.md](VideoBios.md).

#### Memory-controller timing registers

`0x100220`-`0x100240` are nine timing words, T0-T8. nvkm computes them from a VBIOS timing entry of version 0x10 (fields CL, CWL, WR,
RP, RAS, RFC, RC, RCDRD, RCDWR, RRD, WTR and two unnamed fields at entry offsets 0x0d and 0x12); if the entry is absent it reads
the current words and derives CL = (T3 bits 7:0) + 1, CWL and WR from them. G80-GT200 layout (`ramnv50.c`; GT215's `ramgt215.c`
uses the same nine registers with its own formulas):

| Word | Bits 31:24 | Bits 23:16 | Bits 15:8 | Bits 7:0 |
|---|---|---|---|---|
| T0 `0x100220` | RP | RAS | RFC | RC |
| T1 `0x100224` | WR + 1 + CWL | max(field 0x12, 1) | WTR + 1 + CWL | 3 + CL - CWL |
| T2 `0x100228` | CWL - 1 | RRD | RCDWR | RCDRD |
| T3 `0x10022c` | u - 2 + CL | u | CL - 1 | CL - 1 |
| T4 `0x100230` | unchanged | unchanged | field 0x0d | field 0x0d |
| T5 `0x100234` | RFC | max(RCDRD, RCDWR) | CL + 3 (DDR2) or CL + 2 (GDDR3) | RP |
| T6 `0x100238` | (see below) | | | |
| T7 `0x10023c` | unchanged | CL - 1 | unchanged | unchanged |
| T8 `0x100240` | unchanged | unchanged | unchanged | CL - 4 (DDR2) or CL - 2 (GDDR3) |

u = 0x16, or on GT200 (0xa0) 0x19 + the memory-map bit at byte 0x16 mask 0x40. T6 = (0x2b + CL - CWL) << 16 | max(CWL - 2, 1) << 8 |
(0x2e + CL - CWL); on GT200: (0x2d + CL - CWL + that bit) << 16 | CWL << 8 | (0x2f + CL - CWL). If the timing entry has no CWL, it
is CL - 1 for DDR2 and (current T2 bits 31:24) + 1 for GDDR3. envytools' rnndb names T0 bits 31:24 "RC" where nvkm puts RP; the
values written are nvkm's (mainline).

#### GDDR3 mode registers (nvkm `gddr3.c`)

MR0 = `0x1002c0`, MR1 = `0x1002c4`, MR2 = `0x1002e0`, MR3 = `0x1002e4` (rank B at +8). If MR2 bit 0 is set the "high" CL table applies.

| CL | 5 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Code (low table) | 5 | 7 | 0 | 1 | 2 | 3 | 8 | 9 | 6 | - | - | - |
| Code (high table) | - | - | - | - | 2 | 3 | 4 | 5 | 6 | 7 | 0 | 1 |

| WR | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 |
|---|---|---|---|---|---|---|---|---|---|---|
| Code | 0 | 2 | 3 | 4 | 5 | 6 | 7 | 0 | 1 | 1 |

(nvkm notes that WR 4, 6, 12 and CL 13, 14 appear in only some GDDR3 data sheets.) CWL must be 1-7. MR0: bits 11:9 = CWL, bits 6:4 =
CL code bits 2:0, bit 2 = CL code bit 3 (other bits kept). MR1: bits 3:2 = ODT, bits 9:8 = drive strength (RON), bits 5:4 = WR code
bits 1:0, bit 7 = WR code bit 2, bit 6 = DLL off (other bits kept). DDR2 and DDR3 use nvkm's `sddr2.c`/`sddr3.c` (JEDEC encodings)
and are reclocked only on GT215 and later.

#### G80 to GT200 (HWSQ script, nvkm `ramnv50.c`)

Only GDDR3 boards: other memory types make the mode-register calculation fail and the reclock is refused. Steps, all inside one HWSQ
script (15.2) except the calculation:

1. Calculate: choose the first VBIOS performance entry (version 0x25-0x3f) whose memory clock is at least the target; take its
   memory-map entry for the board's strap; compute T0-T8 and the mode registers; compute MPLL coefficients (N1, M1, P) from the
   VBIOS PLL limits for `0x4008`.
2. On chips up to G96, if the ramcfg bit at byte 3 mask 0x02 is clear: clear `0x100710` bit 9. Clear `0x100200` bit 11.
3. Wait for vblank on the largest head (12); `0x611200 = 0x3300` (display); `0x002504 = 1` (freeze PFIFO); wait 8 µs; pause memory
   (FB_PAUSE, wait for FB_PAUSED); wait 2 µs.
4. If the timing entry asks for ODT: drive the ODT GPIO (function 0x2e) on, then wait 20 µs.
5. Precharge all (`0x1002d4 = 1`), two refreshes (`0x1002d0 = 1` twice), auto-refresh off (`0x100210 = 0`), self-refresh on
   (`0x1002dc = 1`).
6. MPLL: mask `0xc040` with 0xc000c000 → 0x0000c000; mask `0x4008` with 0x4200 → 0x200 | (memory-map bit 0x16/0x40 << 14); `0x400c`
   bits 15:0 = N1 << 8 | M1; mask `0x4008` with 0x91ff0000 → (0x90000000 if the target is at most 750 MHz, else 0x80000000) | bias
   P << 19 | P << 22 | P << 16. G92 and later: `0x100da0` = 0x10 (≤ 750 MHz) or 0. Drive the FBVDDQ GPIO (function 0x18) to the
   ramcfg's level. Wait 96 µs.
7. Mask `0x4008` with 0x2200 → 0x2000. Self-refresh off (`0x1002dc = 0`), precharge (`0x1002d4 = 1`), auto-refresh on (`0x100210 =
   0x80000000`); wait 12 µs.
8. Mode registers: write MR1 then MR0 (forced even if unchanged). Timings, in this order: T3, T1, T6, T7, T8, T0, T2, T4, T5.
9. `0x10021c` bit 16 cleared unless the ramcfg bit 3/0x02 is set; `0x100200` bit 12 = inverse of ramcfg bit 4/0x02. Rebuild
   `0x100710`, `0x100714`, `0x100718`, `0x10071c` from ramcfg bits (nvkm `ramnv50.c` lists each bit; meanings unknown). If the memory
   map has bit 0x16/0x20: `0x1005a0` = ramcfg bytes 7, 6, 5 (bits 23:16, 15:8, 7:0), `0x1005a4` = bytes 9, 8, clear `0x10053c` bit 12;
   else set `0x10053c` bit 12. Write MR1 again.
10. ODT GPIO off if the timing entry does not ask for it. Unless the DLL is to stay off: DLL reset (set MR0 bit 8, clear it, wait
    24 µs).
11. Resume memory (wait for FB_PAUSED to clear); `0x611200 = 0x3330`; `0x002504 = 0`.
12. Afterwards (still in the script): set `0x100200` bit 11 if the memory map has bit 0x17/0x02; clear `0x4008` bit 14 if bit
    0x16/0x40 is clear; set `0x10021c` bit 16 and (up to G96) `0x100710` bit 9 if ramcfg bit 3/0x02 is set.

#### GT215, GT216, GT218 (PMU MEMX script, nvkm `ramgt215.c`)

DDR2, DDR3 and GDDR3 are supported. The script is built on the host and executed by the PMU (`MEMX`), because the PMU can run it
while host accesses are blocked.

MEMX script format (`pmu/memx.c`, `fuc/memx.fuc`): the host asks MEMX for its data area (INFO/DATA → base, size), takes the data
port with `0x10a580 = 3`, sets `0x10a1c0 = 0x01000000 | base` and streams packets to `0x10a1c4`: a header word (word count << 16 |
opcode), then the words. Consecutive commands with the same opcode share one packet (WAIT, DELAY and VBLANK are always sent alone).
It reads the end position back from `0x10a1c0` bits 23:0, releases the port and sends EXEC (base, end).

| Opcode | Name | Words | Action in the PMU |
|---|---|---|---|
| 1 | ENTER | 0 | Block host access: GT215 sets `0x1610` bits 1:0 to 2 (the GF100 build changes `0x1620`/`0x26f0` instead), raises the PMU's FB_PAUSE output and waits until it is set; records the start time |
| 2 | LEAVE | 0 | Records the end time, drops FB_PAUSE and waits for it to clear, clears `0x1610` bits 5:4 and 1:0 |
| 3 | WR32 | 2 × n | Register writes (address, data) |
| 4 | WAIT | 4 | Poll (address & mask) == data for up to the given ns |
| 5 | DELAY | 1 | Wait ns |
| 6 | VBLANK | 1 | Wait for the end, then the start, of vblank on head 0 or 1 (PMU input bits 3 and 5); other values do nothing |
| 7 | TRAIN | 0 | GT215 memory link training (below); results stored in the TRAIN area |

Link training (only when the VBIOS training table, the one the BIT 'M' entry points to at offset 0x05 (nvkm `M0205`), has an entry of type 5;
done once, at the first reclock):

1. Setup: allocate 32 KiB of VRAM; `0x100538 = 0x10000000 | address >> 16`, `0x1005a8 = 0xffff`, set `0x10f800` bit 0; load the
   16-word pattern (0xaaaaaaaa, 0xcccccccc, 0xdddddddd, 0xeeeeeeee, 0, 0x11111111, 0x44444444, 0xdddddddd, 0x33333333, 0x55555555,
   0x77777777, 0x66666666, 0x99999999, 0x88888888, 0xeeeeeeee, 0xbbbbbbbb) 48 times into `0x10f8c0`/`0x10f900` and
   `0x10f8e0`/`0x10f920` (index register written with i << 8 | i before each word); write the pattern twice into the buffer
   through the PRAMIN window (`0x1700` = address >> 16; offsets 0 and 0x100); save `0x100720`, `0x1111e0`, `0x111400`.
2. Training run: switch to the training frequency from the table, then a script: clear `0x100200` bit 11, `0x611200 = 0x3300`,
   vblank, wait for `0x611200` bits 1:0 = 0, `0x1610` bits 7,1:0 = 3, clear `0x100080` bit 5, clear `0x10f804` bit 31,
   `0x1700 = 0`, TRAIN. In TRAIN the PMU tries 4 settings of `0x1111e0` (0x02000000 | n × 0x101) × 16 settings of `0x100720`
   (0x1111 × i in both halves), each time pulsing `0x100080` bit 5, starting a test with `0x10053c = 0x80003002` and waiting for
   `0x100560` bit 31, and records the 64 result words. Then restore `0x10f804` bit 31, `0x10053c = 0`, the saved three registers,
   `0x100080` bit 5, `0x1700`, `0x1610`, `0x611200 = 0x3330`, `0x100200` bit 11; and switch back to the old frequency.
3. Evaluation: for each of the 8 byte lanes find the first and last passing setting (result bit 0x101 << lane, entries with bit 31
   valid), take the middle, count which group of 16 it falls in; the most common group g gives `0x1111e0 = 0x02000000 | (g + 3) ×
   0x101`; each lane's middle, clamped into that group, gives its nibble of `0x100720`; `0x111400 = 0`.

Reclock script (calculation as for G80, but the memory-map entry comes from the frequency directly, version 0x10 tables):

1. Before the script: if ramcfg byte 2 bit 0x10 is set clear `0x111104` bits 10:9, else set `0x111100` bit 30 and clear `0x111104`
   bits 8:7. Clear `0x100200` bit 11. If the new clock uses the PLL and the old one did not, program the source `0x4128` and lock
   the PLL (`0x4004` = coefficients, set `0x4000` bit 0, clear bit 4, wait up to 64 µs for bit 17, set bit 4).
2. Vblank; `0x611200 = 0x3300`; freeze PFIFO (`0x2504` bit 0), wait 10 µs, wait for `0x2504` bit 4; ENTER; wait 2 µs.
3. Unless ramcfg byte 2 bit 0x10: mask `0x111100` 0x04020000 → 0x00020000 (GDDR3) or 0x04020000. If the DLL is to be turned off:
   DDR3 → precharge and write MR1 when its bit 0 is clear; GDDR3 → write MR1 when its bit 6 is clear (1 µs waits).
4. ODT GPIO on if requested; precharge, two refreshes, auto-refresh off, self-refresh on, wait 2 µs. GT215 (0xa3) at ≤ 500 MHz:
   set `0x100700` bits 2:1.
5. FBVDDQ change, with the PLL bypassed while the GPIO switches.
6. Clock switch, four cases: PLL → PLL goes through a 324 MHz divider clock first (`0x4000` bit 2, source `0x4168` = 0x00083101,
   bypass bit 3, `0x1110e0` bits 19, 15, `0x4018 = 0x1000`, relock the PLL with the new coefficients); to a PLL: set `0x4000` bits
   8, 2, 0, `0x4018 = 0x1000 | r`, `0x100da0`; to a divider: source `0x4168`, mask `0x4000` 0x108 → 8, `0x1110e0` bits 19 and 15,
   `0x4018 = 0x9000 | r`, `0x100da0`. r = 0x10000000 (≤ 750 MHz) | 0x4000 if the DLL stays on; `0x100da0` = 0x10 at ≤ 750 MHz. Wait
   20 µs.
7. If the memory map has byte 4 bit 0x08: write `0x1005a0`, `0x1005a4`, `0x10f804` from ramcfg bytes and clear `0x10053c` bit 12.
   Otherwise apply the training result (`0x100080 = 0x1020`, `0x111400`, `0x1111e0`, `0x100720`) if training was done, set
   `0x10053c` bit 12, clear `0x10f804` bit 31, and write `0x100760`, `0x1007a0`, `0x1007e0` (mask 0x22222222) = 0x22222222 at ≤ 750
   MHz, else 0. GT215 above 500 MHz: clear `0x100700` bits 2:1.
8. With a PLL: `0x1110e0` mask 0x88000 → 0x11000, clear `0x4000` bit 3 (leave bypass). Self-refresh off, precharge, auto-refresh on,
   wait 2 µs.
9. Mode registers MR2, MR1, MR0 (only those that change, 1 µs each). Timings T3, T1, T6, T7, T2, T4, T5, T0, T8.
10. `0x100200` bit 12 = inverse of ramcfg byte 2 bit 0x08; rebuild `0x100714`, `0x100718`, `0x10071c`, `0x111100` from the ramcfg and
    memory type (per-bit rules in `ramgt215.c`; GT218 differs).
11. ODT off if not requested; DLL reset (MR0 bit 8 set, 1 µs, cleared, 1 µs) unless the DLL stays off; wait 31 µs (GDDR3) or 14 µs;
    DDR3: `0x100264 = 1`, 2 µs. Pulse `0x100700` bit 24.
12. LEAVE; `0x611200 = 0x3330`; set `0x100200` bit 11 if the memory map asks; restore `0x111104`/`0x111100` bit 30; turn off the
    unused clock source (`0x4168` bits 0 and 8 after a PLL switch; else `0x4000` bit 0 and `0x4128` bits 0 and 8).

Around the script the host sets `0x1534` bit 1, and afterwards clears `0x2504` bit 0 and `0x1534` bit 1 and sets bit 4 of
`0x616308` and `0x616b08` (nvkm: avoids display flicker). The meanings of `0x1534`, `0x1610`, `0x100700`-`0x10071c`, `0x111100`
and the other bits written from ramcfg flags are not documented anywhere (Open gaps); a driver reproduces nvkm's values.

## 16. Quirks and workarounds

- **G80 PFIFO context kick hang.** On G80, PFIFO waits for every engine to acknowledge a context kick; an engine that cannot answer
  hangs it forever. Set `0xb860` bit 0 during the kick (10.8). G84+ use `0x2520` to exclude engines instead.
- **CACHE1 GET wraps at 0x800** on G80-family chips although the register counts to 0xffc (14.2).
- **Channel ids 0 and 127** are not used.
- **PGRAPH TLB flush** must wait for PGRAPH to be idle on G84 and later (9.3), except MCP79/7A where nvkm skips this (no tlb_flush
  hook in its GR implementation; a plain flush is done).
- **MSI** is broken on MCP77/78 (0xaa).
- **BSP on G92** is disabled by default (nvkm); the copy engine on MCP89 is disabled by default.
- **PCIe extended tags:** if the device cannot use extended tags, clear `0x41c` bits 6:5 (4).
- **Shader clock** must stay at least twice the core clock on some chips when reclocking (15.1).
- **Thermal sensor** on G84+ is only valid when fuse 0x1a8 reads 1 (15.4).
- **Context pointer word 3** in nvkm uses the low half of the start address where the high half belongs (10.8).
- **The 0x400-word pad** after the PGRAPH context image: nvkm adds it with a comment that it does not know why (8.1,
  [NV50Tesla.Context.md](NV50Tesla.Context.md)); keep it.
- **FB_PAUSE blocks MMIO on G80+**: while an HWSQ or MEMX script holds memory paused, the CPU cannot even read registers, so every
  step between pause and resume must be in the script (15.2, 15.6).
- **Compute grid z** must be looped in software: the hardware grid is two-dimensional (11.9).
- **M2MF line limit** of 2047 lines per pass; Mesa switches to the 2D engine for rows wider than 64 KiB on tiled surfaces (11.7).
- **SIFC uploads**: Mesa uses an R8 linear destination of width 65536 whose address is rounded down to 256 bytes, with the rest of
  the offset as the x position (11.7); the alignment the 2D engine requires is not documented.
- **Memory reclock** must wait for vblank on the largest active head (12).
- **GT215 VBIOS init scripts and absent partitions.** On GT215, GT216 and GT218 (the chips using nvkm's gt215 devinit; MCP89 has
  its own devinit without this filter) the init scripts can write per-partition registers of partitions the board does not have,
  and such a write upsets the register interface for a while. Drop a script write when its address lies in one of the ranges below
  and (address / stride) & 7 is at or beyond the partition count, popcount(`0x1540` bits 23:16). The index uses the absolute
  address, not the offset from the range start, and is compared with the count, not with the fuse mask (as nvkm does):

  | From | To | Stride |
  |---|---|---|
  | 0x100720 | 0x1008bc | 4 |
  | 0x100a20 | 0x100adc | 4 |
  | 0x100d80 | 0x100ddc | 4 |
  | 0x110000 | 0x110f9c | 4 |
  | 0x111000 | 0x11103c | 8 |
  | 0x111080 | 0x1110fc | 4 |
  | 0x111120 | 0x1111fc | 4 |
  | 0x111300 | 0x1114bc | 4 |

## 17. Kernel-to-user interface

How the Linux nouveau driver exposes this hardware (`include/uapi/drm/nouveau_drm.h`), as a model for an equivalent interface:

| Ioctl (DRM_COMMAND_BASE +) | Purpose |
|---|---|
| 0x00 GETPARAM | Query: PCI vendor (3), device (4), bus type (5), FB size (8), AGP size (9), chipset id (11), VM VRAM base (12), GRAPH_UNITS (13, the value of `0x1540`), PTIMER time (14), has BO usage (15), has page flip (16), max pushes per exec (17), VRAM BAR size (18), VRAM used (19), has VMA tile mode (20). |
| 0x02 CHANNEL_ALLOC / 0x03 CHANNEL_FREE | Create or destroy a channel with a VRAM and a GART ctxdma handle; returns the channel id and the notifier. |
| 0x07 NVIF | The generic object interface (class creation, methods) used by libdrm for objects such as 2D/3D/compute and video engines. |
| 0x10 VM_INIT, 0x11 VM_BIND, 0x12 EXEC | The newer explicit-VM interface (user-managed virtual addresses and syncobjs). |
| 0x40 GEM_NEW | Allocate a buffer: size, alignment, domain (CPU 1, VRAM 2, GART 4, MAPPABLE 8, COHERENT 0x10, NO_SHARE 0x20), tile mode and tile flags (the storage kind; NOUVEAU_GEM_TILE_COMP 0x00030000 asks for compression tags on NV50; layout mask 0xff00). |
| 0x41 GEM_PUSHBUF | Submit pushbuffer segments (each becomes an IB entry; bit 23 of the length = no prefetch) with a list of buffers and their domains; the kernel validates and fences them. |
| 0x42 GEM_CPU_PREP / 0x43 GEM_CPU_FINI | Wait for the GPU to finish with a buffer before CPU access. |
| 0x44 GEM_INFO | Return a buffer's size, domain, offset, map handle and tiling. |

The kernel side owns channels, RAMFC, RAMHT, the runlist, the VM page tables, context images, firmware loading and all interrupts.
User space owns the pushbuffer contents (all class methods), TIC/TSC tables, shader code and constant buffers, and fences through the
query mechanism. The software class (10.7) gives user space vblank-synchronised semaphore releases for page flips.

## 18. Implementation checklist

1. Identify the chip from BOOT_0; build per-chip tables (classes, engine sets, register variants: TP stride, MP base, trap mask,
   fault decoding width, pci/bus/gpio variants).
2. Map BARs; read the VBIOS; run devinit scripts when not posted.
3. PMC enable and interrupt plumbing; PBUS init; PTIMER setup.
4. PFB: trap mask, VRAM detection, IGP stolen memory and poller, system flush page.
5. Instance memory allocator over VRAM with the PRAMIN window; then BAR3 mapping and BAR flush.
6. VM: page directory and page tables (4 KiB and 64 KiB), PTE runs, kinds, compression tags, TLB flushes per client.
7. BAR1 and BAR3 address spaces and DMA objects.
8. PFIFO: init, channel table, runlist with double buffering, RAMFC/RAMHT/DMA objects, USERD, IB ring, channel teardown and context
   kick, pause.
9. Interrupt handlers for PFIFO (cache error with software methods, DMA pusher recovery, semaphore, non-stall), PGRAPH (data errors,
   all trap units, MP errors), PFB faults, PBUS, PTIMER, GPIO.
10. PGRAPH: ctxprog generator and upload, context image size and initial values per chip and unit mask, zcull init, TLB-flush wait.
11. Object creation for 0030, 502d, 5039, 50c0/85c0, 5097/8297/8397/8597/8697 and the software class.
12. User-mode stack: initial 3D state (7.5), render targets, shaders and code upload, TIC/TSC, vertex arrays and indexed draws, 2D and
    M2MF copies, queries and fences, compute launches.
13. Video and copy engines: PMPEG; xtensa loading (VP2); falcon loading (VP3/VP4, SEC, CE); their interrupts and contexts; CE methods;
    the user-mode decode methods and PCIPHER ([NV50Tesla.Video.md](NV50Tesla.Video.md)), given the non-free microcode.
14. Display: see [DisplayEvo.md](DisplayEvo.md).
15. Clocks (read on all chips; change with HWSQ; MCP77/79 15.1), PMU on GT215+ and its processes, memory reclock (15.6), thermal
    sensor and alarms, fan PWM and tachometer, GPIO, suspend/resume (15.5).
16. Performance counters (optional): PCOUNTER single, quad and record modes ([NV50Tesla.Pcounter.md](NV50Tesla.Pcounter.md)).
17. Test against Mesa's NV50 driver behaviour and the nouveau kernel driver on real G80/G9x/GT2xx/MCP7x hardware.

## 19. Open gaps

Sources searched for every item below: Linux nouveau (nvkm, nouveau_drm, the open falcon microcode), Mesa (nv50 driver, VP2 and VP3
video, the codegen), envytools (docs/hw, rnndb, hwtest, envydis, vdpow), linux-firmware (WHENCE and container headers only), and
the nouveau wiki. Nothing in this document was checked on hardware. No item is marked "(unverified)"; facts from one source only
name that source where they are given.

**Not needed by a driver** (hardware internals: a driver works by reproducing the documented values or by avoiding the case):

- Raw VRAM layout below the GOB: the bank swizzle and intra-GOB reordering per kind (only the partition interleave is documented,
  9.6). A driver never needs it: it maps tiled VRAM through BAR1 with the kind, or copies with the 2D engine, M2MF or the copy
  engine. To learn it anyway, write known patterns through BAR1 with a kind and read them back with kind 0.
- Registers known only by name or by the value drivers write. Driver use: write the values given. The registers: `0x250c`
  CHSW_DEBUG_1 (0x6f3cfc34); the BAR1 remapper `0x1900`-`0x197f` (zeroed); xtensa `+0x104`/`+0x10c` status values and
  `+0x108`/`+0x110` (8.3); `0x1534`, `0x1610` outside the MEMX ENTER/LEAVE use, `0x100700`-`0x10071c`, `0x111100` and the bits of
  the reclock that come from ramcfg flags (15.6); CFG0 bits 11 and 12; DBI bits 17:16. The P2P block at `0x1980` has its fields
  named (5.2), but how they make a peer transfer is not described; a single-GPU driver does not use it.
- 3D class methods named UNK in envytools and Mesa: UNK0FDC and UNK19C0 ("goes to PROP/ROP"), UNK1400_LANES (lane counts only),
  ZETA_ARRAY_MODE bit 16. Mesa's values are given (7.5, 11.1).
- Ctxprog: flag 0x0b, why nvkm saves area 1 again at the end, and why it pads the image with 0x400 words (8.1). The program is
  reproduced as nvkm generates it.
- Texture trap detail words and PROP trap words other than the fault address and the CUDA access word (14.3). They are logged,
  not decoded.
- The meaning of the VP2 parameter constants (0x654321, 0x3987654, 0x55001) and of most fields of the VP2/VP3 parameter
  structures. They are interfaces of NVIDIA's microcode, and Mesa's values are used as they are ([NV50Tesla.Video.md](NV50Tesla.Video.md)).
- PCOUNTER: most signal meanings (the `???` and `??` entries), CTR_CYCLES_ALT, CTRL bits 16 and 30, SPEC_SRC's second input, and
  the falcon signals marked unknown ([NV50Tesla.Pcounter.md](NV50Tesla.Pcounter.md)). PCOUNTER is optional; nvkm and Mesa do not
  use it on this family.
- Kind 0x7e (BLOCKLINEAR_128_MS4 in envytools) is rejected by nvkm's kind table, and BLOCKLINEAR_24 (0x44-0x46, 0x4b-0x4d) is GT200+
  in envytools but accepted everywhere by nvkm (9.5). No mainline path creates these kinds.

**No public source:**

- Whole-GPU reset: no function-level reset is described in any source. Re-POST through the VBIOS (15.5) is the only documented
  path.
- Whether the G80 external NVIO display chip has registers of its own (12).
- The video microcode is NVIDIA's and is not in linux-firmware. The nouveau wiki names an extraction route (8), but the per-chip
  list of files the extraction script produces is not in any reference tree.

**Needs a hardware test** (a source documents the behaviour, the sources disagree, or only hardware can decide):

- PLAYLIST_LEN `0x32ec` pending bit on G84+: nvkm polls bit 8, while envytools puts the count in bits 11:0 and the status bit at 12.
  Mainline follows bit 8. Test: write a playlist of more than 255 entries on a G84+ chip and see which bit clears.
- IB entry word 1 bit 8 (written 0 by every driver): set it on a test channel and compare the behaviour.
- IB entry word 1 bit 31 before GF100: NO_PREFETCH (envytools `dma-pusher.rst`, nvkm) or a size bit (envytools rnndb). Mainline
  uses NO_PREFETCH.
- GT215+ thermal alarms through PMC bit 19 (envytools and nvkm's MC table) instead of nvkm's polling (15.4). Test: program a low
  threshold and watch `0x100` bit 19 and `0x20100`.
- Z16 kinds 0x68-0x6f on G80-G98 (9.5): envytools says GT200+, while nvkm and Mesa use them on every chip. Test: render to a Z16
  surface with kind 0x6c on a G84, sample it, and compare both against the same scene with a pitch kind 0x00 surface.
- ZETA_ARRAY_MODE bit 16 (11.1), CP_ADDRESS as its own segment or an alias (11.9), how far the texture unit reads past a linear
  surface (9.6), and which addresses the 2D engine checks for DATA_ERROR 0x0b (11.7). Mesa's rules are given in those sections,
  together with the experiments.
- Which binding points other than the texture unit auto-size blocks (9.6). Avoid by never creating oversized blocks.

**Covered by other documents:** display (EVO) in [DisplayEvo.md](DisplayEvo.md); VBIOS tables, devinit scripts, PLL limits and
memory tables in [VideoBios.md](VideoBios.md); the shader ISA in [ShaderIsa.md](ShaderIsa.md) and
[ShaderIsa.Nv50Tesla.md](ShaderIsa.Nv50Tesla.md); falcon generalities in [Falcon.md](Falcon.md).
