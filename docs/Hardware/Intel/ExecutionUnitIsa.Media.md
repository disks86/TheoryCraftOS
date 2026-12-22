# Intel EU media messages: media block, AVC loop-filter control data, video motion estimation

Companion of [ExecutionUnitIsa.md](ExecutionUnitIsa.md) (section 11.11). It describes the shared-function messages that the media
kernels of Gen4 to Gen9 use and that Mesa does not emit: media block read and write, the AVC in-loop deblocking ("ILDB") control
data read of G45 and Gen5, and the video motion estimation messages (VME, SFID 8) with the check-and-refinement engine messages
(CRE, SFID 13) of Haswell and later. Conventions are those of the main document: "DW n" is the n-th doubleword of a register or
message register, `a:b` an inclusive bit range, mlen and rlen the message and response lengths in registers.

## Sources

Apart from the G45 and Ironlake PRM sections in the table, no programmer's reference manual could be fetched; everything else
below comes from programs that use these messages and from the names and descriptions in Intel's open compilers and assembler. Facts carry the source beside them where it is not one of these.

| Tree and file | Used for |
|---|---|
| intel-vaapi-driver (commit fd727a4), `src/shaders/h264/ildb/ILDB_header.inc`, `AVC_ILDB.inc`, `Load_ILDB_Cntrl_Data.asm`, `Load_ILDB_Cntrl_Data_16DW.asm`, `AVC_ILDB_Child_*.asm`, `AVC_ILDB_Filter_Y_h.asm` | Media block and ILDB descriptors of Gen4, G45 and Gen5, the ILDB control-data read and its expanded layout |
| same, `src/shaders/h264/mc/header.inc` | Gen4/G45/Gen5 media block descriptors of the motion-compensation kernels |
| same, `src/shaders/vme/vme.inc`, `vme7.inc`, `vme75.inc`, `vme8.inc`, `intra_frame*.asm`, `inter_frame*.asm`, `inter_bframe*.asm`, `mpeg2_inter*.asm` and the assembled `.g6b`, `.g7b`, `.g75b`, `.g8b`, `.g9b` binaries | VME and CRE descriptors, message register roles and the fields the encoder kernels set and read, media block reads on Gen6 to Gen9 |
| same, `src/shaders/post_processing/*/*.g*b` | Media block write descriptors on Gen5 to Gen9 |
| igt-gpu-tools (commit fdd72b2), `lib/iga64_macros.h`, `lib/gpgpu_fill.c`, `lib/i915/shaders/media/media_fill_gen8.asm`, `media_vme.gxa` | Media block header with FFTID in DW4, Gen8 and Gen11 descriptors |
| intel-graphics-compiler vISA (igc-visa tree), `documentation/visa/instructions/MEDIA_LD.md`, `MEDIA_ST.md`, `VME_IME.md`, `VME_SIC.md`, `VME_FBR.md`, `VME_IDM.md` | Block size limits and register pitch, field modifiers, VME operand sizes |
| same, `visa/iga/IGALibrary/Backend/Messages/MessageDecoderHDC.cpp` | Name of descriptor bits 10:8 of the media block messages |
| Mesa `src/intel/compiler/brw/brw_eu_defines.h`, `gen/gen_enums.h`, `elk/elk_eu_defines.h`, `elk/elk_disasm.c` | Message type numbers |
| Intel cm-compiler (C for Media, MIT licence), tag 0.91, `lib/Headers/cm/include/cm/gen7_5_vme.h`, `gen8_vme.h`, `gen9_vme.h`, `gen10_vme.h`, `gen11_vme.h` | VME/CRE field accessors and message builders: the generated layout in [ExecutionUnitIsa.Vme.md](ExecutionUnitIsa.Vme.md), stream modes, IDM, the Gen10/Gen11 HEVC mode |
| G45 PRM Volume 4, section 5.10.4; Ironlake PRM (IHD-OS-022810) Volume 4 Part 1, sections 5.10.2.1.2 and 5.10.5 | Media block descriptor bits 10:8 and 15:14, header and limits on G45 and Gen5 (section 1) |
| G45 PRM Volume 4 (subsystem and cores), section 5.10.8 "AVC Loop Filter Read" | Packed loop-filter record, header, descriptor restrictions and the derivation of the expanded response (section 2) |
| intel-vaapi-driver `src/gen7_vme.c` (`gen7_vme_avc_state_setup`) | Gen7 VME state entries selected by the QP index in the descriptor |
| xf86-video-intel `xvmc/shader/mc/*_igd.g4a`, `read_*_igd.g4i` | G45 media block reads whose header DW4 holds kernel data (section 1.2) |

The binaries were decoded with a scratch script that reads the SEND instructions of the `.g*b` hex files (SFID, descriptor,
mlen, rlen, header bit); the descriptor values below are taken from that decoding and from the `#define`s of the kernels.

## 1. Media block read and write

A media block message moves a rectangle of bytes between a 2D surface (named by a binding table entry) and the GRF. The rectangle
is given in bytes horizontally and rows vertically, so the surface format only matters for the pitch and tiling of the surface.

### 1.1 Descriptors

| Generation | SFID | Message type field | Read | Write | Example descriptors |
|---|---|---|---|---|---|
| Gen4 (965) | 4 read, 5 write | read: target cache in bits 15:14 (1 render cache, 2 sampler cache), type in bits 13:12 = 2; write: type in bits 14:12 = 2 | type 2 | type 2 | 0x04106000 render cache read, 0x0410A000 sampler cache read, 0x05102000 write, 0x0511A000 write with write commit (vaapi `ILDB_header.inc`, Gen4 section) |
| G45 | as Gen4 | read type in bits 13:11 | type 4 (Mesa G45 enumeration, also "media block read") | type 2 | the same bit patterns as Gen4: 0x6000 decodes as render cache + type 4 in G45's wider field |
| Gen5 | 4 read, 5 write | as G45 | type 4 | type 2 | 0x02086000 render cache read, 0x0208A000 sampler cache read, 0x02082000 write, 0x0218A000 write with commit (vaapi); post-processing 0x12082007 (write, mlen 9, BTI 7) |
| Gen6 | 4 sampler cache read, 5 render cache write | bits 16:13 | type 4 (0x8000) | type 10 (0x14000) | 0x02188004 (mlen 1, rlen 1, BTI 4), 0x04094008 (write, mlen 2, BTI 8) |
| Gen7 | 4 sampler cache read, 5 render cache write | bits 17:14 | type 4 (0x10000) | type 10 (0x28000) | 0x02190004 read (VME kernels), 0x040A801C write (mlen 2, BTI 0x1C), 0x120A8018 write (mlen 9) (post-processing kernels) |
| Gen7.5, Gen8 | 4 (sampler cache) for reads in the vaapi VME kernels; 12 (data cache 1) for reads and writes in the Gen8 post-processing kernels | bits 17:14 on SFID 4, bits 18:14 on SFID 12 | type 4 | type 10 | 0x02190004 read on SFID 4; 0x02290004 read (rlen 2) and 0x120A8018 write on SFID 12 |
| Gen9 | 12 (data cache 1) | bits 18:14 | type 4 | type 10 | 0x02190004 read, 0x02290005 read (rlen 2, BTI 5), 0x120A8018 write (mlen 9) |

Mesa's enumerations give the Gen6 values (GFX6 read type 4, write type 10), the Gen7 render-cache values (read 4, write 10) and
the data-cache-1 values (`GEN_DATAPORT_DC_PORT1_MEDIA_BLOCK_READ` 4, `..._WRITE` 10). Mesa never emits these messages.

