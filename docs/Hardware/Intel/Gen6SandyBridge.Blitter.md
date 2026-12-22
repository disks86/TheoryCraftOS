# Intel Gen6 Sandy Bridge: blitter engine commands

Companion to [Gen6SandyBridge.md](Gen6SandyBridge.md), section 13.3. It lists every 2D command of the blitter ring (BCS) with its
dword layout, the fields they share, the rules for overlapping copies and tiled surfaces, and how Y tiling is selected.

Sources:

- Intel, "Intel OpenSource HD Graphics Programmer's Reference Manual (PRM) for the 2011 Intel Core Processor Family" (May 2011),
  Volume 1 Part 5 "Blitter Engine": chapter 1 (BLT engine: sections 1.2 to 1.10, commands and field definitions) and chapter 2
  (blitter command streamer). Abbreviated "PRM Vol. 1 Part 5" below.
- xf86-video-intel (the X.Org Intel driver), `src/sna/kgem.c` (Y-tiling select on the blitter, overlap fix-up), `src/sna/sna_blt.c`,
  `src/sna/gen6_render.c` and `src/sna/sna_reg.h` (opcodes as a production driver emits them on this generation).
- Linux `drivers/gpu/drm/i915/gt/intel_gt_regs.h` (BCS_SWCTRL), `gem/selftests/i915_gem_client_blt.c`.

## 1. Command format

