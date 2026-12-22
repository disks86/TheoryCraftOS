# Intel Gen11 (Ice Lake, Elkhart Lake, Jasper Lake): blitter (BCS) programming

Companion to [Gen11IceLake.md](Gen11IceLake.md), section 11.8. Mesa's genxml has no XY_* commands for Gen11, so this file is
assembled from:

- Intel PRM "Ice Lake Volume 10: Copy Engine" (IHD-OS-ICLLP-Vol 10-1.20, January 2020): engine rules, coordinate and pitch
  limits, the state saved in the context. Cited as **ICL Vol 10**.
- Intel PRM "Ice Lake Volume 2c: Command Reference: Registers" (IHD-OS-ICLLP-Vol 2c-1.20): BCS_SWCTRL, BCS MMIO range. Cited as
  **ICL Vol 2c**.
- Intel PRM "Skylake Volume 2a: Command Reference: Instructions" (IHD-OS-SKL-Vol 2a-05.16): bit layouts of the XY_* commands. The
  Ice Lake command reference (Vol 2a) was not readable here (file too large for the tools); ICL Vol 10 lists the same BR register set
  and the same command set as Skylake, and the Linux GVT command parser (`gvt/cmd_parser.c`) lists the same opcodes for every
  generation it supports, so the Skylake layouts are taken to apply. Cited as **SKL Vol 2a**.
- Intel PRM "Lakefield Volume 2a: Command Reference: Instructions" (IHD-OS-LKF-Vol 2a-5.21, May 2021). Lakefield carries the same
  Gen11 graphics IP as Ice Lake, so this is the Gen11 edition of the command reference; it is used where it differs from or adds to
  SKL Vol 2a (XY_FAST_COPY_BLT, XY_FULL_MONO_PATTERN_BLT, XY_MONO_PAT_FIXED_BLT). Cited as **LKF Vol 2a**.
- Intel "965 Express Chipset Family PRM, Volume 1: Graphics Core" (January 2008), section 14.10.1 BR00: the only published value
  table for the chroma-key transparency range mode (section 5.3). Cited as **965 Vol 1**.
- Linux `gt/intel_gpu_commands.h`, `gt/intel_migrate.c`, `gem/selftests/i915_gem_client_blt.c`, `gt/intel_workarounds.c`.
- igt-gpu-tools `lib/intel_cmds_info.c` and `lib/intel_blt.c`; mesa-amber `src/mesa/drivers/dri/i965/brw_blit.c`
  (the classic i965 driver, which used the blitter on this generation); xf86-video-intel `src/sna/kgem_debug.c`.

## 1. Engine facts

| Item | Value | Source |
|---|---|---|
| MMIO range claimed by the BCS | `0x22000`-`0x224FF` | ICL Vol 10 |
| Engine base | `0x22000`; per-engine registers at base + offset (main document 5.2) | ICL Vol 2c |
| Non-privileged registers a batch may access | BCS_GPR (`0x22600`-), BCS_SWCTRL | ICL Vol 10 |
| Context image size register | BCS_CXT_SIZE `0x221A8` | ICL Vol 2c |
| Maximum scan line | 32768 bytes | ICL Vol 10 |
| Maximum height | 65536 lines | ICL Vol 10 |
| Raster operations | all 256 | ICL Vol 10 |
| Patterns | 8x8 pixels; 8/16/32 bpp colour patterns aligned to 64/128/256 bytes; mono pattern in the command (BR20/BR21) | ICL Vol 10 |
| Immediate data | mono source at most 128 bytes; colour pattern at most 256 bytes | ICL Vol 10 |
| Mono source and pattern base addresses | cache-line aligned | ICL Vol 10 |
| Coordinates | X1/Y1 inclusive, X2/Y2 exclusive; 16-bit signed; only destination coordinates may be negative (they are clipped) | ICL Vol 10, SKL Vol 2a |
| Overlap | XY_* copies handle overlapping source and destination themselves: equal base addresses with source X1 < destination X1 walk right to left, source Y1 < destination Y1 walk bottom to top | ICL Vol 10, SKL Vol 2a |
| Cacheable memory | only linear surfaces may be mapped cacheable; cacheable-to-cacheable transfers are not supported; patterns and mono sources must not be cacheable; cacheable writes do not snoop the CPU cache | ICL Vol 10 |
| Coherency with 3D | colour sources and destinations go through the render cache, patterns and mono sources through the texture cache; flush both before a blit destination is sampled as a texture | ICL Vol 10 |
| Flush | MI_FLUSH_DW (post-sync write for completion); PIPE_CONTROL is not a blitter command | Linux, ICL Vol 10 |