Descriptor bits 10:8 select field access (Gen4 to Gen5 values from vaapi `ILDB_header.inc`; IGA names the field "vertical line
stride override"):

| Bits 10:8 | Meaning (vaapi name) |
|---|---|
| 0b000 | Use the surface state's own vertical line stride |
| 0b100 (0x400) | Override, frame: every row |
| 0b110 (0x600) | Override, top field: every second row starting at row 0 |
| 0b111 (0x700) | Override, bottom field: every second row starting at row 1 |

So bit 10 enables the override, bit 9 is the vertical line stride (1 = skip every other row) and bit 8 the stride offset
(1 = start on the odd row). The G45 PRM (Volume 4, section 5.10.4.1) and the Ironlake PRM (Volume 4 Part 1, section 5.10.5.1)
state exactly this: bit 10 replaces the surface state's vertical line stride and offset by bits 9 and 8; bit 9 is the number of
rows (0 or 1) skipped between rows; bit 8 the starting row, ignored when bit 9 is 0. With the override the surface height is
derived: a frame surface read as a field has half its rows ((Height + 1) / 2, so Height + 1 must be even), a field surface read as
a frame twice its rows. On Broadwater A-stepping parts the three bits are ignored (erratum). No later PRM was available, so the
same reading for Gen6 and later rests on the unchanged vaapi values and IGA's name. IGA's disassembler (`MessageDecoderHDC.cpp`, media block read/write case) does print three sub-field names for these bits,
"override", "skip" and "offset", but its bit tests are inconsistent (it tests bit 9 for both override and offset and never
bit 10), so it cannot settle which bit is which.
vISA's MEDIA_LD/MEDIA_ST modifiers encode the same choice as 0 (none), 2 (top field) and 3 (bottom field). The vaapi field reads
from the sampler cache on Gen5 also set descriptor bit 14 (0x0208E600, 0x0208E700), so bits 15:14 are 3 for them, while the Gen4
values of the same reads (0x0410A600, 0x0410A700) keep 2. The Ironlake PRM (Volume 4 Part 1, section 5.10.2.1.2) names value 3
"sampler cache field mode": the sampler cache is filled with field cache lines, allowed only for a media block read whose
resulting vertical line stride (from the surface state or from bits 9:8) is 1. On Gen4 (Broadwater, Crestline) the value is
reserved (same section, Gen4 table), which is why the Gen4 kernels keep 2.

Header present (bit 19 on Gen5 and later) is always set: the header is required.

### 1.2 Header

One register, built from zero or from r0:

| DW | Content |
|---|---|
| DW0 | X offset of the block's left edge, in bytes, signed (kernels pass negative values to read left of a macroblock; out-of-surface bytes follow the surface's clamping) |
| DW1 | Y offset of the block's top row, in rows, signed |
| DW2 | bits 15:0 = block width in bytes minus 1; bits 31:16 = block height in rows minus 1 as the kernels write them. The G45 and Ironlake PRMs define only bits 4:0 (width, 1 to 32 bytes) and 21:16 (height, 1 to 64 rows) and say the rest is ignored (examples: 0x000F000F = 16 bytes by 16 rows, 0x0000001F = 32 bytes by 1 row, 0x000F0003 = 4 bytes by 16 rows, 0x00070003 = 4 bytes by 8 rows) |
| DW3 | 0 in every kernel seen; ignored (G45 and Ironlake PRMs) |
| DW4 or DW5 | The thread's FFTID / dispatch ID, see below. G45 and Ironlake PRMs: DW4 ignored (reserved for the binding table pointer the hardware supplies), DW5 bits 7:0 FFTID, DW5 bits 31:8 ignored |
| DW6, DW7 | 0 or copied from r0; debug (G45 PRM) |

FFTID placement, two sources disagree:

- intel-vaapi-driver writes r0 byte 20 (r0 DW5 bits 7:0, the dispatch ID) into header byte 20 (DW5 bits 7:0) of every media
  block read of its VME kernels (Gen6 to Gen9), and its Gen4/5 kernels copy r0 into the header and overwrite DW0 to DW2.
- igt-gpu-tools `lib/iga64_macros.h` and `lib/gpgpu_fill.c` copy r0 DW5 (the whole doubleword) into header DW4 for the Gen7.5 to
  Xe media block write, and `media_fill_gen8.asm` copies all of r0 before setting DW0 to DW2.
- xf86-video-intel's G45 XvMC motion-compensation kernels (`xvmc/shader/mc/*_igd.g4a` with `read_*_igd.g4i`) build the read
  header in a register that is never loaded from r0: they set DW0 and DW1 from the thread payload, DW2 to the block size, and use
  the low word of DW4 as their own forward/backward flag, which they test before each read; DW5 is never loaded from r0 (most of these kernels leave it
  as it was, `dual_prime_igd.g4a` fills the register from constant data). On G45 at least, then, a media block read worked
  without the dispatch ID in either doubleword.

