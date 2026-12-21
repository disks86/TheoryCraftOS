# NVIDIA display engines: NV04 CRTC/RAMDAC, EVO and NVDisplay

This document describes the display hardware of NVIDIA GPUs from NV04 to Blackwell well enough to write a mode-setting driver for it.
It covers two different designs:

- The **NV04-style display** (NV04 to NV4x, and the C51 to C73 integrated parts): VGA-compatible CRTCs programmed through indexed
  VGA ports and memory-mapped PCRTC/PRAMDAC registers. The driver programs every timing register directly.
- The **NV50+ display engine** (G80 onwards): a separate engine that takes commands through DMA push buffers ("channels"). The
  driver sends methods to a core channel (heads, output resources) and to per-plane channels, then asks for an UPDATE. Hardware
  and the driver then go through a three-stage **supervisor** handshake to change modes. Two generations share this model:
  - **EVO** (G80 to GP10x): core, base, overlay, overlay-immediate and cursor channels, two to four heads.
  - **NVDisplay** (GV100 onwards): core, window, window-immediate and cursor channels; windows are assigned to heads.

The document also covers the output resources (DAC, SOR, PIOR), DisplayPort link training and the AUX channel, HDMI infoframes and
audio, I2C bit-banging, GPIO-based hot plug and the panel backlight.

Companion file:

- [DisplayEvo.Methods.md](DisplayEvo.Methods.md): every method of every EVO and NVDisplay channel class, with bit fields and values.

Shared documents: [VideoBios.md](VideoBios.md) (DCB output and connector tables, the I2C/CCB and GPIO tables, the IED "OnInt" and
"OffInt" scripts, the DP info table and its per-rate scripts, PLL limits), [GspRm.md](GspRm.md) (Turing and later run the display
through GSP-RM firmware when it is used), [MemoryAndFifo.md](MemoryAndFifo.md) (instance memory, BAR1, RAMHT concepts),
[NV30NV40.md](NV30NV40.md), [NV50Tesla.md](NV50Tesla.md), [NVC0Fermi.md](NVC0Fermi.md), [NVE0Kepler.md](NVE0Kepler.md),
[MaxwellPascal.md](MaxwellPascal.md), [TuringAndLater.md](TuringAndLater.md) (the GPUs these display engines sit in),
[Falcon.md](Falcon.md) and [Tegra.md](Tegra.md) (Tegra SoCs use a different display controller and are not covered here).

## 1. Scope and identification

### 1.1 Generations

The display implementation is chosen by chipset number (bits 28:20 of `PMC.BOOT_0`), not by PCI ID. The table gives the display,
I2C and GPIO variants for each chip. A later variant inherits everything from the one it is based on unless a section below says
otherwise.

| Chips (chipset) | Display | I2C | GPIO | Notes |
|---|---|---|---|---|
| NV04, NV05 | nv04 | nv04 | none | One CRTC, VGA ports |
| NV10 to NV4x (0x10 to 0x4b), C51 (0x4e), C61 (0x4c), C67/C68 (0x67/0x68), C73 (0x63) | nv04 | nv04 (C51: nv4e) | nv10 | Two CRTCs, see 1.3 |
| G80 (0x50) | nv50 | nv50 | nv50 | First EVO |
| G84, G86, G92 (0x84, 0x86, 0x92) | g84 | nv50 | nv50 | HDMI added |
| G94, G96, G98 (0x94, 0x96, 0x98) | g94 | g94 | g94 | DisplayPort, AUX, 4 SORs |
| GT200 (0xa0) | gt200 | nv50 | g94 | |
| GT215, GT216, GT218 (0xa3, 0xa5, 0xa8) | gt215 | g94 | g94 | HDA audio over HDMI/DP, SOR backlight divider |
| MCP77, MCP79 (0xaa, 0xac) | mcp77 | g94 | g94 | IGP |
| MCP89 (0xaf) | mcp89 | g94 | g94 | DP lane map differs |
| GF100 to GF116 (0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf) | gt215 | g94 | g94 | Fermi GPUs keep the EVO1 display |
| GF117 (0xd7) | gf119 | gf117 | gf119 | |
| GF119 (0xd9) | gf119 | gf119 | gf119 | EVO2: four heads, new register map |
| GK104, GK106, GK107 (0xe4, 0xe6, 0xe7) | gk104 | gk104 | gk104 | |
| GK110, GK110B, GK208, GK208B (0xf0, 0xf1, 0x106, 0x108) | gk110 | gk110 | gk104 | |
| GM107, GM108 (0x117, 0x118) | gm107 | gk110 | gk104 | Identity DP lane map |
| GM200, GM204, GM206 (0x120, 0x124, 0x126) | gm200 | gm200 | gk104 | Output routing registers, 8 AUX channels |
| GP100 (0x130) | gp100 | gm200 | gk104 | |
| GP102 to GP108 (0x132 to 0x13b) | gp102 | gm200 | gk104 | Moved channel push registers |
| GV100 (0x140) | gv100 | gm200 | gk104 | First NVDisplay |
| TU102, TU104, TU106, TU116, TU117 (0x162 to 0x168) | tu102 | gm200 | gk104 | GSP-RM optional |
| GA100 (0x170) | none | | | Compute only, no display |
| GA102 to GA107 (0x172 to 0x177) | ga102 | gm200 | ga102 | New SOR clock and GPIO blocks |
| AD102 to AD107 (0x192 to 0x197) | ga102 via GSP-RM only | | | |
| GB202 to GB207 (0x1a2 to 0x1a7) | gb202 via GSP-RM only | | | New window/core classes, ELV |

On Turing and later, when the GPU runs GSP-RM firmware, the GM200 I2C, GK104 GPIO and GA102 GPIO blocks are not driven directly
(their functions report "no device"): display I2C, GPIO and output control go through GSP-RM calls (see [GspRm.md](GspRm.md)). The
EVO/NVDisplay channels themselves are still driven by the host through the same push buffers and user areas.

### 1.2 Display classes

Each NV50+ display is represented by a root class and one class per channel type. The root class tells the driver which channel
classes exist. The class number's last two hex digits give the type: `7d` core, `7c` base, `7e` overlay or window, `7b` overlay
immediate or window immediate, `7a` cursor.

| Chips | Root | Core | Base | Overlay / window | Overlay-imm / window-imm | Cursor |
|---|---|---|---|---|---|---|
| G80 | NV50_DISP 0x5070 | 0x507d | 0x507c | 0x507e | 0x507b | 0x507a |
| G84, G86, G92 | G82_DISP 0x8270 | 0x827d | 0x827c | 0x827e | 0x827b | 0x827a |
| GT200 | GT200_DISP 0x8370 | 0x837d | 0x837c | 0x837e | 0x827b | 0x827a |
| G94, G96, G98, MCP77, MCP79 | GT206_DISP 0x8870 | 0x887d | 0x837c | 0x837e | 0x827b | 0x827a |
| GT215, GT216, GT218, MCP89, GF100 to GF116 | GT214_DISP 0x8570 | 0x857d | 0x857c | 0x857e | 0x857b | 0x857a |
| GF117, GF119 | GF110_DISP 0x9070 | 0x907d | 0x907c | 0x907e | 0x907b | 0x907a |
| GK104, GK106, GK107 | GK104_DISP 0x9170 | 0x917d | 0x917c | 0x917e | 0x917b | 0x917a |
| GK110, GK208 | GK110_DISP 0x9270 | 0x927d | 0x927c | 0x917e | 0x917b | 0x917a |
| GM107, GM108 | GM107_DISP 0x9470 | 0x947d | 0x927c | 0x917e | 0x917b | 0x917a |
| GM20x | GM200_DISP 0x9570 | 0x957d | 0x927c | 0x917e | 0x917b | 0x917a |
| GP100 | GP100_DISP 0x9770 | 0x977d | 0x927c | 0x917e | 0x917b | 0x917a |
| GP102 to GP108 | GP102_DISP 0x9870 | 0x987d | 0x927c | 0x917e | 0x917b | 0x917a |
| GV100 | GV100_DISP 0xc370 | 0xc37d | none | window 0xc37e | window-imm 0xc37b | 0xc37a |
| TU10x | TU102_DISP 0xc570 | 0xc57d | none | 0xc57e | 0xc57b | 0xc57a |
| GA10x | GA102_DISP 0xc670 | 0xc67d | none | 0xc67e | 0xc67b | 0xc67a |
| AD10x | AD102_DISP 0xc770 | 0xc77d | none | 0xc67e | 0xc67b | 0xc67a |
| GB20x | GB202_DISP 0xca70 | 0xca7d | none | 0xca7e | 0xca7b | 0xca7a |

AD102 has no window, window-immediate or cursor classes of its own: the GSP-RM class list for AD10x names the GA102 classes, and
its capability object is GV100_DISP_CAPS. Methods are almost identical within a group. The Linux driver programs:

| Core class in use | Head method layout | Uses |
|---|---|---|
| 0x507d | 507d | NV50 |
| 0x827d, 0x837d, 0x887d, 0x857d | 827d (507d plus separate cursor and LUT ctxdmas) | G84 to GF116 |
| 0x907d | 907d | GF117, GF119 |
| 0x917d, 0x927d, 0x947d, 0x957d, 0x977d, 0x987d | 917d (907d plus 128 and 256 pixel cursors, 1025-entry base LUT) | GK104 to GP10x |
| 0xc37d | c37d | GV100 |
| 0xc57d, 0xc67d, 0xc77d | c57d | TU10x, GA10x, AD10x |
| 0xca7d | ca7d | GB20x |

The display capabilities object (GV100_DISP_CAPS 0xc373, GB202_DISP_CAPS) is a read-only mapping of the capability area at
`0x640000` (section 5.10).

### 1.3 Resource counts

| Generation | Heads | DACs | SORs | PIORs | Windows | How the counts are found |
|---|---|---|---|---|---|---|
| NV04 | 1 or 2 | 1 or 2 | none | none | none | Two heads on NV10-family and later chips, except PCI device ID groups (`id & 0x0ff0`) `0x0100` (NV10), `0x0150` (NV15), `0x01a0` (nForce IGP) and `0x0200` (NV20) |
| NV50 to GF116 | 2 | 3 | 2 (G94+: 4) | 3 | | Masks in `0x610184`: DACs bits 22:20, SORs bits 25:24 (G94+: 27:24), PIORs bits 30:28 |
| GF119 to GP10x | up to 4 | up to 4 | up to 8 | none | | `0x612004`: heads bits 3:0, DACs bits 7:4 (DACs end at GM20x), SORs bits 15:8; number of heads `0x022448` |
| GV100+ | up to 8 | none | up to 8 | none | up to 32 | `0x610060`: heads bits 7:0, SORs bits 15:8; `0x610064`: windows; `0x610074`: number of heads 3:0, SORs 11:8, windows 25:20 |

## 2. Sources

All facts come from the Linux tree (7.4-rc7, `drivers/gpu/drm/nouveau`). Mesa has no display code for NVIDIA hardware apart from
format-modifier helpers; nothing here was taken from Mesa.

| Area | Files |
|---|---|
| Chip to implementation map | `nvkm/engine/device/base.c` |
| NV50+ display engine | `nvkm/engine/disp/` : `base.c`, `chan.c`, `nv50.c`, `g84.c`, `g94.c`, `gt200.c`, `gt215.c`, `mcp77.c`, `mcp89.c`, `gf119.c`, `gk104.c`, `gk110.c`, `gm107.c`, `gm200.c`, `gp100.c`, `gp102.c`, `gv100.c`, `tu102.c`, `ga102.c`, `gb202.c`, `r535.c`, `dp.c`, `outp.c`, `head.c`, `ior.c`, `conn.c`, `uoutp.c`, `udisp.c`, `ucaps.c` |
| ctxdma objects, RAMHT | `nvkm/engine/dma/usernv50.c`, `usergf100.c`, `usergf119.c`, `usergv100.c`, `nvkm/core/ramht.c` |
| I2C, AUX, GPIO | `nvkm/subdev/i2c/` (`base.c`, `bit.c`, `busnv04.c`, `busnv4e.c`, `busnv50.c`, `busgf119.c`, `auxg94.c`, `auxgm200.c`, `padg94.c`, `padgm200.c`, `g94.c`, `gk104.c`, `gm200.c`, `anx9805.c`), `nvkm/subdev/gpio/` (`nv10.c`, `nv50.c`, `g94.c`, `gf119.c`, `gk104.c`, `ga102.c`), `nvkm/subdev/mc/*.c` (interrupt bits) |
| Modesetting client (DRM side) | `dispnv50/` : `disp.c`, `disp.h`, `handles.h`, `core*.c`, `head*.c`, `base*.c`, `ovly*.c`, `oimm*.c`, `curs*.c`, `wndw*.c`, `wimm*.c`, `lut.c`; `nouveau_backlight.c`, `nouveau_reg.h` |
| NV04-style display | `dispnv04/` : `crtc.c`, `hw.c`, `hw.h`, `nvreg.h`, `dac.c`, `dfp.c`, `arb.c`, `cursor.c`, `disp.c`, `tvnv04.c`, `tvnv17.c`, `overlay.c`; `nvkm/engine/disp/nv04.c` |
| Class definitions | `include/nvhw/class/cl507a.h` to `clca7e.h`, `include/nvif/class.h`, `include/nvif/push*.h` |

## 3. Hardware overview

### 3.1 NV04-style display

Each head has:

- A **CRTC** (PCRTC, `0x600000 + head * 0x2000`): VGA timing generator with NVIDIA extension registers, the framebuffer start
  address, a hardware cursor and the FIFO that fetches scanout data. Its VGA registers are reached through the indexed CRTC port
  (`0x6013d4`/`0x6013d5`) and the attribute port in PRMCIO.
- A **RAMDAC** (PRAMDAC, `0x680000 + head * 0x2000`): palette, pixel clock PLL selection, the flat-panel timing generator and
  scaler, TV encoder timings and the DAC test and load-detect logic. Its palette is reached through the VGA DAC ports in PRMDIO.
- The VGA sequencer and graphics controller (PRMVIO, `0x0c0000 + head * 0x2000`, head forced to 0 before NV40).

Output devices are the analog DAC(s), TMDS (on chip or an external transmitter such as SiI164), LVDS, and TV encoders (internal on
NV17+, external such as CH7006 on older boards). A two-head chip has one set of VGA I/O ports; the extended CRTC register 0x44
("owner") chooses which head the legacy ports address.

### 3.2 NV50 and later display engine

The engine (`0x610000` to `0x61ffff`, plus channel areas at `0x640000` to `0x6fffff`) contains:

- **Channels**: DMA channels that fetch push buffers from memory (core, base, overlay, window, window-immediate) and PIO channels
  whose methods are written straight into a register window (cursor, overlay-immediate). Each channel has a "user" area: a 4 KiB (core
  on GV100+: 64 KiB) MMIO page holding PUT/GET and, for PIO channels, the method registers.
- **Heads**: each head contains a raster generator (RG) that produces timing from a pixel clock (VPLL), a compositor that blends the
  planes, an output LUT, a scaler, dither and a CRC unit. On EVO each head has fixed base, overlay and cursor planes. On NVDisplay a
  pool of windows is assigned to heads with the core channel, each head has a cursor, and an IHUB fetches window data.
- **Output resources (ORs)**: **DAC** (analog VGA/TV), **SOR** (serial output: LVDS, single/dual TMDS, DP, HDMI), **PIOR** (parallel
  output to an external encoder, NV50 to GF116 only). The core channel binds a head to an OR and selects the protocol.
- **Notifiers and semaphores** in memory, written by the engine when an UPDATE completes or a flip begins.
- **Supervisor**: when the core channel's UPDATE changes anything that needs software help (a new pixel clock, OR on/off, an OR
  protocol change), the engine stops at three points and raises a supervisor interrupt. The driver runs VBIOS scripts and programs
  PLLs and OR registers that are not covered by methods, then releases the engine.

The engine keeps two copies of the method state: the **assembly** state (methods received but not yet applied) and the **armed**
state (what the hardware runs). UPDATE moves assembly to armed. Many registers below have an "armed" and an "assembly" copy at
different offsets; the driver reads them during the supervisor to learn what is changing.

Interlocks tie channels together: a core UPDATE can wait for (interlock with) a base/overlay/window update so that both apply on
the same frame, and vice versa.

### 3.3 Turing and later with GSP-RM

When GSP-RM runs (optional on TU10x and GA10x, required on AD10x and GB20x), GSP-RM owns the supervisor, OR control, DP link
training, HDMI, AUX and I2C. The host still allocates the channels and sends push buffers, but output control is done through RM
control calls. See [GspRm.md](GspRm.md). The registers in this document describe the case where the host owns the display.

## 4. Bus resources

| Range (BAR0) | Block | Generations |
|---|---|---|
| `0x000a0000`-`0x000bffff` | Legacy VGA memory window (PRMVGA) | NV04+ |
| `0x000c0000`-`0x000c3fff` | PRMVIO: VGA sequencer, graphics controller, misc output, per head `+0x2000` | NV04 to NV4x |
| `0x00008000`-`0x00008fff` | PVIDEO overlay (NV10+) | NV10 to NV4x |
| `0x0000e000`-`0x0000e7ff` | GPIO, I2C bit-bang, AUX, DP interrupt (NV50 to GF116) | NV50 to GF116 |
| `0x0000d000`-`0x0000dfff` | GPIO, I2C, AUX (GF119+) | GF119+ |
| `0x00021200`-`0x000216ff` | GPIO (GA102+) | GA102+ |
| `0x0010ec00`-`0x0010efff` | HDA codec ELD and control (GF119+) | GF119+ |
| `0x00600000`-`0x00603fff` | PCRTC and PRMCIO (CRTC registers and VGA CRTC/attribute ports), per head `+0x2000` | NV04 to NV4x |
| `0x00610000`-`0x0061ffff` | Display engine control: channel control, interrupts, supervisor, head/OR state, DAC/SOR/PIOR registers | NV50+ |
| `0x00620000`-`0x0063ffff` | IHUB and window capabilities (`0x62e000`, `0x630000`), `0x6254e8` ownership | GV100+ |
| `0x00640000`-`0x0064ffff` | EVO: channel user areas (`0x640000 + user * 0x1000`) and the armed method state. NVDisplay: capability area | NV50+ |
| `0x00660000`-`0x0067ffff` | Assembly method state (EVO2: `0x660000` for the core) | GF119 to GP10x |
| `0x00680000`-`0x00683fff` | PRAMDAC and PRMDIO, per head `+0x2000` | NV04 to NV4x |
| `0x00680000`-`0x0068ffff` | Core channel user area and core method state (armed `+0x8000`) | GV100+ |
| `0x00690000`-`0x006affff` | Window, window-immediate and cursor user areas, `0x690000 + (user - 1) * 0x1000` | GV100+ |
| `0x00690000`-`0x006903ff` + head * 0x400 | HDMI infoframe block (GK104 to GP10x) | GK104 to GP10x |
| `0x006f0000`-`0x006f3fff` | HDMI infoframe block per head `+0x400` | GV100+ |
| `0x00070000` | BAR1/flush control: write 1, poll bit 1 clear (used before kicking a VRAM push buffer) | NV50+ |

Interrupt routing in PMC (`0x000100` status, `0x000140` enable; see [MemoryAndFifo.md](MemoryAndFifo.md)):

| Chips | PMC interrupt bits for display |
|---|---|
| NV04, NV05 | `0x01010000` (bit 24 CRTC0, bit 16 PVIDEO) |
| NV11 to NV4x | `0x03010000` (bits 24 and 25 CRTC0/CRTC1, bit 16 PVIDEO) |
| NV50 to TU10x (host-driven) | `0x04000000` (bit 26); GPIO and I2C/AUX share bit 21 (`0x00200000`) |
| GA10x and later, host-driven | Same bit masks, in leaf 4 of the interrupt tree (TU102-style virtual function block) |
| TU102+ under GSP-RM | interrupt tree vector: the driver asks GSP-RM for its kernel interrupt table (engine index DISP gives the stall vector) and hooks that leaf. GB202 uses the display's low-latency vector (table instance 1) instead of instance 0 |

Push buffers, notifiers, semaphores, LUTs and framebuffers live in VRAM (or system memory for push buffers on EVO) and are reached
by the engine through ctxdma objects (EVO) or physical surface addresses (GB20x). Pixel clocks come from the VPLLs (one per head),
programmed during the supervisor through the VBIOS PLL limits table (see [VideoBios.md](VideoBios.md)).

## 5. Register reference

Widths are 32 bits unless stated. "RW" registers are read-modify-written by the driver; "W1C" means write 1 to clear. Offsets with
`+ h*N` repeat per head, `+ i*N` per OR or channel.

### 5.1 NV04-style CRTC (PCRTC)

| Offset | Name | Fields and use |
|---|---|---|
| `0x600100 + h*0x2000` | INTR_0 | bit 0 VBLANK (W1C) |
| `0x600140 + h*0x2000` | INTR_EN_0 | bit 0 VBLANK enable |
| `0x600800 + h*0x2000` | START | Scanout start address in VRAM (byte offset, bits 1:0 clear) |
| `0x600804 + h*0x2000` | CONFIG | 1 = start address from START, not VGA; 4 = NV04 start latched at hsync; 2 = NV10+ start latched at hsync. Prepare writes 1, mode set writes 4 (NV04) or 2 (NV10+) |
| `0x600810 + h*0x2000` | CURSOR_CONFIG | bit 0 enable; bit 4 double scan; bit 8 address space PNVM (cursor in VRAM); bit 12 32 bpp (NV11+); bit 16 64 pixels wide; bits 27:24 lines (2 = 32, 4 = 64); bit 28 alpha blend |
| `0x600818 + h*0x2000` | GPIO | GPIO lines 0 and 1 (not on NV10, where it aliases CURSOR_CONFIG) |
| `0x60081c + h*0x2000` | GPIO_EXT | GPIO lines 2 to 9 (NV30+ saved and restored per head) |
| `0x600830`, `0x600834` + h*0x2000 | 830, 834 | Set to vdisplay - 3 and vdisplay - 1 (NV10+) |
| `0x600850 + h*0x2000` | 850 | GPIO lines 10 to 13; NV40 copied from head 0 |
| `0x600860 + h*0x2000` | ENGINE_CTRL | bit 4 head owns the I2C; bit 12 head owns the video overlay; bits 17:16 set by hardware when CR33 is written |
| `0x600868 + h*0x2000` | (scanout position) | bits 31:16 horizontal, 15:0 vertical position (read) |

### 5.2 NV04 VGA ports and extended CRTC registers

VGA ports are byte registers: CRTC index/data at `0x6013d4`/`0x6013d5`, attribute index/write `0x6013c0`, attribute read `0x6013c1`,
input status 1 `0x6013da` (bit 0 display disabled, bit 3 vertical retrace), input status 0 `0x6013c2` (bit 4 DAC sense), all
`+ h*0x2000`. Sequencer `0x0c03c4`/`0x0c03c5`, graphics `0x0c03ce`/`0x0c03cf`, misc output write `0x0c03c2`, read `0x0c03cc`. Palette:
pixel mask `0x6813c6`, read index `0x6813c7`, write index `0x6813c8`, data `0x6813c9` (three bytes per entry, R then G then B),
`+ h*0x2000`.

