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
  - `nv50/nv84_video*.c`, `nv50/nv98_video*.c`, `nouveau_vp3_video*.c` (video decoding).

## 3. Hardware overview

An NV50 GPU is a set of MMIO-addressed units behind one PCI function. The ones a driver touches:

| Unit | MMIO range | Purpose |
|---|---|---|
| PMC | 0x000000-0x000fff | Identification, engine enable/reset (`0x200`), top-level interrupt status and enable (`0x100`, `0x140`). |
| PBUS | 0x001000-0x001fff | Bus interface: MMIO fault interrupt, HWSQ sequencer, instance window base (`0x1700`), BAR control (`0x1704`-`0x1710`), unit fuses (`0x1540`, `0x154c`). |
| PFIFO | 0x002000-0x003fff | Channel scheduler and command fetcher (DMA pusher, CACHE1, method dispatch to engines). |
| USERD | 0xc00000-0xcfffff | Per-channel control page: PUT/GET pointers for the pushbuffer, 0x2000 bytes per channel. |
| PTIMER | 0x009000-0x009fff | 64-bit nanosecond timer and alarm. |
| PCOUNTER | 0x00a000-0x00afff | Performance counters (not described). |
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
| I/O ports | an I/O BAR after the memory BARs | small | Legacy access; not used by a native driver (unverified: not described in the sources). |
| Expansion ROM | ROM BAR | board dependent | Video BIOS image, see [VideoBios.md](VideoBios.md). |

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
| 0x000140 | INTR_EN_0 | Write 1 to arm the interrupt output, 0 to disarm it (disarm while the handler runs, then read back to post the write). |
| 0x000640 | INTR_ALLOW (not used on this family) | nvkm drives a per-unit allow mask here only from Fermi on; on every NV50-family chip, GT215 and MCP89 included, it uses only `0x100`/`0x140` and masks each unit in the unit's own enable register. Whether GT215 implements `0x640` is unverified; do not rely on it. |
| 0x000200 | ENABLE | One bit per unit; 0 holds the unit in reset. |

`INTR_0` bits:

| Bit(s) | Unit |
|---|---|
| 0x00000001 | PMPEG (G80-GT200) / PMSPPP (G98+) |
| 0x00000100 | PFIFO |
| 0x00001000 | PGRAPH |
| 0x00004000 | PCRYPT (G84) / PSEC (G98, MCP7x) |
| 0x00008000 | PBSP (G84) / PMSVLD (G98+) |
| 0x00020000 | PVP (G84) / PMSPDEC (G98+) |
| 0x00040000 | PMU (GT215+) |
| 0x00080000 | PTHERM (GT215+) |
| 0x00100000 | PTIMER |
| 0x00200000 | GPIO / I2C |
| 0x00400000 | PCE0 (GT215+) |
| 0x04000000 | PDISPLAY |
| 0x10000000 | PBUS |
| 0x00001101 / 0x0002d101 / 0x00429101 | PFB fault (MMU trap) on G80 / G84 and G98 / GT215: the FB handler is called when any of these bits is set, because the trap may be raised by any client unit (unverified exact meaning of the mask). |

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
| 0x001084 | FUSE_CTRL | Bit 11 = fuse read enable (set before reading `0x021000+`). |
| 0x001098 | HWSQ_CTRL | Bits 4:3: set both to arm the sequencer, clear bit 3 to stop it. |
| 0x001100 | INTR | W1C. Bit 3 = MMIO access fault, bit 16 = PTHERM alarm (G84-GT200, routed through PBUS). |
| 0x001140 | INTR_EN | Write 0x00010008 at init. |
| 0x001304 | HWSQ_ENTRY | Write 0 (entry point) before starting. |
| 0x001308 | HWSQ_STATUS | Bit 8 = sequencer running. |
| 0x00130c | HWSQ_START | G80: 3, G94+: 1 to start. |
| 0x001318 | HWSQ (G94+) | Write 0 before upload (unverified meaning). |
| 0x001400 | HWSQ_CODE (G80-G92) | 64 words of sequencer code. |
| 0x080000 | HWSQ_CODE (G94+) | 128 words of sequencer code. |
| 0x001540 | GRAPH_UNITS | 15:0 TP enable, 23:16 ROP/partition enable, 27:24 MP-per-TP enable, 30 video engines present. |
| 0x00154c | UNIT_FUSE2 | 0 PCIe version, 2 display present, 5 BSP/MSVLD present, 6 CIPHER/SEC/VIC present, 7 PCIe 5 GT/s, 9 CE present. |
| 0x001570, 0x001574 | SEMA_OFFSET, SEMA_VALUE (G80) | CPU-side semaphore release through a DMA object (see 10.7). |
| 0x001700 | PRAMIN_BASE | VRAM address >> 16 of the 1 MiB window at BAR0 `0x700000`. |
| 0x001704 | BAR_INST | Instance block of the BAR virtual spaces: address >> 12; bit 30 = valid (write once without, once with). |
| 0x001708 | BAR1_DMA | 0x80000000 \| (DMA object offset in that instance block >> 4). |
| 0x00170c | BAR3_DMA | 0x80000000 \| (DMA object offset >> 4). |
| 0x001710 | SEMA_DMA | 0x80000000 \| DMA object handle offset for the CPU-side semaphore release. |
| 0x001900 + i*4, i<8 | BAR unknown | Zeroed at BAR init (unverified meaning). |
| 0x009084, 0x009088 | MMIO_FAULT_ADDR, DATA | Faulting address (23:2) with bit 1 = write; data. |
| 0x060010, 0x060014 | SEMA_OFFSET, SEMA_VALUE (G84+) | As `0x1570`/`0x1574`. |

### 5.3 PFIFO