State that the XY_SETUP_* commands load and that the following XY_PIXEL_BLT, XY_SCANLINES_BLT, XY_TEXT_BLT and
XY_TEXT_IMMEDIATE_BLT use (negative pitch not allowed for pixel and text commands), saved and restored in the logical context
(ICL Vol 10): BR01 (solid-pattern select, clip enable, mono source and pattern transparency, colour depth, raster operation,
destination pitch, 32-bpp channel mask), BR05 background colour, BR06 foreground colour, BR07 pattern base address, BR09 destination
base address, BR20/BR21 the two dwords of a mono pattern, BR24/BR25 the clip rectangle. Every other BR register is internal and not
readable.

## 2. BCS_SWCTRL (`0x22200`, masked, context saved)

ICL Vol 2c. Write with the mask in bits 31:16 (`(bit << 16) | value`).

| Bit | Meaning |
|---|---|
| 0 | Source is Tile-Y (rather than Tile-X) when the command says "source tiled" |
| 1 | Destination is Tile-Y when the command says "destination tiled" |
| 2 | Do not invalidate the blitter cache on a BCS flush (XY_FAST_COPY_BLT only) |
| 3 | Shrink the blitter cache from 128 to 16 cache lines (XY_FAST_COPY_BLT only) |

Bits 0 and 1 do not affect XY_FAST_COPY_BLT, which carries tiling in the command. The engine must be idle when bits 0/1 change:
emit MI_FLUSH_DW, then MI_LOAD_REGISTER_IMM, then the blit (ICL Vol 2c; mesa-amber `brw_blit.c` does the same, flushing before and
after). mesa-amber notes that the register lives in the engine's power context, not in the per-client logical context, so a driver
that changes it must restore it before every blit rather than relying on the context switch; ICL Vol 2c marks it context saved.
Mainline Linux only sets it from the blit self-test.

## 3. Command header

All blitter commands: bits 31:29 = 2 (2D client), bits 28:22 opcode, bits 7:0 DWord Length = total dwords - 2. On Gen8 and later
every graphics address is 48 bits and takes two dwords, so each command is one dword longer per address than on Gen7 and earlier
(xf86-video-intel `kgem_debug.c` lists the older lengths).