Standard CRTC registers 0x00 to 0x18 have their VGA meaning. The NVIDIA extensions used by a driver:

| Index | Name | Fields |
|---|---|---|
| 0x19 | RPC0 (repaint 0) | bits 7:5 = pitch (in 8-byte units) bits 10:8 |
| 0x1a | RPC1 | bit 2 "large" (set when hdisplay < 1280); bits 7:6 DPMS: `0x80` standby (hsync off), `0x40` suspend (vsync off), `0xc0` off |
| 0x1b | FF | FIFO burst size code (log2 of burst / 16 on NV04/NV10; see 12.1.5) |
| 0x1c | ENH | bit 5 cleared at mode set (other bits preserved) |
| 0x1f | LOCK | write `0x57` to unlock extended registers, `0x99` to lock. NV50+: index 0x3f |
| 0x20 | FFLWM | FIFO low watermark bits 7:0 (in 8-byte units) |
| 0x21 | | VGA shadow lock (saved, written with the special value from the lock helper) |
| 0x25 | LSR | bit 0 vtotal bit 10, bit 1 vdisplay-end bit 10, bit 2 vsync-start bit 10, bit 3 vblank-start bit 10, bit 4 hblank-end bit 6 |
| 0x28 | PIXEL | bits 1:0 format: 1 = 8 bpp, 2 = 16 bpp, 3 = 32 bpp ((depth + 1) / 8); bit 7 set for TMDS, LVDS or TV output |
| 0x2d | HEB | bit 0 htotal bit 8, bit 1 hdisplay-end bit 8, bit 2 hblank-start bit 8, bit 3 hsync-start bit 8, bit 4 interlace half-line bit 8 |
| 0x2e | | Write-only dummy used to force a preceding write to take effect (NV11 owner change) |
| 0x2f, 0x30, 0x31 | HCUR_ADDR2/0/1 | Cursor image address: CR30 bits 6:0 address, bit 7 address-space; CR31 bit 0 enable, bit 1 double, bits 7:2 address; CR2F upper address bits |
| 0x33 | LCD | bit 0 LCD select; route mask `0x3b` |
| 0x36, 0x37 | DDC status / write | Bit-bang I2C bus; default for VBIOS I2C port 1 (see 12.10.2) |
| 0x39 | ILACE | Interlace half-line position, `0xff` = progressive |
| 0x3b | SCRATCH3 | `0x11` LVDS, `0x88` TMDS, `0x22` analog (BIOS scratch) |
| 0x3c | SCRATCH4 | Preserved |
| 0x3e, 0x3f | DDC status / write | Bit-bang I2C bus; default for VBIOS I2C port 0 (12.10.2) |
| 0x41 | EBR | bit 0 vtotal bit 11, bit 2 vdisplay-end bit 11, bit 4 vsync-start bit 11, bit 6 vblank-start bit 11 |
| 0x42 | | bit 6 pitch bit 11 |
| 0x44 | OWNER | Which head the legacy ports address: 0 head A, 3 head B, 4 tied (both) |
| 0x45 | CSB | Colour saturation boost (digital vibrance, older chips) |
| 0x46 | RCR | bit 7 big-endian framebuffer fetch |
| 0x47 | | FIFO low watermark bits 15:8 (NV20+) |
| 0x49 | | Saved and restored |
| 0x4b | | Head 0: bit 7 set at mode set |
| 0x52 | TVOUT_LATENCY | Head 0 value + 4 on head 0 |
| 0x53, 0x54 | | Flat-panel horizontal and vertical timing, written 0; must be written during vertical retrace on NV11/NV17 class chips |
| 0x57, 0x58 | | Index/data pair for a 16-entry sub-register file (CR58[0..15]) |
| 0x59 | | 1 if the digital output is off-chip |
| 0x5b | | Colour saturation (newer chips) |
| 0x85, 0x86 | | NV40: `0xff` and `0x01` |
| 0x9f | | NV30+: `0x11` off-chip digital, else `0x01` |

### 5.3 NV04 PRAMDAC

| Offset (+ h*0x2000) | Name | Fields and use |
|---|---|---|
| `0x680300` | CU_START_POS | Cursor position: bits 15:0 X, bits 31:16 Y (signed) |
| `0x680404` | NV10_CURSYNC | `1 << 25` at mode set (NV10+) |
| `0x680500` | NVPLL_COEFF | Core PLL (head 0 only) |
| `0x680504` | MPLL_COEFF | Memory PLL (head 0 only) |
| `0x680508` | VPLL_COEFF | Head 0 pixel PLL: bits 7:0 M, 15:8 N, 18:16 log2 P (NV30/35: bits 6:4 M2, N2 split in 23:19; bit 7 enables the second stage) |
| `0x68050c` | PLL_COEFF_SELECT | bit 2 use VPLL2 (NV40); bit 8 MPLL programmable; bit 9 VPLL programmable; bit 10 NVPLL programmable; bit 11 VPLL2 source; bits 19:16 TV clock sources; bit 28 VCLK ratio /2; bit 29 VCLK2 ratio /2 |
| `0x680510` | PLL_SETUP_CONTROL | |
| `0x680520` | VPLL2 | Head 1 pixel PLL |
| `0x680524` | SEL_CLK | Clock routing for TMDS/LVDS links (NV30+) |
| `0x680528` | DITHER_NV11 | |
| `0x68052c` | DACCLK | bit 0 DAC clock select; bit 8 head; bits 20:16 TV routing (`0x1a` for TV on NV40) |
| `0x680570`, `0x680574`, `0x680578`, `0x68057c` | NVPLL_B, MPLL_B, VPLL_B, VPLL2_B | Second-stage coefficients on two-register PLL chips (bit 31 enables VCO2 on NV31+) |
| `0x680580` | 580 | bit 8 VPLL1 single-stage, bit 28 VPLL2 single-stage (NV1x) |
| `0x680600` | GENERAL_CONTROL | bits 5:4 = 3 pixel mix on; bit 8 VGA state select; bit 12 alternate mode (set for 16 bpp); bits 17:16 = 2 75-ohm termination; bit 20 8-bit palette; bits 29:28 = 2 long pipe (NV11+) |
| `0x680608` | TEST_CONTROL | bit 12 test point insert; bit 16 DAC power down; bit 28 sense result (all channels high) |
| `0x680610` | TESTPOINT_DATA | bits 29:0 test colour (R 9:0, G 19:10, B 29:20), bit 31 not blank |
| `0x680630`, `0x680634` | | 630 = 0 (green mode off) |
| `0x680700` | TV_SETUP | 0 for non-TV |
| `0x680720`-`0x680738` | TV_VTOTAL, TV_VSKEW, TV_VSYNC_DELAY, TV_HTOTAL, TV_HSKEW, TV_HSYNC_DELAY, TV_HSYNC_DELAY2 | TV encoder timing |
| `0x680800`-`0x680818` | FP_VDISPLAY_END, FP_VTOTAL, FP_VCRTC, FP_VSYNC_START, FP_VSYNC_END, FP_VVALID_START, FP_VVALID_END | Flat-panel vertical timing |
| `0x680820`-`0x680838` | FP_HDISPLAY_END, FP_HTOTAL, FP_HCRTC, FP_HSYNC_START, FP_HSYNC_END, FP_HVALID_START, FP_HVALID_END | Flat-panel horizontal timing |
| `0x68083c` | FP_DITHER | |
| `0x680848` | FP_TG_CONTROL | bits 1:0 vsync (1 positive, 2 disabled); bits 5:4 hsync; bits 9:8 mode (0 scale, 1 centre, 2 native); bit 20 read programmed; bit 24 12-bit width; bits 29:28 display enable (1 positive, 2 disabled) |
| `0x68084c` | FP_MARGIN_COLOR | |
| `0x680850`-`0x680864` | | Dither tables (850/854/858 and 85c/860/864) |
| `0x680880` | FP_DEBUG_0 | bit 0 X scale enable; bit 4 Y scale enable; bit 7 TMDS enabled; bit 8 X bilinear; bit 12 Y bilinear; bit 20 X round; bit 24 Y round; bit 28 power down FP clock |
| `0x680884` | FP_DEBUG_1 | bits 11:0 X scale value, bit 12 X test mode; bits 27:16 Y scale, bit 28 Y test mode |
| `0x680888`, `0x68088c` | FP_DEBUG_2, FP_DEBUG_3 | |
| `0x6808b0`, `0x6808b4` | FP_TMDS_CONTROL, FP_TMDS_DATA | Indirect access to the on-chip TMDS transmitter: write index (bit 16 write disable for reads) then data |
| `0x6808c0` | 8C0 | `0x100` |
| `0x680900` | 900 | bit 16 set when CONFIG uses hsync start latching (NV40) |
| `0x680a20`, `0x680a24`, `0x680a34` | | `0`, `0xfffff`, `1` |
| `0x680c00` | CTV | Internal TV encoder registers (NV17+) |

The NV04 nvkm also uses `0x680800` (vblank start = FP_VDISPLAY_END), `0x680804` (vtotal), `0x680820` and `0x680824` to report the
raster for scanout position queries, and `0x8100` (PVIDEO interrupt status) on chipsets 0x10 to 0x40.

### 5.4 NV50 to GF116 (EVO1) control registers

| Offset | Name | Fields and use |
|---|---|---|
| `0x610010` | INST | Display instance memory: `(addr >> 8) | 9`. The instance block is 64 KiB, 64 KiB aligned, and holds the RAMHT at its start |
| `0x610020` | INTR_0 | bits 20:16 channel error per channel (W1C, `0x10000 << chid`); bits 4:0 channel awaken |
| `0x610024` | INTR_1 | bit 2 vblank head 0, bit 3 vblank head 1; bit 4 supervisor 1, bit 5 supervisor 2, bit 6 supervisor 3; bit 8 VBIOS release request. Write the bits back to acknowledge |
| `0x610028` | INTR_EN_0 | bit `chid` channel awaken enable, bit `16 + chid` channel error enable. Channel init writes mask `0x00010001 << chid` with data `0x00010000 << chid`: error on, awaken off. Awaken is turned on separately (bit `chid`, after acknowledging bit `chid` of `0x610020`) only while an awaken event is wanted |
| `0x61002c` | INTR_EN_1 | bit `2 + head` vblank enable; init value `0x370` enables the supervisor and VBIOS interrupts |
| `0x610030` | SUPERVISOR | Per-head flags: `0x20 << h` and `0x80 << h` head h is changing; `0x200 << h` its pixel clock changes. Write `0x80000000` to release the current stage |
| `0x610080 + chid*8` | ERROR_ADDR | bits 11:2 method, bits 14:12 type, bits 23:16 code. Write `0x90000000` to clear |
| `0x610084 + chid*8` | ERROR_DATA | Method data |
| `0x610184` | CAPS | Copied from `0x614004`; OR masks (section 1.3) |
| `0x610190 + h*0x10` .. `0x61019c` | HEAD_CAPS | Copied from `0x616100`..`0x61610c + h*0x800` |
| `0x6101d0 + i*4` | DAC_CAPS | Copied from `0x61a000 + i*0x800` |
| `0x6101e0 + i*4` | SOR_CAPS | Copied from `0x61c000 + i*0x800` |
| `0x6101f0 + i*4` | PIOR_CAPS | Copied from `0x61e000 + i*0x800` |
| `0x610200 + ctrl*0x10` | CHAN_CTRL | bit 0 enable, bit 1 DMA mode, bit 4 put-pointer write enable; bit 24 (core) ; bits 20:16 state; bit 31 busy. See 6.3 |
| `0x610204 + ctrl*0x10` | CHAN_PUSH | Push buffer: target (1 VRAM, 2 non-coherent system, 3 coherent system) in the low bits, `addr >> 8` above (`target | addr >> 8`, see 6.3) |
| `0x610208 + ctrl*0x10` | CHAN_PUSH_2 | `0x00010000` |
| `0x61020c + ctrl*0x10` | CHAN_PUSH_3 | Channel index (0 for core) |
| `0x610ad0 + h*0x540` (+4 armed) | HEAD_PCLK | bits 21:0 pixel clock in kHz |
| `0x610ae8 + h*0x540` | HEAD_BLANK_END | bits 31:16 vblank end, 15:0 hblank end |
| `0x610af0 + h*0x540` | HEAD_BLANK_START | Same layout |
| `0x610af8 + h*0x540` | HEAD_TOTAL | Same layout (vtotal, htotal) |
| `0x610b00 + h*0x540` | HEAD_SYNC_END | Same layout |
| `0x610b58 + i*8` (+4 armed) | DAC_CTRL state | bits 1:0 owning head mask, bits 11:8 protocol |
| `0x610b70 + i*8` (+4 armed) | SOR_CTRL state | NV50 to GT200; G94 and later at `0x610794 + i*8`. bits 1:0 head mask, bits 11:8 protocol, bits 19:16 depth |
| `0x610b80 + i*8` (+4 armed) | PIOR_CTRL state | Same layout |
| `0x614004` | CAPS source | |
| `0x614200 + h*0x800` | RG_DIV | bits 3:0 pixel clock divider (set in supervisor 2.2) |
| `0x614280 + i*0x800` | DAC_CLK | mask `0x07070707`, write 0 |
| `0x614300 + i*0x800` | SOR_CLK | bits 10:8 and 2:0 = `div << 8 | div` (div = 1 for dual link); G94: bit 18 = DP high rate (bw > 6, i.e. 2.7 Gb/s); bits 17:16 and 25:24 used by the G94 TMDS workaround |
| `0x614380 + i*0x800` | PIOR_CLK | mask `0x707`, write 1 |
| `0x616100`-`0x61610c + h*0x800` | HEAD_CAPS source | |
| `0x616340 + h*0x800` | RG_VLINE | Current line; reading it latches the horizontal position into `0x616344` |
| `0x616344 + h*0x800` | RG_HLINE | |
| `0x6194e8` | VBIOS_OWNER | bit 0 VBIOS owns the display; bit 1 status. See 7.2 |
| `0x61a000 + i*0x800` | DAC_CAPS source | |
| `0x61a004 + i*0x800` | DAC_PWR | See 12.5 |
| `0x61a00c + i*0x800` | DAC_LOAD | See 12.5 |
| `0x61c000 + i*0x800` | SOR_CAPS source | |
| `0x61c004 + i*0x800` | SOR_PWR | bit 0 normal-state power, bit 16 alternate-state power, bit 31 trigger/busy |
| `0x61c030 + i*0x800` | SOR_PWR_STATE | bit 28 busy; bits 3:0 sequencer program counter (G94 workaround) |
| `0x61c040 + i*0x800 + pc*4` | SOR_SEQ | Power sequencer instructions (G94 workaround writes `0x1f008000`) |
| `0x61c080 + i*0x800` | SOR_PWM_DIV | GT215+: PWM divider for the backlight |
| `0x61c084 + i*0x800` | SOR_PWM_CTL | Backlight, see 12.12 |
| `0x61e000 + i*0x800` | PIOR_CAPS source | |
| `0x61e004 + i*0x800` | PIOR_PWR | Like DAC_PWR, field `0x101 << shift` |
| `0x640000 + user*0x1000` | USER | Channel user area: `+0x00` PUT, `+0x04` GET (in bytes, bits 11:2) |

SOR DisplayPort, HDMI and audio registers are listed in sections 12.6 to 12.9.

### 5.5 Channel numbering

A channel has a **control index** (`ctrl`, selects the CHAN_CTRL slot and the interrupt bit) and a **user index** (selects the user
area). They are the same except where noted.

| Generation | core | base(h) | overlay(h) | overlay-imm(h) | cursor(h) | window(n) | window-imm(n) |
|---|---|---|---|---|---|---|---|
| NV50 to GF116 | 0 | 1 + h | 3 + h | 5 + h | 7 + h | | |
| GF119 to GP100 | 0 | 1 + h | 5 + h | 9 + h | 13 + h | | |
| GP102 to GP10x | 0 | 1 + h | 5 + h | ctrl 9 + h, user 13 + h | ctrl 13 + h, user 17 + h | | |
| GV100+ | 0 | | | | 73 + h | 1 + n | 33 + n |

### 5.6 GF119 to GP10x (EVO2) control registers

| Offset | Name | Fields and use |
|---|---|---|
| `0x610010` | INST | `(addr >> 8) | 9` as on NV50 |
| `0x610088` | INTR | Top level: bit 0 channel awaken, bit 1 channel exception, bit 20 supervisor, bits 24 + h head h |
| `0x61008c` | INTR_AWAKEN | bit chid, W1C |
| `0x610090` | INTR_EN_AWAKEN | bit chid |
| `0x61009c` | INTR_EXC | bit chid, W1C |
| `0x6100a0` | INTR_EN_EXC | bit chid |
| `0x6100ac` | INTR_SUPER | bits 2:0 supervisor 1/2/3 (write back to acknowledge); bit 8 VBIOS release request |
| `0x6100b0` | INTR_EN_SUPER | init `0x307` (supervisor 1-3 and VBIOS bits), 0 at fini |
| `0x6100bc + h*0x800` | HEAD_INTR | bit 0 vblank; write the value back, then read `0x6100c0 + h*0x800` |
| `0x6100c0 + h*0x800` | HEAD_INTR_EN | bit 0 vblank enable |
| `0x6101b4`-`0x6101bc + h*0x800` | HEAD_CAPS | Copied from `0x616104`..`0x61610c + h*0x800` |
| `0x6101c0 + i*0x800` | DAC_CAPS | Copied from `0x61a000 + i*0x800` |
| `0x6101d0` | SUPERVISOR | Write `0x80000000` to release a stage |
| `0x6101d4 + h*0x800` | SUPER_HEAD | bit 12 (`0x1000`) head changing; bit 16 (`0x10000`) pixel clock change. Write 0 after reading |
| `0x6101f0 + chid*12` | EXC_STAT | bits 11:2 are the method byte offset bits 11:2 directly (method = `stat & 0xffc`, unlike GV100), bits 14:12 type. Write `0x90000000` to clear. GP102+: `0x6111f0` (data `0x6111f4`, code `0x6111f8`) |
| `0x6101f4 + chid*12` | EXC_DATA | |
| `0x6101f8 + chid*12` | EXC_CODE | |
| `0x610490 + ctrl*0x10` | CHAN_CTRL | Same bits as NV50 CHAN_CTRL |
| `0x610494 + ctrl*0x10` | CHAN_PUSH | GP102+: `0x611494` |
| `0x610498 + ctrl*0x10` | CHAN_PUSH_2 | `0x00010000`; GP102+: `0x611498` |
| `0x61049c + ctrl*0x10` | CHAN_PUSH_3 | 1; GP102+: `0x61149c` |
| `0x612004` | CAPS | Head, DAC, SOR masks (1.3) |
| `0x612200 + h*0x800` | RG_DIV | bits 3:0 |
| `0x612280 + i*0x800` | DAC_CLK | |
| `0x612300 + i*0x800` | SOR_CLK | bits 22:18 link rate code (DP: bw in 0.27 Gb/s units; TMDS: `0x14` high speed, `0x0a` otherwise); bits 10:8 div2 and bits 2:0 div1 (1 for dual link; div2 also 1 for high-speed TMDS); bits 17:16 = 1 for DP on TU102+ |
| `0x612308 + m*0x100`, `0x612388 + m*0x100` | OR routing | GM200+: link A and B routing for output m, bits 4:0 = `link << 4 | (sor + 1)`, 0 = none |
| `0x616308 + h*0x800` | HEAD_UNDERFLOW | mask `0x111` to `0x010`: disables underflow reporting at init |
| `0x616330`, `0x616334` + h*0x800 | RG position | GV100+ vline/hline |
| `0x616340`, `0x616344` + h*0x800 | RG position | GF119 to GP10x |
| `0x6301c4 + i*0x800` | SOR_CAPS | Copied from `0x61c000 + i*0x800` |
| `0x640000 + h*0x300` | HEAD armed state | Core methods as applied: `+0x404` OR depth bits 9:6 (6 = 30 bpp, 5 = 24, 2 and 0 = 18), `+0x414` total, `+0x418` sync end, `+0x41c` blank end, `+0x420` blank start, `+0x450` pixel clock in Hz |
| `0x660000 + h*0x300` | HEAD assembly state | Same layout as armed (base `0x640000 + 0x20000`) |
| `0x640180 + i*0x20` (+0x20000 assembly) | DAC state | bits 3:0 head mask, bits 11:8 protocol |
| `0x640200 + i*0x20` (+0x20000 assembly) | SOR state | bits 3:0 head mask, bits 11:8 protocol |

### 5.7 GV100+ (NVDisplay) control registers