| Address | Name | Fields |
|---|---|---|
| 0x002044 | DMA_TIMESLICE | Write 0x01003fff at init (same value as RAMFC word 0x44). |
| 0x002100 | INTR | W1C. 0 CACHE_ERROR, 4 (0x10, unknown, acknowledge only), 12 DMA_PUSHER, 20 SEMAPHORE, 30 non-stall (G84+). |
| 0x002140 | INTR_EN | Write 0xbfffffff at init (non-stall disabled until a waiter asks for it). |
| 0x002500 | CACHES | Bit 0 = reassign (channel switching enabled). |
| 0x00250c | unknown | Write 0x6f3cfc34 at init (unverified meaning). |
| 0x002520 | ENGINE_IGNORE (G84+) | Bits 5:0: engines (id-1) that must not be waited on during a context kick. |
| 0x002600 + id*4, id<128 | CHANNEL | Bit 31 = enabled. Bits 30:0 = RAMFC address >> 12 (G80) or >> 8 (G84+). 0 = unbound. |
| 0x003200 | CACHE1_PUSH0 | Bit 0 = push enabled. |
| 0x003204 | CACHE1_PUSH1 | Bits 6:0 = current channel id. |
| 0x003220 | CACHE1_DMA_PUSH | Bit 0 = DMA pusher enabled. |
| 0x003228 | CACHE1_DMA_STATE | Bits 31:29 = error: 0 none, 1 CALL_SUBR_ACTIVE, 2 INVALID_MTHD, 3 RET_SUBR_INACTIVE, 4 INVALID_CMD, 5 IB_EMPTY, 6 MEM_FAULT. |
| 0x003240, 0x003244 | DMA_PUT, DMA_GET | Low 32 bits of the pushbuffer PUT/GET. |
| 0x003250 | CACHE1_PULL0 | Bit 0 = puller enabled; bit 8 = the current method goes to software (engine 0). Bit 4 HASH_FAILED, bit 12 HASH_BUSY. |
| 0x003258 | CACHE1_HASH | Bits 15:0 = instance of the last RAMHT lookup. |
| 0x00326c | CACHE1_SEMAPHORE | Bit 0 set to release a waiting acquire after a SEMAPHORE interrupt. |
| 0x003270 | CACHE1_GET | Read position in CACHE1 (byte offset, wraps at 0x800). |
| 0x003280 | CACHE1_ENGINE | 4 bits per subchannel: engine id of the object bound there (0 = software). |
| 0x0032ec | RUNLIST_COUNT | Write the entry count to submit; bit 8 = update pending. |
| 0x0032f4 | RUNLIST_ADDR | Runlist VRAM address >> 12. |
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
| 0x400040 | RESET_UNITS | Write a unit bit then 0 to reset a unit after a trap: 0x2 M2MF, 0x80 STRMOUT. |
| 0x40008c | CTXCTL_MODE | Write 4 to enable hardware context switching. |
| 0x400100 | INTR | W1C. 0 NOTIFY, 1 COMPUTE_QUERY, 4 ILLEGAL_MTHD, 5 ILLEGAL_CLASS, 6 DOUBLE_NOTIFY, 12 CONTEXT_SWITCH, 16 BUFFER_NOTIFY, 20 DATA_ERROR, 21 TRAP, 24 SINGLE_STEP. |
| 0x400108 | TRAP | W1C. One bit per trapping unit (table in 14.3). |
| 0x400110 | DATA_ERROR_CODE | Reason for DATA_ERROR (table in 14.3). |
| 0x400138, 0x40013c | TRAP_EN, INTR_EN | Write 0xffffffff at init. |
| 0x400324 | CTXPROG_ADDR | Upload position for the ctxprog (write 0). |
| 0x400328 | CTXPROG_DATA | Ctxprog words, written in sequence (at most 512). |
| 0x40032c | CTX_CUR | Bits 27:0 = current channel instance >> 12; bit 31 = valid. |
| 0x400330 | CTX_NEXT | Next channel instance; zeroed at init. |
| 0x400380, 0x400384, 0x400388 | STATUS_UNITS | 3-bit status fields, value 1 = unit busy (used by the TLB flush wait). |
| 0x400500 | FIFO_ACCESS | Bit 0 = accept methods from PFIFO; bit 16 also written at init (0x00010001). |
| 0x400700 | STATUS | Bit 0 busy; per-unit busy bits (names in the TLB-flush paragraph). |
| 0x400704 | TRAPPED_ADDR | 18:16 subchannel, 12:2 method. |
| 0x400708 | TRAPPED_DATA | Data word of the trapped method. |
| 0x400804 / 0x400808..0x400848 | DISPATCH trap status / fault data | See 14.3. |
| 0x400814 | TRAPPED_CLASS | Class of the object at the trapped subchannel. |
| 0x400824..0x400830 | CTX_CTL | Zeroed at init; bit 31 of 0x400824 cleared after each interrupt. |
| 0x400c04 | VFETCH trap status | |
| 0x401800 | STRMOUT trap status | |
| 0x402000 | unknown trap status (bit 0x20 of TRAP) | |
| 0x402c20 + i*0x10, i<8 | ZCULL region | Four words per region, zeroed at init. |
| 0x402ca8, 0x402cc0 | ZCULL control | Init values in 7.4. |
| 0x405018 | CCACHE trap status | |
| 0x406800 | M2MF trap status | |
| 0x408000-0x40ffff | Per-TP / per-MP units | TP stride 0x1000 (G80-G98) or 0x800 (GT200+); MP stride 0x80. |

### 5.5 PFB and MMU