| Command | Opcode | DWord Length field (Gen8+) | Total dwords | Notes |
|---|---|---|---|---|
| XY_SETUP_BLT | `0x01` | 8 | 10 | Loads BR01, clip, destination, colours, pattern address |
| XY_SETUP_CLIP_BLT | `0x03` | 1 | 3 | Clip rectangle only |
| XY_SETUP_MONO_PATTERN_SL_BLT | `0x11` | 8 | 10 | As XY_SETUP_BLT with a mono pattern |
| XY_PIXEL_BLT | `0x24` | 0 | 2 | One pixel at the given position, setup state |
| XY_SCANLINES_BLT | `0x25` | 1 | 3 | One span, setup state |
| XY_TEXT_BLT | `0x26` | 3 | 5 | Mono glyph from memory |
| XY_TEXT_IMMEDIATE_BLT | `0x31` | 1 + n | 3 + n | n immediate dwords; n must be even or the engine hangs |
| XY_COLOR_BLT | `0x50` | 5 | 7 | Solid fill |
| XY_PAT_BLT | `0x51` | 6 | 8 | Colour pattern fill |
| XY_MONO_PAT_BLT | `0x52` | 8 | 10 | Mono pattern fill |
| XY_SRC_COPY_BLT | `0x53` | 8 | 10 | Colour copy with ROP |
| XY_MONO_SRC_COPY_BLT | `0x54` | 8 | 10 | Mono source expansion |
| XY_FULL_BLT | `0x55` | 0x0A | 12 | Source + pattern + destination ROP |
| XY_FULL_MONO_SRC_BLT | `0x56` | 0x0A | 12 | |
| XY_FULL_MONO_PATTERN_BLT | `0x57` | 0x0C | 14 | Colour source, mono pattern (section 5.7; LKF Vol 2a) |
| XY_FULL_MONO_PATTERN_MONO_SRC_BLT | `0x58` | 0x0C | 14 | |
| XY_MONO_PAT_FIXED_BLT | `0x59` | 6 | 8 | One of ten built-in mono patterns (section 5.8; LKF Vol 2a) |
| XY_MONO_SRC_COPY_IMMEDIATE_BLT | `0x71` | 6 + n | 8 + n | |
| XY_PAT_BLT_IMMEDIATE | `0x72` | 4 + n | 6 + n | |
| XY_SRC_COPY_CHROMA_BLT | `0x73` | 0x0A | 12 | Chroma-keyed copy |
| XY_FULL_IMMEDIATE_PATTERN_BLT | `0x74` | 8 + n | 10 + n | |
| XY_FULL_MONO_SRC_IMMEDIATE_PATTERN_BLT | `0x75` | 8 + n | 10 + n | |
| XY_PAT_CHROMA_BLT | `0x76` | 8 | 10 | |
| XY_PAT_CHROMA_BLT_IMMEDIATE | `0x77` | 6 + n | 8 + n | |
| XY_FAST_COPY_BLT | `0x42` | 8 | 10 | Gen9+ fast copy, no ROP |

Opcodes from SKL Vol 2a and Linux `gvt/cmd_parser.c` (they agree). Lengths from SKL Vol 2a, and for 0x57 and 0x59 from LKF Vol 2a;
the immediate forms add n dwords of immediate data. No open driver emits 0x57 or 0x59.

## 4. Common DW1 (BR13 / BR01)

For every XY_* command except XY_FAST_COPY_BLT (SKL Vol 2a):

| Bits | Field |
|---|---|
| 31 | Solid pattern select (setup and pattern commands); reserved elsewhere |
| 30 | Clipping enable |
| 29 | Mono source transparency mode (1: background pixels not written) |
| 28 | Mono pattern transparency mode |
| 25:24 | Colour depth: 0 8-bit, 1 16-bit 565, 2 16-bit 1555, 3 32-bit |
| 23:16 | Raster operation (`0xCC` source copy, `0xF0` pattern copy, `0x5A` pattern XOR destination, ...) |
| 15:0 | Destination pitch, signed: bytes for linear surfaces; dwords for tiled ones, up to 32K dwords (128 KiB); the pitch of a tiled surface is a whole number of tiles, 512 bytes for Tile-X and 128 bytes for Tile-Y |

DW0 of the copy commands (XY_SRC_COPY_BLT, XY_SRC_COPY_CHROMA_BLT and the MONO/FULL commands that read a source): bits 21:20 the
32-bpp write mask (bit 21 alpha, bit 20 RGB; used only at 32 bpp; the drivers set both), bit 15 source tiled,
bit 11 destination tiled. Whether "tiled" means X or Y comes from BCS_SWCTRL.

## 5. Command layouts used by drivers

### 5.1 XY_COLOR_BLT (7 dwords)