| Offset | Name | Fields and use |
|---|---|---|
| `0x610010` | INST | `8 | target` (1 VRAM, 2 non-coherent, 3 coherent) |
| `0x610014` | INST_HI | Instance address `>> 16` |
| `0x610060` | HEAD_SOR_MASK | bits 7:0 heads, bits 15:8 SORs |
| `0x610064` | WNDW_MASK | Windows present |
| `0x610068` | LOCK_PIN_CAPS | Copied to `0x640008` at init (TU102: write `0x21` instead) |
| `0x610074` | COUNTS | bits 3:0 heads, bits 11:8 SORs, bits 25:20 windows |
| `0x610078` | | bit 0 set at init (capabilities valid) (unverified meaning) |
| `0x6104e0 + ctrl*4` | CHAN_CTRL | bit 0 enable (cursor), bit 1 put enable, bit 4 connect; same use as EVO CHAN_CTRL |
| `0x610630` | CORE_STATE | bits 20:16 state, `0xb` = idle |
| `0x610664 + (ctrl - 1)*4` | WNDW_STATE | bits 19:16 state, `0x4` = idle; cursor channels: bits 18:16 = 4 |
| `0x6107a8` | SUPERVISOR | Write `0x80000000` to release |
| `0x6107ac + h*4` | SUPER_HEAD | bit 12 head changing, bit 16 clock change; write 0 after reading |
| `0x610b20 + ctrl*0x10` | CHAN_PUSH_HI | Upper bits of the push word |
| `0x610b24 + ctrl*0x10` | CHAN_PUSH_LO | Lower bits of the push word |
| `0x610b28 + ctrl*0x10` | CHAN_PUSH_2 | 1 |
| `0x610b2c + ctrl*0x10` | CHAN_PUSH_3 | `0x40` |
| `0x611020 + chid*12` | EXC_STAT | bits 11:0 method >> 2, bits 14:12 type; `+4` data, `+8` code (only channels 0 to 32 have data and code). Write `0x90000000` |
| `0x611800 + h*4` | HEAD_TIMING_STAT | bit 0 last data, bit 1 load-v, bit 2 vblank. W1C |
| `0x611848` | CTRL_ERROR | Error status |
| `0x61184c` | EXC_WNDW | bit n window n |
| `0x611850` | EXC_WIMM | bit n window-immediate n |
| `0x611854` | EXC_OTHER | bit 0 core, bits 23:16 cursor h |
| `0x611858` | AWAKEN_WNDW | W1C |
| `0x61185c` | AWAKEN_OTHER | bit 0 core, W1C |
| `0x611860` | SUPER_STAT | bits 2:0 supervisor 1/2/3; write back to acknowledge |
| `0x611c00 + h*4` | HEAD_TIMING_STAT (TU102 GSP) | bit 1 vblank. Read here, but acknowledged by writing 2 to `0x611800 + h*4`; enabling vblank also writes 2 to `0x611800 + h*4` before setting bit 1 of `0x611d80 + h*4` |
| `0x611c30` | CTRL_DISP | bits 2:0 supervisor, bit 3 VBIOS release, bit 7 error, bit 8 awaken |
| `0x611cc0 + h*4` | HEAD_TIMING_MSK | Interrupt mask (routes to host): 4 |
| `0x611ce4` | EXC_WNDW_MSK | Window mask |
| `0x611ce8` | EXC_WIMM_MSK | Window mask |
| `0x611cec` | EXC_OTHER_MSK | `head_mask << 16 | 1` |
| `0x611cf0` | CTRL_DISP_MSK | `0x187` |
| `0x611cf4` | OR_MSK | 0 |
| `0x611d80 + h*4` | HEAD_TIMING_EN | bit 2 vblank enable (TU102 GSP: bit 1) |
| `0x611da4` | EXC_WNDW_EN | bit n |
| `0x611da8` | EXC_WIMM_EN | bit n |
| `0x611dac` | EXC_OTHER_EN | bit 0 core, bit 16 + h cursor |
| `0x611db0` | CTRL_DISP_EN | `0x187` at init, 0 at fini |
| `0x611db4` | OR_EN | 0 |
| `0x611ec0` | INTR | bits 7:0 head timing h, bit 9 window exception, bit 10 window-imm exception, bit 11 other exception, bit 12 CTRL_DISP |
| `0x611ef0 + h*4` | HEAD_TIMING_EN (GB202) | bit 1 vblank |
| `0x611f34` | INTR_REARM (GB202) | Write 1 after handling an interrupt |
| `0x6254e8` | VBIOS_OWNER | bit 0 VBIOS owns, bit 1 status |
| `0x62e000 + i*4` | IHUB_CAPS | 4 words (TU102: 3), copied to `0x640010` |
| `0x630050 + n*0x800` | WNDW_CAPS | 6 words, copied to `0x6401e4 + n*0x20` (TU102: `0x630100` to `0x640780`) |
| `0x616100 + h*0x800` | POSTCOMP_CAPS | 6 words, copied to `0x640030 + h*0x20` (TU102: 5 words from `0x616140` to `0x640680`) |
| `0x616300 + h*0x800` | RG_CAPS | Copied to `0x640048 + h*0x20` |
| `0x680000 + h*0x400` (+0x8000 armed) | HEAD state | `+0x2004` OR depth bits 7:4 (5 = 30 bpp, 4 = 24, 1 = 18), `+0x200c` pixel clock in Hz (GB202: bit 31 = ADJ1000DIV1001), `+0x2064` total, `+0x2068` sync end, `+0x206c` blank end, `+0x2070` blank start (head method offsets) |
| `0x680300 + i*0x20` (+0x8000 armed) | SOR state | bits 7:0 head mask, bits 11:8 protocol |

GB202 uses a head stride of `0x800` in the method state instead of `0x400`.

### 5.8 Error types

The type field of the EVO and NVDisplay exception registers:

| Type | Meaning |
|---|---|
| 0 | none |
| 1 | push buffer error |
| 2 | trap |
| 3 | reserved method |
| 4 | invalid argument |
| 5 | invalid state |
| 7 | unresolvable handle (ctxdma handle not in RAMHT) |

### 5.9 GPIO, I2C and AUX registers

See section 12.10 and 12.11 for the field layouts. Offsets:

| Block | NV04/NV10 | NV50 to GF116 | GF119 to TU10x | GA102+ |
|---|---|---|---|---|
| GPIO lines | `0x600818`, `0x60081c`, `0x600850` (PCRTC) | `0xe104`, `0xe108`, `0xe280`, `0xe284` (+ G94: `0xe100`, `0xe28c` extra bits) | `0xd610 + line*4`, apply `0xd604` | `0x021200 + line*4` |
| GPIO interrupt | `0x1104` status, `0x1144` enable | `0xe054` status, `0xe050` enable (G94+: `0xe074`, `0xe070` for lines 16-31) | `0xdc00`, `0xdc08`, `0xdc80`, `0xdc88` (GK104+) | `0x021640`, `0x021648`, `0x02164c`, `0x021654` |
| I2C bit-bang | VGA CRTC 0x36/0x37, 0x3e/0x3f, 0x50/0x51 (unverified for 0x50) | `0xe138`... table (12.10.1) | `0xd014 + port*0x20` | as GF119 (GSP: none) |
| AUX channel | | G94: `0xe4c0 + ch*0x50` | GF119: `0xe4c0`; GM200+: `0xd930 + ch*0x50` | as GM200 |
| AUX interrupt | | `0xe06c` status, `0xe068` enable | GK104+: `0xdc60` status, `0xdc68` enable | as GK104 |
| AUX pad mode | | `0xe500`/`0xe50c + pad*0x50` | GM200+: `0xd970`/`0xd97c + pad*0x50` | |

### 5.10 NVDisplay capability area (`0x640000`)

On GV100+, the area at `0x640000` (4 KiB) is filled at init by copying the hardware capability registers (section 7.4) and is
mapped read-only to clients as the CAPS object. Layout as written by the init sequence:

| Offset | Content |
|---|---|
| `0x640000` | bit 8 + i: SOR i capabilities valid |
| `0x640004` | bit n: window n capabilities valid |
| `0x640008` | Lock pin capabilities |
| `0x64000c` | bit 8 set on TU102+ (unverified meaning) |
| `0x640010` | IHUB capabilities (4 words; 3 on TU102) |
| `0x640030 + h*0x20` | Head post-compositor capabilities (6 words; TU102+: at `0x640680`, 5 words) |
| `0x640048 + h*0x20` | Head RG capabilities |
| `0x640144 + i*8` | SOR i capabilities |
| `0x6401e4 + n*0x20` | Window n capabilities (6 words; TU102+: at `0x640780`) |

## 6. Access patterns

### 6.1 NV04 indexed registers

- **VGA CRTC registers** of head h: write the index byte to `0x6013d4 + h*0x2000`, then read or write the data byte at
  `0x6013d5 + h*0x2000`.
- **CR57/CR58 sub-registers**: write the sub-index to CR57, then access CR58.
- **Attribute registers**: read input status 1 (`0x6013da`) to reset the index/data flip-flop, write the index (with bit 5 set to
  keep the palette enabled, clear to disable the display while programming) to `0x6013c0`, then write data to `0x6013c0` or read
  from `0x6013c1`.
- **Sequencer and graphics registers**: index/data byte pairs in PRMVIO (`0x0c03c4`/`0x0c03c5`, `0x0c03ce`/`0x0c03cf`). The head
  offset `+0x2000` applies from NV40; earlier chips use head 0 and select the head through CR44.
- **Unlock**: write `0x57` to CR1F on each head before touching extended registers; write `0x99` to lock again. Restore the saved
  value when handing the display back.
- **Head ownership (CR44)**: on a two-head chip the legacy ports address the head selected by CR44 of head 0: write 0 for head A, 3
  for head B. On NV11 (PCI ID group `0x0110`) the write does not take effect reliably: read CR1F on both heads first, write CR44,
  then write CR2E twice with the same value. The "tied" state (4) is read back from `0x1084` bit 28 on NV11.
- **Sequencer reset**: wrap changes to SR01 (clocking mode) in a synchronous reset (SR00 = 1, then 3) so that the timing generator
  does not glitch.
- **VGA protect**: before loading a full register state, set SR01 bit 5 (screen off) and reset the sequencer; undo afterwards.
- **CR53/CR54 timing**: on two-head chips older than NV20 (GeForce 4 MX display architecture), wait for the start and then the end
  of vertical retrace (input status 1 bit 3 set, then clear; up to 650 ms each) before writing CR42, CR53, CR54 and the CR58 file,
  or the chip locks up.
- **ENGINE_CTRL ordering**: write PCRTC ENGINE_CTRL before CR33 (LCD), because writing CR33 sets bits 17:16 of ENGINE_CTRL.

### 6.2 Register state save and load (NV04)

A full head state is loaded in this order (each step with the VGA protect described above active):

1. RAMDAC: NV10_CURSYNC (NV10+), PLL_COEFF_SELECT (head 0 register), SEL_CLK (NV30+ two-register PLLs), DITHER_NV11 (NV11 and NV17
   class), GENERAL_CONTROL, 630 and 634 (NV17+), TV registers, flat-panel vertical registers (`0x680800` to `0x680818`) and
   horizontal ones (`+0x20`), FP_DITHER and the dither tables (NV30+ class), FP_TG_CONTROL, FP_DEBUG_0 to FP_DEBUG_2, FP_MARGIN_COLOR,
   8C0 (NV17+), A20/A24/A34 (NV40), the VPLL (through the clock code, VBIOS PLL limits).
2. Extended registers: ENGINE_CTRL (two heads), stop the video overlay (`0x8704` = 1, `0x8140` = 0, overlay offsets 0, limits =
   VRAM size - 1), `0x1588` = 0, CURSOR_CONFIG, 830, 834, GPIO_EXT (NV30+), 850 and the RAMDAC 900 bit (NV40), CONFIG, then CR19,
   CR1A, CR25, CR28, CR33, CR2D, CR1C, CR1B, CR20, CR47 (NV20+), CR9F (NV30+), CR49, CR30, CR31, CR2F (with the NV40 cursor
   fix-up), CR39, CR3B, CR3C, and on NV10+: CR41, CR45, CR4B, CR52; on GF4-architecture chips CR42, CR53, CR54, CR58[0..15], CR59,
   CR5B, CR85, CR86 (with the retrace wait above). Finally PCRTC START.
3. Palette: pixel mask `0xff`, write index 0, 768 data bytes.
4. VGA: misc output, sequencer 0 to 4, CRTC 0x00 to 0x18 (unlock CR11 bit 7 first), graphics 0 to 8, attribute 0 to 0x14.

### 6.3 EVO channel bring-up and teardown

**Push buffer (DMA) channel, NV50 to GF116** (CHAN_CTRL = `0x610200 + ctrl*0x10`):

1. Core channel only, unstick a channel left by the VBIOS: if (CTRL & `0x009f0000`) == `0x00020000`, set bit 23 (`0x00800000`);
   if (CTRL & `0x003f0000`) == `0x00030000`, set bits 22:21 (`0x00600000`).
2. Write the push word to `0x610204 + ctrl*0x10`: `target | (address >> 8)`, target 1 VRAM, 2 non-coherent system memory, 3
   coherent system memory. The push buffer is one 4 KiB page, 4 KiB aligned.
3. Write `0x00010000` to `0x610208 + ctrl*0x10`.
4. Write the control index (0 for core) to `0x61020c + ctrl*0x10`.
5. Set bit 4 (`0x10`) of CTRL (allow PUT writes).
6. Write the saved PUT (0 on first start) to the user area `0x640000 + user*0x1000 + 0x00`.
7. Write `0x00000013` to CTRL (`0x01000013` for the core channel).
8. Poll CTRL until bit 31 clears, timeout 2 s. On timeout the channel failed to start (-EBUSY).

Teardown: for a non-core channel, mask CTRL with `0x00001010` to `0x00001000` (clear bit 4 and set bit 12, meaning unknown); for the
core, clear bit 4 only. Then clear bits 1:0 and poll up to 2 s until
(CTRL & `0x001e0000`) == 0, then read and save PUT for the next start.

**PIO channel (cursor, overlay-immediate), NV50 to GF116**: write `0x00002000` to CTRL and poll 2 s for (CTRL & `0x30000`) == 0; then
write `0x00000001` and poll for (CTRL & `0x30000`) == `0x10000`. Teardown: clear bit 0 and poll for (CTRL & `0x30000`) == 0.

**GF119 to GP10x**: identical, with CTRL at `0x610490 + ctrl*0x10` and the push registers at `0x610494`/`0x610498`/`0x61049c`
(`0x611494`/`0x611498`/`0x61149c` on GP102+): push word, `0x00010000`, then 1. The final CTRL write is again `0x00000013`, or
`0x01000013` for the core. PIO channels skip the `0x2000` step: write 1 and poll for (CTRL & `0x30000`) == `0x10000`.

**GV100+**:

1. Form the 64-bit push word `target | (address >> 8)` as on EVO. Write bits 31:0 to `0x610b24 + ctrl*0x10` and bits 63:32 to
   `0x610b20 + ctrl*0x10`; then `0x610b28 + ctrl*0x10` = 1 and `0x610b2c + ctrl*0x10` = `0x40`.
2. Set bit 4 of `0x6104e0 + ctrl*4`.
3. Write PUT (user area, see 6.4).
4. Write `0x13` to `0x6104e0 + ctrl*4` (mask `0x13`).
5. Wait idle: core polls `0x610630` until (value & `0x1f0000`) == `0xb0000`; windows and window-immediates poll
   `0x610664 + (ctrl - 1)*4` until (value & `0xf0000`) == `0x40000`. Timeout 2 s.

Teardown: clear bit 4 of `0x6104e0 + ctrl*4`, wait idle, clear bit 1, save PUT. Cursor channels: start by writing 1 to
`0x6104e0 + ctrl*4` and wait until (`0x610664 + (ctrl-1)*4` & `0x70000`) == `0x40000`; stop by setting bit 4, waiting idle and
clearing bit 0.

Every channel must also be bound into the display RAMHT (6.5) and have its interrupts enabled (section 14).

### 6.4 User areas and kicking

| Generation | User area of channel `user` | Size |
|---|---|---|
| NV50 to GP10x | `0x640000 + user*0x1000` | 4 KiB |
| GV100+ core | `0x680000` | 64 KiB |
| GV100+ others | `0x690000 + (user - 1)*0x1000` | 4 KiB |

For DMA channels, the user area holds PUT at `+0x00` and GET at `+0x04` (byte offsets into the push buffer; on EVO classes the field
is bits 11:2). For PIO channels the method offsets of the class are registers in this page: for example `0x507a` FREE at `+0x08`
(bits 5:0 free slots), UPDATE at `+0x80`, SET_CURSOR_HOT_SPOT_POINT_OUT at `+0x84`; `0xc37a` UPDATE at `+0x200` and the position at
`+0x208`. Before writing a PIO method wait (up to 100 ms) for FREE to report at least as many slots as words to be written.

**Kicking a DMA channel**: write all method words, then, if the push buffer is in VRAM, flush BAR1 writes by writing 1 to `0x070000`
and polling until bit 1 clears (2 s), then write the new byte offset to PUT.

**Free space** (in 32-bit words). Let `max` be the usable size, `0x1000/4 - 1` words, minus a further 12 words on every class before
GV100 (a hardware bug on those classes makes the last 12 words of the push buffer unusable). With `cur` the current write position and
`get` = GET/4:

- if `get > cur`: free = `get - cur - 5`;
- otherwise free = `max - cur`.

A wrap is needed when `cur + size >= max`. In that case: if GET is 0, first kick (if PUT is still 0) and wait until GET is non-zero, so that
the wrap never makes PUT equal GET; then write a JUMP to offset 0 at `cur`, set `cur` = 0 and wait again for enough free space. Each
wait times out after 2 s.

### 6.5 RAMHT and ctxdma objects

The display instance block (64 KiB on EVO; set by `0x610010`) starts with a hash table that maps 32-bit handles used in methods
(SET_CONTEXT_DMA_*) to ctxdma objects in the same instance memory. The RAMHT is `0x1000` bytes (512 entries) before GV100 and
`0x2000` bytes (1024 entries) on GV100+. Each entry is two words: `+0` handle, `+4` context.

Hash: with `bits` = log2(number of entries), fold the handle by XOR-ing successive `bits`-wide chunks (low first), then XOR
`chid << (bits - 4)`. On a collision probe linearly to the next entry, wrapping at the end. `chid` here is the channel's user index.

Context word. `obj` is the byte offset of the ctxdma object inside the display instance block:

| Generation | Context |
|---|---|
| NV50 to GF116 | `(obj << 10) | (user << 28) | user` |
| GF119 to GP10x | `(obj << 9) | (user << 27) | 1` |
| GV100+ | `(obj << 9) | (user << 25) | 0x40` |

ctxdma objects are 6 words (24 bytes, 16-byte aligned in the instance block):

| Generation | Word 0 | Word 1 | Word 2 | Word 3 | Word 4 | Word 5 |
|---|---|---|---|---|---|---|
| NV50 | flags0 | limit bits 31:0 | start bits 31:0 | (limit bits 63:32) << 24 OR (start bits 63:32) (only bits 39:32 are meaningful) | 0 | flags5 |
| GF100 to GF116 | flags0 (GF100 form) | as NV50 | as NV50 | as NV50 | 0 | flags5 (GF100 form) |
| GF119 to GP10x | flags0 | start >> 8 | limit >> 8 | 0 | 0 | 0 |
| GV100+ | flags0 | (start >> 8) bits 31:0 | (start >> 8) bits 63:32 | (limit >> 8) bits 31:0 | (limit >> 8) bits 63:32 | not written |

NV50 flags0 = `comp << 29 | kind << 22 | priv << 20 | target | access | class`, with target `0x00000` VM, `0x10000` VRAM, `0x20000`
coherent PCI, `0x30000` non-coherent PCI; access `0x40000` read-only, `0x80000` read-write; flags5 = `part << 16`. Defaults for a
non-VM target: priv 1 ("user"), partition size code 1 (256 bytes), no compression, pitch kind (0).

GF100 flags0 = `kind << 22 | priv << 20 | target | access | class` (no compression field); flags5 = `unknown << 16`, where the unknown
field is 2 for the default non-VM ctxdma and 0 for VM ctxdmas (meaning not known).

GF119 flags0 = `kind << 20 | page << 6 | 9` for VRAM (page 0 large pages, 1 small pages). A ctxdma created without arguments on a
non-VM target defaults to pitch kind and small pages; the framebuffer ctxdmas use large pages. Only VRAM targets are supported for
display ctxdmas on GF119 to GP10x.

GV100 flags0 = `0x4` (read-write) `| target` (1 VRAM, 2 coherent PCI, 3 non-coherent PCI) `| 0x40` if small pages (page field non-zero,
also the default) `| 0x100000` if the surface is block-linear (kind non-zero). Only words 0 to 4 are written.

Framebuffer ctxdma arguments used by the Linux driver, per chipset number: below `0x80` (G80 itself) partition 256 only; below
`0xc0` partition 256 plus the memory kind; below `0xd0` the GF100 form with the kind; `0xd0` (GF119) and later the GF119/GV100
form with large pages and the kind. All of them cover VRAM from 0 to usable VRAM size - 1.

GB202 has no ctxdmas: surfaces are given by physical address methods (for example SET_SURFACE_ADDRESS_HI/LO_NOTIFIER with a TARGET
field).

## 7. Initialization

### 7.1 NV04-style display

1. Record whether the chip has two heads and a GF4-style display (1.3, 6.1).
2. Unlock the extended registers of both heads (CR1F = `0x57`), and save CR21 for later.
3. On NV11 (chipset `0x11`) check each VPLL against the VBIOS limits; if M, N or P are out of range, program the lowest valid clock
   (M = max M, N = min N, P = max usable P). An out-of-range VPLL on an unused head locks the chip when the palette is read.
4. Save the full register state of each head (6.2, in the save direction: RAMDAC, VGA, palette, extended) so it can be restored when
   the driver unloads.
5. Save the VGA font memory if the console needs it (planes 2 and 3 of the 64 KiB VGA window).
6. For each output from the DCB (see [VideoBios.md](VideoBios.md)) create a DAC, TMDS/LVDS or TV encoder.
7. Enable the vblank interrupt per head when wanted: `0x600140 + h*0x2000` = 1; acknowledge with `0x600100 + h*0x2000` = 1.

### 7.2 NV50 to GF116

1. Copy capabilities: `0x614004` to `0x610184`; for each head h, `0x616100`, `0x616104`, `0x616108`, `0x61610c` (+ h*0x800) to
   `0x610190`, `0x610194`, `0x610198`, `0x61019c` (+ h*0x10); for each DAC i `0x61a000 + i*0x800` to `0x6101d0 + i*4`; SOR i
   `0x61c000 + i*0x800` to `0x6101e0 + i*4`; PIOR i `0x61e000 + i*0x800` to `0x6101f0 + i*4`. The engine uses these copies to know what
   hardware exists.
2. Take the display from the VBIOS: if `0x610024` bit 8 is set, write `0x100` to `0x610024`, clear bit 0 of `0x6194e8`, and poll up
   to 2 s for bit 1 of `0x6194e8` to clear. On timeout fail with -EBUSY.
3. Point the engine at its instance block: `0x610010` = `(inst >> 8) | 9`.
4. Enable interrupts: `0x61002c` = `0x370` (supervisor and VBIOS), `0x610028` = 0 (no channel interrupts yet).
5. Create the RAMHT and ctxdmas (6.5), then the channels (6.3).

Fini: after the channels are stopped, write 0 to `0x610024` and to `0x610020`; the Linux driver does this to turn the display
interrupts off. Whether the enable registers `0x61002c`/`0x610028` also need clearing is not stated (unverified).

### 7.3 GF119 to GP10x

1. For each head h: copy `0x616104`, `0x616108`, `0x61610c` (+ h*0x800) to `0x6101b4`, `0x6101b8`, `0x6101bc` (+ h*0x800).
2. For each DAC i: `0x61a000 + i*0x800` to `0x6101c0 + i*0x800`.
3. For each SOR i: `0x61c000 + i*0x800` to `0x6301c4 + i*0x800`.
4. Take ownership: if `0x6100ac` bit 8 is set, write `0x100` to `0x6100ac`, clear bit 0 of `0x6194e8`, poll 2 s for bit 1 to clear.
5. `0x610010` = `(inst >> 8) | 9`.
6. `0x610090` = 0, `0x6100a0` = 0, `0x6100b0` = `0x307`.
7. For each head: mask `0x616308 + h*0x800` with `0x111` to `0x010`. This turns off underflow reporting, which some GK104 VBIOSes
   leave enabled and which otherwise floods the interrupt handler.

Fini: `0x6100b0` = 0.

### 7.4 GV100+

1. Take ownership: if `0x6254e8` bit 1 is set, clear bit 0 and poll 2 s for bit 1 to clear.
2. Lock-pin capabilities: copy `0x610068` to `0x640008` (TU102+: write `0x21`).
3. For each SOR i: set bit `8 + i` of `0x640000`, copy `0x61c000 + i*0x800` to `0x640144 + i*8`.
4. For each head h: copy `0x616300 + h*0x800` to `0x640048 + h*0x20`; copy 6 words from `0x616100 + h*0x800` to `0x640030 + h*0x20`
   (TU102+: 5 words from `0x616140 + h*0x800` to `0x640680 + h*0x20`).