Every 2D command has command type 2 in bits 31:29 and a 7-bit opcode in bits 28:22. The other fields of dword 0 (called BR00 in the
PRM, the blitter's internal register names) are shared:

| Bits | Field | Used by |
|------|-------|---------|
| 21 | write the alpha byte (bits 31:24) of 32-bit pixels | commands that write colour |
| 20 | write the RGB bytes (bits 23:0) of 32-bit pixels | same. For 8- and 16-bit pixels only bit 20 matters |
| 19:17 | monochrome source: bit position of the first pixel within the first byte of each scan line | mono-source commands |
| 19:17 | transparency range mode (chroma key), see below | the CHROMA commands |
| 18:15 | fixed pattern number | XY_MONO_PAT_FIXED_BLT |
| 16 | text: 0 bit packed, 1 byte packed | XY_TEXT_BLT, XY_TEXT_IMMEDIATE_BLT |
| 15 | source is tiled | commands with a colour source |
| 14:12 | pattern horizontal seed: the pattern column that corresponds to destination X = 0 | pattern commands |
| 11 | destination is tiled | every XY command (never the non-XY COLOR_BLT and SRC_COPY_BLT, which are linear only) |
| 10:8 | pattern vertical seed: the pattern row that corresponds to destination Y = 0 | pattern commands |
| 7:0 | dword count - 2 (4:0 in the two non-XY commands) | all |

The tiled bits mean X tiling unless the Y-tiling select of section 4 is set for that operand: on Sandy Bridge the blitter handles
both X and Y tiling (PRM Vol. 1 Part 5, BR00 bit 11).

## 2. Command list

`XY` commands take X/Y coordinates; the others take a byte address and a byte width. "Setup" state (section 3.2) is used by the
commands marked S. Header = dword 0 with the length filled in and all option bits clear.

| Command | Opcode | Header | Dwords | Dword layout after the header |
|---------|--------|--------|--------|-------------------------------|
| COLOR_BLT | 0x40 | 0x50000003 | 5 | BR13, BR14 (height << 16 / width in bytes), BR09 destination address, BR16 colour |
| SRC_COPY_BLT | 0x43 | 0x50C00004 | 6 | BR13 (bit 30 = right-to-left), BR14, BR09, BR11 source pitch, BR12 source address |
| XY_SETUP_BLT | 0x01 | 0x40400006 | 8 | BR01, BR24 clip top-left, BR25 clip bottom-right, BR09 destination base, BR05 background, BR06 foreground, BR07 pattern address |
| XY_SETUP_CLIP_BLT | 0x03 | 0x40C00001 | 3 | BR24, BR25 |
| XY_SETUP_MONO_PATTERN_SL_BLT | 0x11 | 0x44400007 | 9 | BR01, BR24, BR25, BR09, BR05, BR06, BR20 and BR21 (the 8x8 mono pattern) |
| XY_PIXEL_BLT (S) | 0x24 | 0x49000000 | 2 | BR22 the pixel (y << 16 / x) |
| XY_SCANLINES_BLT (S) | 0x25 | 0x49400001 | 3 | BR22 start, BR23 end of one scan line |
| XY_TEXT_BLT (S) | 0x26 | 0x49800002 | 4 | BR22, BR23, BR12 source address |
| XY_TEXT_IMMEDIATE_BLT (S) | 0x31 | 0x4C400001 + n | 3 + n | BR22, BR23, then n dwords of glyph bits; n must be even |
| XY_COLOR_BLT | 0x50 | 0x54000004 | 6 | BR13, BR22 top-left, BR23 bottom-right, BR09, BR16 colour |
| XY_PAT_BLT | 0x51 | 0x54400004 | 6 | BR13, BR22, BR23, BR09, BR15 colour pattern address |
| XY_MONO_PAT_BLT | 0x52 | 0x54800007 | 9 | BR13, BR22, BR23, BR09, BR16 background, BR17 foreground, BR20, BR21 |
| XY_SRC_COPY_BLT | 0x53 | 0x54C00006 | 8 | BR13, BR22, BR23, BR09, BR26 source top-left, BR11 source pitch, BR12 source base |
| XY_MONO_SRC_COPY_BLT | 0x54 | 0x55000006 | 8 | BR13, BR22, BR23, BR09, BR12 source address, BR18 background, BR19 foreground |
| XY_FULL_BLT | 0x55 | 0x55400007 | 9 | BR13, BR22, BR23, BR09, BR11, BR26, BR12, BR15 |
| XY_FULL_MONO_SRC_BLT | 0x56 | 0x55800007 | 9 | BR13, BR22, BR23, BR09, BR12, BR18, BR19, BR15 |
| XY_FULL_MONO_PATTERN_BLT | 0x57 | 0x55C0000A | 12 | BR13, BR22, BR23, BR09, BR11, BR26, BR12, BR16, BR17, BR20, BR21 |
| XY_FULL_MONO_PATTERN_MONO_SRC_BLT | 0x58 | 0x5600000A | 12 | BR13, BR22, BR23, BR09, BR12, BR18, BR19, BR16, BR17, BR20, BR21 |
| XY_MONO_PAT_FIXED_BLT | 0x59 | 0x56400005 | 7 | BR13, BR22, BR23, BR09, BR16, BR17 |
| XY_MONO_SRC_COPY_IMMEDIATE_BLT | 0x71 | 0x5C400005 + n | 7 + n | BR13, BR22, BR23, BR09, BR18, BR19, then n dwords of source bits (whole quadwords: n even) |
| XY_PAT_BLT_IMMEDIATE | 0x72 | 0x5C800003 + n | 5 + n | BR13, BR22, BR23, BR09, then the colour pattern (16, 32 or 64 dwords for 8, 16, 32 bpp) |
| XY_SRC_COPY_CHROMA_BLT | 0x73 | 0x5CC00008 | 10 | as XY_SRC_COPY_BLT, then BR18 key low, BR19 key high |
| XY_FULL_IMMEDIATE_PATTERN_BLT | 0x74 | 0x5D000006 + n | 8 + n | BR13, BR22, BR23, BR09, BR11, BR26, BR12, then the colour pattern |
| XY_FULL_MONO_SRC_IMMEDIATE_PATTERN_BLT | 0x75 | 0x5D400006 + n | 8 + n | BR13, BR22, BR23, BR09, BR12, BR18, BR19, then the colour pattern |
| XY_PAT_CHROMA_BLT | 0x76 | 0x5D800006 | 8 | BR13, BR22, BR23, BR09, BR15, BR18 key low, BR19 key high |
| XY_PAT_CHROMA_BLT_IMMEDIATE | 0x77 | 0x5DC00005 + n | 7 + n | BR13, BR22, BR23, BR09, BR18, BR19, then the colour pattern |

Source: PRM Vol. 1 Part 5, sections 1.8 and 1.9. The opcodes agree with Linux `gt/intel_gpu_commands.h` and xf86-video-intel
`src/sna/sna_reg.h`.

## 3. Fields

### 3.1 Dword fields

| Name | Bits | Meaning |
|------|------|---------|
| BR13 / BR01 | 31 | solid pattern select (mono-pattern commands): skip reading the pattern and use the background colour as the pattern |
| | 30 | clipping enable (against BR24/BR25) |
| | 29 | mono source transparency: 1 = source 0-bits leave the destination unchanged, 0 = they use the background colour |
| | 28 | mono pattern transparency: the same for pattern bits. Must not be combined with solid pattern select (nothing is drawn) |
| | 25:24 | colour depth: 0 = 8 bpp, 1 = 16 bpp 5-6-5, 2 = 16 bpp 1-5-5-5, 3 = 32 bpp |
| | 23:16 | raster operation (ROP3; 0xCC copy source, 0xF0 copy pattern, 0x00 / 0xFF black / white, 0x66 xor source) |
| | 15:0 | destination pitch, signed (see 3.3) |
| BR11 | 15:0 | source pitch, signed (see 3.3) |
| BR14 | 28:16 | height in scan lines (non-XY commands) |
| | 12:0 | width in bytes (non-XY commands) |
| BR22, BR26 | 31:16 / 15:0 | destination / source top-left Y and X: signed 16-bit, inclusive |
| BR23 | 31:16 / 15:0 | destination bottom-right Y and X: signed 16-bit, exclusive |
| BR24, BR25 | 30:16 / 14:0 | clip rectangle top-left (inclusive) and bottom-right (exclusive): 15-bit positive |
| BR09, BR12 | 31:0 | destination and source base addresses (position of X = 0, Y = 0; for the non-XY commands the first byte) |
| BR15, BR07 | 31:6 | colour pattern address in linear memory, aligned to the pattern size: 64, 128 or 256 bytes for 8, 16, 32 bpp |
| BR05, BR16, BR18 | 31:0 | background colours (setup, pattern, source); BR16 is also the solid fill colour. 8 bpp uses bits 7:0, 16 bpp 15:0 |
| BR06, BR17, BR19 | 31:0 | foreground colours (setup, pattern, source) |
| BR18, BR19 in CHROMA commands | 31:0 | chroma key range: low (pixel >= low) and high (pixel <= high) |
| BR20, BR21 | 31:0 | the 8x8 monochrome pattern, low and high dword |

The PRM's register descriptions give the base addresses as 29 bits (a 512 MiB graphics address space, the limit of older parts);
the 2 GiB global GTT of Sandy Bridge and the drivers' use of full 32-bit relocations suggest the limit no longer applies, but the PRM
does not say so (see the main document, section 19, "Needs a hardware test").

Transparency range mode (dword 0 bits 19:17 in the CHROMA commands; the BR00 description places the same field at bits 10:8):

| Value | Meaning |
|-------|---------|
| xx0 | off |
| 001 | source colour key: a pixel is written only when the source's R, G and B are not all within [low, high] |
| 011 | the same comparing A, R, G and B |
| 101 | destination key on A, R, G, B: written only when the destination pixel is within the range |
| 111 | destination key on R, G, B |

The pattern CHROMA commands accept only the destination modes.

### 3.2 Setup state

XY_SETUP_BLT, XY_SETUP_MONO_PATTERN_SL_BLT and XY_SETUP_CLIP_BLT load state that later commands use: XY_PIXEL_BLT,
XY_SCANLINES_BLT, XY_TEXT_BLT and XY_TEXT_IMMEDIATE_BLT take their ROP, depth, pitch, destination base, colours and pattern from it,
and every XY command with clipping enabled uses its clip rectangle. Negative pitches are not allowed with the pixel and text
commands. The setup state is part of the blitter's logical state; with one set of clip registers, a ring shared by several users
must either never enable clipping and never use the setup-dependent commands, or re-emit the setup before them.

### 3.3 Pitch and tiling

- Linear surface: pitch in bytes, signed, up to +-32 KiB. For XY commands with colour sources the source pitch must be a multiple
  of 4 bytes.
- Tiled surface (bit 11 or 15 set): pitch in dwords (bytes / 4), so up to 128 KiB. The byte pitch must be a multiple of 512 for X
  tiling and of 128 for Y tiling.
- A tiled destination or colour source base address must be 4 KiB aligned; reach a point inside the surface through the
  coordinates.
- Monochrome sources, patterns and text are always linear.
- The XY_SETUP family and XY_SETUP_CLIP_BLT carry a tiling bit too; it applies to the destination of the commands that use the setup
  state.

### 3.4 Monochrome data

- A mono source is word aligned per scan line: unused bits up to the next 16-bit boundary at the end of a line are skipped. The
  first pixel of each line is at the bit position given in dword 0 bits 19:17. Text may instead be bit packed (lines follow each
  other without padding) or byte packed (each line starts on a byte).
- Mono patterns are 8 bytes: byte n is pattern row n, and in each byte bit 7 is column 0 and bit 0 column 7. A pattern pixel is
  taken from column (destination X + horizontal seed) mod 8 and row (destination Y + vertical seed) mod 8.
- XY_MONO_PAT_FIXED_BLT patterns (dword 0 bits 18:15), as the 8 bytes rows 0 to 7:

| Value | Name | Rows 0 to 7 |
|-------|------|-------------|
| 0 | horizontal hatch | 00 00 00 FF 00 00 00 00 |
| 1 | vertical hatch | 08 08 08 08 08 08 08 08 |
| 2 | forward diagonal | 80 40 20 10 08 04 02 01 |
| 3 | backward diagonal | 01 02 04 08 10 20 40 80 |
| 4 | cross | 08 08 08 FF 08 08 08 08 |
| 5 | diagonal cross | 81 42 24 18 18 24 42 81 |
| 8 | screen door | 55 AA 55 AA 55 AA 55 AA |
| 9 | wide screen door | CC 33 CC 33 CC 33 CC 33 |
| 10 | walking one | 88 44 22 11 88 44 22 11 |
| 11 | walking zero | 77 BB DD EE 77 BB DD EE |

Values 6, 7 and 12 to 15 are reserved. (Bytes transcribed from the bit pictures of PRM Vol. 1 Part 5, section 1.9.14.)

### 3.5 Geometry

- Destination pixel address = base + Y * pitch + X * bytes per pixel; the same for the source.
- Top and left are inclusive, bottom and right exclusive. A blit whose right edge is not greater than its left edge, or whose bottom
  is not below its top, after clipping, draws nothing (the engine rejects it before any memory access).
- Negative coordinates are allowed: a negative source X or Y moves the destination start by the same amount before clipping.
- Monochrome source and text blits: at most 32,745 pixels wide.

## 4. Y tiling select

The tiled bits of dword 0 select X tiling unless the corresponding bit of BCS_SWCTRL (0x22200, a masked register: bits 31:16 are the
write mask) is set: bit 0 makes a tiled source Y-tiled, bit 1 a tiled destination. The register is part of the blitter's saved
state.

Sequence xf86-video-intel uses before a blit whose tiling differs from the current setting (`kgem_bcs_set_tiling`):

1. MI_FLUSH_DW (so that no blit in flight sees the change).
2. MI_LOAD_REGISTER_IMM: 0x22200 = (0x3 << 16) | (source is Y ? 1 : 0) | (destination is Y ? 2 : 0).

It restores both bits to 0 (X) before the batch ends, so that other users of the ring keep the default. The LRI is accepted in a
non-secure batch for this register: registers 0x22XX are not protected from MI_LOAD_REGISTER_IMM in non-secure batches (PRM Vol. 1
Part 5, section 2.1.8). Source: xf86-video-intel `src/sna/kgem.c`; Linux `gt/intel_gt_regs.h` (BCS_SWCTRL, BCS_SRC_Y bit 0,
BCS_DST_Y bit 1).

## 5. Rules

From PRM Vol. 1 Part 5 sections 1.6 and 1.7.1, and xf86-video-intel:

1. Overlap: for XY copies the engine chooses the direction itself. When source and destination base addresses are equal and the
   source X1 is less than the destination X1, it copies right to left; when the bases are equal and the source Y1 is less than the
   destination Y1, it copies bottom to top. It does not compare the rectangles. The non-XY SRC_COPY_BLT takes the X direction from
   BR13 bit 30, and a negative pitch walks upwards.
2. Linear overlapping copies are undefined when a cache line of source line Y overlaps a cache line of destination line Y - 1. To
   copy within one linear surface safely, use the same base address for source and destination and make both pitches multiples of
   64 bytes; otherwise copy in two steps through a temporary surface.
3. All reserved fields must be 0.
4. At least one command must follow an immediate blit (one carrying inline data) before the ring runs empty: add an MI_NOOP.
5. Colour sources and destinations go through the render cache; patterns and monochrome sources through the texture cache. Flush
   the caches (MI_FLUSH_DW on the blitter ring) before a blit destination is used as a texture, and invalidate texture caches on the
   render engine before sampling it.
6. Cacheable (snooped) memory may be a source or a destination, not both, and only for linear surfaces; patterns and mono sources
   cannot be in snooped memory. Snooped writes reach memory only when evicted from the render cache: flush.
7. xf86-video-intel issues an XY_SETUP_CLIP_BLT with a zero rectangle (header `0x40C00001`, then two zero dwords) after a self-copy
   (source and destination the same buffer) on this generation and later. It does not use the blitter at all on Sandy Bridge
   revisions below 8, which it calls pre-production parts with a broken blitter.
8. End a sequence of blits with MI_FLUSH_DW, with a post-sync write when the CPU or another engine waits for the result.

## 6. Blitter ring registers

The blitter ring has the per-engine block at 0x22000 (main document section 5.1). Points specific to it:

- RING_TIMESTAMP at 0x22358: the PRM states it advances every 640 ns on this engine (PRM Vol. 1 Part 5, section 2.1.8.1), against
  80 ns for the render engine's (PRM Vol. 1 Part 3). MI_FLUSH_DW's timestamp post-sync write also reports 640 ns units.
- The MI commands the blitter ring accepts: MI_ARB_CHECK, MI_BATCH_BUFFER_END, MI_BATCH_BUFFER_START, MI_FLUSH_DW,
  MI_LOAD_REGISTER_IMM, MI_NOOP, MI_REPORT_HEAD, MI_SEMAPHORE_MBOX, MI_STORE_REGISTER_MEM, MI_STORE_DATA_IMM, MI_STORE_DATA_INDEX,
  MI_SUSPEND_FLUSH, MI_UPDATE_GTT, MI_USER_INTERRUPT, MI_WAIT_FOR_EVENT, MI_DISPLAY_FLIP and the load-scan-lines messages (PRM Vol. 1
  Part 5, chapter 2.2).