| DW | Contents |
|---|---|
| 0 | header, bits 21:20 write mask, bit 11 destination tiled, length 5 |
| 1 | BR13 (section 4) |
| 2 | destination Y1 << 16 \| X1 |
| 3 | destination Y2 << 16 \| X2 (exclusive) |
| 4-5 | destination address, bits 47:0 (tiled: 4 KiB aligned; linear: 64-byte aligned) |
| 6 | fill colour |

### 5.2 XY_SRC_COPY_BLT (10 dwords)

| DW | Contents |
|---|---|
| 0 | header, write mask, bit 15 source tiled, bit 11 destination tiled, length 8 |
| 1 | BR13 |
| 2 | destination Y1 << 16 \| X1 |
| 3 | destination Y2 << 16 \| X2 |
| 4-5 | destination address |
| 6 | source Y1 << 16 \| X1 |
| 7 | source pitch (bits 15:0, signed; same units as the destination pitch) |
| 8-9 | source address |

The ROP must use the source and no pattern.

### 5.3 XY_SRC_COPY_CHROMA_BLT (12 dwords)

As XY_SRC_COPY_BLT (DW0 length 0x0A, DW1 bits 29:26 reserved, so no transparency bits there), plus DW0 bits 19:17 "transparency
range mode", DW10 (BR18) the low transparency colour (a pixel component >= this value matches) and DW11 (BR19) the high transparency
colour (<= this value). SKL Vol 2a and LKF Vol 2a name the field without a value table, and no open driver uses the command.

The only published encoding is for the same field of the Gen4 blitter (965 Vol 1, BR00, where the internal register holds it in
bits 10:8). The colour is compared component by component and the results ANDed:

| Value | Compared with | Components | The destination pixel is written when |
|---|---|---|---|
| `xx0` | (no keying) | | always (normal operation) |
| `001` | source pixel | R, G, B | the source pixel is outside the range |
| `011` | source pixel | A, R, G, B | the source pixel is outside the range |
| `101` | destination pixel | A, R, G, B | the destination pixel is inside the range |
| `111` | destination pixel | R, G, B | the destination pixel is inside the range |

That this table still holds on Gen11 is an assumption (the Gen11 manuals keep the field name, position and BR18/BR19 meaning but
print no values); it is listed for a hardware check in the main document. For XY_PAT_CHROMA_BLT (0x76) the 965 manual allows only
the destination modes, since that command has no source.

### 5.4 XY_SETUP_BLT (10 dwords) and XY_SETUP_MONO_PATTERN_SL_BLT (10 dwords)

| DW | XY_SETUP_BLT | XY_SETUP_MONO_PATTERN_SL_BLT |
|---|---|---|
| 1 | BR01 (section 4) | BR01 |
| 2 | clip Y1 << 16 \| X1 (15-bit positive) | clip Y1/X1 |
| 3 | clip Y2 << 16 \| X2 | clip Y2/X2 |
| 4-5 | destination address | destination address |
| 6 | background colour | background colour |
| 7 | foreground colour | foreground colour |
| 8-9 | colour pattern address (64-byte aligned) | mono pattern, 64 bits (BR20, BR21) |

mesa-amber emits XY_SETUP_BLT as 10 dwords on Gen8+.

### 5.5 XY_TEXT_BLT and XY_TEXT_IMMEDIATE_BLT

XY_TEXT_BLT: DW0 bit 16 selects byte-packed (each glyph row starts on a byte) versus bit-packed source data; DW1 destination
Y1/X1; DW2 Y2/X2; DW3-4 the mono source address (64-byte aligned). XY_TEXT_IMMEDIATE_BLT carries the bits inline after DW2; the
immediate dword count must be even (pad with a zero dword). Both use the setup state (BR01, colours, destination, clip).

### 5.6 XY_FAST_COPY_BLT (10 dwords)