5. For each window n: set bit n of `0x640004`; copy 6 words from `0x630050 + n*0x800` to `0x6401e4 + n*0x20` (TU102+: from
   `0x630100 + n*0x800` to `0x640780 + n*0x20`, and set bit 8 of `0x64000c`).
6. Copy 4 IHUB words from `0x62e000` to `0x640010` (TU102+: 3 words).
7. Set bit 0 of `0x610078`.
8. Instance memory: `0x610010` = `8 | target`, `0x610014` = `inst >> 16`.
9. Interrupts: `0x611cf0` = `0x187` and `0x611db0` = `0x187`; `0x611cec` = `(head_mask << 16) | 1`, `0x611dac` = 0; `0x611ce8` =
   window mask, `0x611da8` = 0; `0x611ce4` = window mask, `0x611da4` = 0; per head `0x611cc0 + h*4` = 4, `0x611d80 + h*4` = 0;
   `0x611cf4` = 0, `0x611db4` = 0.

Fini: `0x611db0` = 0.

### 7.5 Driver bring-up on top of the engine (NV50+)

1. Allocate a 4 KiB "sync" buffer in VRAM for notifiers and semaphores (layout in 9.4).
2. Before GB202, create two ctxdmas for each channel and bind them in the RAMHT: handle `0xf0000000` (SYNCBUF) covering the sync
   buffer (start to start + `0xfff`, VRAM, read-write), and `0xf0000001` (VRAM) covering all of VRAM (0 to VRAM size - 1). Framebuffer
   ctxdmas use handle `0xfb000000 | kind` (one per memory kind, covering all VRAM with that kind); CRC ctxdmas use
   `0xfc000000 | head << 1 | i`.
3. Create the core channel (6.3). The Linux driver puts push buffers in coherent system memory, except on Pascal (GP10x only, not
   Volta or later), where they go in VRAM by default: Pascal added 47-bit physical addresses but parts of its EVO still accept only
   40-bit push buffer addresses, which a large or IOMMU-mapped system address can exceed. A module option forces either choice.
4. Send the core init methods and kick:
   - EVO: SET_CONTEXT_DMA_NOTIFIER = `0xf0000000`.
   - GV100 and TU10x+: SET_CONTEXT_DMA_NOTIFIER, then for each of 8 windows WINDOW_SET_WINDOW_FORMAT_USAGE_BOUNDS (RGB packed 1, 2,
     4 and 8 bytes per pixel; GV100 also YUV packed 4:2:2), WINDOW_SET_WINDOW_ROTATED_FORMAT_USAGE_BOUNDS = 0, and
     WINDOW_SET_WINDOW_USAGE_BOUNDS (max pixels fetched per line `0x7fff`, input LUT 1025 entries (GV100) or ILUT allowed (TU10x+),
     input scaler 2 taps, no upscaling).
   - GB202: the same window bounds plus WINDOW_SET_PHYSICAL(i) = `1 << i`; for each of 4 heads HEAD_SET_HEAD_USAGE_BOUNDS (cursor
     256x256, OLUT allowed, output scaler 2 taps, upscaling allowed), HEAD_SET_TILE_MASK(h) = `1 << h`, TILE_SET_TILE_SIZE(h) = 0.
5. Read capabilities: EVO (507d to 98xd) clear the capability word of the core notifier, send SET_NOTIFIER_CONTROL (write mode,
   offset of the core notifier, notify enable), GET_CAPABILITIES (0), SET_NOTIFIER_CONTROL (notify disable), kick, and poll up to 2 s
   for the DONE bit (word 1 bit 0 for 507d-class notifiers, the CAPABILITIES_4 word for 907d-class). NVDisplay: create and map the
   CAPS object (5.10).
6. Create one base, overlay, overlay-immediate and cursor channel per head (EVO), or one window and window-immediate channel per
   window plus one cursor per head (NVDisplay). Windows `2h` and `2h + 1` belong to head h by default (static mapping); the core
   assigns them with WINDOW_SET_CONTROL(n).OWNER = `n >> 1` at the first commit.
7. Read back the state the VBIOS left (section 12.3.6) so the first commit can take over a lit display without blanking it.

## 8. Firmware

The display engine itself runs no driver-loaded firmware before Turing. Three kinds of external code matter:

- **VBIOS scripts.** Output power-up and power-down, TMDS and LVDS link configuration, and DP per-rate setup are done by IED scripts
  stored in the VBIOS (the DCB output entry points at "OnInt"/"OffInt" script tables, and the DP info table has scripts for
  before/after link training, spread spectrum on/off and link disable). The supervisor handler runs them with the VBIOS script
  interpreter. Formats and the matching rules are in [VideoBios.md](VideoBios.md) and the opcode list in
  [VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md). How the supervisor picks a script is in 12.3.4.
- **The VBIOS-owned display at boot.** The VBIOS leaves a lit display and holds ownership (`0x6194e8`, `0x6254e8` on GV100+); see
  7.2 to 7.4 for the handover.
- **GSP-RM** (TU10x and later when used). GSP-RM owns the supervisor, ORs, DP, HDMI, I2C and GPIO; see [GspRm.md](GspRm.md). The
  push buffer protocol and method sets in this document still apply to the channels the host owns.

## 9. Memory management

### 9.1 Surfaces

| Property | EVO (507c to 917c, 507d head) | NVDisplay (c37e+) |
|---|---|---|
| Address | ctxdma handle (SET_CONTEXT_DMA_ISO) plus offset `>> 8` (256-byte aligned) | ctxdma handle per plane plus offset `>> 8`; GB202: physical address methods |
| Size | SURFACE_SET_SIZE: width 14:0 (EVO 507c: 15 bits), height 30:16 | SET_SIZE, SET_SIZE_IN, SET_SIZE_OUT, SET_POINT_IN |
| Pitch layout | MEMORY_LAYOUT = PITCH, PITCH field = pitch `>> 8` (pitch must be a multiple of 256) | SET_PLANAR_STORAGE pitch field = pitch `>> 6` |
| Block-linear layout | MEMORY_LAYOUT = BLOCKLINEAR, PITCH field = width in blocks (pitch / 64 bytes, a GOB is 64 bytes wide), BLOCK_HEIGHT = log2 of GOBs per block (0 to 5) | same, BLOCK_HEIGHT in SET_STORAGE |
| Kind | SURFACE_SET_PARAMS.KIND (NV50 to GT21x: page kind such as `0x70` generic 8 bpp, `0x7a`) | from the ctxdma |

The block height for a block-linear surface is the tiling mode's GOB height code (Fermi and later: bits 7:4 of the buffer's tile
mode; Tesla: the tile mode itself). The allowed DRM format modifiers follow from this: NV50-family 2D block-linear with page kinds
`0x7a`, `0x78` and `0x70` and block heights 1 to 32 GOBs; Fermi to Pascal with kind `0xfe` (generic, sector layout 1, GOB height
generation 0); Turing and later with the generation-2 GOB layout (see [MemoryAndFifo.md](MemoryAndFifo.md)).

Scanout formats (the FORMAT field of SURFACE_SET_PARAMS / SET_PARAMS):

| Code | Format | Classes |
|---|---|---|
| `0x1e` | I8 (indexed through the LUT) | all |
| `0xe8` | R5G6B5 | all |
| `0xe9` | A1R5G5B5 | all |
| `0xcf` | A8R8G8B8 (also used for X8R8G8B8) | all |
| `0xd5` | A8B8G8R8 | all |
| `0xd1` | A2B10G10R10 | all |
| `0xdf` | A2R10G10B10 | c37e+ |
| `0xca` | RF16_GF16_BF16_AF16 (half float) | 507c+; on EVO base needs SET_PROCESSING USE_GAIN_OFS and SET_CONVERSION OFS `0x64` |
| `0xc6` | R16_G16_B16_A16 | c37e+ |
| `0xe6`, `0xf9` | X8R8G8B8, X8B8G8R8 | c37e+ |
| `0x28`, `0x29` | Y8 U8 Y8 V8 and U8 Y8 V8 Y8 packed 4:2:2 (overlay/window, colour space YUV 601) | 507e overlay, c37e+ |
| others | Planar and semi-planar YUV (`0x35` to `0x7b`) | c37e+ (listed in the companion) |

### 9.2 Cursor images

- EVO1 (507d to 887d): A8R8G8B8 only (format code 1 in HEAD_SET_CONTROL_CURSOR), 32x32 or 64x64, square, packed (pitch = width * 4),
  in VRAM through the core's VRAM ctxdma (`0xf0000001`). NV50 has no separate cursor ctxdma; G82+ set HEAD_SET_CONTEXT_DMA_CURSOR.
- 917d (GK104+): adds 128x128 and 256x256. Kepler needs cursor images in 4 KiB pages, so the Linux driver limits Kepler to 128x128
  and uses 256x256 from GM107.
- NVDisplay: format is the window format code; size as 917d; composition set by HEAD_SET_CONTROL_CURSOR_COMPOSITION (K1 = `0xff`,
  cursor factor K1, viewport factor "-K1 x source alpha", mode BLEND).
- The cursor position is set through the cursor PIO channel (signed X 15:0, Y 31:16), the hot spot fields are left at 0 and the
  driver subtracts the hot spot itself.

### 9.3 LUT formats

LUTs are tables in VRAM addressed through the VRAM ctxdma and an offset `>> 8`. Each entry is 8 bytes: 16-bit red at `+0`, green at
`+2`, blue at `+4`, `+6` unused. Interpolating modes need one entry more than the nominal size, so the last entry is repeated.

| Head class | Entries | Value encoding |
|---|---|---|
| 507d, 827d (HEAD_SET_BASE_LUT, MODE LORES for 8 bpp surfaces, HIRES otherwise) | 256 (+1) | 11-bit value `<< 3` |
| 907d, 917d (HEAD_SET_OUTPUT_LUT, INTERPOLATE_257_UNITY_RANGE or INTERPOLATE_1025_UNITY_RANGE) | 256 or 1024 (+1) | 14-bit value `+ 0x6000` |
| c37d (HEAD_SET_CONTROL_OUTPUT_LUT SIZE_257 or SIZE_1025, RANGE UNITY, OUTPUT_MODE INTERPOLATE); c37e input LUT the same | 256 or 1024 (+1) | as 907d |
| c57d+ (HEAD_SET_OLUT_CONTROL MODE DIRECT10, INTERPOLATE enable, SIZE 1029; HEAD_SET_OLUT_FP_NORM_SCALE = `0xffffffff`) | 32-byte zero header, then 1024 (+1) entries | 16-bit value. A 256-entry gamma table is expanded to 1024 by inserting three linearly interpolated entries after each input entry |

On EVO the base channel can use the head's LUT (SET_BASE_LUT_LO ENABLE = USE_CORE_LUT); for 8 bpp indexed surfaces the LUT acts as
the palette. The Linux driver double-buffers each LUT (two copies, toggled every update) so that a new table can be written while
the old one is scanned out.

### 9.4 Notifiers, semaphores and the sync buffer

The driver keeps all notifiers and semaphores in one 4 KiB VRAM buffer, addressed with the SYNCBUF ctxdma. The Linux layout (any
layout works; notifier offsets must meet the alignment of the class):

| Offset | Use |
|---|---|
| `0x000` | Core notifier |
| `0x040 * (1 + c) + 0x00` | Semaphore 0 of window c (EVO: base of head h is c = h, overlay of head h is c = 4 + h) |
| `0x040 * (1 + c) + 0x10` | Semaphore 1 of window c |
| `0x040 * (1 + c) + 0x20` / `+0x30` | Notifier of window c (two copies, alternated on every flip) |

Notifier formats:

| Class | Words | Fields |
|---|---|---|
| 507d core (NOTIFIER_1, `0x54` words) | word 0 | bit 0 DONE (completion), bits 29:16 timestamp |
| | word 1 | bit 0 DONE for GET_CAPABILITIES; the following words hold the capabilities |
| 907d core (NOTIFIER_3) | | CAPABILITIES_4 word bit 0 DONE; SOR caps at word `or * 2` of the capability block (DP_INTERLACE bit) |
| 507c base, 507e overlay (BASE_NOTIFIER_1) | word 0 | bits 15:0 presentation count, bits 29:16 timestamp, bits 31:30 status (0 not begun, 1 begun, 2 finished) |
| c37d core, c37e window (NV_DISP_NOTIFIER, 4 words) | word 0 | bits 7:0 present count, bit 8 field, bit 9 flip type (0 non-tearing, 1 immediate), bits 31:30 status (0, 1, 2 as above); words 1 to 3 timestamp and reserved |

SET_NOTIFIER_CONTROL takes the offset in 4-byte units (EVO, bits 11:2) or 16-byte units (NVDisplay, bits 11:4); MODE WRITE or
WRITE_AWAKEN (WRITE_AWAKEN also raises the channel's awaken interrupt); the core form has a NOTIFY enable bit (bit 31 EVO, bit 12
NVDisplay) that applies to the next UPDATE only.

Semaphores (base/overlay/window): SET_SEMAPHORE_CONTROL (offset), SET_SEMAPHORE_ACQUIRE (value to wait for before the flip),
SET_SEMAPHORE_RELEASE (value written when the flip is done), SET_CONTEXT_DMA_SEMAPHORE (handle, 0 disables).

Waits used by the driver:

- Core completion: before the update write 0 (EVO) or status NOT_BEGUN plus zeroed words 1 to 3 (NVDisplay) to the core notifier;
  after the kick poll until DONE = 1 (EVO) or status = FINISHED (NVDisplay), 2 s timeout.
- Flip: reset the window notifier to NOT_BEGUN, include SET_NOTIFIER_CONTROL in the flip, and poll for status BEGUN (2 s) when the
  caller needs to know the flip has latched.

## 10. Command submission

### 10.1 Push buffer format

A push buffer is a ring of 32-bit words (one 4 KiB page). Each command starts with a header word followed by its data words:

| Bits | Field |
|---|---|
| 31:29 | OPCODE: 0 METHOD (incrementing), 1 JUMP, 2 NONINC_METHOD, 3 SET_SUBDEVICE_MASK |
| 27:18 | METHOD_COUNT: number of data words that follow |
| 11:2 (EVO), 13:2 (c37b and NVDisplay window/core, 14-bit offset space), 15:2 (c97b, GB202) | METHOD_OFFSET: method byte offset `>> 2` |

- METHOD: the data words go to consecutive methods starting at the offset.
- NONINC_METHOD: all data words go to the same method.
- JUMP: bits 11:2 (EVO and c37b) or 15:2 (c97b) give the byte offset to continue from; used to wrap to 0.
- SET_SUBDEVICE_MASK: bits 11:0 select GPUs in an SLI group; a single-GPU driver does not need it.
- A data word of 0 with header 0 is a NOP.

The method offsets per class are in [DisplayEvo.Methods.md](DisplayEvo.Methods.md). Two NVDisplay methods are used by the Linux
driver although they are missing from the class header: core `0x2008 + h*0x400` (HEAD_SET_CONTROL, bit 0 = interlaced) and
`0x2074 + h*0x400` (HEAD_SET_RASTER_VERT_BLANK2: bits 31:16 YEND, 15:0 YSTART). On c57d and later the same holds, and core
`0x2020 + h*0x400` takes the DP MST stream's display ID allocated by GSP-RM (12.7.8); ca7d names it HEAD_SET_DISPLAY_ID.

### 10.2 Updates and interlocks

Methods only change the assembly state; UPDATE applies them. Interlock flags make an update wait for, and apply together with, the
pending update of other channels.

EVO core UPDATE (507d `0x0080`): interlock bits per head h: cursor `1 << (h*8)`, base `2 << (h*8)`, overlay `4 << (h*8)` (507d to
887d); `1 << (h*4)`, `2 << (h*4)`, `4 << (h*4)` (907d to 98xd). Bits NOT_DRIVER_FRIENDLY, NOT_DRIVER_UNFRIENDLY and INHIBIT_INTERRUPTS
are written 0. EVO base and overlay UPDATE (`0x0080`): bit 0 interlock with core. Cursor PIO UPDATE: bit 0 interlock with core
(written 0).

NVDisplay:

- Core: SET_INTERLOCK_FLAGS (`0x218`, bit h = cursor h), SET_WINDOW_INTERLOCK_FLAGS (`0x21c`, bit n = window n), then UPDATE (`0x200`)
  with bit 0 set, SPECIAL_HANDLING NONE, INHIBIT_INTERRUPTS 0. GB202 also sets RELEASE_ELV (bit 0 is that field on ca7d).
- Window: SET_INTERLOCK_FLAGS (`0x370`: bit 0 core, bit 1 + h cursor h), SET_WINDOW_INTERLOCK_FLAGS (`0x374`), UPDATE (`0x200`) with bit
  0 set and bit 12 INTERLOCK_WITH_WIN_IMM when the paired window-immediate also changes.
- Window-immediate: UPDATE (`0x200`) with bit 0 set and bit 1 INTERLOCK_WITH_WINDOW.
- Cursor PIO: UPDATE (`0x200`) = 1.

### 10.3 Commit sequence

The order the Linux driver uses for an atomic commit, which avoids invalid-state errors:

1. For each head being disabled or changed: clear its state in the core (ctxdma ISO = 0, cursor off, LUT off) and disable its
   planes (base/overlay/window: SET_PRESENT_CONTROL non-tearing, SET_CONTEXT_DMA_ISO = 0, notifier and semaphore handles 0).
2. Disable the outputs being turned off (OR SET_CONTROL with owner NONE). Disabling an output requires a core interlock.
3. If anything was disabled and must take effect before the new state, update the windows (with their interlocks) and then the
   core, waiting for the core notifier.
4. Enable outputs: OR SET_CONTROL with the owner head (mask on 907d+) and protocol (12.4).
5. Program heads (12.2).
6. NVDisplay: if window ownership changes, send WINDOW_SET_CONTROL(n).OWNER and update the core without window interlock.
7. Program cursor and LUT methods of the heads.
8. Program the planes (image, LUT, CSC, blending, notifier, semaphore).
9. Update the windows/base/overlay channels, then the core with SET_NOTIFIER_CONTROL around UPDATE, and wait for the core notifier.
   A cursor-only change updates the core without waiting.
10. Wait for each flipped window's notifier to reach BEGUN.

On EVO, changing SET_CONTEXT_DMA_ISO of a head while its cursor is enabled must be accompanied by re-sending the cursor offset
(HEAD_SET_OFFSET_CURSOR), or the core reports INVALID_STATE.

### 10.4 Plane programming

**EVO base (507c to 917c)** per flip: SET_PRESENT_CONTROL (BEGIN_MODE 0 non-tearing or 1 immediate, MIN_PRESENT_INTERVAL 1 for vsynced
flips, 0 for async), SET_CONTEXT_DMA_ISO, SET_PROCESSING and SET_CONVERSION (gain 0, offset `0x64` for FP16, 0 otherwise),
SURFACE_SET_OFFSET(0, 0) = offset `>> 8`, SURFACE_SET_SIZE, SURFACE_SET_STORAGE, SURFACE_SET_PARAMS (format, super-sample X1, gamma
linear, layout FRM (frame), kind, partition stride 256), SET_BASE_LUT_LO (USE_CORE_LUT or DISABLE), then UPDATE. The plane covers the
whole head viewport (no scaling, no positioning). The core must have announced the base's pixel depth beforehand with
HEAD_SET_BASE_CHANNEL_USAGE_BOUNDS (USABLE, PIXEL_DEPTH BPP_8/16/32/64; 917d adds BASE_LUT USAGE_1025); overlays likewise with
HEAD_SET_OVERLAY_USAGE_BOUNDS.

**EVO overlay (507e to 917e)**: like the base, plus the position and size on the head; formats include packed YUV.

**NVDisplay window (c37e+)** per flip: SET_PRESENT_CONTROL (interval, begin mode, timestamp mode off), SET_SIZE, SET_STORAGE,
SET_PARAMS (format, colour space, input range bypass, no de-gamma, CSC enable, no clamp, no UV swap), SET_PLANAR_STORAGE(0),
SET_CONTEXT_DMA_ISO(0), SET_OFFSET(0) = offset `>> 8`, SET_POINT_IN(0) (source x, y in pixels), SET_SIZE_IN (source size),
SET_SIZE_OUT (destination size), the window-immediate SET_POINT_OUT(0) (destination position), the input LUT (SET_CONTROL_INPUT_LUT,
SET_OFFSET_INPUT_LUT, SET_CONTEXT_DMA_INPUT_LUT), the 3x4 colour matrix (SET_CSC_RED2RED and the 11 following words), and composition:
SET_COMPOSITION_CONTROL (colour key off, DEPTH = z order), SET_COMPOSITION_CONSTANT_ALPHA (K1 = plane alpha), SET_COMPOSITION_FACTOR_SELECT
(source and destination factors for both match and no-match), the colour key ranges set to full (`0x0000` to `0xffff`).

## 11. Rendering and compute state

Not applicable: the display engine does not render. See the GPU generation documents.

## 12. Display

### 12.1 NV04-style mode setting

#### 12.1.1 Sequence

1. **Prepare** (per head): select the head (CR44) on two-head chips, turn vblank off, set DPMS off (12.1.6), blank the screen
   (SR01 bit 5), write PCRTC CONFIG = 1 (start address from START), and on NV40 clear bit 16 of RAMDAC `0x680900`.
2. **Compute** the new register state: VGA timing (12.1.2), extended registers (12.1.3), VPLL (12.1.4), FIFO arbitration (12.1.5),
   flat-panel and TV state if the output is digital or TV.
3. **Commit**: load the state (6.2), set the scanout base (12.1.3), on big-endian hosts set CR46 bit 7, DPMS on, vblank on.
4. Encoders are programmed between compute and commit: DAC/TMDS/LVDS through VBIOS scripts and the FP registers, TV through the TV
   encoder registers or the external encoder's I2C registers.

#### 12.1.2 VGA timing values

From a mode in pixels and lines (hdisplay, hsync_start, hsync_end, htotal; same for v), compute in character clocks of 8 pixels:

| Value | Formula |
|---|---|
| horizDisplay | hdisplay / 8 - 1 |
| horizStart | hsync_start / 8 + 1 |
| horizEnd | hsync_end / 8 + 1 |
| horizTotal | htotal / 8 - 5 |
| horizBlankStart | hdisplay / 8 - 1 |
| horizBlankEnd | htotal / 8 - 1 |
| vertDisplay | vdisplay - 1 |
| vertStart | vsync_start - 1 |
| vertEnd | vsync_end - 1 |
| vertTotal | vtotal - 2 |
| vertBlankStart | vdisplay - 1 |
| vertBlankEnd | vtotal - 1 |

For a flat-panel (TMDS or LVDS) output the CRTC timing is overridden (the FP timing generator in PRAMDAC produces the real panel
timing): vertStart = vertTotal - 3, vertEnd = vertTotal - 2, vertBlankStart = vertStart, horizStart = horizTotal - 5, horizEnd =
horizTotal - 2, horizBlankEnd = horizTotal + 4. For interlaced modes vertTotal is made odd.

Register encoding (standard VGA plus the extension bits):