| Address | Name | Fields |
|---|---|---|
| 0x100200 | MEM_CONFIG0 | Bit 2 = two ranks. |
| 0x100204 | MEM_CONFIG1 | 15:12 column address bits; 19:16 row address bits of rank 0, minus 8; 23:20 row address bits of rank 1, minus 8; 25:24 log2(banks) - 2. Used for the row-block size (7.2). |
| 0x10020c | VRAM_SIZE | (v & 0xff) << 32 \| (v & 0xffffff00) = VRAM bytes. |
| 0x100250 | MEM_CONFIG2 | Bit 0: partitions interleave in threes (row block ×3). |
| 0x100320 | COMP_TAGS | Tag count - 1; 0 means no compression tags at all. |
| 0x100714 | MEM_TYPE | Bits 2:0: 0 DDR1, 1 DDR2 or DDR3 (decided from the VBIOS), 2 GDDR3, 3 GDDR4, 4 GDDR5. |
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
| 0x020000 | THERM_ALARM_EN (G84+) | Write 0x3ff: rising and falling interrupts for thresholds 0, 1, 2, 4 and shutdown. |
| 0x020008, 0x02000c | THERM_SENSOR_CFG (G84+) | Sensor enable: mask 0x80008000 to 0x80000000 and 0x80000003 to 0, if fuse 0x1a8 reads 1. |
| 0x020010 | THERM_SENSOR_CFG (G80) | Clear bit 30 to enable the sensor. |
| 0x020014 | THERM_RAW (G80) | Bits 13:0 raw reading. |
| 0x020100 | THERM_INTR (G84+) | Bits 9:0, W1C. |
| 0x020400 | THERM_TEMP (G84+) | Calibrated temperature in °C. |
| 0x020414, 0x020480, 0x020484, 0x0204c0, 0x0204c4 | THERM thresholds | Down-clock, shutdown temperature and hysteresis, critical, fan-boost. |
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
  aperture with write-combining. Tiled ("block linear") buffers are mapped with their storage kind so that BAR1 accesses are
  de-tiled by the hardware.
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
    `VB_ELEMENT_BASE = 0`; on 8297+ `VERTEX_ID_BASE = 0`; `UNK0FDC = 1`; `UNK19C0 = 1` (unknown methods with Mesa's values).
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
| PVP (VP2) | G84, G86, G92, G94, G96, GT200 | Xtensa image `nouveau/nv84_xuc00f`, at most 0x40000 bytes | Not redistributable NVIDIA firmware extracted from the binary driver (unverified provenance) |
| PBSP (VP2) | same | Xtensa image `nouveau/nv84_xuc103` | same |
| VP2 decoder kernels (user mode) | same | `nouveau/nv84_bsp-h264`, `nv84_vp-h264-1`, `nv84_vp-h264-2`, `nv84_vp-mpeg12` | Loaded by the user-mode driver into a buffer and pointed to by methods (13.3) |
| MSVLD, MSPDEC, MSPPP (VP3, VP4) | G98, MCP77/79, GT215-GT218, MCP89 | Falcon: `nouveau/nvXX_fuc084`, `_fuc085`, `_fuc086` (self-bootstrapping image), or `nvXX_fuc08Nd` + `nvXX_fuc08Nc` (data and code) | extracted from the binary driver (unverified provenance); XX = chipset in hex |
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
| 0x00400000 \| (mod << 18) \| (ip << 8) \| (0x80 if branch-on-clear) \| flag | BRA | Branch to word ip (bits 16:8) when the flag (bits 6:0) is set (or clear). mod 1 = call, 2 = return, 0 = jump. |
| 0x00500000 \| (0x80 if wait-for-set) \| flag | WAIT | Wait until the flag reaches the state. |
| 0x00700000 \| (0x80 if set) \| flag | SET | Set or clear a flag. |
| 0x00600004 | NEWCTX | Load the next channel's context pointer. |
| 0x00600005 | NEXT_TO_SWAP | |
| 0x00600006 | SET_CONTEXT_POINTER | Current position in the context image = scratch register (in words). The generator emits LOAD_SR(pos) + SET_CONTEXT_POINTER whenever it moves the position. |
| 0x00600007 | SET_XFER_POINTER | Transfer area base = scratch register (words). |
| 0x00600009 | ENABLE | |
| 0x0060000c | END | Stop the program. |
| 0x0060000d | NEXT_TO_CURRENT | Make the loaded channel current. |
| 0x0090ffff / 0x0091ffff | DISABLE1 / DISABLE2 | |
| 0x008000ff / 0x008800ff | XFER_1 / XFER_2 | Start the transfer of area 1 / area 2. |
| 0x00c000ff / 0x00c800ff | SEEK_1 / SEEK_2 | Set the strand length of area 1 / area 2 from the scratch register. |

Flags:

The flag number is (word × 32) + bit. A state is the flag's bit value: BRA branches when the flag equals 1, or equals 0 when bit 7
(branch-on-clear) is set; WAIT encodes the state 1 with bit 7 set and 0 without it; SET writes 1 with bit 7 set and 0 without it.
The way nvkm uses WAIT ("wait STATUS, BUSY", "wait INTR, PENDING", "wait NEWCTX, BUSY", "wait XFER, BUSY") only makes sense if
WAIT stalls *while* the flag has the encoded state, i.e. until it leaves it (inferred from use; unverified).

| Number | Name | State values |
|---|---|---|
| 0x00 | SWAP_DIRECTION | 0 = load, 1 = save |
| 0x01 | UNK01 | 0 clear, 1 set |
| 0x03 | UNK03 | 0 clear, 1 set |
| 0x05 | USER_SAVE | 0 not pending, 1 pending |
| 0x06 | USER_LOAD | 0 not pending, 1 pending |
| 0x0b | UNK0B | 0 clear, 1 set |
| 0x0e | XFER_SWITCH | 0 disable, 1 enable |
| 0x1c | STATE | 0 stopped, 1 running |
| 0x1d | UNK1D | 0 clear, 1 set |
| 0x20 | UNK20 | 0 clear, 1 set |
| 0x40 | STATUS | 0 busy, 1 idle (this and higher numbers are status flags that are only tested) |
| 0x44 | AUTO_SAVE | 0 not pending, 1 pending |
| 0x45 | AUTO_LOAD | 0 not pending, 1 pending |
| 0x4a | NEWCTX | 0 busy, 1 done |
| 0x4b | XFER | 0 idle, 1 busy |
| 0x4d | ALWAYS | 0 false, 1 true |
| 0x4f | INTR | 0 not pending, 1 pending |

So "wait NEWCTX, BUSY" in the listing is `0x00500000 | 0x4a` (state 0), and "bra STATUS, BUSY, label" is a branch-on-clear of
flag 0x40. A forward branch is emitted before its target is known; the generator patches the ip field once the
label is reached (a placeholder has bits 31:24 = 0xff, which must not remain in the uploaded program).

The program skeleton is the `generate` block of [NV50Tesla.Context.md](NV50Tesla.Context.md): on AUTO_SAVE or USER_SAVE it waits for
PGRAPH to go idle with no interrupt pending and sets SWAP_DIRECTION to save; on AUTO_LOAD it issues DISABLE1, DISABLE2, ENABLE,
NEXT_TO_SWAP; on load it issues NEWCTX, waits for it and skips the load entirely if UNK0B is set. In both directions it then runs the
register list (CTX instructions for the MMIO area) and the two transfer areas. After a save it branches back to the load check, so a
pending load of the next channel follows in the same run; after a load it sets UNK20, sets SWAP_DIRECTION to save, loads the last
area base into SET_XFER_POINTER, issues SEEK_1 with 4 and XFER_1 and waits on XFER (purpose unknown). On exit it clears
UNK01/UNK03/UNK1D, issues NEXT_TO_CURRENT unless a user save is pending, clears the user flags and XFER_SWITCH, sets
STATE = stopped and ends.

The semantics of the flags named UNKnn and the exact behaviour of SEEK, DISABLE1/2 and ENABLE are not described in the sources: a
driver must reproduce the program exactly (unverified beyond "nvkm uses this program").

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
   `0x08501c = 0xfff2`; MSPPP `0x086010 = 0xffd2`, `0x08601c = 0xfff2` (interrupt enable and routing; unverified meaning of the bits).
7. To stop: if the engine is enabled in `0x200`, clear bits 1:0 of `base + 0x048` and write `base + 0x014 = 0xffffffff`.

Firmware names tried in order: `nouveau/nvXX_fucYYY` (self-bootstrapping), then `nouveau/nvXX_fucYYYd` and `nvXX_fucYYYc`, where XX is
the chipset in two hex digits and YYY = base >> 12 in three hex digits (084, 085, 086). SEC and CE carry their microcode in the driver.

### 8.3 Xtensa firmware loading (VP2 PVP and PBSP)

PVP is at `0x00f000` and PBSP at `0x103000`. Let base be that address.

1. Load the file `nouveau/nv84_xucYYY` (YYY = base >> 12: `00f` for VP, `103` for BSP), at most 0x40000 bytes, into a 0x40000-byte VRAM
   buffer aligned to 0x1000.
2. Write `base + 0xd10 = 0x1fffffff`, `base + 0xd08 = 0x0fffffff` (unverified meaning).
3. Write `base + 0xd28` = 0x9c544 (VP) or 0x90044 (BSP) (unverified meaning).
4. Write `base + 0xc20 = 0x3f` (clear interrupts), `base + 0xd84 = 0x3f` (enable interrupts).
5. Write `base + 0xcc0 = buffer >> 8` (code region base), `base + 0xcc4 = 0x1c` (region setup), `base + 0xcc8 = size >> 8`
   (region limit).
6. Write `base + 0xde0` = the value of `PMC.BOOT_0` (a scratch word the firmware reads).
7. Write `base + 0xce8 = 0xf`, then again `base + 0xc20 = 0x3f` and `base + 0xd84 = 0x3f`.
8. The FIFO interface (`base + 0xd94`, FIFO_CTRL) is enabled later from the interrupt handler, once the firmware has booted:
   when `base + 0xd04` reads 0x10001, `base + 0xd0c` reads 0x200, a channel is set in `base + 0xc28` and no interrupt is left
   pending, set `base + 0xd94` to 0x111 (VP) or 0x1111 (BSP).
9. To stop: `base + 0xd84 = 0`, `base + 0xd94 = 0`.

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
| 0 | Present (for 64 KiB pages the entry is 0x1) |
| 1 | Small pages: set for 4 KiB page tables (the entry for 4 KiB pages starts as 0x3) |
| 3:2 | Page-table location: 0 = VRAM, 2 (0x8) = system memory snooped, 3 (0xc) = system memory not snooped |
| 6:5 | Page-table size for 4 KiB pages: 0 = full (1 MiB table, 131072 entries covering 512 MiB), 1 (0x20) = 256 KiB table (128 MiB), 2 (0x40) = 128 KiB table (64 MiB), 3 (0x60) = 64 KiB table (32 MiB) |
| 39:12 | Page-table address (bits 39:12 of a 4 KiB-aligned address, stored in place) |

An unused PDE is written as 0xdeadcafe00000000 (present bit clear). A 64 KiB-page table covers 512 MiB with 8192 entries (64 KiB).

PTE (64 bits):

| Bits | Meaning |
|---|---|
| 0 | Valid |
| 3 | Read only |
| 5:4 | Aperture: 0 = VRAM, 2 = system memory snooped, 3 = system memory not snooped, or stolen memory on IGPs |
| 6 | Privileged (only privileged clients may access) |
| 9:7 | log2 of the number of consecutive PTEs that map a physically contiguous, naturally aligned block (0-7: 1 to 128 entries) |
| 39:12 | Physical address (page-aligned, stored in place); on IGPs, stolen base + offset |
| 46:40 | Storage kind (memory type, 9.5) |
| 48:47 | Compression mode (0 none, 1 or 2 compressed; must be 0 unless the aperture is VRAM and the page is 64 KiB) |
| 63:49 | First compression tag of the page |

Writing PTEs: group consecutive PTEs into the largest aligned power-of-two runs (up to 128) where the physical pages are
contiguous, and write the run length into bits 9:7 of every PTE of the run. For compressed mappings each 64 KiB page consumes `comp`
tags, and the tag field advances by `comp` from one page to the next. Tags are allocated from a pool of `0x100320 + 1` tags, one
tag per 64 KiB per compression level.

### 9.3 TLB flush

After editing PTEs or PDEs that an engine may have cached, write `0x100c80 = (client << 16) | 1` and poll bit 0 clear (2 s):

| Client id | Engine |
|---|---|
| 0x0 | PGRAPH (see below) |
| 0x1 | PVP / PMSPDEC |
| 0x6 | BAR (BAR1 and BAR3 spaces) |
| 0x8 | PMPEG / PMSPPP |
| 0x9 | PBSP / PMSVLD |
| 0xa | PCRYPT / PSEC |
| 0xd | PCE0 |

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
7. Write 0 to `0x1900 + i*4` for i = 0..7.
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

(The MSAA index is 0 for 1x, 1 for 2x, 2 for 4x, 3 for 8x; unverified for every combination.) Compression is available only for
VRAM, 64 KiB pages, and only when tags are available.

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
- The layout of bytes inside a tile (the GOB swizzle and how it interacts with bank swizzling) is not described in the sources:
  an engine (2D, M2MF, CE, or BAR1 with the right kind) must do the conversion (unverified; see Open gaps). The copy engine
  microcode computes tile offsets with the same tile-level formula.
- Linear surfaces (Mesa allows them only for single-level, single-layer, non-MSAA colour surfaces): pitch aligned to 64 bytes (the
  caller's pitch alignment); the allocation is pitch × next power of two of max(height, 8) rows, because the texture unit prefetches
  as generously as for a tiled surface (Mesa's reason; the exact hardware overfetch is unverified).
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
   | 0x3c | 0x403f6078 |
   | 0x44 | 0x01003fff |
   | 0x48 | pushbuffer DMA object offset in the instance block >> 4 |
   | 0x50 | IB ring virtual address, bits 31:0 |
   | 0x54 | IB ring virtual address bits 39:32, \| (log2(IB size in bytes / 8) << 16) |
   | 0x60 | 0x7fffffff |
   | 0x78 | 0 |
   | 0x7c | 0x30000000 \| engine mask (nvkm passes 0xfff: all engines usable) |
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
| 0x48 | REF | Reference counter written by the REF_CNT method (unverified on NV50) |
| 0x58 / 0x5c | TOP_LEVEL_GET | Low / high word of the address of the last fetched pushbuffer word; bit 31 of the high word = valid, bits 7:0 = address bits 39:32 |
| 0x88 | IB_GET | Index of the next IB entry the GPU fetches (read only) |
| 0x8c | IB_PUT | Index of the next free IB entry; the CPU writes it to submit |

IB entry (8 bytes, little-endian):

| Word | Bits | Meaning |
|---|---|---|
| 0 | 31:2 | Segment address bits 31:2 (4-byte aligned) |
| 1 | 7:0 | Segment address bits 39:32 |
| 1 | 9 | Not main: nvkm clears it for segments of the main command stream it builds itself and sets it for other segments it points at (exact hardware meaning unverified) |
| 1 | 30:10 | Segment length in 32-bit words |
| 1 | 31 | No prefetch: the segment may be modified by the GPU itself, do not prefetch |

nouveau uses an IB ring of 0x2000 bytes (1024 entries, of which 1023 are usable so that PUT never catches GET).

Submission: write the commands into the pushbuffer, write the IB entry at index PUT, make the writes visible (write barrier; for
write-combined BAR1 mappings, a read back), then write the new PUT to USERD 0x8c. The GPU reports progress through IB_GET; a fence
(10.9) tells when the work has finished executing, not only fetched.

Method header words inside a segment:

| Pattern | Meaning |
|---|---|
| `(count << 18) \| (subc << 13) \| method` | Increasing: the next count data words go to method, method + 4, ... (count 1..2047; bit 30:29 = 0). |
| `0x40000000 \| (count << 18) \| (subc << 13) \| method` | Non-increasing: all count words go to the same method (used for data uploads such as SIFC, CB_DATA, index arrays). |
| `0x00030000 \| (subc << 13) \| method`, followed by a count word | Long non-increasing (NV50 extension): the next word is the count, for transfers of more than 2047 words. Bits 17:16 = 3 mark it (Mesa uses it for index-buffer uploads; the field name is unverified). |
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

- Context = (engine id << 20) \| (object offset in the channel instance block >> 4). Engine ids: 0 = software (also used for DMA
  objects), 1 = PGRAPH, 2 = PMPEG (G80-GT200) / MSPPP (G98+), 3 = the "ME" engine (G84-GT200) / PCE0 (GT215+), 4 = PVP /
  MSPDEC, 5 = PCRYPT / SEC, 6 = PBSP / MSVLD.
- Hash for a table of 2^bits entries: h = 0; while handle != 0 { h ^= handle & (2^bits - 1); handle >>= bits }. On NV50 every
  channel has its own table, so the channel id term (h ^= chid << (bits - 4)) is 0.
- Insert at h; if the slot is used, probe h + 1, h + 2, ... wrapping at the end, until a free slot is found (a full table is an error).
- Delete by zeroing both words.

Graphics object instance (16 bytes, 16-byte aligned): word 0 = class number, words 1-3 = 0. The same format is used for the PMPEG and
PCRYPT objects. Falcon and xtensa engine objects need no instance (their RAMHT entry still names the engine) (unverified: nvkm binds
no instance for them, and a RAMHT entry with no instance uses a non-zero dummy offset 0x40 >> 4 on chips before G84).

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
   `ZETA_HORIZ`, `ZETA_VERT` and `ZETA_ARRAY_MODE` = layers (bits 15:0) with bit 16 set by Mesa for some surfaces (unknown flag,
   field UNK; unverified rule).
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
   `TEX_CACHE_CTL = 0x20` to invalidate the texture cache (unverified bit meaning; Mesa's value).
3. Bind: `BIND_TIC(stage) = (tic index << 9) | (texture slot << 1) | 1`; `BIND_TSC(stage) = (tsc index << 12) | (sampler slot << 4)
   | 1`. Unbind with VALID = 0.

TIC entry as Mesa builds it for a tiled 2D texture (layout in [NV50Tesla.Formats.md](NV50Tesla.Formats.md)):

| Word | Contents |
|---|---|
| 0 | Component sizes, data types and the X/Y/Z/W swizzle sources |
| 1 | Address bits 31:0 |
| 2 | Address bits 39:32 \| TEXTURE_TYPE \| GOBS_PER_BLOCK_HEIGHT and DEPTH from the tile mode (tile bits 7:4 go to 24:22, bits 11:8 to 27:25) \| bit 12 (LOD_ANISO_QUALITY_2) \| BORDER_SOURCE_COLOR \| SRGB \| NORMALIZED_COORDS |
| 3 | 0x00300000 (LOD_ANISO_QUALITY and LOD_ISO_QUALITY high). Instead of that, 0x20000000 (USE_HEADER_OPT_CONTROL alone) for the view Mesa's blitter uses to filter-resolve an 8-sample surface (why this value is needed is unverified) |
| 4 | Bit 31 always set (named USE_TEXTURE_HEADER_V2 on G84+; Mesa sets it on G80 too) \| width (for MSAA: width << ms_x) |
| 5 | (Height << ms_y) & 0xffff \| depth << 16 \| last mip level << 28. On G84+ the last level of the whole resource; on G80 the last level of the view. Cleared for unnormalised-coordinate views of mipmapped resources |
| 6 | 0x03000000 (0x88000000 when ms_x > 1); Mesa's comment calls these the sampling points (field meaning unverified beyond the names in [NV50Tesla.Formats.md](NV50Tesla.Formats.md)) |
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
  shader code and descriptors this way in chunks of up to 0x8000 bytes, using an R8_UNORM linear destination of width 65536 and
  x = offset & 0xff on a destination that starts at offset & ~0xff (unverified detail of the alignment rule).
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
6. CPU data can be pushed with `DATA` (non-increasing) after setting `LINE_LENGTH_IN`/`LINE_COUNT` with the input "from pushbuffer"
   (unverified: the inline mode of M2MF on NV50 is not used by Mesa).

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

The long report is 16 bytes: u32 sequence, u32 value (or a 64-bit counter in words 0-1 for counters, unverified), u64 nanosecond
timestamp. Counter statistics must be enabled with `COUNTER_ENABLE` and reset with `COUNTER_RESET`.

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
the 3D class set up (inferred from Mesa's behaviour; that the two classes share this address is unverified).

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
- The display reads VRAM through the VM in the same way as the engines; G80's NVIO chip handles TMDS/LVDS for some boards (unverified;
  see [DisplayEvo.md](DisplayEvo.md)).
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
through these engines; their method interfaces are only partly known (see Open gaps).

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

The per-frame methods are in Mesa's `nv84_video_bsp.c` / `nv84_video_vp.c` and are not documented here (Open gaps).

### 13.4 PCRYPT (G84-GT200)

- Init: `0x102130 = 0xffffffff`, `0x102140 = 0xffffffbf`, `0x10200c = 0x10`.
- Interrupt: status `0x102130` (bit 0 INVALID_STATE, 1 ILLEGAL_MTHD, 2 ILLEGAL_CLASS, 7 QUERY, 8 FAULT), method `0x102190`, data
  `0x102194`, channel instance `0x102188` bits 30:0 (<< 12). Acknowledge `0x102130 = status`, `0x10200c = 0x10`.
- Context image 256 bytes; object 16 bytes with the class in word 0.

### 13.5 VP3/VP4 engines and SEC (falcon)

Loaded and started as in 8.2. Interrupt handling for all falcon engines (base = engine address):

1. dest = `base + 0x01c`; pending = `base + 0x008` & dest & ~(dest >> 16).
2. The channel is identified by `base + 0x050` bits 29:0 (instance >> 12).
3. Bit 6 (0x40): method error. SEC (`0x087040`) and CE (`0x104040`) report it as: bits 15:0 = error code, bits 26:16 = method >> 2,
   bits 29:27 = subchannel; `base + 0x044` = data. SEC codes: 0 ILLEGAL_MTHD, 1 INVALID_BITFIELD, 2 INVALID_ENUM, 3 QUERY. CE codes:
   1 ILLEGAL_MTHD, 2 INVALID_ENUM, 3 INVALID_BITFIELD. Acknowledge with `base + 0x004 = 0x40`.
4. Bit 4 (0x10): microcode halted. Acknowledge with `base + 0x004 = 0x10`.
5. Any other bit: acknowledge by writing it to `base + 0x004`.

Context images are 256 bytes. The VP3/VP4 decoders are driven by Mesa's `nouveau_vp3_video*.c` and `nv98_video*.c` (per-frame
methods not documented here).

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
computes the start offset of the copy as described in 9.6. Tile mode value 0xe in bits 3:0 selects a 16-byte-wide tile (used by
the Fermi build of the same microcode; unverified on GT215).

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
- **Bit 4.** Unknown; acknowledge by writing `0x2100 = 0x10`.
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
   | 0x020 | unknown (named UNK6800 by status) | `0x402000` | `0x402000 = 0xc0000000`. |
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
   | 0x01 | PVP | 0x01 | PT_TOO_SHORT | 0x03 | DISPATCH |
   | 0x04 | PEEPHOLE | 0x02 | PAGE_NOT_PRESENT | 0x04 | PFIFO_WRITE |
   | 0x05 | PFIFO | 0x03 | PAGE_SYSTEM_ONLY | 0x05 | CCACHE |
   | 0x06 | BAR | 0x04 | PAGE_READ_ONLY | 0x06 | PMSPPP |
   | 0x08 | PMPEG / PMSPPP | 0x06 | NULL_DMAOBJ | 0x07 | CLIPID |
   | 0x09 | PBSP | 0x07 | WRONG_MEMTYPE | 0x08 | PFIFO_READ |
   | 0x0a | PCRYPT | 0x0b | VRAM_LIMIT | 0x09 | VFETCH |
   | 0x0b | PCOUNTER | 0x0f | DMAOBJ_LIMIT | 0x0a | TEXTURE |
   | 0x0c | SEMAPHORE_BG | | | 0x0b | PROP |
   | 0x0d | PCE0 | | | 0x0c | PVP |
   | 0x0e | PMU | | | 0x0d | PBSP |
   | | | | | 0x0e | PCRYPT |
   | | | | | 0x0f | PCOUNTER |
   | | | | | 0x11 | PDAEMON |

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

1. `0x002504 = 1` (block PFIFO), wait 8 µs, set flag 0x10 to 0 (memory off), wait for flag 0 to read 1.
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
6. Set flag 0x10 to 1 (memory on), wait for flag 0 to read 0, `0x002504 = 0` (unblock PFIFO).

PLL search (single stage): with the limits from the VBIOS PLL table (VCO min/max, input min/max, M/N/P ranges; see
[VideoBios.md](VideoBios.md); all frequencies in kHz, maxP = the table's "usable" P maximum):

1. If clk × 2^maxP is below the VCO minimum, lower the VCO range to [clk × maxP, 2 × clk × maxP] (nvkm multiplies by maxP here, not
   by 2^maxP). If clk + clk / 200 (0.5 %) is above the VCO maximum, raise the maximum to that.
2. For P = minP .. maxP: clkP = clk × 2^P; skip this P if clkP is below the VCO minimum; end the search if it is above the maximum.
3. For M = minM .. maxM: end the whole search when crystal / M is below the minimum input frequency; skip this M when it is above the
   maximum. N = (clkP × M + crystal / 2) / crystal. If N < minN try the next M; if N > maxN go on to the next P.
4. Actual clock = ((N × crystal + 2^P / 2) / 2^P + M / 2) / M (integer arithmetic). Keep the closest; return at once on an exact
   match. The result is the best clock found (0 if none).

MCP77/79 use their own clock code (`clk/mcp77.c`, not covered here; Open gaps).

### 15.2 HWSQ (hardware sequencer)

A small sequencer in PBUS executes a byte-code script without CPU involvement, so that clock and memory changes complete with
precise timing. Script opcodes (bytes):

| Bytes | Meaning |
|---|---|
| `0xe2 d0 d1 d2 d3` | Load a 32-bit data value |
| `0x42 d0 d1` | Load the low 16 bits of the data value (high half unchanged) |
| `0xe0 a0 a1 a2 a3` | Set the 32-bit register address and write the data value to it |
| `0x40 a0 a1` | Set the low 16 bits of the address (high half unchanged) and write |
| `0x80 + flag` / `0xa0 + flag` / `0xc0 + flag` | Set flag (0-31) to "unchanged/-1" / 0 / 1 (flag + 0x80, + 0x20 for data >= 0, + another 0x20 for data >= 1) |
| `0x5f flag value` | Wait until the flag equals the value |
| `0x00 \| (shift << 2) \| usec` | Delay usec × 4^shift microseconds (usec 0-3) |
| `0x7f` | End (padding fills the rest of the buffer) |

Flags used: 0x10 = memory enable (write), flag 0 = memory disabled status, flags 1 and 3 = vblank of head 0 and head 1 (the vblank
waits are used by the memory reclock script in nvkm `ramnv50.c`, not by the engine-clock script above).

Script buffer: the bytes are packed little-endian into words, at most 512 bytes; the rest of the last word is padded with 0x7f, and
the word count uploaded is (bytes + 4) / 4 (so a script that ends on a word boundary gets one extra word of 0x7f padding).

Execution: G80-G92: clear `0x1098` bit 3; `0x1304 = 0`; write the script words to `0x1400 + i × 4` (at most 64 words); set bits 4:3 of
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

Reclocking memory on GT215 uses the PMU's MEMX process (scripts of ENTER, LEAVE, WR32, WAIT, DELAY, VBLANK, TRAIN commands); the memory
timing tables come from the VBIOS. This is not covered here (Open gaps).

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

### 15.4 Thermal and fan

- G80: enable the sensor by clearing `0x20010` bit 30, wait 20 ms. Raw value = `0x20014` bits 13:0. Temperature = raw × slope_mult /
  slope_div + offset_num / offset_den + offset_constant - 8, with the constants from the VBIOS thermal table; unusable if any is 0.
- G84 and later: if fuse `0x1a8` (read `0x021000 + 0x1a8` with `0x1084` bit 11 set) equals 1, enable the sensor (mask `0x20008`
  0x80008000 → 0x80000000, `0x2000c` 0x80000003 → 0) and wait 20 ms; temperature in °C = `0x20400`. Without that fuse the sensor is
  not usable.
- Alarms (G84+): `0x20000 = 0x3ff`; thresholds: shutdown `0x20480` (hysteresis `0x20484`), critical `0x204c0`, fan boost `0x204c4`,
  down-clock `0x20414`. Interrupt status `0x20100` bits 9:0, reaching the CPU through PBUS bit 16 (14.5). Bits: 0x002 down-clock
  (`0x20414`), 0x004 shutdown (`0x20480`), 0x008 fan boost (`0x204c4`), 0x010 critical (`0x204c0`).
- The hardware has no hysteresis for the down-clock, fan-boost and critical thresholds, so the driver emulates it on each interrupt:
  read the temperature; if the threshold register currently equals the alarm temperature (the alarm just fired going up), write
  temperature - hysteresis to it; otherwise (it fired going down) write the alarm temperature back. Then acknowledge with
  `0x20100 = 0xffffffff` and `0x1100 = 0x10000` (PBUS). The shutdown threshold has its own hysteresis register.
- GT215, GT216, GT218 and MCP89: nvkm installs no thermal interrupt handler and checks the thresholds by polling the temperature
  in software (it programs the same registers at init); whether the hardware alarm interrupt works on them is unverified.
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
- Whole GPU: no function-level reset is described in the sources; a full re-POST (VBIOS init scripts) restores the card (unverified).
- Suspend/resume: VRAM content survives D3hot only if the board keeps it powered; nvkm saves instance memory to system RAM before
  suspend and re-runs devinit on resume (unverified detail for this family).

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
- **The 0x400-word pad** after the PGRAPH context image is needed for reasons nobody documented
  ([NV50Tesla.Context.md](NV50Tesla.Context.md)).
- **Compute grid z** must be looped in software: the hardware grid is two-dimensional (11.9).
- **M2MF line limit** of 2047 lines per pass; Mesa switches to the 2D engine for rows wider than 64 KiB on tiled surfaces (11.7).
- **SIFC uploads** need an R8 linear destination of width 65536 and 256-byte alignment of the x position (11.7, unverified rule).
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
13. Video and copy engines: PMPEG; xtensa loading (VP2); falcon loading (VP3/VP4, SEC, CE); their interrupts and contexts; CE methods.
14. Display: see [DisplayEvo.md](DisplayEvo.md).
15. Clocks (read on all chips; change with HWSQ), PMU on GT215+, thermal sensor and alarms, fan PWM and tachometer, GPIO.
16. Test against Mesa's NV50 driver behaviour and the nouveau kernel driver on real G80/G9x/GT2xx/MCP7x hardware.

## 19. Open gaps

- Nothing in this document was checked on hardware; it is derived from the Linux nouveau and Mesa sources only.
- The layout of bytes inside a 64-byte-wide tile (GOB swizzle) and the bank-swizzle effect of kinds are not described in the
  sources; software de-tiling cannot be written from them (use the 2D engine, M2MF, CE or BAR1 with the kind).
- Many registers and methods are known only by `UNKnnnn` names and the values the drivers write (`0x250c`, `0x1900+`, `0x1318`,
  `0x4008e8`, PGRAPH `UNK0FDC`, `UNK19C0`, `UNK1400_LANES`, VP2 methods 0x180-0x62c, xtensa `0xd08`/`0xd10`/`0xd28`/`0xce8`, falcon
  `0x010`/`0x01c` engine values).
- The meaning of the ctxprog flags named UNK01/UNK03/UNK0B/UNK1D/UNK20 and the exact SEEK/DISABLE/ENABLE semantics; the purpose of the
  0x400-word pad after the context image.
- Memory reclocking (G80-GT200 `ramnv50`, GT215 `ramgt215` with PMU MEMX scripts and memory training) and the MCP77/79 clock code
  were not documented. The GT215 engine reclock (15.3) is documented from nvkm only; nvkm does not reclock this family by default.
- The PMU microcode's processes and message formats beyond the queue mechanism (IDLE, PERF, MEMX, I2C) are not documented.
- Video decoding: the per-frame method interfaces of the VP2 (PVP/PBSP) and VP3/VP4 (MSVLD/MSPDEC/MSPPP) engines and the formats of
  their firmware are not documented; the firmware itself is non-free and must be extracted from NVIDIA's driver.
- PCRYPT and SEC methods (content protection) are not documented.
- Memory-controller registers `0x100200`/`0x100204` are decoded (7.2) only as far as nvkm uses them; other fields are unknown.
- Texture trap detail words and the PROP words other than the fault address and the CUDA access word are not decoded in the
  sources.
- Whether `0x000640` (per-unit interrupt allow mask) exists on GT215/MCP89, and whether their thermal alarm interrupt works (nvkm
  polls instead), is unverified.
- The ctxprog WAIT semantics (stall while the flag has the encoded state) are inferred from use (8.1).
- That the compute class executes from the 3D class's FP code segment is inferred from Mesa (11.9); the meaning of TIC word 3 value
  0x20000000 for 8-sample filtering and of TIC word 6 values is unknown.
- The linear-surface height padding (power of two, at least 8 rows) is Mesa's allowance for texture prefetch, not a documented
  hardware rule.
- The exact meaning of IB entry bit 9 ("not main") and of USERD `0x48` are unverified.
- The PCI device ID to chip mapping in [NV50Tesla.PciIds.md](NV50Tesla.PciIds.md) is grouped by ID range and is unverified per
  device; BOOT_0 is authoritative.
- Whole-GPU reset, suspend/resume and runtime power gating are not covered.
- Display (EVO) is deferred to [DisplayEvo.md](DisplayEvo.md); VBIOS tables and scripts to [VideoBios.md](VideoBios.md); shader ISA
  to [ShaderIsa.md](ShaderIsa.md).
- Performance counters (PCOUNTER) are not covered.