| DW | Bits | Field |
|---|---|---|
| 0 | 21:20 | Source tiling: 0 linear, 1 Tile-X, 2 Tile-Y (legacy Y or Yf, see DW1 bit 31), 3 64 KiB tile (Ys) |
| 0 | 19:15 | Reserved, must be zero on Gen11 (LKF Vol 2a). SKL Vol 2a defines source horizontal (19:17) and vertical (16:15) alignment fields for Ys/Yf mip tails here; the Gen11 manual drops them |
| 0 | 14:13 | Destination tiling, same encoding |
| 0 | 12:8 | Reserved, must be zero on Gen11 (LKF Vol 2a; SKL Vol 2a: destination horizontal and vertical alignment) |
| 0 | 7:0 | Length 8 |
| 1 | 31 | Source Tile-Y type: 0 legacy Tile-Y, 1 Tile-Yf |
| 1 | 30 | Destination Tile-Y type |
| 1 | 26:24 | Colour depth: 0 8 bpp, 1 16 bpp, 2 reserved, 3 32 bpp, 4 64 bpp, 5 128 bpp (64 and 128 bpp only with 64 KiB tiling per SKL Vol 2a and LKF Vol 2a; igt uses them for linear and Tile-Y as well) |
| 1 | 15:0 | Destination pitch (positive only) |
| 2 | | Destination Y1 << 16 \| X1 |
| 3 | | Destination Y2 << 16 \| X2 |
| 4-5 | | Destination address (64-byte aligned) |
| 6 | | Source Y1 << 16 \| X1 |
| 7 | 15:0 | Source pitch (positive) |
| 8-9 | | Source address (64-byte aligned) |

The tiling values must not change between fast copies without a flush in between (LKF Vol 2a). Rules (SKL Vol 2a, which LKF Vol 2a
repeats, unless noted):

- Pitch: linear in bytes, a multiple of 16 for linear-to-linear copies and of 64 when one side is tiled; tiled in dwords.
- The first pixel of each row must lie on a 16-byte boundary.
- No raster operation, no clipping, no overlap between source and destination.
- The hardware inserts a flush when the engine switches between legacy XY_* blits and fast copies. Two fast copies that write the
  same destination need an MI_FLUSH_DW between them.
- Tile-X with fast copy: igt's `intel_cmds_info.c` gen11 table lists linear, Tile-Y, Yf and 64 KiB tiling for XY_FAST_COPY_BLT and
  no Tile-X; Linux's blit self-test treats Tile-X as supported before Gen12; SKL Vol 2a and the Gen11 LKF Vol 2a both give Tile-X
  an encoding (value 1, "legacy Tile-X"). Mainline
  (`intel_migrate.c`) copies only linear buffers, so it does not decide the question. This remains open in the main document.
- Wa_1209644611 (Linux `gt/intel_migrate.c`, `wa_1209644611_applies`): on Gen11 avoid fast copy when the height is at most 8 rows and height mod 4 is 3;
  use XY_SRC_COPY_BLT for those.
- BLIT_CCTL (engine base + `0x204`, source MOCS bits 6:0, destination MOCS bits 14:8, each written as `index << 1`) is not in ICL
  Vol 2c and Linux programs it in the default context only from Gen12 on (`gen12_ctx_gt_mocs_init`, `intel_workarounds.c`). The
  blit self-test writes it on every generation before fast copies, which has no effect on Gen11 if the register is absent. Treat
  BLIT_CCTL as not present on Gen11; which MOCS entry Gen11 fast copies use is not stated in any source read (main document, Open
  gaps).

### 5.7 XY_FULL_MONO_PATTERN_BLT (opcode 0x57, 14 dwords)

LKF Vol 2a. Source, monochrome pattern and destination in one raster operation; the source has the destination's depth. Source
and destination may overlap (the engine picks the walk direction as for XY_SRC_COPY_BLT). Solid pattern select together with mono
pattern transparency draws nothing.