| Register | Value |
|---|---|
| Misc output | `0x23`, plus `0x40` for negative hsync and `0x80` for negative vsync. If the mode does not specify polarities: vdisplay < 400: `0xa3`; < 480: `0x63`; < 768: `0xe3`; else `0x23` (vdisplay doubled for double scan) |
| SR00..SR04 | 0, `0x21` (`0x29` for half clock), `0x0f`, 0, `0x0e` |
| CR00 | horizTotal |
| CR01 | horizDisplay |
| CR02 | horizBlankStart |
| CR03 | `0x80 | (horizBlankEnd & 0x1f)` |
| CR04 | horizStart |
| CR05 | bit 7 = horizBlankEnd bit 5, bits 4:0 = horizEnd bits 4:0 |
| CR06 | vertTotal bits 7:0 |
| CR07 | bit 0 vertTotal bit 8, bit 1 vertDisplay bit 8, bit 2 vertStart bit 8, bit 3 vertBlankStart bit 8, bit 4 = 1, bit 5 vertTotal bit 9, bit 6 vertDisplay bit 9, bit 7 vertStart bit 9 |
| CR08 | 0 |
| CR09 | bit 7 double scan, bit 6 = 1, bit 5 vertBlankStart bit 9 |
| CR0A..CR0F | 0 |
| CR10 | vertStart |
| CR11 | `0x20 | (vertEnd & 0x0f)` |
| CR12 | vertDisplay |
| CR13 | (pitch / 8) bits 7:0 |
| CR14 | 0 |
| CR15 | vertBlankStart |
| CR16 | vertBlankEnd |
| CR17 | `0x43` (DPMS adds bit 7) |
| CR18 | `0xff` |
| CR19 | bits 7:5 = (pitch / 8) bits 10:8 |
| CR1A | `0x04` if hdisplay < 1280, else 0 |
| CR25 | bit 4 horizBlankEnd bit 6, bit 3 vertBlankStart bit 10, bit 2 vertStart bit 10, bit 1 vertDisplay bit 10, bit 0 vertTotal bit 10 |
| CR2D | bit 3 horizStart bit 8, bit 2 horizBlankStart bit 8, bit 1 horizDisplay bit 8, bit 0 horizTotal bit 8 (bit 4 interlace value bit 8) |
| CR39 | interlaced: `(horizTotal / 2) & ~1` (bits 7:0, bit 8 in CR2D bit 4); progressive: `0xff` |
| CR41 | bit 6 vertBlankStart bit 11, bit 4 vertStart bit 11, bit 2 vertDisplay bit 11, bit 0 vertTotal bit 11 |
| CR42 | bit 6 = (pitch / 8) bit 11 |
| GR00..GR08 | 0, 0, 0, 0, 0, `0x40`, `0x05`, `0x0f`, `0xff` |
| AR00..AR0F | 0 to 15 (identity) |
| AR10..AR14 | `0x01`, 0, `0x0f`, 0, 0 |

#### 12.1.3 Extended state and scanout base

- CR28 = `(depth + 1) / 8` (1, 2 or 3 for 8, 15/16 and 24/32 bpp), plus bit 7 for a digital or TV output.
- GENERAL_CONTROL = `0x00100100 | 0x30` (8-bit palette, VGA state select, pixel mix on), plus `0x1000` for 16 bpp and `0x20000000`
  (long pipe) on NV11+.
- NV10_CURSYNC = `0x02000000` (NV10+).
- CURSOR_CONFIG = 64 lines, 64 pixels, cursor in VRAM (`0x04010100`), plus `0x1000` (32 bpp ARGB) on NV11+ and `0x10` for double scan.
- ENGINE_CTRL = `0x10` on head 0 (head 0 owns I2C), 0 on head 1.
- CR3B = `0x11` LVDS / `0x88` TMDS / `0x22` other; CR4B (head 0) = saved value `| 0x80`; CR52 = head 0's saved value, plus 4 on
  head 0; CR59 = 1 if the digital output is off-chip; CR9F (NV30+) = `0x11` off-chip, `0x01` otherwise; CR53 = CR54 = 0; CR85 =
  `0xff`, CR86 = 1 (NV40).
- PCRTC 830 = vdisplay - 3, 834 = vdisplay - 1; CONFIG = 2 (NV10+) or 4 (NV04).
- RAMDAC 630 = 0, TV_SETUP = 0, 8C0 = `0x100`, A20 = 0, A24 = `0xfffff`, A34 = 1.
- Scanout base: START = (buffer offset & ~3) + y * pitch + x * bytes_per_pixel. Also rewrite CR13, CR19 and CR42 (pitch) and the
  FIFO registers CR1B, CR20 and CR47 (12.1.5) when the framebuffer changes.

#### 12.1.4 Pixel PLL

The VPLL is programmed from the VBIOS PLL limits table entry for VPLL0 (head 0) or VPLL1 (head 1) (see [VideoBios.md](VideoBios.md)).
Output frequency:

    f = refclk * N1 * N2 / (M1 * M2) >> log2P

Register decoding:

- Single-register PLLs (VPLL_COEFF `0x680508`, VPLL2 `0x680520`): M1 bits 7:0, N1 bits 15:8, log2P bits 18:16 (only 3 bits used).
  NV30 and NV35 (chipset `0x30`/`0x35`): M1 is only 4 bits; if bit 7 is set the second stage is on, M2 = bits 6:4, N2 = bits 23:19
  arranged as `((v >> 21) & 0x18) | ((v >> 19) & 7)`.
- Two-register PLLs (NV31, NV34 and NV40 family): the second register (`0x680578` for VPLL, `0x68057c` for VPLL2; i.e. +`0x70` or
  +`0x5c`) holds M2/N2 in bits 15:0 when bit 31 is set.
- NV1x: RAMDAC `0x680580` bit 8 (VPLL1) or bit 28 (VPLL2) forces single-stage operation.
- Above chipset `0x40`, if the clock is at most half the maximum VCO1 frequency, only one stage is used.
- PLL_COEFF_SELECT: keep only the VPLL1, VPLL2 and TV fields (bits 9, 28; 11, 29; 19:16), add bit 2 (use VPLL2) on the whole NV40
  family (Curie), and bits 8 and 10 (MPLL and NVPLL programmable) below chipset `0x41`; then set the head's group: head 0 bit 9 (VPLL
  programmable) and bit 28 (VCLK ratio /2), head 1 bit 11 (VPLL2 source) and bit 29 (VCLK2 ratio /2).

The M/N/P search itself (nearest frequency within the VCO limits) is the generic NVIDIA PLL calculation described in
[VideoBios.md](VideoBios.md).

#### 12.1.5 FIFO arbitration

The CRTC fetch FIFO needs a burst size and a low watermark that depend on pixel clock, memory clock, core clock and memory type.
Results go to CR1B (burst code), CR20 (watermark bits 7:0) and CR47 (watermark bits 15:8, NV20+).

**NV04 (TNT)**, with pclk, mclk, nvclk in kHz, bpp, CAS latency `cas` and page-miss cost `pagemiss`:

1. Start with burst `cbs` = 128, nvclks = 10, mclks = 13 + cas, extra = 3.
2. Loop: `mclk_loop` = mclks + extra; `us_m` = mclk_loop * 10^6 / mclk; `us_n` = nvclks * 10^6 / nvclk; `us_p` = nvclks * 10^6 / pclk;
   drain = pclk * bpp / 8; `cpm_us` = 3 * pagemiss * 10^6 / mclk; `us_crt` = cpm_us + us_m + us_n + us_p;
   lwm = us_crt * drain / 10^6 + 1; m1 = lwm + cbs - 512; p1 = (m1 * pclk / mclk) * bpp / 8.
3. If (p1 < m1 and m1 > 0) or lwm > 519: if extra is already 0 stop, else decrement extra and repeat. Otherwise stop.
4. lwm = max(lwm, 384).

**NV10 to NV1x** (Celsius):

1. fill_rate = mclk * memory_width / 8, drain_rate = pclk * bpp / 8 (kB/s); fifo_len = 1536 bytes with two heads, else 1024.
2. Fixed latency: pclks = 4, nvclks = 9, mclks = 18 + (memory type 0 ? 2 : 1) * memory_width / 32.
   fill_lat = mclks * 10^6 / mclk + nvclks * 10^6 / nvclk + pclks * 10^6 / pclk (ns).
3. Extra latency: xclks = 4 * mem_page_miss + mclks + (bpp == 32 ? 8 : 4); extra_lat = xclks * 10^6 / mclk; with two heads
   extra_lat += fill_lat + extra_lat + 80.
4. Burst: max_burst_o = (1 + fifo_len - extra_lat * drain_rate / 10^6) * (fill_rate / 1000) / ((fill_rate - drain_rate) / 1000);
   burst = min(max_burst_o, 1024, 80 * fill_rate / 10^6), rounded down to a power of two.
5. Watermark: min_lwm = (fill_lat + extra_lat) * drain_rate / 10^6 + 1; max_lwm = fifo_len - burst + fill_lat * drain_rate / 10^6
   + burst * drain_rate / fill_rate; lwm = min_lwm + 10 * (max_lwm - min_lwm) / 100.

Encoding for NV04 and NV10: CR1B = log2(burst / 16), watermark register value = lwm / 8.

Inputs: mclk and nvclk from the MPLL and NVPLL (12.1.4), except nForce (PCI ID `0x01a0`), where mclk = 400000 / P with P from PCI
function 0:0.3 config `0x6c` bits 11:8 (0 means 4), and nForce2 (`0x01f0`), where mclk = PCI 0:0.5 config `0x4c` / 1000. Memory
type = `0x100200` (PFB CFG0) bit 0; width = 128 if `0x101000` (PEXTDEV BOOT_0) bit 4 else 64; CAS latency = `0x100204` (CFG1) bits
3:0; page miss = CFG1 bits 7:4 + bit 31. On nForce/nForce2: type from PCI 0:0.1 config `0x7c` bit 12, width 64, latency 3, page miss
10.

**NV20 and later** (Kelvin+): fixed values: burst code = log2(512 / 32) = 4, watermark = (2048 - 512) / 8 = 192. C51 and C512
(PCI ID groups `0x0240`, `0x03d0`): burst 128, watermark `0x480`.

#### 12.1.6 DPMS

Per head: select the head (CR44), read CR1A and clear bits 7:6. Then:

| State | SR01 bit 5 (screen off) | CR17 bit 7 (sync enable) | CR1A bits 7:6 |
|---|---|---|---|
| On | 0 | 1 | 00 |
| Standby | 1 | 1 | 10 (hsync off) |
| Suspend | 1 | 1 | 01 (vsync off) |
| Off | 1 | 0 | 11 |

Write SR01 inside a sequencer reset, wait 10 ms, write CR17, end the reset, then write CR1A.

#### 12.1.7 Hardware cursor

- Cursor image in VRAM, 64x64; address in CR30/CR31/CR2F (address `>> 11` spread over the fields; bit 0 of CR31 enables). The NV40
  cursor needs the address registers re-written after a mode load.
- NV04/NV10 cursor format is A1R5G5B5 (16-bit): convert ARGB8888 with `(a & 0x80000000) >> 16 | (r & 0xf8) << 7 | (g & 0xf8) << 2
  | b >> 3` (as packed bits: alpha bit 15, red 14:10, green 9:5, blue 4:0).
- NV11+ use 32-bit ARGB with CURSOR_CONFIG bit 12; partially transparent alpha values a (0 < a < 255) are stored as a + 1. On NV11
  big-endian hosts the bytes are swapped.
- Position: RAMDAC CU_START_POS (X bits 15:0, Y bits 31:16).

#### 12.1.8 Analog load detection

**NV04 to NV1x (sense through the VGA input status):**

1. Select head 0. Save and set CR17 bit 7, clear SR01 bit 5, clear TEST_CONTROL bit 16 (power up the DAC), wait 10 ms.
2. Save CR28 and clear bit 7 and the format bits; save CR1A and clear bits 7:6.
3. Save palette entry 0 and the pixel mask; set the pixel mask to 0.
4. GENERAL_CONTROL: clear the 8-bit-palette and 75-ohm bits, set pixel mix.
5. For blue = 8 to `0x17`: write palette entry 0 = (0, 0, blue); sample twice (below); stop if the samples disagree after 10 tries or
   the sense is false.
   - Sample: wait (10 ms max each) for input status 1 bit 0 to be clear, then set, then clear (a blanking edge); wait 100 µs; read
     input status 0 bit 4 (sense); then re-read every 100 µs until two consecutive reads agree (up to the HBLANK oscillation limit).
6. Restore everything. A monitor is present if the loop reached blue = `0x18` with the sense set.

**NV17 and later (test-point method):**

1. Test value, packed as `r | g << 10 | b << 20`: for a TV DAC `0xa0` each (`0x0a0280a0`) or the VBIOS TV DAC test value; for a VGA
   DAC `0x140` each (`0x14050140`, `0x94050140` with the not-blank bit 31) or the VBIOS DAC test value.
2. Clear TEST_CONTROL bit 16 of the output's DAC (offset `+0x68` for the second DAC); clear bits 27 and 29 of `0x1588`
   (POWERCTRL_2; mask `0xd7ffffff`); for the second DAC also clear bits 5:4 of `0x1590` (POWERCTRL_4).
3. Set the TVDAC0/TVDAC1 GPIOs (function tags `0x0c`, `0x2d`) to 1 for TV, 0 for VGA. Wait 4 ms.
4. Route the DAC to a head that is running (DACCLK bit 8; flip the head if its CR1A bits 7:6 show it is off), clear bits 0 and 4 of
   DACCLK; on NV40 set bits 20:16 to `0x1a` for TV or clear them for VGA. Wait 1 ms, then set DACCLK bit 0.
5. On the head: TESTPOINT_DATA = `0x80000000 | testval`, set TEST_CONTROL bit 12. Wait 5 ms.
6. Read TEST_CONTROL of the DAC twice and AND the values. Load is present if bit 28 (all channels sense high) is set; bits 28:26
   report the three channels individually (unverified bit assignment).
7. Restore TESTPOINT_DATA, TEST_CONTROL, DACCLK, POWERCTRL registers and the GPIOs.

### 12.2 NV50+ head programming

#### 12.2.1 Timing translation

The hardware counts from one pixel/line into the sync pulse, not from the start of the active area. From a DRM-style mode (with
interlaced modes halved vertically):

| Field | Value |
|---|---|
| h.active (RASTER_SIZE width) | htotal |
| h.synce (RASTER_SYNC_END X) | hsync_end - hsync_start - 1 |
| h.blanke (RASTER_BLANK_END X) | hblank_end - hsync_start - 1 (hblank_end = htotal for ordinary modes) |
| h.blanks (RASTER_BLANK_START X) | h.blanke + hdisplay |
| v.active (RASTER_SIZE height) | vtotal |
| v.synce | vsync_end - vsync_start - 1 |
| v.blanke | vblank_end - vsync_start - 1 |
| v.blanks | v.blanke + vdisplay |
| v.blank2s, v.blank2e (RASTER_VERT_BLANK2) | progressive: YSTART 1, YEND 0. Interlaced: blank2e = v.active + v.blanke, blank2s = blank2e + vdisplay, and v.active becomes 2 * vtotal + 1 |
| VERT_BLANK_DMI duration (507d to 887d) | (vtotal - vdisplay - 2) * htotal * 1000 / clock_kHz (µs; an underestimate is safe, 0 works) |
| Pixel clock | 507d/827d: HEAD_SET_PIXEL_CLOCK FREQUENCY in kHz (bits 21:0), MODE CLK_CUSTOM (2). 907d+: HEAD_SET_PIXEL_CLOCK_FREQUENCY in Hz, and the same value in ..._FREQUENCY_MAX; 907d also writes PIXEL_CLOCK_CONFIGURATION MODE CLK_CUSTOM, no hopping |

Frame-packed 3D modes double the input height (iH += vtotal).

#### 12.2.2 Methods per head

EVO (507d layout, 907d at `0x0400 + h*0x300`; see the companion for exact offsets):

- `view`: HEAD_SET_CONTROL_OUTPUT_SCALER (1 tap each way, bias 0), HEAD_SET_VIEWPORT_SIZE_IN (iW, iH), HEAD_SET_VIEWPORT_SIZE_OUT and
  _OUT_MIN (oW, oH); 907d+ also _OUT_MAX.
- `mode`: pixel clock, HEAD_SET_CONTROL (interlace), overscan colour 0, RASTER_SIZE, RASTER_SYNC_END, RASTER_BLANK_END,
  RASTER_BLANK_START, RASTER_VERT_BLANK2, RASTER_VERT_BLANK_DMI (507d only), DEFAULT_BASE_COLOR 0.
- `core` (primary surface of the core channel, shown when no base is enabled): HEAD_SET_OFFSET, HEAD_SET_SIZE, HEAD_SET_STORAGE,
  HEAD_SET_PARAMS (A8R8G8B8, pitch kind, partition stride 256), HEAD_SET_CONTEXT_DMA_ISO (VRAM handle), HEAD_SET_VIEWPORT_POINT_IN. The
  driver points it at offset 0 of VRAM with pitch = ALIGN(width, 64) * 4 when only an overlay or cursor is visible. Clearing sets
  CONTEXT_DMA_ISO = 0.
- `base`/`ovly`: the usage bounds (10.4).
- `curs`: HEAD_SET_CONTROL_CURSOR (enable, format, size, hot spot 0, alpha blend), HEAD_SET_OFFSET_CURSOR (offset `>> 8`), and on
  827d+ HEAD_SET_CONTEXT_DMA_CURSOR.
- `olut`: HEAD_SET_BASE_LUT_LO/HI (507d, 827d) or HEAD_SET_OUTPUT_LUT_LO/HI (907d+) and HEAD_SET_CONTEXT_DMA_LUT (827d+).
- `dither`: HEAD_SET_DITHER_CONTROL (enable, bits 6 or 8, mode, phase 0).
- `procamp`: HEAD_SET_PROCAMP (colour space RGB, chroma LPF auto, SAT_COS, SAT_SINE; 907d+ dynamic range VESA, range compression off).
- `or` (907d+): HEAD_SET_CONTROL_OUTPUT_RESOURCE (CRC mode, hsync polarity, vsync polarity, pixel depth) and HEAD_SET_CONTROL =
  `0x31ec6000 | head << 25 | interlace`. The 907d class header defines only bit 0 (STRUCTURE, interlaced) of this method, so what the
  constant selects (presumably lock and stereo defaults) is unverified.
  On 507d to 887d the polarities and pixel depth are part of the OR's SET_CONTROL method instead (SOR and PIOR SET_CONTROL HSYNC/VSYNC
  polarity and PIXEL_DEPTH; DAC_SET_POLARITY for DACs).

NVDisplay (c37d head at `0x2000 + h*0x400`, ca7d at `0x2000 + h*0x800`; the ca7d header confirms the stride, for example
HEAD_SET_CONTROL at `0x2008 + h*0x800`, and ca7d defines HEAD_SET_CONTROL by name):

- `view`: HEAD_SET_VIEWPORT_SIZE_IN and _OUT.
- `mode`: RASTER_SIZE, SYNC_END, BLANK_END, BLANK_START, the undocumented VERT_BLANK2 at `0x2074` and HEAD_SET_CONTROL at `0x2008`,
  PIXEL_CLOCK_FREQUENCY and _MAX in Hz, and HEAD_SET_HEAD_USAGE_BOUNDS (cursor 256x256, output LUT 1025 (c37d) or OLUT allowed with
  2-tap output scaler (c57d+), upscaling allowed).
- `curs`: HEAD_SET_CONTROL_CURSOR (enable, format, size, hot spot 0, de-gamma none), HEAD_SET_CONTROL_CURSOR_COMPOSITION,
  HEAD_SET_CONTEXT_DMA_CURSOR(h, 0), HEAD_SET_OFFSET_CURSOR(h, 0).
- `olut`: c37d HEAD_SET_CONTROL_OUTPUT_LUT, HEAD_SET_OFFSET_OUTPUT_LUT, HEAD_SET_CONTEXT_DMA_OUTPUT_LUT; c57d HEAD_SET_OLUT_CONTROL,
  HEAD_SET_OLUT_FP_NORM_SCALE, HEAD_SET_CONTEXT_DMA_OLUT, HEAD_SET_OFFSET_OLUT. On c57d+ an identity OLUT is always loaded when no gamma
  table is given.
- `dither`: as EVO plus OFFSET_ENABLE disabled.
- `procamp`: RGB, chroma LPF off, VESA range, no range compression, graphics black level.
- `or`: HEAD_SET_CONTROL_OUTPUT_RESOURCE with the depth code translated (EVO 6 to NVD 5, 5 to 4, 2 to 1, 0 to 4), colour-space
  override off, and on c57d EXT_PACKET_WIN none.

#### 12.2.3 Viewport, scaling and underscan

The output viewport (oW, oH) starts as the mode's active size; the input (iW, iH) is the framebuffer mode size. Then:

1. Underscan (when enabled, or "auto" on an HDMI sink): with r = (oH << 19) / oW: if a horizontal border bX is set, oW -= 2 * bX
   and oH -= 2 * bY if bY is set, else oH = (oW * r + r / 2) >> 19. Without bX: oW -= oW / 16 + 32 and oH as above.
2. Scaling mode CENTER: oW = min(iW, oW), oH = min(iH, oH).
3. Scaling mode ASPECT: if oW * iH > iW * oH, oW = (oH * r + r / 2) >> 19 with r = (iW << 19) / iH; else oH = (oW * r + r / 2) >> 19 with
   r = (iH << 19) / iW.
4. Mode NONE uses the user mode directly (no scaling). Panels without EDID always scale to full screen.

#### 12.2.4 Dither and colour controls

- Dither mode codes (HEAD_SET_DITHER_CONTROL bits): ENABLE bit 0, BITS bits 2:1 (0 to 6 bits, 1 to 8 bits), MODE bits 6:3 (0 dynamic
  error accumulation, 1 static error accumulation, 2 dynamic 2x2, 3 static 2x2; 907d adds 4 temporal), PHASE bits 8:7. On c37d and
  later the same values go in other fields: ENABLE bit 0, OFFSET_ENABLE bit 2, BITS bits 5:4 (adds 2 = 10 bits, 3 = 12 bits), MODE
  bits 10:8, PHASE bits 13:12; the driver keeps the 507d-style values and moves each field. In "auto" mode the driver dithers
  (dynamic 2x2) when the framebuffer depth exceeds 3 * output bpc, to 8 bits when the output has at least 8 bpc and to 6 bits
  otherwise.