Both forms work in their programs, which suggests the unit ignores the field or that a copy of r0 provides it either way. For G45
and Ironlake the PRMs settle the layout: the FFTID is read from DW5 bits 7:0 (vaapi's placement) and DW4 is ignored; the G45 XvMC
kernels' success without it then means the data port does not depend on the value for reads. No source says which doubleword the
hardware reads on Gen7.5 and later, where igt uses DW4. See "Needs a hardware test" in section 19 of the main document.

### 1.3 Payload and response layout

The data travels row by row, each row at a register pitch that depends only on the width (vISA `MEDIA_LD.md`, table of legal
width and height combinations; the G45 and Ironlake PRMs give the same rule, the pitch being the next power of two not below the
width, and the same maximum heights for widths up to 32 bytes, their limit):

| Block width (bytes) | Register pitch (bytes) | Maximum height (rows) |
|---|---|---|
| 1 to 4 | 4 | 64 |
| 5 to 8 | 8 | 32 |
| 9 to 16 | 16 | 16 |
| 17 to 32 | 32 | 8 |
| 33 to 64 | 64 | 4 |

Row i starts at byte i * pitch of the response (or of the data that follows the header for a write); the bytes beyond the width in
each row are undefined on a read and ignored on a write. The maximum is therefore 256 bytes, 8 registers of 32 bytes. The
response length is ceil(height * pitch / 32). The response lengths in the vaapi kernels agree (width in bytes by height in rows):
32 by 1 returns 1 register, 4 by 16 returns 2, 4 by 8 returns 1, 16 by 16 returns 8, 13 by 8 (pitch 16) returns 4, 13 by 13
returns 7, 10 by 5 returns 3, 8 by 13 returns 4, 32 by 8 returns 8 and 20 by 1 returns 1. A write's message length is 1 + the same count
(0x120A8018: mlen 9 = header + 8 registers for 256 bytes). vISA also requires the X offset of a write to be a multiple of 4 bytes,
and states that an out-of-bounds write is dropped while an out-of-bounds read returns a value that depends on the surface format.

The G45 PRM (Volume 4, section 5.10.4) adds, for G45 and Gen5: the surface must be SURFTYPE_2D with a 32-byte aligned base (so no
stateless access) and must not be accessed through the data cache; the send's execution mask is ignored; the X offset and width of
a write must be multiples of 4 bytes, and on Gen4 (Broadwater, Crestline) those of a read too; otherwise offset and width must be
aligned to the surface's pixel size. An out-of-bounds read returns the edge pixel replicated (bytes for 8-bit formats, words for
16-bit, doublewords for 32-bit, and for the packed 4:2:2 formats the edge luma with the pair's chroma); an out-of-bounds write is
dropped. With an X-major tiled surface, a location must not be written in frame mode and read back in field mode through the render
cache without a flush in between.

### 1.4 Use as the control-data read on Gen4

Gen4 ("Crestline") has no AVC loop-filter read; its deblocking kernels keep the control data already expanded to 64 doublewords per
macroblock in memory and fetch it with a 16x16 media block read from the sampler cache (descriptor 0x0410A000 plus response
length 8 in the Gen4 position, bits 19:16), header DW0 and DW1 = the X and Y origin of the macroblock's 16-by-16-byte record in
the control-data surface (Y plus 16 for the bottom macroblock of an MBAFF pair), DW2 = 0x000F000F. The kernel takes this path when
its parameters say the data is already expanded, and the G45/Gen5 read of section 2 otherwise (`Load_ILDB_Cntrl_Data.asm`). The 8 registers returned have the layout of section 2.3.

## 2. AVC loop-filter control-data read (G45, Gen5)

### 2.1 Descriptor

| Generation | Descriptor | Fields |
|---|---|---|
| G45 ("Bearlake-C" in vaapi) | 0x04105800 + response length 8 (Gen4 layout: response length in bits 19:16) + BTI | SFID 4, render cache (bits 15:14 = 1), type 3 in bits 13:11 (Mesa `G45_DATAPORT_READ_MESSAGE_AVC_LOOP_FILTER_READ` = 3) |
| Gen5 | 0x02085800 + response length 8 (bits 24:20) + BTI | the same fields, Gen5 length positions |

The binding table entry is the control-data buffer that the AVC bitstream decoder writes (`ILDB data` buffer of
`AVC_BSD_OBJECT`, see [Gen4Gen5.Media.md](Gen4Gen5.Media.md)): 64 bytes per macroblock, 16 doublewords.

### 2.2 Header

| DW | Content |
|---|---|
| DW2 | Global byte offset of the macroblock's 16-doubleword record (a multiple of 64 bytes in vaapi; the bottom macroblock of an MBAFF pair is at +64). The G45 PRM requires 16-byte alignment (bits 3:0 zero) |
| DW5 bits 7:0 | Dispatch ID (the header is built from r0) |
| DW6, DW7 | Debug (G45 PRM) |
| DW0, DW1, DW3, DW4, DW5 bits 31:8 | Ignored (G45 PRM; DW4 is reserved for the hardware's binding table pointer) |

G45 PRM (Volume 4, section 5.10.8, "AVC Loop Filter Read"): descriptor bits 12:8 are ignored (on G45 bits 12:11 belong to the
message type field); the surface must be a SURFTYPE_BUFFER with a doubleword-aligned base; reads past its end return zero; the
send's execution mask is ignored. Original Gen4 (Broadwater, Crestline) does not support the message.

### 2.3 Response: expanded control data

The data port reads the 16 doublewords and returns 8 registers (256 bytes) in which the bit-packed fields are expanded into bytes
and the filter parameters (tc0, alpha, beta) are already derived from the boundary strengths and the index values. The layout,
generated from the offsets the vaapi kernels use (`AVC_ILDB.inc`, non-Apple build; byte offsets into the 8-register response):

| Byte | Response register.byte | Size | Field (kernel name) | Content |
|---|---|---|---|---|
| 0 | 0.0 | 1 | `HorizOrigin` | Macroblock horizontal position (unit not stated by the source; the deblocking kernels take the pixel origin of the block from their own parameters instead) |
| 1 | 0.1 | 1 | `VertOrigin` | Macroblock vertical position (unit not stated by the source) |
| 2 | 0.2 | 1 | `BitFlags` | Bit 0 MBAFF frame; 1 current MB is a field MB; 2 left MB is a field MB; 3 above MB is a field MB; 4 filter internal 8x8 edges; 5 filter internal 4x4 edges; 6 filter the left MB edge; 7 filter the top MB edge |
| 4 | 0.4 | 1 | `bbSinternalLeftVert` | Boundary strengths of the left internal vertical edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 5 | 0.5 | 1 | `bbSinternalMidVert` | Boundary strengths of the middle internal vertical edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 6 | 0.6 | 1 | `bbSinternalRightVert` | Boundary strengths of the right internal vertical edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 7 | 0.7 | 1 | `bbSinternalTopHorz` | Boundary strengths of the top internal horizontal edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 8 | 0.8 | 1 | `bbSinternalMidHorz` | Boundary strengths of the middle internal horizontal edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 9 | 0.9 | 1 | `bbSinternalBotHorz` | Boundary strengths of the bottom internal horizontal edge, 2 bits per strength value (one value per 4 luma / 2 chroma pixels) |
| 10 | 0.10 | 2 | `wbSLeft0` | Boundary strengths of the external left edge, set 0 (set 1 is used in MBAFF mode), 4 bits per strength value; 2 bytes |
| 12 | 0.12 | 2 | `wbSLeft1` | Boundary strengths of the external left edge, set 1 (set 1 is used in MBAFF mode), 4 bits per strength value; 2 bytes |
| 14 | 0.14 | 2 | `wbSTop0` | Boundary strengths of the external top edge, set 0 (set 1 is used in MBAFF mode), 4 bits per strength value; 2 bytes |
| 16 | 0.16 | 2 | `wbSTop1` | Boundary strengths of the external top edge, set 1 (set 1 is used in MBAFF mode), 4 bits per strength value; 2 bytes |
| 18 | 0.18 | 1 | `bIndexAinternal_Y` | H.264 indexA for luma, internal edges |
| 19 | 0.19 | 1 | `bIndexBinternal_Y` | H.264 indexB for luma, internal edges |
| 20 | 0.20 | 1 | `bIndexAleft0_Y` | H.264 indexA for luma, left edge, set 0 |
| 21 | 0.21 | 1 | `bIndexBleft0_Y` | H.264 indexB for luma, left edge, set 0 |
| 22 | 0.22 | 1 | `bIndexAleft1_Y` | H.264 indexA for luma, left edge, set 1 |
| 23 | 0.23 | 1 | `bIndexBleft1_Y` | H.264 indexB for luma, left edge, set 1 |
| 24 | 0.24 | 1 | `bIndexAtop0_Y` | H.264 indexA for luma, top edge, set 0 |
| 25 | 0.25 | 1 | `bIndexBtop0_Y` | H.264 indexB for luma, top edge, set 0 |
| 26 | 0.26 | 1 | `bIndexAtop1_Y` | H.264 indexA for luma, top edge, set 1 |
| 27 | 0.27 | 1 | `bIndexBtop1_Y` | H.264 indexB for luma, top edge, set 1 |
| 28 | 0.28 | 1 | `bIndexAinternal_Cb` | H.264 indexA for Cb, internal edges |
| 29 | 0.29 | 1 | `bIndexBinternal_Cb` | H.264 indexB for Cb, internal edges |
| 30 | 0.30 | 1 | `bIndexAleft0_Cb` | H.264 indexA for Cb, left edge, set 0 |
| 31 | 0.31 | 1 | `bIndexBleft0_Cb` | H.264 indexB for Cb, left edge, set 0 |
| 32 | 1.0 | 1 | `bIndexAleft1_Cb` | H.264 indexA for Cb, left edge, set 1 |
| 33 | 1.1 | 1 | `bIndexBleft1_Cb` | H.264 indexB for Cb, left edge, set 1 |
| 34 | 1.2 | 1 | `bIndexAtop0_Cb` | H.264 indexA for Cb, top edge, set 0 |
| 35 | 1.3 | 1 | `bIndexBtop0_Cb` | H.264 indexB for Cb, top edge, set 0 |
| 36 | 1.4 | 1 | `bIndexAtop1_Cb` | H.264 indexA for Cb, top edge, set 1 |
| 37 | 1.5 | 1 | `bIndexBtop1_Cb` | H.264 indexB for Cb, top edge, set 1 |
| 38 | 1.6 | 1 | `bIndexAinternal_Cr` | H.264 indexA for Cr, internal edges |
| 39 | 1.7 | 1 | `bIndexBinternal_Cr` | H.264 indexB for Cr, internal edges |
| 40 | 1.8 | 1 | `bIndexAleft0_Cr` | H.264 indexA for Cr, left edge, set 0 |
| 41 | 1.9 | 1 | `bIndexBleft0_Cr` | H.264 indexB for Cr, left edge, set 0 |
| 42 | 1.10 | 1 | `bIndexAleft1_Cr` | H.264 indexA for Cr, left edge, set 1 |
| 43 | 1.11 | 1 | `bIndexBleft1_Cr` | H.264 indexB for Cr, left edge, set 1 |
| 44 | 1.12 | 1 | `bIndexAtop0_Cr` | H.264 indexA for Cr, top edge, set 0 |
| 45 | 1.13 | 1 | `bIndexBtop0_Cr` | H.264 indexB for Cr, top edge, set 0 |
| 46 | 1.14 | 1 | `bIndexAtop1_Cr` | H.264 indexA for Cr, top edge, set 1 |
| 47 | 1.15 | 1 | `bIndexBtop1_Cr` | H.264 indexB for Cr, top edge, set 1 |
| 48 | 1.16 | 1 | `ExtBitFlags` | Bit 0: do not deblock this macroblock |
| 64 | 2.0 | 2 | `wEdgeCntlMap_IntLeftVert` | Edge-filter enable map, 1 bit per pixel, for the left internal vertical edge; 2 bytes |
| 66 | 2.2 | 2 | `wEdgeCntlMap_IntMidVert` | Edge-filter enable map, 1 bit per pixel, for the middle internal vertical edge; 2 bytes |
| 68 | 2.4 | 2 | `wEdgeCntlMap_IntRightVert` | Edge-filter enable map, 1 bit per pixel, for the right internal vertical edge; 2 bytes |
| 70 | 2.6 | 2 | `wEdgeCntlMap_IntTopHorz` | Edge-filter enable map, 1 bit per pixel, for the top internal horizontal edge; 2 bytes |
| 72 | 2.8 | 2 | `wEdgeCntlMap_IntMidHorz` | Edge-filter enable map, 1 bit per pixel, for the middle internal horizontal edge; 2 bytes |
| 74 | 2.10 | 2 | `wEdgeCntlMap_IntBotHorz` | Edge-filter enable map, 1 bit per pixel, for the bottom internal horizontal edge; 2 bytes |
| 80 | 2.16 | 2 | `wEdgeCntlMapA_ExtLeftVert0` | Edge-filter enable map, 1 bit per pixel, for the left external vertical edge, set 0, half A; 2 bytes |
| 82 | 2.18 | 2 | `wEdgeCntlMapB_ExtLeftVert0` | Edge-filter enable map, 1 bit per pixel, for the left external vertical edge, set 0, half B; 2 bytes |
| 84 | 2.20 | 2 | `wEdgeCntlMapA_ExtTopHorz0` | Edge-filter enable map, 1 bit per pixel, for the top external horizontal edge, set 0, half A; 2 bytes |
| 86 | 2.22 | 2 | `wEdgeCntlMapB_ExtTopHorz0` | Edge-filter enable map, 1 bit per pixel, for the top external horizontal edge, set 0, half B; 2 bytes |
| 88 | 2.24 | 2 | `wEdgeCntlMapA_ExtLeftVert1` | Edge-filter enable map, 1 bit per pixel, for the left external vertical edge, set 1, half A; 2 bytes |
| 90 | 2.26 | 2 | `wEdgeCntlMapB_ExtLeftVert1` | Edge-filter enable map, 1 bit per pixel, for the left external vertical edge, set 1, half B; 2 bytes |
| 92 | 2.28 | 2 | `wEdgeCntlMapA_ExtTopHorz1` | Edge-filter enable map, 1 bit per pixel, for the top external horizontal edge, set 1, half A; 2 bytes |
| 94 | 2.30 | 2 | `wEdgeCntlMapB_ExtTopHorz1` | Edge-filter enable map, 1 bit per pixel, for the top external horizontal edge, set 1, half B; 2 bytes |
| 96 | 3.0 | 1 | `bTc0_v00_0_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, luma, set 0 |
| 97 | 3.1 | 1 | `bTc0_v10_0_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, luma, set 0 |
| 98 | 3.2 | 1 | `bTc0_v20_0_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, luma, set 0 |
| 99 | 3.3 | 1 | `bTc0_v30_0_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, luma, set 0 |
| 100 | 3.4 | 1 | `bTc0_v01_Y` | tc0 clipping value, vertical edge 1 (0 = macroblock edge), segment 0, luma |
| 101 | 3.5 | 1 | `bTc0_v11_Y` | tc0 clipping value, vertical edge 1 (0 = macroblock edge), segment 1, luma |
| 102 | 3.6 | 1 | `bTc0_v21_Y` | tc0 clipping value, vertical edge 1 (0 = macroblock edge), segment 2, luma |
| 103 | 3.7 | 1 | `bTc0_v31_Y` | tc0 clipping value, vertical edge 1 (0 = macroblock edge), segment 3, luma |
| 104 | 3.8 | 1 | `bTc0_v02_Y` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 0, luma |
| 105 | 3.9 | 1 | `bTc0_v12_Y` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 1, luma |
| 106 | 3.10 | 1 | `bTc0_v22_Y` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 2, luma |
| 107 | 3.11 | 1 | `bTc0_v32_Y` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 3, luma |
| 108 | 3.12 | 1 | `bTc0_v03_Y` | tc0 clipping value, vertical edge 3 (0 = macroblock edge), segment 0, luma |
| 109 | 3.13 | 1 | `bTc0_v13_Y` | tc0 clipping value, vertical edge 3 (0 = macroblock edge), segment 1, luma |
| 110 | 3.14 | 1 | `bTc0_v23_Y` | tc0 clipping value, vertical edge 3 (0 = macroblock edge), segment 2, luma |
| 111 | 3.15 | 1 | `bTc0_v33_Y` | tc0 clipping value, vertical edge 3 (0 = macroblock edge), segment 3, luma |
| 112 | 3.16 | 1 | `bTc0_h00_0_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, luma, set 0 |
| 113 | 3.17 | 1 | `bTc0_h01_0_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, luma, set 0 |
| 114 | 3.18 | 1 | `bTc0_h02_0_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, luma, set 0 |
| 115 | 3.19 | 1 | `bTc0_h03_0_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, luma, set 0 |
| 116 | 3.20 | 1 | `bTc0_h10_Y` | tc0 clipping value, horizontal edge 1 (0 = macroblock edge), segment 0, luma |
| 117 | 3.21 | 1 | `bTc0_h11_Y` | tc0 clipping value, horizontal edge 1 (0 = macroblock edge), segment 1, luma |
| 118 | 3.22 | 1 | `bTc0_h12_Y` | tc0 clipping value, horizontal edge 1 (0 = macroblock edge), segment 2, luma |
| 119 | 3.23 | 1 | `bTc0_h13_Y` | tc0 clipping value, horizontal edge 1 (0 = macroblock edge), segment 3, luma |
| 120 | 3.24 | 1 | `bTc0_h20_Y` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 0, luma |
| 121 | 3.25 | 1 | `bTc0_h21_Y` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 1, luma |
| 122 | 3.26 | 1 | `bTc0_h22_Y` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 2, luma |
| 123 | 3.27 | 1 | `bTc0_h23_Y` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 3, luma |
| 124 | 3.28 | 1 | `bTc0_h30_Y` | tc0 clipping value, horizontal edge 3 (0 = macroblock edge), segment 0, luma |
| 125 | 3.29 | 1 | `bTc0_h31_Y` | tc0 clipping value, horizontal edge 3 (0 = macroblock edge), segment 1, luma |
| 126 | 3.30 | 1 | `bTc0_h32_Y` | tc0 clipping value, horizontal edge 3 (0 = macroblock edge), segment 2, luma |
| 127 | 3.31 | 1 | `bTc0_h33_Y` | tc0 clipping value, horizontal edge 3 (0 = macroblock edge), segment 3, luma |
| 128 | 4.0 | 1 | `bAlphaLeft0_Y` | alpha threshold for luma, left edge, set 0 |
| 129 | 4.1 | 1 | `bBetaLeft0_Y` | beta threshold for luma, left edge, set 0 |
| 130 | 4.2 | 1 | `bAlphaTop0_Y` | alpha threshold for luma, top edge, set 0 |
| 131 | 4.3 | 1 | `bBetaTop0_Y` | beta threshold for luma, top edge, set 0 |
| 132 | 4.4 | 1 | `bAlphaInternal_Y` | alpha threshold for luma, internal edge |
| 133 | 4.5 | 1 | `bBetaInternal_Y` | beta threshold for luma, internal edge |
| 144 | 4.16 | 1 | `bAlphaLeft1_Y` | alpha threshold for luma, left edge, set 1 (MBAFF only) |
| 145 | 4.17 | 1 | `bBetaLeft1_Y` | beta threshold for luma, left edge, set 1 (MBAFF only) |
| 146 | 4.18 | 1 | `bAlphaTop1_Y` | alpha threshold for luma, top edge, set 1 (MBAFF only) |
| 147 | 4.19 | 1 | `bBetaTop1_Y` | beta threshold for luma, top edge, set 1 (MBAFF only) |
| 152 | 4.24 | 1 | `bTc0_v00_1_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, luma, set 1 (MBAFF only) |
| 153 | 4.25 | 1 | `bTc0_v10_1_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, luma, set 1 (MBAFF only) |
| 154 | 4.26 | 1 | `bTc0_v20_1_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, luma, set 1 (MBAFF only) |
| 155 | 4.27 | 1 | `bTc0_v30_1_Y` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, luma, set 1 (MBAFF only) |
| 156 | 4.28 | 1 | `bTc0_h00_1_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, luma, set 1 (MBAFF only) |
| 157 | 4.29 | 1 | `bTc0_h01_1_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, luma, set 1 (MBAFF only) |
| 158 | 4.30 | 1 | `bTc0_h02_1_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, luma, set 1 (MBAFF only) |
| 159 | 4.31 | 1 | `bTc0_h03_1_Y` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, luma, set 1 (MBAFF only) |
| 160 | 5.0 | 1 | `bTc0_v00_0_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, Cb, set 0 |
| 161 | 5.1 | 1 | `bTc0_v10_0_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, Cb, set 0 |
| 162 | 5.2 | 1 | `bTc0_v20_0_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, Cb, set 0 |
| 163 | 5.3 | 1 | `bTc0_v30_0_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, Cb, set 0 |
| 164 | 5.4 | 1 | `bTc0_v02_Cb` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 0, Cb |
| 165 | 5.5 | 1 | `bTc0_v12_Cb` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 1, Cb |
| 166 | 5.6 | 1 | `bTc0_v22_Cb` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 2, Cb |
| 167 | 5.7 | 1 | `bTc0_v32_Cb` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 3, Cb |
| 168 | 5.8 | 1 | `bTc0_h00_0_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, Cb, set 0 |
| 169 | 5.9 | 1 | `bTc0_h01_0_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, Cb, set 0 |
| 170 | 5.10 | 1 | `bTc0_h02_0_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, Cb, set 0 |
| 171 | 5.11 | 1 | `bTc0_h03_0_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, Cb, set 0 |
| 172 | 5.12 | 1 | `bTc0_h20_Cb` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 0, Cb |
| 173 | 5.13 | 1 | `bTc0_h21_Cb` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 1, Cb |
| 174 | 5.14 | 1 | `bTc0_h22_Cb` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 2, Cb |
| 175 | 5.15 | 1 | `bTc0_h23_Cb` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 3, Cb |
| 176 | 5.16 | 1 | `bTc0_v00_0_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, Cr, set 0 |
| 177 | 5.17 | 1 | `bTc0_v10_0_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, Cr, set 0 |
| 178 | 5.18 | 1 | `bTc0_v20_0_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, Cr, set 0 |
| 179 | 5.19 | 1 | `bTc0_v30_0_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, Cr, set 0 |
| 180 | 5.20 | 1 | `bTc0_v02_Cr` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 0, Cr |
| 181 | 5.21 | 1 | `bTc0_v12_Cr` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 1, Cr |
| 182 | 5.22 | 1 | `bTc0_v22_Cr` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 2, Cr |
| 183 | 5.23 | 1 | `bTc0_v32_Cr` | tc0 clipping value, vertical edge 2 (0 = macroblock edge), segment 3, Cr |
| 184 | 5.24 | 1 | `bTc0_h00_0_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, Cr, set 0 |
| 185 | 5.25 | 1 | `bTc0_h01_0_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, Cr, set 0 |
| 186 | 5.26 | 1 | `bTc0_h02_0_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, Cr, set 0 |
| 187 | 5.27 | 1 | `bTc0_h03_0_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, Cr, set 0 |
| 188 | 5.28 | 1 | `bTc0_h20_Cr` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 0, Cr |
| 189 | 5.29 | 1 | `bTc0_h21_Cr` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 1, Cr |
| 190 | 5.30 | 1 | `bTc0_h22_Cr` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 2, Cr |
| 191 | 5.31 | 1 | `bTc0_h23_Cr` | tc0 clipping value, horizontal edge 2 (0 = macroblock edge), segment 3, Cr |
| 192 | 6.0 | 1 | `bAlphaLeft0_Cb` | alpha threshold for Cb, left edge, set 0 |
| 193 | 6.1 | 1 | `bBetaLeft0_Cb` | beta threshold for Cb, left edge, set 0 |
| 194 | 6.2 | 1 | `bAlphaTop0_Cb` | alpha threshold for Cb, top edge, set 0 |
| 195 | 6.3 | 1 | `bBetaTop0_Cb` | beta threshold for Cb, top edge, set 0 |
| 196 | 6.4 | 1 | `bAlphaInternal_Cb` | alpha threshold for Cb, internal edge |
| 197 | 6.5 | 1 | `bBetaInternal_Cb` | beta threshold for Cb, internal edge |
| 200 | 6.8 | 1 | `bAlphaLeft0_Cr` | alpha threshold for Cr, left edge, set 0 |
| 201 | 6.9 | 1 | `bBetaLeft0_Cr` | beta threshold for Cr, left edge, set 0 |
| 202 | 6.10 | 1 | `bAlphaTop0_Cr` | alpha threshold for Cr, top edge, set 0 |
| 203 | 6.11 | 1 | `bBetaTop0_Cr` | beta threshold for Cr, top edge, set 0 |
| 204 | 6.12 | 1 | `bAlphaInternal_Cr` | alpha threshold for Cr, internal edge |
| 205 | 6.13 | 1 | `bBetaInternal_Cr` | beta threshold for Cr, internal edge |
| 224 | 7.0 | 1 | `bAlphaLeft1_Cb` | alpha threshold for Cb, left edge, set 1 (MBAFF only) |
| 225 | 7.1 | 1 | `bBetaLeft1_Cb` | beta threshold for Cb, left edge, set 1 (MBAFF only) |
| 226 | 7.2 | 1 | `bAlphaTop1_Cb` | alpha threshold for Cb, top edge, set 1 (MBAFF only) |
| 227 | 7.3 | 1 | `bBetaTop1_Cb` | beta threshold for Cb, top edge, set 1 (MBAFF only) |
| 232 | 7.8 | 1 | `bTc0_v00_1_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, Cb, set 1 (MBAFF only) |
| 233 | 7.9 | 1 | `bTc0_v10_1_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, Cb, set 1 (MBAFF only) |
| 234 | 7.10 | 1 | `bTc0_v20_1_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, Cb, set 1 (MBAFF only) |
| 235 | 7.11 | 1 | `bTc0_v30_1_Cb` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, Cb, set 1 (MBAFF only) |
| 236 | 7.12 | 1 | `bTc0_h00_1_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, Cb, set 1 (MBAFF only) |
| 237 | 7.13 | 1 | `bTc0_h01_1_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, Cb, set 1 (MBAFF only) |
| 238 | 7.14 | 1 | `bTc0_h02_1_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, Cb, set 1 (MBAFF only) |
| 239 | 7.15 | 1 | `bTc0_h03_1_Cb` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, Cb, set 1 (MBAFF only) |
| 240 | 7.16 | 1 | `bAlphaLeft1_Cr` | alpha threshold for Cr, left edge, set 1 (MBAFF only) |
| 241 | 7.17 | 1 | `bBetaLeft1_Cr` | beta threshold for Cr, left edge, set 1 (MBAFF only) |
| 242 | 7.18 | 1 | `bAlphaTop1_Cr` | alpha threshold for Cr, top edge, set 1 (MBAFF only) |
| 243 | 7.19 | 1 | `bBetaTop1_Cr` | beta threshold for Cr, top edge, set 1 (MBAFF only) |
| 248 | 7.24 | 1 | `bTc0_v00_1_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 0, Cr, set 1 (MBAFF only) |
| 249 | 7.25 | 1 | `bTc0_v10_1_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 1, Cr, set 1 (MBAFF only) |
| 250 | 7.26 | 1 | `bTc0_v20_1_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 2, Cr, set 1 (MBAFF only) |
| 251 | 7.27 | 1 | `bTc0_v30_1_Cr` | tc0 clipping value, vertical edge 0 (0 = macroblock edge), segment 3, Cr, set 1 (MBAFF only) |
| 252 | 7.28 | 1 | `bTc0_h00_1_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 0, Cr, set 1 (MBAFF only) |
| 253 | 7.29 | 1 | `bTc0_h01_1_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 1, Cr, set 1 (MBAFF only) |
| 254 | 7.30 | 1 | `bTc0_h02_1_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 2, Cr, set 1 (MBAFF only) |
| 255 | 7.31 | 1 | `bTc0_h03_1_Cr` | tc0 clipping value, horizontal edge 0 (0 = macroblock edge), segment 3, Cr, set 1 (MBAFF only) |

176 fields. Bytes not listed are unused.

Reading guide for the table:

- "set 0" and "set 1": an MBAFF macroblock can have a frame/field mismatch with its left or top neighbour, so the left and top
  edges then have two sets of strengths and indices (set 1 used only in MBAFF mode).
- tc0 names: for vertical edges `bTc0_v<segment><edge>`, for horizontal edges `bTc0_h<edge><segment>`; edge 0 is the macroblock
  edge, 1 to 3 the internal 4x4 edges; the segment is the 4-pixel (luma) or 2-pixel (chroma) piece along the edge.
- Byte 48 (`ExtBitFlags`, bit 0 "do not deblock"): the G45 PRM lists response doublewords 12 to 15 (bytes 48 to 63) as reserved,
  while the packed record carries `DisableDeblockingFilterIdc` in DW12 bits 1:0 (below). vaapi's kernels read the bit at byte 48,
  which implies the data port copies DW12 through; the PRM does not say so.

### 2.4 Packed record in memory

The bitstream decoder writes one 16-doubleword (64-byte) record per macroblock. Its layout, from the G45 PRM (Volume 4, section
5.10.8, table of the AVC-LF data structure), is the same as the first 48 bytes of the response for DW0 to DW11: flags and origin
in DW0, the 2-bit internal strengths in DW1 and DW2 bits 15:0, the 4-bit external strengths in DW2 bits 31:16 to DW4 bits 15:0,
and the indexA/indexB bytes in DW4 bits 31:16 to DW11. The PRM's table has three slips, corrected below from its own writeback
table and from the vaapi offsets of section 2.3, which agree with each other.

| DW | Bits | Field | Note |
|---|---|---|---|
| 0 | 31:24 | reserved, 0 |  |
| 0 | 23 | `FilterTopMbEdgeFlag` |  |
| 0 | 22 | `FilterLeftMbEdgeFlag` |  |
| 0 | 21 | `FilterInternal4x4EdgesFlag` |  |
| 0 | 20 | `FilterInternal8x8EdgesFlag` |  |
| 0 | 19 | `FieldModeAboveMbFlag` |  |
| 0 | 18 | `FieldModeLeftMbFlag` |  |
| 0 | 17 | `FieldModeCurrentMbFlag` |  |
| 0 | 16 | `MbaffFrameFlag` |  |
| 0 | 15:8 | `VertOrigin` |  |
| 0 | 7:0 | `HorzOrigin` |  |
| 1 | 31:30 | `bS_h13` |  |
| 1 | 29:28 | `bS_h12` |  |
| 1 | 27:26 | `bS_h11` |  |
| 1 | 25:24 | `bS_h10` |  |
| 1 | 23:22 | `bS_v33` |  |
| 1 | 21:20 | `bS_v23` |  |
| 1 | 19:18 | `bS_v13` |  |
| 1 | 17:16 | `bS_v03` |  |
| 1 | 15:14 | `bS_v32` |  |
| 1 | 13:12 | `bS_v22` |  |
| 1 | 11:10 | `bS_v12` |  |
| 1 | 9:8 | `bS_v02` |  |
| 1 | 7:6 | `bS_v31` |  |
| 1 | 5:4 | `bS_v21` |  |
| 1 | 3:2 | `bS_v11` |  |
| 1 | 1:0 | `bS_v01` |  |
| 2 | 31:28 | `bS_v30_0` |  |
| 2 | 27:24 | `bS_v20_0` | PRM prints the range as 17:24 |
| 2 | 23:20 | `bS_v10_0` |  |
| 2 | 19:16 | `bS_v00_0` |  |
| 2 | 15:14 | `bS_h33` |  |
| 2 | 13:12 | `bS_h32` |  |
| 2 | 11:10 | `bS_h31` |  |
| 2 | 9:8 | `bS_h30` |  |
| 2 | 7:6 | `bS_h23` |  |
| 2 | 5:4 | `bS_h22` |  |
| 2 | 3:2 | `bS_h21` |  |
| 2 | 1:0 | `bS_h20` |  |
| 3 | 31:28 | `bS_h03_0` |  |
| 3 | 27:24 | `bS_h02_0` |  |
| 3 | 23:20 | `bS_h01_0` |  |
| 3 | 19:16 | `bS_h00_0` |  |
| 3 | 15:12 | `bS_v30_1` | PRM names it bS_v03; the writeback table and vaapi place set-1 left strengths here |
| 3 | 11:8 | `bS_v20_1` | PRM names it bS_v02 (see above) |
| 3 | 7:4 | `bS_v10_1` | PRM names it bS_v01 (see above) |
| 3 | 3:0 | `bS_v00_1` | PRM names it bS_v00 (see above) |
| 4 | 31:24 | `bIndexBinternal_Y` |  |
| 4 | 23:16 | `bIndexAinternal_Y` | PRM prints the name bIndexBinternal_Y but describes it as index A |
| 4 | 15:12 | `bS_h03_1` |  |
| 4 | 11:8 | `bS_h02_1` |  |
| 4 | 7:4 | `bS_h01_1` |  |
| 4 | 3:0 | `bS_h00_1` |  |
| 5 | 31:24 | `bIndexBleft1_Y` |  |
| 5 | 23:16 | `bIndexAleft1_Y` |  |
| 5 | 15:8 | `bIndexBleft0_Y` |  |
| 5 | 7:0 | `bIndexAleft0_Y` |  |
| 6 | 31:24 | `bIndexBtop1_Y` |  |
| 6 | 23:16 | `bIndexAtop1_Y` |  |
| 6 | 15:8 | `bIndexBtop0_Y` |  |
| 6 | 7:0 | `bIndexAtop0_Y` |  |
| 7 | 31:24 | `bIndexBleft0_Cb` |  |
| 7 | 23:16 | `bIndexAleft0_Cb` |  |
| 7 | 15:8 | `bIndexBinternal_Cb` |  |
| 7 | 7:0 | `bIndexAinternal_Cb` |  |
| 8 | 31:24 | `bIndexBtop0_Cb` |  |
| 8 | 23:16 | `bIndexAtop0_Cb` |  |
| 8 | 15:8 | `bIndexBleft1_Cb` |  |
| 8 | 7:0 | `bIndexAleft1_Cb` |  |
| 9 | 31:24 | `bIndexBinternal_Cr` |  |
| 9 | 23:16 | `bIndexAinternal_Cr` |  |
| 9 | 15:8 | `bIndexBtop1_Cb` |  |
| 9 | 7:0 | `bIndexAtop1_Cb` |  |
| 10 | 31:24 | `bIndexBleft1_Cr` |  |
| 10 | 23:16 | `bIndexAleft1_Cr` |  |
| 10 | 15:8 | `bIndexBleft0_Cr` |  |
| 10 | 7:0 | `bIndexAleft0_Cr` |  |
| 11 | 31:24 | `bIndexBtop1_Cr` |  |
| 11 | 23:16 | `bIndexAtop1_Cr` |  |
| 11 | 15:8 | `bIndexBtop0_Cr` |  |
| 11 | 7:0 | `bIndexAtop0_Cr` |  |
| 12 | 31:2 | reserved, 0 |  |
| 12 | 1:0 | `DisableDeblockingFilterIdc` |  |
| 13 | 31:0 | reserved, 0 |  |
| 14 | 31:0 | reserved, 0 |  |
| 15 | 31:0 | reserved, 0 |  |

`DisableDeblockingFilterIdc` is the slice's disable_deblocking_filter_idc (0 filter, 1 no filtering, 2 filter but treat other
slices' macroblocks as unavailable, 3 reserved); the PRM offers it as a hint so a kernel can skip macroblocks of slices that turn
the filter off.

The data port derives the rest of the response from these fields (G45 PRM, section 5.10.8.3):

1. Alpha and beta for each edge set: the H.264 threshold tables (ITU-T H.264 Table 8-16) indexed by indexA and indexB; the same
   tables serve Y, Cb and Cr.
2. tc0 for each edge segment: the H.264 tc0 table (Table 8-17) indexed by indexA and the segment's strength 1 to 3; a strength
   of 4 on an external edge gives tc0 = 0. External edges use set 0's strengths and indexA, and in MBAFF mode set 1's for the
   `_1_` values.
3. Edge control maps, 4 bits per segment (one per pixel row or column): internal edges 1111 when the strength is non-zero, else
   0000; external edges get map A (deblock enable: 1111 when the strength is non-zero) and map B (algorithm: 1111 only when the
   strength is 4, selecting the strong filter).

## 3. Video motion estimation (VME) and check-and-refinement engine (CRE)

The VME unit compares a 16x16 source macroblock with a reference window and returns the best motion vectors, partition shape,
intra modes and distortions. It is a shared function reached with SEND to SFID 8. From Haswell the work is split: the integer
motion estimation (IME) stays on SFID 8, while skip-and-intra check (SIC) and fractional/bidirectional refinement (FBR) go to the
CRE, SFID 13. The source and reference pictures are bound as "VME surfaces" (advanced surface state); see
[Gen6SandyBridge.Video.md](Gen6SandyBridge.Video.md) and [Gen7IvyBridgeHaswell.Video.md](Gen7IvyBridgeHaswell.Video.md) for the
state, the binding table and the output record format of the encoder.

### 3.1 Descriptors

| Generation | SFID | Message | Descriptor (header present) | mlen | rlen | Type field |
|---|---|---|---|---|---|---|
| Gen6 (Sandy Bridge) | 8 | intra | 0x08184000 | 4 | 1 | bits 14:13: 1 inter, 2 intra, 3 mixed (intra and inter) |
| Gen6 | 8 | mixed | 0x08486000 | 4 | 4 | as above |
| Gen7 (Ivy Bridge) | 8 | intra | 0x0A184000 + QP-dependent index | 5 | 1 | as above |
| Gen7 | 8 | mixed | 0x0A686000 + index | 5 | 6 | as above |
| Gen7.5 (Haswell) | 8 | IME | 0x0A784000 | 5 | 7 | bits 14:13 = 2 |
| Gen7.5 | 13 | SIC | 0x0E782000 | 7 | 7 | bits 14:13 = 1 |
| Gen7.5 | 13 | FBR | 0x0E786000 | 7 | 7 | bits 14:13 = 3 |
| Gen8, Gen9 | 8 | IME | 0x0C784000 | 6 | 7 | 2 |
| Gen8, Gen9 | 13 | SIC | 0x10782000 | 8 | 7 | 1 |
| Gen8, Gen9 | 13 | FBR | 0x10786000 | 8 | 7 | 3 |
| Gen11 | 13 | (as used by igt `media_vme.gxa`) | 0x10780000 + BTI | 8 | 7 | 0 |
| Gen8, Gen9 | 8 | IDM (distortion mesh; Intel cm-compiler 0.91 `gen8_vme.h`, `gen9_vme.h`) | 0x0B080000 + BTI | 5 | 16 | 0 |

Bits 7:0 of every descriptor are the binding table index of the source VME surface (0 in vaapi). On Gen7 the kernels build the
descriptor in a0.0 and add a look-up-table index derived from the macroblock's QP: ((QP & 0x38) << 5) + ((QP & 6) << 10), i.e.
QP bits 5:3 in descriptor bits 10:8 and QP bits 2:1 in bits 12:11 (the kernels name them "lut_index" and "lut_subindex",
`intra_frame_ivb.asm`, `inter_frame_ivb.asm`). What they select follows from how the Gen7 driver fills the VME state that the
interface descriptor's sampler-state pointer names (intel-vaapi-driver `src/gen7_vme.c`, `gen7_vme_avc_state_setup`; mainline
Mesa and Linux have no VME code):

1. The VME state is an array of 8 entries of 32 doublewords (128 bytes). Entry i serves QP 8i to 8i + 7, so descriptor bits
   10:8 (QP bits 5:3) are the entry index; QP values past 51 use the QP 51 costs.
2. In each entry, DW0 to DW13 are the search path (the same for every entry; values depend on slice type and quality level),
   and DW14 to DW31 hold four cost sets for QP 8i, 8i + 2, 8i + 4 and 8i + 6, so descriptor bits 12:11 (QP bits 2:1) pick one of
   the four: set j has a 16-bit cost in DW14 (sets 0 and 1, low and high half) or DW15 (sets 2 and 3), and four doublewords of
   mode and motion-vector costs at DW16 + 4j to DW19 + 4j. The driver copies each set from its per-QP cost table (32 bytes per QP:
   doublewords 0, 1, 3 and 4 into the four doublewords, the low half of doubleword 2 into the 16-bit cost).

The per-field meaning of the cost doublewords is not stated in this driver beyond "mode/motion-vector cost". The driver's own
code reuses the QP + 2 table for set 2 instead of loading the QP + 4 table (it does not reload its table pointer); that is a
driver detail, not a hardware rule. igt's Gen11 kernel uses message type 0 on SFID 13; what that type selects on Gen11 is not described by any source.

Intel's C-for-Media compiler headers (cm-compiler tag 0.91, `gen7_5_vme.h` to `gen9_vme.h`) build the same descriptors and add: IME
descriptor bits 16:15 select stream mode (0 none, 1 stream-out, 2 stream-in, 3 both), which lengthens the IME input to 4 or 6
registers after the universal input and the response to 9 or 11 registers; on Gen8 and Gen9 a message of type 0 on SFID 8 is
the distortion-mesh (IDM) query. Their Gen10 and Gen11 headers (`gen10_vme.h`, `gen11_vme.h`) add an HEVC mode, descriptor bit
18, with the operation in bits 10:8 (Gen10: 0 SIC, 1 IME, 2 FBR, 3 HPM, 4 SRM, 5 RPM; Gen11: 0 skip RDE, 1 IME, 2 inter RDE,
3 intra RDE, 4 FME mesh) and stream-in enable in bit 16; with bit 18 clear the AVC types above apply (IDM on SFID 8 with mlen 4
on Gen11). The full field layout of every VME and CRE message of Gen7.5 to Gen9 is generated from those headers into
[ExecutionUnitIsa.Vme.md](ExecutionUnitIsa.Vme.md).

vISA operand sizes (`VME_IME.md`, `VME_SIC.md`, `VME_FBR.md`, `VME_IDM.md`): universal input 128 bytes (4 registers of 32 bytes,
the M0 and M1 below plus two more), IME input 64, 128 or 192 bytes depending on the stream mode, IME output 224, 288 or 352
bytes (7, 9 or 11 registers; vaapi always uses the 7-register single-reference form).

### 3.2 Message registers as the kernels use them

| Register | Gen6 | Gen7 | Gen7.5 IME | Gen7.5 SIC / FBR | Gen8, Gen9 IME | Gen8, Gen9 SIC / FBR |
|---|---|---|---|---|---|---|
| m0 | universal M0 | universal M0 | universal M0 | universal M0 | universal M0 | universal M0 |
| m1 | universal M1 | universal M1 | universal M1 | universal M1 | universal M1 | universal M1 |
| m2 | top neighbour row (intra) | 0 | cost table (from the thread's constant data) | cost table | cost table | cost table |
| m3 | left neighbour column (intra) | top neighbour row | search path | SIC: 0; FBR: IME MV result 1 | cost centres: one doubleword pair per 8x8 block (DW 2n list 0, DW 2n+1 list 1); the kernels put the same predictor in all four | 0 (FWD/BWD cost centre) |
| m4 | - | left neighbour column | search path, continued | SIC: top row; FBR: IME result 2 | search path | SIC: 0 (skip centre); FBR: IME result 1 |
| m5 | - | - | - | SIC: left column; FBR: IME result 3 | search path, continued | SIC: top row; FBR: IME result 2 |
| m6 | - | - | - | SIC: chroma; FBR: IME result 4 | - | SIC: left column; FBR: IME result 3 |
| m7 | - | - | - | - | - | SIC: chroma; FBR: IME result 4 |

"IME result n" is response register n of the preceding IME message (its motion vectors), copied unchanged.

### 3.3 Universal message, M0

| Bytes | Field | Values used |
|---|---|---|
| 0-1, 2-3 | Reference window 0 origin X, Y (signed words) | Gen6: absolute pixel position (macroblock origin - 16, - 12 for a 48x40 window; - 8, - 8 for 32x32). Gen7 and later: relative to the macroblock, the same -16/-12 or -8/-8, plus 12 or 8 (or 4 and 4) when the left or top neighbour is not available, plus the motion vector predictor rounded to a multiple of 4 pixels |
| 4-5, 6-7 | Reference window 1 origin X, Y | A copy of window 0 |
| 8-9, 10-11 | Source macroblock X, Y in pixels | macroblock column * 16, row * 16 |
| 12-15 | Search and mode control (DW3) | bits 9:8 search control: 0x000 single reference, 0x100 dual start, 0x300 dual record, 0x700 dual reference (0x400 plus 0x300); bits 13:12 sub-pixel mode: 0 integer, 0x1000 half, 0x3000 quarter; bit 18 (0x40000) FBR: disable bidirectional motion estimation; bit 21 (0x200000) inter distortion as Haar transform SAD; bit 23 (0x800000) intra distortion as Haar SAD. The kernels leave the inter partition mask bits at 0 (all partitions allowed) |
| 20 | Dispatch ID (r0 byte 20) | always |
| 22-23 | Reference window width (byte 22) and height (byte 23) | 0x30, 0x28 = 48x40; 0x20, 0x20 = 32x32 |

### 3.4 Universal message, M1

| Bytes | Field | Values used |
|---|---|---|
| 0-3 | bit 1 adaptive search enable | 0x2 |
| 4 | Maximum number of motion vectors | 0x20 (32), or taken from the thread's constant data |
| 4-7 | bit 30: forward/backward pruning enable | Gen6 sets 0x40000000; the Gen7 kernels add a constant named `FB_PRUNING_DISABLE` whose value is 0, so they leave pruning off |
| 8-11 | bits 15:0: search path length fields (two bytes); bits 31:28: start centre (vaapi). Intel's C-for-Media headers name the bytes: byte 8 search path length (1 to 63), byte 9 maximum number of search units (1 to 63), byte 10 start centre 0 (X in bits 3:0, Y in 7:4), byte 11 start centre 1 (same split), so vaapi's "bits 31:28" is start centre 1's Y | 0x30003030 in the P-frame kernels; 0x00001212 with start centre 0 in the B-frame kernels (Gen7 to Gen9) |
| 16-19 | Gen7.5 and later: motion vector cost centre (predictor), X and Y words | median of the neighbours' vectors |
| 20-23 | Gen7 and later: motion vector predictor for refinement | the same predictor |
| 28 | Intra partition mask: bit 0 disables 16x16, bit 1 disables 8x8, bit 2 disables 4x4 | 0x2 when the 8x8 transform is off |
| 29 | Neighbour availability for intra prediction: 0x60 left (A and E), 0x10 top (B), 0x08 top-right (C), 0x04 top-left (D); at a slice edge the kernels AND it with 0xE0 | built from the macroblock position |
| 30 | Bit 5 (0x20) disables the DC coefficient in the Haar SATD | Gen7.5 and later SIC |

On Gen8 byte 15 of M0 (the top byte of the search control doubleword) takes sub-partition disable bits: 0x10 disables 8x4,
0x20 disables 4x8 (set by the VP8 intra kernel, `vp8_intra_frame_gen8.asm`, since VP8 has neither). Search path bytes (IME input, from message register 3 on Gen7.5 and 4 on Gen8 and Gen9; 56 bytes, `IMESearchPathDelta0` to `55`):
each byte is one step to the next search unit, X in bits 3:0 and Y in bits 7:4, counted in search units (cm-compiler 0.91
`gen9_vme.h`). The header does not say whether the 4-bit steps are signed; the vaapi search paths use 0x01, 0x10, 0x0F and 0xF0,
which only make sense as +1 and -1 steps in two's complement. Reference window width and height (M0 bytes 22 and 23) must be
multiples of 4 from 20 to 64 (same header).

The remaining bytes of M0 and M1, which the vaapi kernels leave at 0, are laid out in
[ExecutionUnitIsa.Vme.md](ExecutionUnitIsa.Vme.md) (`UNIInput` r0 and r1), from Intel's C-for-Media headers.

### 3.5 Intra neighbour registers

1. Top row: a 32-byte by 1-row media block read at (X - 8, Y - 1) of the source luma gives 8 bytes left of the macroblock and 24 above it.
   The kernels clear DW0 and keep only byte 7 of DW1 (mask 0xFF000000): the top-left pixel in byte 7 followed by the 16 top and
   8 top-right pixels in bytes 8 to 31. On Gen7.5 and later SIC, byte 5 of this register is set to 1 ("luma intra mode").
2. Left column: a 4-byte by 16-row media block read at (X - 4, Y) gives 16 rows of 4 bytes; the kernels copy byte 3 of each row (the column
   right next to the macroblock) into bytes 0 to 15. DW4 (bytes 16 to 19) holds the neighbours' intra prediction modes
   (0x11111111 in the kernels); on Gen7.5 and later SIC DW7 holds the intra mode penalty (0x010101) and the word at bytes 20 to 21
   the top-left chroma pair.
3. Chroma (Gen7.5 and later SIC): the top chroma row from a 32-byte by 1-row read at (X - 8, Y/2 - 1) of the interleaved CbCr
   plane (X, Y the luma origin of the macroblock: a CbCr row is as many bytes wide as a luma row), of which bytes 8 to 23 go to
   DW4 to DW7 of the chroma register, and the left chroma column from a 4-byte by 8-row read at (X - 4, Y/2), whose right-most
   CbCr pair (bytes 2 and 3 of each row) goes to words 0 to 7.

### 3.6 Responses

| Register, bytes | Content (as the kernels read it) |
|---|---|
| wb0 DW0 bits 1:0 | Inter macroblock shape: 0 16x16, 1 16x8, 2 8x16, 3 8x8 |
| wb0 DW0 bit 13 | Intra macroblock flag (0x2000) |
| wb0 word 1, bit 4 (Gen6) or bit 5 (Gen7 and later) | "32 motion vectors" flag: the result carries more than one vector per 8x8 |
| wb0 DW2 | Inter distortion |
| wb0 word at bytes 12-13 | Intra distortion |
| wb0 DW4 to DW6 | Intra prediction modes (luma 4x4/8x8 modes, 16x16 and chroma modes) |
| wb0 bytes 25, 26 | Copied unchanged into FBR M2 bytes 21 and 22 (the kernels describe the FBR fields as the macroblock shape and mode) |
| wb0 DW7 | VME clock count (Gen7.5 and later) |
| wb1 to wb4 | Motion vectors, 128 bytes, which the encoder stores as 32 X, Y word pairs (16 per reference list, per [Gen6SandyBridge.Video.md](Gen6SandyBridge.Video.md)). Gen6 returns each component as an unsigned byte, the position inside the reference window in quarter pixels; the kernel widens the bytes to words and subtracts 64 (X) and 48 (Y), the window's offset of 16 and 12 pixels, to obtain vectors relative to the macroblock. Gen7 and later return word components that the kernels store unchanged |
| wb5 | Gen7.5 and later: 16 signed words of inter distortion (`InterDistortion`; ExecutionUnitIsa.Vme.md, `UNIOutput`) |
| wb6 | Gen7.5 and later: forward and backward reference IDs of the four 8x8 blocks (bytes 0 to 3, 4 bits each), luma non-zero coefficient counts of the four blocks (bytes 4 to 7), chroma counts (bytes 16, 17) and, on Gen8 and Gen9, the summed and maximum inter distortions (bytes 18 to 31); see ExecutionUnitIsa.Vme.md, `UNIOutput`. On Ivy Bridge (Gen7), which those headers do not cover, wb5 and wb6 remain undescribed |

An intra-only message returns 1 register (wb0). FBR takes the shape in M2 byte 20 (bits 1:0 from wb0 DW0) and the sub-shapes in
bytes 21 and 22 before it refines the vectors.