| DW | Bits | Field |
|---|---|---|
| 0 | 31:29, 28:22 | client 2, opcode `0x57` |
| 0 | 21:20 | 32-bpp write mask (bit 21 alpha, bit 20 RGB) |
| 0 | 15 | source tiled (X or Y by BCS_SWCTRL) |
| 0 | 14:12 | pattern horizontal seed: pattern pixel used for destination X = 0 (pixel = (X + seed) mod 8) |
| 0 | 11 | destination tiled |
| 0 | 10:8 | pattern vertical seed: pattern row used for destination Y = 0 |
| 0 | 7:0 | length `0x0C` |
| 1 | 31 | solid pattern select |
| 1 | 30 | clipping enable |
| 1 | 28:27 | transparency mode, printed as "mono source transparency mode" although the command has no mono source (0 use the background colour, 1 transparent) |
| 1 | 25:24, 23:16, 15:0 | colour depth, raster operation, destination pitch (section 4) |
| 2, 3 | | destination Y1/X1, Y2/X2 (signed 16-bit) |
| 4-5 | | destination address |
| 6 | 15:0 | source pitch (signed; bits 31:16 must be zero) |
| 7 | | source Y1/X1 |
| 8-9 | | source address |
| 10 | | pattern background colour (BR16; 8, 16 or 32 bits used by depth) |
| 11 | | pattern foreground colour (BR17) |
| 12, 13 | | pattern data, low and high dword (BR20, BR21) |

Note that the source pitch comes before the source coordinates here, unlike XY_SRC_COPY_BLT.

### 5.8 XY_MONO_PAT_FIXED_BLT (opcode 0x59, 8 dwords)

LKF Vol 2a. Pattern fill with one of the engine's built-in 8x8 mono patterns instead of 64 bits of pattern data (two dwords
shorter than XY_MONO_PAT_BLT); no source.

| DW | Bits | Field |
|---|---|---|
| 0 | 21:20 | 32-bpp write mask |
| 0 | 18:15 | fixed pattern: 0 horizontal hatch, 1 vertical hatch, 2 forward diagonal, 3 backward diagonal, 4 cross, 5 diagonal cross, 8 screen door, 9 wide screen door, 10 walking one, 11 walking zero; 6, 7 and 12-15 reserved |
| 0 | 14:12 | pattern horizontal seed |
| 0 | 11 | destination tiled |
| 0 | 10:8 | pattern vertical seed |
| 0 | 7:0 | length 6 |
| 1 | 30 | clipping enable |
| 1 | 28 | mono pattern transparency (0 background colour, 1 transparent) |
| 1 | 25:24, 23:16, 15:0 | colour depth, raster operation, destination pitch |
| 2, 3 | | destination Y1/X1, Y2/X2 |
| 4-5 | | destination address |
| 6 | | pattern background colour (BR16) |
| 7 | | pattern foreground colour (BR17) |

The bit patterns behind the ten names are not printed in any manual read; they are the hardware's own, and a driver that needs a
specific pattern can use XY_MONO_PAT_BLT with explicit pattern data instead.

## 6. Driver limits used in practice

From mesa-amber `brw_blit.c` (the i965 driver that drove this blitter):

- Pitches must fit the signed 16-bit field: the blitter path is refused when the pitch value is 32768 or more (bytes for linear, dwords for tiled).
- Tiled surface base addresses 4 KiB aligned; linear ones 64-byte aligned on Gen8+; pitches a multiple of 4.
- Copies whose coordinates would overflow the signed 16-bit fields are split into chunks of at most 16384 pixels per side, so that the tile-relative start plus the chunk still fits.
- BCS_SWCTRL is reprogrammed around each blit that uses Tile-Y, with MI_FLUSH_DW before and after.

From igt `intel_blt.c`: the same fast-copy tiling and depth encodings as section 5.6 (it calls tiling value 2 "Y, Yf or Tile-4",
depending on generation).