- Procamp saturation: with vibrance v (0 to 200, 100 neutral) and hue h (0 to 180, 90 neutral): SAT_COS = ((v - 100) * 2047 + (v > 100
  ? 50 : 0)) / 100 & `0xfff`; SAT_SINE = ((h - 90) * 2047) / 100 & `0xfff` (12-bit two's complement).

### 12.3 The supervisor

#### 12.3.1 When it happens

A core UPDATE that changes a head's pixel clock, raster, OR binding or OR protocol (anything the engine cannot apply on its own)
causes the engine to run three supervisor stages. At each stage it stops, raises the supervisor interrupt, and waits until the driver
writes the release value. The planes and cursor never trigger a supervisor.

| Stage | Hardware state when raised | Driver work |
|---|---|---|
| 1 | Old configuration still running | Read armed and assembly state of every head and OR; for each affected head, run the "off" script of the OR being detached (script 1, "OffInt1") |
| 2 | Heads stopped, ORs detached | 2.0: for each affected head, run script 2 ("OffInt2") of the OR being detached. 2.1: for each head with a clock change, program its VPLL to the new pixel clock. 2.2: for each affected head, attach the new OR (12.3.3) |
| 3 | New configuration running | For each affected head, run the "OnInt3" script of the new OR (clock-compare entry 1), then the OR's stage 3 workaround |

#### 12.3.2 Interrupt and release registers

| Generation | Stage bits | Per-head flags | Release |
|---|---|---|---|
| NV50 to GF116 | `0x610024` bits 4, 5, 6 (stage 1, 2, 3); write the bit back | `0x610030`: affected if `0x20 << h` (stage 1 only) and `0x80 << h`; clock change `0x200 << h` | `0x610030` = `0x80000000` |
| GF119 to GP10x | `0x6100ac` bits 0, 1, 2 | `0x6101d4 + h*0x800`: affected bit 12, clock bit 16; write 0 to each after use | `0x6101d0` = `0x80000000` |
| GV100+ | `0x611860` bits 0, 1, 2 (via CTRL_DISP `0x611c30` bits 2:0) | `0x6107ac + h*4`: affected bit 12, clock bit 16; write 0 after use | `0x6107a8` = `0x80000000` |

The handler must run in a context that can sleep (scripts have delays). Do the stage work, then write the release value; acknowledge
the interrupt bit itself in the interrupt handler before scheduling the work.

#### 12.3.3 Stage 2.2 in detail

For each affected head, find the OR whose assembly state names the head (12.3.6), then:

1. For an LVDS SOR, override the depth (24 if the panel is 8 bpc, else 18) and the link (3 for dual link, else 1) from the VBIOS
   panel data, since the methods do not carry them.
2. Run the "OnInt2" script for the new pixel clock (clock-compare entry 0), see 12.3.4.
3. Program the RG clock divider of the head (`0x614200`/`0x612200 + h*0x800` bits 3:0; the divider comes from the OR state, normally
   0).
4. For a DP SOR: compute and program the transfer-unit and watermark settings (12.7.6).
5. Program the OR clock: DAC (`0x614280 + i*0x800` mask `0x07070707` to 0; GF119+: `0x612280`), SOR (12.6.2), PIOR (`0x614380 +
   i*0x800` mask `0x707` to 1).
6. Run the OR's stage 2 workaround (G94 TMDS, 12.6.3).

#### 12.3.4 Choosing the VBIOS script

The output's DCB entry has an IED table ("output table") entry. The match key is `m = (0x100 << head) | (ffs(link) << 6) | or`, where
link is the sublink mask (1 = A, 2 = B, 3 = both) and or is the OR index. Within the entry, a configuration sub-table is matched on
the EVO protocol code and flags (SOR only: `0x02` for 24-bit LVDS, `0x01` for dual link). The sub-table holds two clock-compare
lists (entry 0 for OnInt2, entry 1 for OnInt3) mapping pixel clock ranges (kHz) to scripts. Scripts run with the output, OR index,
link and head as context. See [VideoBios.md](VideoBios.md).

#### 12.3.5 Supervisor when nothing is attached

If an affected head has no OR in the armed state (stage 1/2.0) or in the assembly state (2.2/3.0), skip the script and OR steps for
that head but still release the stage.

#### 12.3.6 Reading armed and assembly state

Head state (needed for the pixel clock and the DP calculation):

| Generation | Base | Fields |
|---|---|---|
| NV50 to GF116 | `0x610ae8 + h*0x540` (assembly), `+4` armed | `+0x00` blank end (v 31:16, h 15:0), `+0x08` blank start, `+0x10` total, `+0x18` sync end; pixel clock `0x610ad0 + h*0x540` bits 21:0 (kHz); OR depth from the OR state |
| GF119 to GP10x | `0x660000 + h*0x300` (assembly), `0x640000 + h*0x300` (armed) | `+0x404` depth bits 9:6, `+0x414` total, `+0x418` sync end, `+0x41c` blank end, `+0x420` blank start, `+0x450` pixel clock (Hz) |
| GV100+ | `0x682000 + h*0x400` (assembly), `+0x8000` armed (GB202: stride `0x800`) | `+0x004` depth bits 7:4, `+0x064` total, `+0x068` sync end, `+0x06c` blank end, `+0x070` blank start, `+0x00c` pixel clock (Hz; GB202 bit 31 = 1000/1001) |

OR state:

| Generation | DAC | SOR | PIOR | Fields |
|---|---|---|---|---|
| NV50 | `0x610b58 + i*8` | `0x610b70 + i*8` | `0x610b80 + i*8` | `+0` assembly, `+4` armed; head mask bits 1:0, protocol bits 11:8, SOR/PIOR depth bits 19:16 |
| G94 to GF116 | `0x610b58 + i*8` | `0x610794 + i*8` | `0x610b80 + i*8` | same |
| GF119 to GP10x | `0x640180 + i*0x20` | `0x640200 + i*0x20` | | `+0x20000` assembly; head mask bits 3:0, protocol bits 11:8 |
| GV100+ | | `0x680300 + i*0x20` | | `+0x8000` armed; head mask bits 7:0, protocol bits 11:8 |

SOR protocol codes: 0 LVDS custom, 1 single TMDS link A, 2 single TMDS link B, 5 dual TMDS (links A and B), 8 DP link A, 9 DP link B,
`0xf` custom. Depth codes: 0 default, 2 18 bpp 4:4:4, 5 24 bpp 4:4:4, 6 30 bpp 4:4:4 (1, 3, 4 are 4:2:2 variants); on NVDisplay
1 18 bpp, 4 24 bpp, 5 30 bpp. The OR's link mask follows from the protocol (A = 1, B = 2, dual = 3).

At driver start the same registers let the driver adopt the VBIOS's configuration: for each output whose OR is armed, take the head
from the head mask and the protocol from bits 11:8, and treat that head as already enabled.

### 12.4 Output resource assignment

#### 12.4.1 OR SET_CONTROL

| Method | Fields used |
|---|---|
| DAC_SET_CONTROL(i) (507d `0x400 + i*0x80`, 907d `0x180 + i*0x20`) | OWNER (507d: 1 head 0, 2 head 1; 907d: head mask), PROTOCOL 0 RGB_CRT (TV protocols 1 to 7 exist on 507d) |
| SOR_SET_CONTROL(i) (507d `0x600 + i*0x40`, 907d `0x200 + i*0x20`, c37d `0x300 + i*0x20`) | OWNER / OWNER_MASK, PROTOCOL (above), on 507d to 887d also HSYNC/VSYNC polarity (bits 12, 13) and PIXEL_DEPTH (837d+: bits 19:16) |
| PIOR_SET_CONTROL(i) (507d `0x700 + i*0x40`) | OWNER, PROTOCOL 0 EXT_TMDS_ENC or 1 EXT_TV_ENC, polarities, depth |

Writing the control with owner 0 detaches the OR.

#### 12.4.2 Protocol selection

- DAC: RGB_CRT.
- TMDS on a SOR: if the output uses sublink A: dual TMDS if the pixel clock is at least 165 MHz, the DCB entry allows dual link and
  the sink is not HDMI; otherwise single TMDS A. Sublink B: single TMDS B.
- LVDS: LVDS_CUSTOM. Dual link if the clock is at least the VBIOS "dual-link transition clock" or the panel strap says so; 24-bit if
  the VBIOS panel data says so (the supervisor overrides, 12.3.3).
- DP: DP_A or DP_B by sublink; depth from bpc (6: 18_444, 8: 24_444, 10: 30_444).
- PIOR: EXT_TMDS_ENC; a PIOR is clocked at twice the pixel rate (the driver doubles the clock it requests) and only exists on heads 0
  and 1.
- HDMI (the HDMI enable, AVI and vendor infoframes) is used on every class except NV50_DISP (so from G84 on, including G94 to G98
  and MCP77/79, which use the G84-style per-head HDMI registers). On a TMDS SOR the HDMI enable is sent before the protocol is chosen.
- HDA audio (ELD and the audio enables) needs GT214_DISP (GT215, GT216, GT218, MCP89, GF100 to GF116) or GF110_DISP and later: not
  NV50 to GT200 and not GT206_DISP (G94 to G98, MCP77/79). Only TMDS and DP outputs (and DP MST streams) carry audio, never LVDS.

#### 12.4.3 Choosing the OR (GM200 and later output routing)

From GM200 (DCB 4.1) a DCB output does not name a fixed SOR. The driver picks one and programs the routing register:

- Routing: `0x612308 + n*0x100` (sublink A of output index n, unverified indexing by DCB output) and `0x612388 + n*0x100` (sublink
  B); value bits 4:0 = `(link << 4) | (sor + 1)` where link is the sublink, 0 = not routed. Readback uses `0x612308 + m*0x80`
  (unverified).
- Policy: LVDS and eDP use the SOR with the same index as the output (identity); otherwise prefer the SOR already armed for this
  output, then a SOR whose HDA capability matches whether audio is wanted (12.9), then any free SOR.
- External outputs (DCB location 1) driving TMDS or DP use a PIOR with the TMDS protocol (pre-GF119 only).
- At first start, if an output has routing set but no head armed and it is DP, run its "disable link training" script (12.7.5) so the
  link is in a known state.

### 12.5 DAC

| Register (+ i*0x800) | Use |
|---|---|
| `0x61a004` DAC_PWR | Wait for bit 31 to clear (2 s), then mask `0xc0000000 | (0x55 << shift)` with the new value, then wait for bit 31 again. shift = 0 sets the normal-state controls, 16 the alternate (power-saving) state. Within the 8-bit field: bit 6 = power down, bit 4 = data (blank) off, bit 2 = vsync off, bit 0 = hsync off; bit 31 = start (written 1) |
| `0x61a00c` DAC_LOAD | Load detect: write `0x00100000 | load_value`, wait 9.5 ms, read, write 0. Result: bit 31 valid, bits 29:27 per-channel load (R, G, B) |

Load-detect sequence: program the alternate state (shift 16) with power up and data, vsync and hsync all disabled (field `0x15`), write
the load value (the VBIOS DAC test value, default 340), wait 9500 µs, read the result, clear the register, and program the alternate
state back to all powered down (`0x55`). If bit 31 of the result is clear the sense timed out (-ETIMEDOUT); otherwise the result is
bits 29:27 (the driver reports a monitor when they are all set, `0x7`).

### 12.6 SOR: TMDS and LVDS

#### 12.6.1 Power

`0x61c004 + i*0x800`: wait for bit 31 clear (2 s); set or clear bit 0 (normal state; bit 16 for the alternate state) together with
bit 31 (`0x80000000 | on`); wait for bit 31 clear; then wait (2 s) for `0x61c030 + i*0x800` bit 28 to clear (power sequencer done).

#### 12.6.2 Clock

- NV50 to GF116: `0x614300 + i*0x800` mask `0x00000707` = `(div << 8) | div` with div = 1 for dual link, else 0.
- GF119 to TU10x: `0x612300 + i*0x800`. For TMDS, mask `0x007c0000` = speed `<< 18` with speed `0x14` (high speed, above 340 MHz) or
  `0x0a`; then mask `0x00000707` = `(div2 << 8) | div1`, both 1 for dual link and div2 also 1 for high-speed TMDS. For DP, bits
  22:18 are the link rate (12.7.3).
- GA102+: `0x00ec08 + i*0x10` = 0 and `0x00ec04 + i*0x10` = div2 (TMDS); the DP rate uses `0x612300` with a code table (12.7.3).

#### 12.6.3 G94 TMDS workaround

Only on the `g94` SOR implementation, which the Linux driver uses for G94, G96 and G98 alone (MCP77/79, GT215 and later SORs do not
run it). When the new protocol is TMDS and `0x614300 + i*0x800` bits 17:16 are 0 or 3 (unverified meaning: the link clock source):

Stage 2 (after the clock):
1. Set bit 31 of `0xe840`.
2. Set bits 25:24 of `0x614300 + i*0x800` to 3.
3. Set bit 0 of `0x61c10c + i*0x800`.
4. Clear bits 27:24 of `0x61c00c + i*0x800`.
5. Set bits 31:24 of `0x61c008 + i*0x800` to `0x14`, wait 400 µs, clear them.
6. Set bits 27:24 of `0x61c00c + i*0x800` to 1.
7. If the SOR is powered (`0x61c004` bit 0): write `0x1f008000` to `0x61c040 + i*0x800 + pc*4`, with pc = `0x61c030 + i*0x800` bits 3:0.

Stage 3 (the same condition is tested again):
1. Read `0x61c004 + i*0x800`. If bit 0 (powered) is set: read `0x61c030 + i*0x800` and take pd_pc = bits 11:8 and pu_pc = bits 3:0;
   write `0x1f008000` to sequencer slot pd_pc (`0x61c040 + i*0x800 + pd_pc*4`); wait up to 2 s for `0x61c030` bit 28 to clear; mask
   `0x61c004` with `0x80000001` to `0x80000000` (power off, trigger); wait again for bit 28 to clear; write `0x00002000` to slot pd_pc
   and `0x1f000000` to slot pu_pc.
2. Clear bit 0 of `0x61c10c + i*0x800` and bits 25:24 of `0x614300 + i*0x800`.
3. If the SOR was powered in step 1, mask `0x61c004` with `0x80000001` to `0x80000001` (power on, trigger).
4. If no SOR has bits 25:24 of its `0x614300` equal to 2 or 3 any more, clear bit 31 of `0xe840`.

#### 12.6.4 Panel power and LVDS

LVDS panel power and backlight sequencing are in the VBIOS scripts and the PANEL_POWER GPIO (function `0x01`). For eDP, when the AUX
channel is powered up, read the PANEL_POWER GPIO; if it reads 0, set it to 1 and remember that the driver turned it on. Then wait
300 ms whether or not the panel was already powered. When the AUX channel is powered down again, set the GPIO back to 0 only if the
driver turned it on.

### 12.7 DisplayPort

#### 12.7.1 Lane mapping and link offsets

DP registers of SOR i are at `0x61c000 + i*0x800`, plus `0x80` when the output uses sublink B (`loff` below). Per-lane fields are 8
bits wide at shift `lane_map[l] * 8` for logical lane l:

| SOR implementation | lane_map (logical 0, 1, 2, 3 to physical) |
|---|---|
| G94, GT215, GF119, GK104 | 2, 1, 0, 3 |
| MCP89 | 3, 2, 1, 0 |
| GM107 and later | 0, 1, 2, 3 |

#### 12.7.2 SOR DP registers

| Register (+ loff) | Use |
|---|---|
| `0x61c10c` DP_CTRL | bits 20:16 lane enable mask (`(1 << nr) - 1`), bit 14 enhanced framing, bit 30 MST (GF119+); G94: mask `0x001f4000`, GF119+: mask `0x401f4000`. Training pattern on G94: mask `0x0f001000`: pattern 0 = `0x00001000`, 1 = `0x01000000`, 2 = `0x02000000`. Bits 8:2 = TU size (G94 to GF116; mask `0x000001fc`). Bit 0 is used by the G94 TMDS workaround; TU102+: bits 1:0 = 1 when the link is set up |
| `0x61c110` DP_PATTERN (GF119+) | mask `0x1f1f1f1f`; one byte per lane: `0x10` no pattern, `0x01` TPS1, `0x02` TPS2, `0x03` TPS3, `0x1b` TPS4 (GM107+) |
| `0x61c12c` DP_PATTERN_B (GM107+) | Same, used instead of `0x61c110` when the output is on sublink B (link bit 0 clear) |
| `0x61c118` DP_DRIVE_CURRENT | 8 bits per lane |
| `0x61c120` DP_PREEMPHASIS | 8 bits per lane |
| `0x61c128` DP_SYMBOLS (G94 to GF116) | bit 24 VTUa, bits 19:16 VTUf, bits 14:8 VTUi (the TU fields are written with mask `0x010f7f00`), bits 5:0 watermark (written separately with mask `0x3f`) |
| `0x61c130` DP_LANE_POWER | bits 3:0 lane power mask (set by power(): the OR of `1 << lane_map[l]` for the lanes in use, so physical lanes); bits 15:8 TX pull-up (GM200+: 4 bits, 11:8); written when the new value is larger or when programming lane 0 |
| `0x61c034` DP_POWER_TRIGGER | Set bit 31 after changing the lane power mask, poll (2 s) for it to clear |
| `0x61c13c` DP_POSTCURSOR2 (GF119+) | 8 bits per lane |
| `0x61c1e0` DP_AUDIO (GT215 to GF116) | mask `0x8000000d`: write `0x80000000 | enable`, poll bit 31 clear |
| `0x61c1e8` DP_AUDIO_HSYMBOLS (G94 to GF116) | bits 15:0 horizontal-blank audio symbols |
| `0x61c1ec` DP_AUDIO_VSYMBOLS (G94 to GF116) | bits 23:0 vertical-blank audio symbols |

Per-head DP registers from GF119 (`+ h*0x800`):

| Register | GF119 to GP10x | GV100+ | Use |
|---|---|---|---|
| Watermark | `0x616610` (`0x08000000 | wm`) | `0x616550` (mask `0x0c00003f`, `0x08000000 | wm`) | SST watermark |
| Audio symbols | `0x616620` (h, bits 15:0), `0x616624` (v, bits 23:0) | `0x616568`, `0x61656c` | |
| Audio enable | `0x616618` | `0x616560` | mask `0x8000000d`: `0x80000000 | enable`, then poll (2 s) for bit 31 to clear |
| MST VCPI | `0x616588` (`slot_nr << 8 | slot`, mask `0x3f3f`), `0x61658c` (`aligned << 16 | pbn`) | TU102+: `0x616578` (slots), `0x61657c` (pbn) | MST time-slot allocation |

#### 12.7.3 Link rate and lane setup ("links")

- G94 to GF116: mask `0x614300 + i*0x800` with `0x000c0000`, setting bit 18 when bw > 6 (2.7 Gb/s or more; bw is the DPCD
  link-rate code: 6 = 1.62, `0x0a` = 2.7, `0x14` = 5.4, `0x1e` = 8.1 Gb/s); bit 19 is always cleared. DP_CTRL mask `0x001f4000` =
  `lane_mask << 16 | ef << 14`.
- GF119 to GV100: `0x612300 + i*0x800` mask `0x007c0000` = `bw << 18`. DP_CTRL mask `0x401f4000` = `mst << 30 | lane_mask << 16 | ef << 14`.
- TU102: as GF119, then wait 40 ms, set bits 17:16 of `0x612300` to 1, set bits 1:0 of DP_CTRL to 1, then write DP_CTRL.
- GA102+: the rate is a code in `0x612300` bits 22:18 (mask `0x007c0000`): bw 6 = 0, `0x0a` = `0x040000`, `0x14` = `0x080000`, `0x1e`
  = `0x0c0000`, 8 (2.16 Gb/s, eDP) = `0x100000`, 9 (2.43) = `0x140000`, `0x0c` (3.24) = `0x180000`, `0x10` (4.32) = `0x1c0000`. Then as
  TU102.
- Then "power": DP_LANE_POWER bits 3:0 = lane mask, set bit 31 of `0x61c034` and poll for it to clear.

#### 12.7.4 Link training

Inputs: the sink's DPCD receiver capabilities (read from `0x000`), the number of LTTPRs (link-training tunable PHY repeaters, from
DPCD `0xf0000` onwards), the chosen rate (bw) and lane count (nr), and the DP info table of the VBIOS ([VideoBios.md](VideoBios.md)).

1. **Capability masking**: ignore TPS4 support on chipsets below `0x110` (Kepler and older) and TPS3 below `0xd0` (Fermi before GF119
   and older).
2. **Pre-training scripts**: run the VBIOS DP script 2 ("enable spread") if the sink supports down-spread (DPCD `0x003` bit 0), else
   script 3 ("disable spread"); then script 0 ("before link training"), except on Ampere and later where it is run per rate (next
   step).
3. **Per-rate script**: on GA100+ (Ampere quirk), walk script 0's 3-byte table `{min_bw, script16}` until bw is not below min_bw and
   run that script. Then, if the DP info table has a "link compare" table: for DP info versions below `0x30` it is a list of 4-byte
   entries `{rate16 in 10 kHz units, script16}` compared against bw * 2700; from `0x30` it is 3-byte entries `{bw8, script16}`
   compared against bw. Skip entries while the current bw is below the entry's value, then run the entry's script.
4. **Source setup**: links() (12.7.3) then power() for nr lanes. If links() reports that an external encoder trained the link
   (12.14), stop here.
5. **Sink setup**: write DPCD `0x100` (LINK_BW_SET) = bw, or 0 if the rate is selected by index (eDP 1.4 rate table), and `0x101`
   (LANE_COUNT_SET) = nr `| 0x80` if enhanced framing is supported `| 0x20` if post-LT adjust is granted. For an indexed rate,
   read-modify-write `0x115` (LINK_RATE_SET) bits 2:0 with the index.
6. For each repeater from the furthest (LTTPR count) down to 0 (the sink itself):
   1. **Clock recovery**: set training pattern 1 (12.7.4.1). Delay = AUX_RD_INTERVAL (DPCD `0x00e` bits 6:0) * 4 ms if the sink's
      DPCD revision is below 1.4 and this is not a repeater, else 100 µs. Loop: drive (12.7.4.2) and wait, read status; done if every
      lane reports CR_DONE. Abort if a lane without CR_DONE is already at maximum swing. If lane 0's voltage swing changed since the
      last try, reset the try count. At most 5 tries at the same voltage.
   2. **Channel equalisation**: pattern 4 for repeaters, else TPS4 if DPCD revision >= 1.4 and TPS4 supported, else TPS3 if revision
      >= 1.2 and TPS3 supported, else TPS2. Delay = AUX_RD_INTERVAL * 4 ms (the repeater's own interval at `0xf0020 + (r-1)*0x50`
      for repeaters), or 400 µs if 0. Loop up to 6 times (drive on every try after the first): done when INTERLANE_ALIGN_DONE (status
      byte 2 bit 0) is set and every lane has CR_DONE, CHANNEL_EQ_DONE and SYMBOL_LOCKED; give up if any lane loses CR_DONE.
   3. Set pattern 0 (training off).
7. **Post-training script**: run DP script 1 ("after link training").
8. On failure the caller may retry with a lower rate or fewer lanes.
9. **Link off**: run DP script 4 ("disable link training") with the armed link, and set nr to 0.

##### 12.7.4.1 Setting a training pattern

1. Source: program the pattern into the SOR (12.7.2: G94 DP_CTRL bits, GF119+ DP_PATTERN with one byte per lane).
2. Sink: read DPCD `0x102` (TRAINING_PATTERN_SET; for repeater r: `0xf0010 + (r-1)*0x50`), replace bits 3:0 with the pattern (TPS4
   is written as 7), set bit 5 (scrambling disable) for any pattern other than 0, clear it for 0, write it back.

##### 12.7.4.2 Drive settings

1. Read status: 3 bytes from DPCD `0x202` (lane 0/1 status, lane 2/3 status, align status), 2 bytes of adjust requests from `0x206`
   (repeaters: status `0xf0030 + (r-1)*0x50`, adjust `0xf0033 + (r-1)*0x50`), and, when post-cursor2 is used, 1 byte from `0x20c`
   (a failed read of that byte is treated as 0). Post-cursor2 is used only in the channel-equalisation phase, and only when the sink
   supports TPS3; clock recovery never uses it.
2. For each lane: vs = request bits 1:0, pe = bits 3:2, pc2 = post-cursor2 request (2 bits per lane). Clamp: if pc2 >= 3, pc2 = 3 with
   the "max post-cursor2 reached" flag (bit 2); if pe >= 3, pe = 3 with the max flag (bit 2 of the pe value, which lands at bit 5 of
   the lane byte, the max-pre-emphasis bit) and vs = 0 without the max-swing flag; else if vs >= 3 - pe, vs = 3 - pe with the max-swing
   flag (bit 2). The lane's TRAINING_LANE_SET byte = `pe << 3 | vs`. The VBIOS lookup in the next step uses the values without flags.
3. For the sink (not for intermediate repeaters), find the VBIOS DP output entry and, inside it, the drive configuration entry for
   (pc2, vs, pe); program the SOR: DP_DRIVE_CURRENT byte = dc, DP_PREEMPHASIS byte = pe, DP_POSTCURSOR2 byte = pc (GF119+), TX pull-up
   = tx_pu.
4. Write the four lane bytes to DPCD `0x103` (repeater: `0xf0011 + (r-1)*0x50`) and, with post-cursor2, two bytes to `0x10f`.

#### 12.7.5 DP output enable and disable

- Enable: power the AUX channel/panel (eDP, 12.6.4), read the DPCD and LTTPR capabilities, pick rate and lanes, train (12.7.4), then
  program the core SOR_SET_CONTROL with DP_A or DP_B.
- Choosing bpc: start at the sink's maximum (up to 10) and step down by 2 while `clock_kHz * bpc * 3 / 8 > nr * bw_kBps` (the
  required data rate exceeds the link rate).
- Disable: SOR_SET_CONTROL owner 0, then run DP script 4 and mark the link off.

#### 12.7.6 Transfer unit and watermark (NV50 to GF116, computed in the supervisor)

Computed in stage 2.2 for the head's new mode, with link_kBps = bw * 27000 (per lane), nr lanes, enhanced framing ef (0 or 1),
pixel clock khz, depth bits per pixel, and `symbol` = 100000. Skip if nr or bw is 0.

1. Horizontal audio symbols: h = (hblanke + htotal - hblanks - 7) * link_kBps / khz - 3 * ef - 12 / nr.
2. Vertical audio symbols: v = (vblanks - vblanke - 25) * link_kBps / khz - (36 / nr + 3) - 1.
3. Program h and v (G94: `0x61c1e8` bits 15:0 and `0x61c1ec` bits 23:0; GF119+: per-head registers, 12.7.2).
4. link_ratio = ((khz * depth / 8) / nr) * symbol / link_kBps.
5. Only on SORs that have the TU registers (G94 to GF116), for TU = 64 down to 32 (32-bit unsigned arithmetic):
   tu_valid = link_ratio * TU; VTUi = tu_valid / symbol; calc = VTUi * symbol; diff = tu_valid - calc.
   - If diff == 0 (exact fit; the hardware does not accept a zero fraction): VTUa = 0, VTUf = 1, VTUi -= 1, and the error is 0.
   - Else if diff >= symbol / 2: VTUf = symbol / (symbol - diff), plus 1 if `symbol - VTUf * diff` is non-zero. If VTUf <= 15: VTUa =
     1, calc += symbol - symbol / VTUf; else VTUa = 0, VTUf = 1, calc += symbol.
   - Else: VTUa = 0, VTUf = min(symbol / diff, 15), calc += symbol / VTUf.
   - In the two non-exact cases the error is calc - tu_valid (calc after the adjustment).
   - Keep the TU with the smallest error (the initial best is 64 * symbol, so the first TU is always taken); stop as soon as the error
     is 0. If no TU was found, report an error and program nothing.
6. Program the best values (G94 to GF116: DP_CTRL bits 8:2 = TU, `0x61c128` = `VTUa << 24 | VTUf << 16 | VTUi << 8`). On GF119 and
   later the SOR has no TU registers, the loop is skipped and bestTU = 64 is used for the watermark.
7. Watermark = ((symbol - link_ratio) * bestTU * link_ratio / symbol) / symbol + 6 (64-bit), written to `0x61c128` bits 5:0 (G94) or
   the per-head watermark register (GF119+). The source itself notes that this is close to, but not the same as, the VBIOS values.

The audio symbol counts in steps 1 and 2 are computed in unsigned 64-bit arithmetic, so a mode with a very short blanking interval
gives a wrapped (huge) value rather than a negative one; the register fields then take only the low bits.

#### 12.7.7 SST watermark and blanking symbols (GF119 and later, computed by the modesetting client)

From GF119 the client (not the supervisor) computes these and passes them to the SOR. With pclk in Hz, link_rate in bytes per
second per lane (bw * 27,000,000), nr lanes, depth in bits, enhanced framing ef, and P = 100000 (precision):

1. ratio_f = pclk * depth * P / (8 * link_rate * nr).
2. wm = adjust + (2 * (depth * P / (8 * nr)) + ratio_f * 64 * (P - ratio_f) / P) / P, with adjust = 2 and limit = 20 normally, 8 and
   22 for the "increased" setting (used when the link is close to full) (unverified trigger). If wm > 39 or wm exceeds the symbols per
   line, the mode does not fit; else wm = max(wm, limit) (unverified: whether the limit is a minimum or a clamp).
3. Blanking: blank_bits = 24 * nr (doubled with ef) + 96 + pixel steering bits; MinHBlank = blank_bits link clocks converted to
   pixels (blank_bits * pclk / link_rate) + 12.
4. hblank_sym = (htotal - hdisplay - MinHBlank) * link_rate / pclk - 1 - 3 - k, with k = 9, 6 or 3 for 1, 2 or 4 lanes; minimum 0.
5. vblank_sym = (hdisplay - 40) * link_rate / pclk - 1 - k', with k' = 39, 21 or 12 for 1, 2 or 4 lanes; minimum 0.
6. Program watermark, hblank_sym and vblank_sym into the per-head registers (12.7.2).

#### 12.7.8 MST

- Set DP_CTRL bit 30 for MST links (GF119+). The first stream to use a link acquires the SOR and trains it; later streams reuse it.
- Each stream (one per head) gets VCPI time slots: program `slot_nr << 8 | start_slot` and `aligned_pbn << 16 | pbn` into the head's
  VCPI registers (12.7.2), then perform the DPCD payload table update on the sink (DP 1.2 MST sideband protocol).
- Under GSP-RM, each stream also needs a display ID from GSP-RM, written to core method `0x2020 + h*0x400` (c57d) or
  HEAD_SET_DISPLAY_ID (ca7d).

### 12.8 HDMI

#### 12.8.1 Infoframe packing

An infoframe (header bytes HB0 to HB2, payload PB0 onwards, at most 17 bytes in total) is written as:

| Word | Bytes |
|---|---|
| header | HB0, HB1, HB2 (bits 7:0, 15:8, 23:16) |
| subpack0 low | bytes 3 to 6 |
| subpack0 high | bytes 7 to 9 |
| subpack1 low | bytes 10 to 13 |
| subpack1 high | bytes 14 to 16 |

Each infoframe unit has a control register: bit 0 enable, bit 16 "send every frame" where present. Disable before writing, write the
words, then enable.

#### 12.8.2 Registers

| Function | G84 to GT200, G94 to G98, MCP77/79 (per head, + h*0x800) | GT215 to GF116 (per SOR, + i*0x800) | GF119 (per head, + h*0x800) | GK104 to GP10x (infoframes + h*0x400) | GV100+ (infoframes + h*0x400) |
|---|---|---|---|---|---|
| AVI control / header / subpacks | `0x616520` / `0x616528` / `0x61652c`..`0x616538` (`0x616524` is not written) | `0x61c520` / `0x61c528` / `0x61c52c`..`0x61c538` | `0x616714` / `0x61671c` / `0x616720`..`0x61672c` | `0x690000` / `0x690008` / `0x69000c`..`0x690018` | `0x6f0000` / `0x6f0008` / `0x6f000c`..`0x6f0018` |
| Vendor (VSI) control / header / subpack 0 | `0x61653c` / `0x616544` / `0x616548`, `0x61654c` | `0x61c53c` / `0x61c544` / `0x61c548`, `0x61c54c` | `0x616730` / `0x616738` / `0x61673c`, `0x616740` | `0x690100` / `0x690108` / `0x69010c`, `0x690110` | `0x6f0100` / `0x6f0108` / `0x6f010c`, `0x6f0110`; then `0x6f0114`..`0x6f0124` written 0 |
| Audio infoframe | `0x616500` control, `0x616508` = `0x000a0184`, `0x61650c` = `0x71`, `0x616510` = 0 | `0x61c500`, `0x61c508`.. (same values) | | | |
| General control (GCP) | | | `0x6167a4` control, `0x6167ac` = `0x10` | `0x6900c0` control, `0x6900cc` = `0x10` | `0x6f00c0`, `0x6f00cc` = `0x10`, or `0x01` to set AVMute (TU102+) |
| ACR | `0x616568`, `0x616578` (see below) | `0x61c568`, `0x61c578` | | `0x690080` = `0x82000000` | `0x6f0080` = `0x82000000` |
| HDMI control (+ h*0x800 from GF119) | `0x6165a4` mask `0x5f1f007f` | `0x61c5a4` mask `0x5f1f007f` | `0x616798` mask `0x401f007f` | `0x616798` | `0x6165c0` |
| Scrambling / SCDC (GM200+) | | | | `0x61c5bc + i*0x800` bits 1:0 | same |

The VSI control is written with mask `0x10001`: `0x10000` while the words are written (disabled), `0x10001` to enable (G84 to GF119;
GK104 and later clear the mask to 0 and set only bit 0). The AVI, audio and GCP controls use bit 0 only.

HDMI control value: `0x40000000` (enable) `| 0x1f000000` (G84 to GF116, the g84 and gt215 implementations; purpose unknown)
`| max_ac_packet << 16 | rekey`, with rekey = 56 and max_ac_packet = (htotal - hdisplay - rekey - 18) / 32. Disabling clears bit 30 of
the HDMI control and bit 0 of every infoframe control (AVI, VSI, audio or GCP).

G84 to GF116 HDMI enable also (per head on G84, per SOR at `0x61c5xx` on GT215): `0x6165d0` mask `0x70001` = `0x10001` (spare bits and
hardware CTS); `0x616568` mask `0x10101` = 0 (ACR control); set `0x616578` bit 31 (ACR 0441 enable); `0x61733c` (not per head): set bit
20 (reset), set bit 28 (lookup enable), clear bit 20.

SCDC (GM200+): high_speed = pixel clock above 340 MHz; bit 1 of `0x61c5bc` = high speed (TMDS clock ratio 1/40), bit 0 = scrambling
(set for high speed, or for low-rate scrambling when the sink requests it). The sink's SCDC registers are set over I2C (address 0x54)
by the client.

#### 12.8.3 GB202 generic infoframes

GB202 sends the vendor infoframe through generic infoframe unit 1 (per head, `+ h*0x400`):

1. Clear bit 0 of `0x6f0138` (control, disable).
2. Poll (2 s) until bit 22 (busy) of `0x6f0138` clears; give up on timeout. Stop here when the infoframe is only being disabled.
3. Set bit 23 (clears the "sent" status).
4. Write 1 to `0x6f03f0` (data port slot select: unit 1), then always write 9 words to `0x6f03f4`: the raw packet with a zero byte
   inserted as HB3 after HB0 to HB2, then the payload (at most 31 bytes of input; the rest of the 36-byte slot is zero).
5. `0x6f013c` = 0 (no flip ID or scanline matching).
6. `0x6f0138` = `0x41`: enable, run mode "always", located in vblank, offset 1, size 0.
7. `0x6f03f8` = 2: audio priority low, which is also the register's initial value (this is not a commit).

GB202 GCP uses `0x6f0040` control and `0x6f004c` data: disable bit 0 of the control, mask bits 7:0 of the data to `0x01` (AVMute set)
when HDMI is being disabled or `0x10` otherwise, enable bit 0. The other bits of `0x6f004c` carry deep-colour fields and must be kept,
so the write is a masked one.

### 12.9 HDA audio

- Audio-capable SORs: GT215, MCP89 and GF119 to GM10x SORs always. On GM200+, SOR i may carry HDA audio if bit i of a mask is set.
  The mask is `0x08a15c` if bit 30 of that register is set; otherwise GM200 reads `0x101034`, GP100 `0x10ebb0 >> 8`, GV100
  `0x118fb0 >> 8`. TU102 and GA102+ always use `0x08a15c`.
- GT215 to GF116 ELD upload: for each ELD byte k write `(k << 8) | byte` to `0x61c440 + i*0x800`, padding with zeros up to `0x60`
  bytes; then set bits `0x80000002` of `0x61c448` (ELD valid, presence). Hot plug for the codec: `0x61c448` bit 0 = present, clear
  bits 0 and 1 when unplugged.
- GF119+: ELD at `0x10ec00 + i*0x30 + h*4` (same byte format, padded with zeros to `0x60` bytes); `0x10ec10 + i*0x30 + h*4` holds
  bit 0 presence, bit 1 ELD valid and bit 31 trigger. Plug: first set the device entry `0x616548 + h*0x800` (GV100+: `0x616528`)
  bits 6:4 = head, then mask `0x10ec10` with `0x80000001` to `0x80000001`. After the ELD upload: mask `0x80000002` to `0x80000002`.
  Unplug: mask `0x80000003` to `0x80000000` (presence and ELD valid cleared).
- For DP, also enable audio in the SOR/head (12.7.2) and program the audio symbols.

### 12.10 I2C

#### 12.10.1 Bit-banged buses

| Implementation | Registers | Drive | Sense |
|---|---|---|---|
| NV04 | VGA CRTC write register (CR37/CR3F/CR51 by port) | SCL = bit 5, SDA = bit 4, always OR bit 0 | read the status register (CR36/CR3E/CR50): SCL bit 2, SDA bit 3 |
| NV4E (C51) | `0x600800 + drive_reg` | SCL: mask `0x2f` with `0x21` (high) or `0x01` (low); SDA: mask `0x1f` with `0x11` or `0x01` | bits 18 (SCL) and 19 (SDA) of the same register, `0x600800 + drive_reg` (the sense index is not used) |
| NV50 to GF116 | Port n of `{0xe138, 0xe150, 0xe168, 0xe180, 0xe254, 0xe274, 0xe764, 0xe780, 0xe79c, 0xe7b8}` | bit 0 SCL, bit 1 SDA (write 1 to release); the driver keeps a copy of the last written value and writes both lines each time | bits 0 and 1 of the same register; init value 7 |
| GF119+ | `0xd014 + port*0x20` | bit 0 SCL, bit 1 SDA | bit 4 SCL, bit 5 SDA; init value 7 |

The I2C/CCB table in the VBIOS gives for each port its type (NV04 bit-bang, NV4E bit-bang, NVIO bit-bang, NVIO AUX, PMGR) and the
drive/sense register indices. A port that is both an I2C bus and an AUX channel is a shared ("hybrid") pad and must be switched to
the right mode before use (12.11.3). The default (primary) and secondary CCB indices come from byte 4 of the I2C table header when
the table version is 3.0 or later (low nibble primary, high nibble secondary); with older tables both are CCB entry 2. The Linux
parser refuses the I2C table when the DCB version is `0x42` or later (layout not known to it). The table is found at DCB offset 2
(DCB 1.5 to 2.x) or 4 (DCB 3.0+); older tables have no header and 16 entries of 4 bytes. GF117 has no AUX channels and no shared pads.

Bit-bang timing: rise/fall time 1 µs, hold 5 µs; wait up to 2.2 ms for a slave holding SCL low (clock stretching). Standard start,
repeated start, stop, 9-clock byte with ACK, and 7-bit addressing. The bus can be reset with 9 SCL pulses.

#### 12.10.2 NV04 port registers

Each DCB I2C entry of the NV04 bit-bang type names its drive (write) and sense (read) CRTC register indices. On BMP-era VBIOSes
(no DCB I2C table) port 0 and port 1 come from the BMP structure (offset `0x36` of the BMP, or fixed offset `0x48` before BMP
version 4): bytes 4/5 are port 0's drive/sense (default CR3F / CR3E), bytes 6/7 port 1's (default CR37 / CR36). A third port at
CR51 / CR50 appears only through the DCB table (unverified). The registers are accessed through head 0's CRTC index port.

### 12.11 DP AUX channel

#### 12.11.1 Registers

Base `aux` = `0xe4c0 + ch*0x50` (G94 to GK1xx) or `0xd930 + ch*0x50` (GM200+):

| Offset | Use |
|---|---|
| `+0x00`..`+0x0c` | Write data, 16 bytes, little-endian words |
| `+0x10`..`+0x1c` | Read data |
| `+0x20` | Address (20-bit DPCD address, or the I2C address for I2C-over-AUX) |
| `+0x24` | Control: bits 3:0 (or `size - 1`) length, bit 8 address-only (length 0 is encoded as `0x100`), bits 15:12 request type, bit 16 transaction start/busy, bits 21:20 (GM200: 22:20) channel request/ownership, bits 25:24 ownership grant (GM200: 26:24), bit 31 reset |
| `+0x28` | Status: bits 4:0 bytes received, bits 11:9 error, bit 8 timeout, bits 19:16 reply (0 ACK, 1 NACK, 2 DEFER, 4 I2C NACK, 8 I2C DEFER), bit 28 sink present |
| `+0x38` | Auto-DPCD enable, bit 16 (GK110 `0xe4f8 + ch*0x50`, GM200 `0xd968 + ch*0x50`); clear it before a manual transaction |

Request type (bits 15:12): 0 I2C write, 1 I2C read, 2 I2C write-status request, 8 native write, 9 native read; bit 2 of the type
(value 4) is I2C MOT (middle of transaction).

#### 12.11.2 Transaction

1. **Acquire**: wait up to 1 ms for (ctrl & `0x03010000`) == 0 (GM200: `0x07010000`). Request the channel: ctrl mask `0x00300000` =
   `0x00100000` (GM200: mask `0x00700000`). Wait 1 ms for (ctrl & `0x03000000`) == `0x01000000` (granted).
2. Check status bit 28 (sink connected); fail with "no device" otherwise.
3. Clear the auto-DPCD bit (GK110+).
4. For writes, copy up to 16 bytes into the write-data registers.
5. ctrl = (ctrl & ~`0x0001f1ff`) | type << 12 | (size ? size - 1 : `0x100`).
6. Write the address.
7. Reset: write ctrl | `0x80000000`, then ctrl.
8. On a retry, wait 400 µs first.
9. Start: write ctrl | `0x00010000`; poll up to 2 ms for bit 16 to clear (timeout = error).
10. Read status: if bit 8 (timeout) or bits 11:9 are set, the transfer failed; otherwise the reply is bits 19:16. When the caller
    asked for retries, any result other than a plain ACK (a DEFER, a NACK or an error) is retried, up to 32 times. The byte count is
    status bits 4:0; read data from the read registers.
11. **Release**: clear ctrl bits `0x00310000` (GM200: `0x00710000`), and set the auto-DPCD bit again if it was cleared in step 3.

I2C over AUX: split transfers into chunks of 16 bytes or less; set MOT on all but the last message of a transfer. GF119 and later AUX
controllers accept address-only transactions (size 0); before GF119 there are none, so the I2C start/stop is emulated in software.

#### 12.11.3 Pad mode

AUX and I2C can share a pad. Pad registers at `0xe500 + pad*0x50` and `0xe50c + pad*0x50` (G94 to GK1xx), `0xd970`/`0xd97c + pad*0x50`
(GM200+):

| Mode | +`0x00` | +`0x0c` |
|---|---|---|
| Off | | set bit 0 |
| I2C | mask `0xc003` = `0xc001` | clear bit 0 |
| AUX | mask `0xc003` = `0x0002` | clear bit 0 |

#### 12.11.4 AUX interrupts

4 bits per channel in one 32-bit register, so 8 channels fit: bit `4*ch` plug, `4*ch + 1` unplug, `4*ch + 2` IRQ (sink HPD pulse),
`4*ch + 3` done. G94 to GF116: enable `0xe068`, status `0xe06c`. GK104+: enable `0xdc68`, status `0xdc60`. The events handled are
`enable & status`; acknowledge by writing the whole status value that was read back to the status register. Enabling an event type for
a channel sets (or clears) the matching bit in its nibble of the enable register; at init all events of every channel are disabled
and pending status is cleared.

### 12.12 Backlight

| Chips | Register | Use |
|---|---|---|
| NV40 class (mobile) | `0x0015f0` (PMC) bits 20:16 | Level 0 to 31; if the field reads 0 at load, the panel has no backlight control here |
| NV50 to GT200 | SOR `0x61c084 + i*0x800` | Write `0x80000000 | (level * 1025 / 100)` (level in percent); read back as (bits 10:0 * 100 + 512) / 1025 (rounded) |
| GT215+ | SOR `0x61c080` divider, `0x61c084` control | Write `0xc0000000 | (level * div / 100)`, but skip the write when div is 0; read as (bits 23:0 * 100 + div / 2) / div, or 100 when div is 0 or the value exceeds div |
| eDP panels | DPCD backlight registers | If the panel supports AUX backlight (DPCD `0x701` bit 1 and `0x702` bit 2), use eDP AUX brightness instead |

### 12.13 GPIO and hot plug

#### 12.13.1 GPIO registers

| Implementation | Line register | Fields |
|---|---|---|
| NV10 | lines 0 and 1: `0x600818`, 16 bits per line at shift line * 16; lines 2 to 9: `0x60081c`, 4 bits per line; lines 10 to 13: `0x600850`, 4 bits per line | 16-bit fields: drive with mask `0x11`, bit 4 = direction (set = input, as given by the caller), bit 0 = output value; sense bit 8. 4-bit fields: drive with mask 3, bit 1 = direction (set = input), bit 0 = output value; sense bit 2 |
| NV50, G94 | lines 0 to 7 in `0xe104`, 8 to 15 in `0xe108`, 16 to 23 in `0xe280`, 24 to 31 in `0xe284`; 4 bits per line | write mask 3 with bit 1 = output enable (the inverse of the direction) and bit 0 = value, sense bit 2 |
| GF119 to TU10x | `0xd610 + line*4` | bit 13 output enable (1 = input when clear), bit 12 output value, bit 14 sense; then set bit 0 of `0xd604` to latch the change |
| GA102+ | `0x021200 + line*4` | same layout as GF119; latch with `0xd604` bit 0 |

GPIO interrupts (per line: rising and falling edge):

| Implementation | Status | Enable | Layout |
|---|---|---|---|
| NV10 | `0x001104` | `0x001144` | bits 15:0 high (rising), bits 31:16 low (falling) |
| NV50 | `0x00e054` | `0x00e050` | same, lines 0 to 15 |
| G94 | also `0x00e074` / `0x00e070` | | lines 16 to 31 |
| GK104 | `0x00dc00`, `0x00dc80` | `0x00dc08`, `0x00dc88` | two banks of 16 lines |
| GA102 | `0x021640`, `0x02164c` | `0x021648`, `0x021654` | two banks |

GPIO reset to the VBIOS defaults is not part of every init in the Linux driver: it runs only when a VBIOS init script asks for it
(an init opcode, see [VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md)) and for one laptop model matched by a firmware (DMI) quirk.
Driver init instead reads the GPU power-status lines (functions `0x10`, `0x4c` and `0x79`) and refuses to continue if any of them
is asserted (external power not connected). The reset: for each GPIO table entry, NV50 writes line (bits 4:0), function (bits 15:8)
and the default value (bit 24) through the normal set path, then writes `unk1 << 16 | unk0` (entry bits 26 and 25) at bit position
(line & 15) into `0xe100` (lines 0 to 15) or `0xe28c` (lines 16 to 31); the meaning of these two bits is unknown. GF119: line =
bits 5:0, default value bit 7, "unk0" (bits 23:16) into `0xd610 + line*4` bits 7:0, and "unk1" (bits 28:24, if non-zero) programs
`0xd740 + (unk1 - 1)*4` = line (output routing).

Function tags used by display: PANEL_POWER `0x01`, TVDAC0 `0x0c`, TVDAC1 `0x2d`, hot-plug detect `0x07`, `0x08`, `0x51`, `0x52`, `0x5e`,
`0x5f`, `0x60` (connector HPD 0 to 6, selected by the connector table entry), unused `0xff`. A logical value is converted to the line
level with the entry's polarity: the table's per-entry "log" values give the drive (bit 1 = direction) and value (bit 0) to use for
logical 0 and 1. Reading back, a line is logically asserted when its sensed level equals bit 0 of the logical-1 value.

#### 12.13.2 Hot plug

- Analog, TMDS and LVDS connectors: the connector's HPD GPIO raises a GPIO edge interrupt; the driver then reads the line and
  re-probes (EDID over I2C, DAC load detection for analog).
- DP and eDP (G94+): the AUX channel's plug, unplug and IRQ interrupts (12.11.4) report connection changes and sink IRQ_HPD pulses
  (handle IRQ_HPD by reading DPCD `0x200`..`0x205` and the MST sideband messages).
- NV04: no hot-plug interrupt; poll.

### 12.14 External encoders and PIOR

PIORs drive external TMDS or DP transmitters through a parallel bus (NV50 to GF116). The Linux driver supports the Analogix ANX9805
(DCB external device types `0x0d` at I2C address `0x39` and `0x0e` at `0x3b`):

- The encoder sits on an I2C bus; its "pad" register set (address `0x39` or `0x3b`) and a second set at a sub-address (DDC
  `0x3d`/`0x3f`, AUX `0x38`/`0x3c`) are used.
- Reset the pad: set and clear register `0x07` bit 4 (DDC) or bit 2 (AUX).
- DDC transfer: register `0x43` = 5, address and length into `0x40` to `0x45`, `0x43` = 1, poll register `0x46` bit 4, read data from
  `0x47`.
- AUX transfer: `0xe4` = `0x80`, write data at `0xf0`.., `0xe5` = `(size - 1) << 4 | type`, address in `0xe6` to `0xe8`, `0xe9` = 1, poll
  `0xe9` until 0; error if pad register `0xf7` bit 0 is set.
- Link training is done by the chip: `0xa0` = bw, `0xa1` = nr `| 0x80` if enhanced framing, `0xa2` = 1, `0xa8` = 1; poll every 5 ms
  (up to 100 times) for completion; bits 6:4 of the status indicate failure (unverified register for the status).

## 13. Video

The NV50+ display engine has no video decoder; YUV surfaces are scanned out by overlay and window planes (formats in 9.1,
methods in the companion file). Video decoding (VP, NVDEC) is covered in the chip documents. This section covers the overlay
scaler of the NV04-style display.

### 13.1 NV10 to NV4x video overlay (PVIDEO, `0x8000`)

One overlay, double buffered (buffer b = 0 or 1), shown on the head that has bit 12 (`0x1000`, overlay select) of its
ENGINE_CTRL (`0x600860 + h*0x2000`) set; clear that bit on the other head.

| Register | Name | Use |
|---|---|---|
| `0x008100` | INTR | Status; write the value back to acknowledge (bits 0 and 4 are the buffer-done bits) |
| `0x008140` | INTR_EN | Interrupt enable |
| `0x008700` | BUFFER | Write `0x1` to show buffer 0, `0x10` to show buffer 1 (the engine switches at the next frame) |
| `0x008704` | STOP | 1 stops the overlay, 0 lets it run |
| `0x008800 + b*4` | UVPLANE_BASE | Base of the chroma plane (0) |
| `0x008808 + b*4` | UVPLANE_LIMIT | Limit of the chroma plane |
| `0x008820 + b*4` | UVPLANE_OFFSET_BUFF | Offset of the chroma plane (NV12/NV21) |
| `0x008900 + b*4` | BASE | Base of the luma surface (0 = start of VRAM) |
| `0x008908 + b*4` | LIMIT | Limit (VRAM size - 1) |
| `0x008910 + b*4` | LUMINANCE | bits 31:16 brightness (signed, brightness - 512 for a 0 to 1024 control), bits 15:0 contrast (0 to 8191, 4096 = 1.0) |
| `0x008918 + b*4` | CHROMINANCE | bits 31:16 saturation * sin(hue), bits 15:0 saturation * cos(hue) (signed; saturation 0 to 8191, 4096 = 1.0) |
| `0x008920 + b*4` | OFFSET_BUFF | Offset of the luma surface |
| `0x008928 + b*4` | SIZE_IN | bits 31:16 height, 15:0 width (source) |
| `0x008930 + b*4` | POINT_IN | bits 31:16 y, 15:0 x (source; must be 0 for the Linux driver) |
| `0x008938 + b*4` | DS_DX | Horizontal step: (src_w << 20) / dst_w |
| `0x008940 + b*4` | DT_DY | Vertical step: (src_h << 20) / dst_h |
| `0x008948 + b*4` | POINT_OUT | bits 31:16 y, 15:0 x (screen) |
| `0x008950 + b*4` | SIZE_OUT | bits 31:16 height, 15:0 width (screen) |
| `0x008958 + b*4` | FORMAT | bits 15:0 pitch; bit 0 planar (NV12/NV21, needs pitch with bit 0 clear); bit 16 YUYV byte order (clear = UYVY); bit 20 display only where the colour key matches; bit 24 BT.709 matrix (clear = BT.601) |
| `0x008b00` | COLOR_KEY | bits 23:0 colour key in the framebuffer format |

Flip sequence: write the per-buffer registers of the buffer not being shown, FORMAT last, then STOP = 0 and BUFFER = `0x1` or `0x10`.
Downscaling is limited: dst must be at least src >> 3 (NV10 to NV2x) or src >> 1 (NV30+). Disable with STOP = 1.

Chroma for a hue h in degrees and saturation s: sin(h) * s and cos(h) * s, which the Linux driver computes with the approximation
sin(x) ~ 4x(180 - x) / (40500 - x(180 - x)) for 0 <= x <= 180 (negated for 180 to 360).

### 13.2 NV04 video overlay (`0x680200`)

| Register | Name | Use |
|---|---|---|
| `0x680140` | INTR_EN_0 | |
| `0x680200` | STEP_SIZE | bits 31:16 ((src_h - 1) << 11) / (dst_h - 1), bits 15:0 ((src_w - 1) << 11) / (dst_w - 1) |
| `0x680204` | CONTROL_Y | `0x001` (blur on, half line) |
| `0x680208` | CONTROL_X | `0x111` (heavy weight, sharpening, smoothing) |
| `0x68020c`, `0x680210` | BUFF0/1_START_ADDRESS | VRAM address of the surface |
| `0x680214`, `0x680218` | BUFF0/1_PITCH_LENGTH | Pitch |
| `0x68021c`, `0x680220` | BUFF0/1_OFFSET | 0 |
| `0x680224`, `0x680228`, `0x68022c` | OE_STATE, SU_STATE, RM_STATE | Zeroed before programming; toggling SU_STATE bit 16 starts a buffer update |
| `0x680230` | WINDOW_START | bits 31:16 y, 15:0 x |
| `0x680234` | WINDOW_SIZE | bits 31:16 height, 15:0 width |
| `0x680238` | FIFO_THRES_SIZE | `0x38` |
| `0x68023c` | FIFO_BURST_LENGTH | `0x03` |
| `0x680240` | KEY | Colour key |
| `0x680244` | OVERLAY | bit 0 enable, bit 4 colour key on, bit 8 YUYV (clear = UYVY) |
| `0x680280`, `0x680284`, `0x680288` | RED/GREEN/BLUE_CSC_OFFSET | `0x69 - b`, `0x3e + b`, `0x89 - b` for brightness b |
| `0x68028c` | CSC_ADJUST | 0 |

Only packed YUYV/UYVY, no source offset, no downscaling. Disable: clear OVERLAY bit 0 and zero the three state registers.

## 14. Interrupts

### 14.1 NV04 to NV4x

Per head `0x600100 + h*0x2000` (bit 0 vblank, write 1 to clear) with enable `0x600140 + h*0x2000`. On chipsets `0x10` to `0x40` also
read `0x8100` (PVIDEO) and write it back. The display interrupt comes through PMC bit 24 (PCRTC) (see 4).

### 14.2 NV50 to GF116

Read `0x610020` (INTR_0) and `0x610024` (INTR_1), then in this order:

1. Channel errors: for each bit `0x10000 << chid` in INTR_0 (chid 0 to 4): read `0x610080 + chid*8` (method address and type, 5.8)
   and `0x610084 + chid*8` (data), report it, write `0x10000 << chid` to `0x610020` and `0x90000000` to `0x610080 + chid*8`.
2. Channel awaken (notifier written with AWAKEN): bits 4:0 of INTR_0 per channel; signal waiters.
3. Vblank head 0 (INTR_1 bit 2) and head 1 (bit 3): signal, write the bit back to `0x610024`.
4. Supervisor (bits 6:4): record the stage, write the bits back, run the stage work in a sleeping context (12.3).

### 14.3 GF119 to GP10x

Read `0x610088`:

1. Bit 0: channel awaken; for each bit of `0x61008c`, signal and write that bit back.
2. Bit 1: channel exception; chid = lowest set bit of `0x61009c`. Read `0x6101f0 + chid*12` (status: method = `stat & 0xffc`, type
   bits 14:12; GP102+ at `0x6111f0`), `0x6101f4` data and `0x6101f8` code. Acknowledge with `0x61009c` = `1 << chid` and
   `0x6101f0 + chid*12` = `0x90000000`.
3. Bit 20: supervisor; `0x6100ac` bits 2:0 are the stage; write them back and run the stage. Other bits of `0x6100ac` are written back.
4. Bits `0x01000000 << h`: head h; read `0x6100bc + h*0x800`, bit 0 = vblank; acknowledge by writing the register to itself, then read
   `0x6100c0 + h*0x800`.

Enable at init: `0x610090` = 0, `0x6100a0` = 0 (channel interrupts are enabled per channel at channel start), `0x6100b0` = `0x307`;
vblank enable `0x6100c0 + h*0x800` bit 0. Disable everything at fini with `0x6100b0` = 0.

### 14.4 GV100 and later

Read `0x611ec0` (top-level status):

| Bit | Source | Handling |
|---|---|---|
| 7:0 | Head h timing | Read `0x611800 + h*4`: bits 1:0 (last data, load-V) write back; bit 2 vblank: signal, write back |
| 9 | Window exception | For each window n set in `0x61184c`: write the bit back, report exception for chid 1 + n |
| 10 | Window-immediate exception | `0x611850`, chid 33 + n |
| 11 | Other exception | `0x611854`: bit 0 core (chid 0); bits 23:16 cursor of head h (chid 73 + h); write bits back |
| 12 | Control | `0x611c30`: bits 2:0 supervisor stage (acknowledge in `0x611860`); bit 3 VBIOS release request (no acknowledge known); bit 7 error, read and clear `0x611848`; bit 8 awaken: `0x611858` (window bits) and `0x61185c` (bit 0 core) written back |

An exception is reported from `0x611020 + chid*12` (method bits 11:0 * 4, type bits 14:12), `0x611024` data and `0x611028` code
(chid <= 32); acknowledge by writing `0x90000000` to `0x611020 + chid*12`.

TU102 and later under GSP-RM, the host handles only vblank: status at `0x611c00 + h*4` bit 1, acknowledged by writing 2 to
`0x611800 + h*4`; enable is `0x611d80 + h*4` bit 1 (after writing 2 to `0x611800 + h*4`), on GB202 `0x611ef0 + h*4` bit 1. GB202
additionally needs `0x611f34` = 1 after each interrupt to re-arm (5.7). Everything else (supervisor, exceptions) is GSP-RM's.

Enable values are in 7.4 step 9; fini writes `0x611db0` = 0.

### 14.5 GPIO and AUX

GPIO edge and AUX plug/unplug/IRQ interrupts are separate interrupt sources that share PMC bit 21 (`0x00200000`) on NV50 to TU10x,
and the same bit in interrupt-tree leaf 4 on GA10x and later when the host drives them (see [MemoryAndFifo.md](MemoryAndFifo.md));
the Linux driver lists no interrupt bit for them before NV50. Read the
status register, AND with the enable, write the status back, then handle each line or channel (12.11.4, 12.13.1).

## 15. Power management

- **DPMS**: NV04 as in 12.1.6. NV50+: on DPMS off, detach the head (core commit with the head disabled) and power down the OR: DAC
  power register with all of hsync, vsync, data and power-down bits set (12.5), SOR power off (12.6.1), DP link off (12.7.5) and the
  backlight off (12.12). eDP panels also drop panel power through the VBIOS scripts.
- **Suspend**: for each channel, wait idle and stop it (6.3) keeping PUT; disable display interrupts (14); NV04 saves the VGA and
  extended register state (6.2) and the VPLLs; GPIOs keep their values only while powered.
- **Resume**: re-run the engine init (7.2 to 7.4) including the RAMHT and the ctxdma objects in instance memory (which is lost if VRAM
  was not preserved), restart the channels at the saved PUT (or at 0 with a fresh push buffer), then re-run a full modeset for every
  active head (the supervisor will re-run the VBIOS scripts).
- **VBIOS handoff**: at load the VBIOS may own the display (EVO1/EVO2 `0x610024` bit 8 / control bit 3 on GV100+). The init sequences
  in section 7 take ownership; before that the driver must not touch the channels. The state the VBIOS lit can be read back (12.3.6).
- **Clock gating** of the display engine is not controlled by the display driver on these chips.

## 16. Errata and quirks

| Item | Chips | Workaround |
|---|---|---|
| Owner change ignored | NV11 | After writing CR44, write CR2E (dummy) and read back; repeat until the head owner sticks (6.1) |
| Random VPLL on an unused head | NV11 | The VPLL of an unused head can power up far outside the VBIOS limits, and reading the palette then hangs the chip. Before touching the palette, read the VPLL; if M1, N1 or log2P is outside the VBIOS limits, program M1 = max M, N1 = min N, log2P = max usable P |
| TMDS registers need FPCLK | Before GeForce4 (NV17) | PRAMDAC TMDS registers of head 0 are only accessible with FPCLK powered: clear FP_DEBUG_0 bit 28 before the access (NV11 locks up otherwise) |
| CR53/CR54 lockup | NV17 and NV18 (GeForce4-class display before Kelvin) | Writing CR53 or CR54 outside vertical retrace locks the chip: wait (650 ms max) for input status 1 bit 3 to become set, then clear, then write CR42, CR53, CR54. NV11 and NV20 do not have registers past CR52 |
| Underflow reporting left on | GK104 | Production VBIOSes may leave it on, flooding interrupts: clear bits 0 and 8 and set bit 4 of `0x616308 + h*0x800` (mask `0x111` = `0x010`) at init (applies to GF119+ engines) |
| TMDS link clock | G94, G96, G98 | Stage 2/3 workaround sequence 12.6.3 |
| Push buffer tail | All EVO classes (before GV100) | A hardware bug makes the last 12 dwords of the 4 KiB push buffer unusable: treat the buffer as 12 dwords shorter, so the wrap (JUMP to 0) happens before them (6.4) |
| 40-bit push buffer addresses | Pascal (GP10x) | The GPU accepts 47-bit physical addresses but parts of its EVO only 40: place push buffers in VRAM (Linux does so by default on Pascal only) or below 2^40 in system memory |
| Cursor in small pages | Kepler (and possibly others) | Cursor surfaces must be in 4 KiB pages |
| Cursor INVALID_STATE | EVO | Leaving the cursor enabled with an offset that is not 256-byte aligned or a surface not set raises an INVALID_STATE exception; program offset and ctxdma together with the enable |
| Lane order | MCP89 | DP lane map 3, 2, 1, 0 (12.7.1) |
| eDP panel power | eDP | The panel needs PANEL_POWER on and 300 ms before AUX works (12.6.4) |
| TPS3 / TPS4 | Below GF119 / below Maxwell (chipset `0x110`) | Mask these patterns out of the sink capabilities (12.7.4 step 1) |
| VBIOS IED scripts per DP rate | GA100+ | DP script 0 is a rate table (12.7.4 step 3) |
| Supervisor without OR | All NV50+ | Skip stage work for a head with no OR attached (12.3.5) |

## 17. Kernel to user-space interface

The Linux driver exposes the hardware through the nvif object model and DRM KMS. A driver for another OS needs the same split.

- nvif display class per generation: NV04_DISP `0x0046`, NV50_DISP `0x5070`, G82 `0x8270`, GT200 `0x8370`, GT214 `0x8570`, GT206
  `0x8870`, GF110 `0x9070`, GK104 `0x9170`, GK110 `0x9270`, GM107 `0x9470`, GM200 `0x9570`, GP100 `0x9770`, GP102 `0x9870`, GV100
  `0xc370`, TU102 `0xc570`, GA102 `0xc670`, AD102 `0xc770`, GB202 `0xca70`. Children: connectors, outputs (acquire/release an OR,
  load detect, DP train, HDMI and infoframe control, backlight, MST VCPI), heads (scanout position, vblank events) and channels
  (core, base/window, overlay, cursor, immediate) whose push buffers user space (the DRM driver) fills.
- DRM KMS: one CRTC per head, primary and overlay planes from base/overlay channels (EVO) or windows (NVDisplay), a cursor plane, and
  connectors/encoders from the DCB. Driver-specific properties: "dithering mode", "dithering depth", "underscan" (off/on/auto),
  "underscan hborder" and "underscan vborder" (0 to 128), "vibrant hue" (0 to 180) and "color vibrance" (0 to 200), plus the
  standard scaling mode, gamma LUT, degamma/CTM (NVDisplay) and audio ELD.
- The NV04 overlay exposes "colorkey", "contrast", "brightness", "hue", "saturation" and "iturbt_709" properties.
- Completion is reported to user space through the notifiers (9.4) turned into DRM vblank and flip events.

## 18. Implementation checklist

1. Identify the chip and its display generation (1.1) and classes (1.2); for GSP-RM chips, use the GSP path ([GspRm.md](GspRm.md)).
2. Parse the VBIOS DCB, connector, I2C, GPIO, IED/output and DP tables ([VideoBios.md](VideoBios.md)).
3. NV04: implement register save/restore (6.2), timing (12.1.2), PLL (12.1.4), arbitration (12.1.5), DPMS, cursor and load detect.
4. NV50+: implement engine init for the generation (7.2 to 7.4), RAMHT and ctxdma objects (6.5), channel start/stop (6.3), push
   buffer submission (6.4, 10.1) and notifier/semaphore handling (9.4).
5. Handle interrupts (14), including the supervisor in a sleeping context (12.3) with the VBIOS script lookup (12.3.4).
6. Implement output control: OR selection (12.4), DAC (12.5), SOR TMDS/LVDS (12.6), DP with AUX and link training (12.7, 12.11),
   HDMI infoframes and audio (12.8, 12.9), I2C (12.10), GPIO/HPD (12.13) and backlight (12.12).
7. Implement head programming (12.2) and plane programming (10.4) with update/interlock rules (10.2, 10.3).
8. Take over the VBIOS display without blanking (12.3.6), and support suspend/resume (15).
9. Test on each generation with analog, TMDS, HDMI with audio, DP SST/MST and eDP; check underscan, dithering and gamma.

## 19. Open gaps

Items marked "(unverified)" in this document, and areas it does not cover:

- Meaning of `0x610078` and `0x64000c` in the init sequences.
- NV04 third I2C port at CR50/CR51 only known from the DCB.
- Whether NV50 fini must also clear the interrupt enable registers.
- NV17 load-detect per-channel bit assignment in TEST_CONTROL bits 28:26.
- Field breakdown of the HEAD_SET_CONTROL constant `0x31ec6000` (the 907d header defines only bit 0).
- Meaning of CHAN_CTRL bit 12 set when an EVO non-core channel stops (6.3).
- G94 TMDS workaround: meaning of `0x614300` bits 17:16, of bits 25:24 and of the `0xe840` bit; meaning of the `0x1f000000` bits in
  the G84 to GF116 HDMI control value.
- GF100 ctxdma flags5 field set to 2 for non-VM ctxdmas (6.5).
- GM200 output routing register indexing (by DCB output or by SOR) and its readback location.
- The DP watermark formula (12.7.6 step 7), which the source itself calls approximate; the SST watermark "increased" trigger and
  limit semantics (12.7.7).
- ANX9805 training status register.
- NV50 GPIO reset bits written to `0xe100`/`0xe28c` (bit layout known, meaning not).
- NV04 cursor address bit layout in CR2F/CR30/CR31 (12.1.7) beyond what the register table states.
- No class headers exist in the source for the cursor and window-immediate classes after c37a/c37b (c57a/c57b, c67a/c67b, ca7a/ca7b);
  `clc97b.h` holds only the push header format (10.1). The Linux driver uses the c37a/c37b method offsets for all of them.
- Not covered in detail: the GSP-RM display path (RPCs and the GSP-owned supervisor; see [GspRm.md](GspRm.md)), PIOR-connected TV
  encoders and the NV04/NV17 TV encoders (tvnv04/tvnv17), CRC capture, the full ca7d/c67e method set (see the companion file), the
  writeback channel, display stream compression, HDMI FRL, and VRR.
- Mesa has no display code; everything here comes from the Linux nouveau driver and the NVIDIA open class headers in it. Nothing in
  this document has been tested on hardware.
