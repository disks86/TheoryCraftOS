# Intel Gen4/Gen4.5/Gen5 graphics: media pipeline and video decode

Companion to [Gen4Gen5.md](Gen4Gen5.md) (section 13). It covers the media pipeline on the render ring (all chips of the document),
the MPEG-2 decode paths built on it, and the bit-serial decoder (BSD) on the video ring of GM45/G45 and Ironlake with the H.264 flow
that uses both rings.

Sources (none of them is mesa or linux; mainline Linux only brings up the video ring and does not decode):

| Source | Used for |
|---|---|
| Intel "Intel HD Graphics" (Ironlake) PRM, Vol. 2 Part 2 "Media", chapter 1 (media pipeline: sections 1.3 command sequence, 1.4 VFE, 1.5 thread spawner, 1.6 state, 1.7 commands, 1.8 thread payloads) and chapter 2 (AVC BSD: 2.5 MMIO, 2.6 sequence, 2.7 commands, 2.8 output) | Every command and state layout below, device feature map, errata |
| Intel "G45: Volume 2 3D and Media" and "965/G35 Volume 2 3D and Media" PRMs | Same media chapter for the older parts; feature differences are marked [DevBW] (965G), [DevCL] (965GM), [DevCTG] (GM45), [DevEL] (G45), [DevILK] (Ironlake) |
| intel-vaapi-driver (`src/i965_media.c`, `i965_media_mpeg2.c`, `i965_media_h264.c`, `i965_avc_bsd.c`, `i965_avc_ildb.c`, `i965_avc_hw_scoreboard.c`, `i965_defines.h`, `i965_device_info.c`) | How a working driver programs these paths, values the PRM leaves open |

Where the two disagree, both are given and the text says which one the working driver (intel-vaapi-driver) follows. Nothing here was
tested on hardware.

## 1. What the hardware offers

| Feature | 965G | 965GM | G4X | ILK |
|---|---|---|---|---|
| Media pipeline on the render ring (`PIPELINE_SELECT` value 1, see 2.1) | yes | yes | yes | yes |
| Generic mode (driver kernels per object) | yes | yes | yes | yes |
| IS mode (inverse scan of MPEG-2 coefficients) | yes | yes | yes | yes |
| VLD mode (MPEG-2 variable-length decode in the VFE) | no (erratum) | yes | yes | yes |
| Interface descriptor remap table | no | no | yes | yes |
| AVC-IT, AVC-MC, VC1-IT modes, `MEDIA_OBJECT_EX`, `VFE_STATE_EX` | no | no | yes | yes |
| Hardware dependency scoreboard (stalling) | no | no | no | yes |
| Video ring (VCS at 0x4000) with AVC BSD (CABAC/CAVLC entropy decode) | no | no | yes | yes |
| Formats exposed by intel-vaapi-driver | none | none | MPEG-2 | MPEG-2, H.264 |

intel-vaapi-driver has H.264 kernels for G4X as well but exposes only MPEG-2 there (`i965_device_info.c`), and limits both chips to
2048x2048. VC-1 decode exists in hardware on G4X/ILK (VC1-IT mode) but no open driver implements it; see Open gaps of the main
document.

All media work is done by **EU kernels** supplied by the driver: the fixed-function hardware decodes the bitstream (VLD mode, BSD) and
spawns one thread per macroblock with the parameters in its registers; the kernel does inverse transform, motion compensation and the
write to the destination surface through the data port.

## 2. Media pipeline on the render ring

### 2.1 Commands

| Command | Header (dword 0) | Dwords | Notes |
|---|---|---|---|
| `PIPELINE_SELECT` | 965G/965GM 0x61040000, G4X/ILK 0x69040000 (the sub-type changed) | 1 | Low bits = 1 selects media, 0 selects 3D; header per Commands companion |
| `MEDIA_STATE_POINTERS` | 0x70000001 | 3 | Pre-Sandy Bridge form |
| `MEDIA_OBJECT` | 0x71000000 + (n - 2) | n | |
| `MEDIA_OBJECT_EX` | 0x71010000 + (n - 2) | n | G4X, ILK |
| `URB_FENCE`, `CS_URB_STATE`, `CONSTANT_BUFFER`, `STATE_BASE_ADDRESS`, `STATE_SIP` | as for 3D (main document, Commands companion) | | Shared with the 3D pipeline |

Media header encoding: command type 3 in bits 31:29, pipeline 2 in bits 28:27, opcode in 26:24, sub-opcode in 23:16, length - 2 in
15:0.

### 2.2 Programming sequence

Per batch (PRM Vol. 2 Part 2 section 1.3.1; intel-vaapi-driver `i965_media_pipeline_setup` follows it):

1. `MI_FLUSH` (or `PIPE_CONTROL` with a write-cache flush) so the 3D pipeline is idle.
   - 965G B/C steps and 965GM only: toggle the vertex cache around the switch with `MI_LOAD_REGISTER_IMM` to CACHE_MODE_1 (0x2124):
     value 0x10000000 before, 0x10001000 after (mask bit 28, data bit 12). The PRM lists this; intel-vaapi-driver does not do it (it
     does not support media on those chips).
   - Before Ironlake, when switching from 3D to media: send an `SF_STATE` whose URB entry count is 0 and a `URB_FENCE` that gives all
     3D sections size 0 (PRM erratum "step 1.5"). intel-vaapi-driver instead emits a NULL `3DSTATE_DEPTH_BUFFER` (surface type NULL,
     format D32_FLOAT) before the switch.
2. `PIPELINE_SELECT` media. It must be followed by a `URB_FENCE` before any media object.
3. `URB_FENCE` with the VFE and CS reallocate bits: VFE fence = end of the VFE section, CS fence = end of the constant section (the
   URB size). The 3D fences are left at 0. Exactly one `URB_FENCE` per sequence.
4. `STATE_BASE_ADDRESS` first (8 dwords on ILK, 6 on G4X/965), with the indirect object base pointing at the buffer that holds
   `MEDIA_OBJECT` indirect data. Then `MEDIA_STATE_POINTERS` (mandatory), `CS_URB_STATE` (at least 1 entry if constants are used),
   optionally `STATE_SIP`. On 965G B/C and 965GM the PRM also requires vertex element and vertex buffer state set up for the media
   indirect loader (one buffer with pitch 0x20, two elements of source format 0x002).
5. `CONSTANT_BUFFER`, at most one per sequence (valid bit set, length = CS entry size - 1).
6. `MEDIA_OBJECT` / `MEDIA_OBJECT_EX` commands.

Any change of media state between objects needs an `MI_FLUSH` first. Initialise the URB fence and `STATE_BASE_ADDRESS` in a context
before its first `PIPELINE_SELECT`. To return to 3D: `MI_FLUSH`, `PIPELINE_SELECT` 3D, then all 3D state including the URB fences
and pipelined pointers (main document 13).

### 2.3 URB use

The URB is split into a VFE section (one entry per thread in flight; the entry carries the thread's inline and indirect data) and a
CS section (the constant buffer). Values intel-vaapi-driver uses, in 512-bit URB rows:

| Use | VFE entries x size | CS entries x size | Maximum threads |
|---|---|---|---|
| MPEG-2 (VLD mode) | 28 x 13 | 1 x 16 | 28 |
| H.264 AVC-IT on ILK (scoreboard) | 63 x 16 | 1 x 1 | 63 |
| H.264 AVC-IT on G4X (no scoreboard) | 23 x 16 | 1 x 1 | 23 |

The VFE section starts at 0; the CS section starts right after it; their sum must not exceed the URB size of the chip (main document
section 11). The driver sets "maximum threads" in `VFE_STATE` to the VFE entry count minus 1.

### 2.4 `VFE_STATE` (memory, 3 dwords, 32-byte aligned)

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:10 | Scratch space base, offset from the general state base |
| 0 | 7 | Extended VFE state present (G4X, ILK; must be 0 on 965) |
| 0 | 3:0 | Per-thread scratch size: n = (n + 1) KiB, 0..11 |
| 1 | 31:25 | Maximum number of threads - 1 |
| 1 | 24:16 | URB entry allocation size - 1 (512-bit rows) |
| 1 | 15:9 | Number of URB entries (1..64) |
| 1 | 6:3 | Mode: 0 generic, 1 VLD (MPEG-2), 2 IS, 4 AVC-MC, 7 AVC-IT, 0xB VC1-IT |
| 1 | 2 | Children present (spawned child threads allowed; must be 0 in VLD mode) |
| 2 | 31:4 | Interface descriptor base, offset from the general state base |

### 2.5 `VFE_STATE_EX` (memory, 8 dwords, G4X and ILK)

Pointed to by `MEDIA_STATE_POINTERS` dword 1 when the extended bit is set and the mode is not VLD.

| Dword | Bits | Field |
|---|---|---|
| 0 | | Reserved |
| 1 | 26 | AVC: residual data fixed-offset flag (must be 1 in AVC-MC mode) |
| 1 | 25:24 | AVC: sub-fields present in indirect data: 0 none (no MV), 1 MV without weight/offset, 3 MV and weight/offset |
| 1 | 23:16 | AVC: residual data offset in the indirect data, dwords, multiple of 8 |
| 1 | 12:8 | AVC: GRF offset of the weight/offset block in the payload |
| 1 | 4:0 | AVC: GRF offset of the residual block in the payload |
| 2 | 31:0 | Interface descriptor remap table, entries 0..7, 4 bits each, entry 0 in bits 3:0 |
| 3 | 31:0 | Remap table, entries 8..15 |
| 4 | 31 | Scoreboard enable (ILK; 0 on G4X) |
| 4 | 30 | Scoreboard type: must be 0 (stalling) on ILK |
| 4 | 7:0 | Scoreboard mask: which of the 8 dependencies are active |
| 5 | 31:0 | Dependencies 0..3: each a byte, high nibble = signed delta Y, low nibble = signed delta X; dependency 0 in bits 7:0 |
| 6 | 31:0 | Dependencies 4..7, same layout |
| 7 | | Reserved, 0 |

The remap table applies only when extended state is in use and the object's selector is 15 or less: interface descriptor used =
`remap[selector]`.

### 2.6 `INTERFACE_DESCRIPTOR` (memory, 4 dwords, 16 bytes each, array at the interface descriptor base)

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:6 | Kernel start pointer: offset from the general state base on 965/G4X, from the instruction base on ILK |
| 0 | 3:0 | GRF register blocks - 1, in blocks of 8 registers (0..15 = 8..128 registers); see the note |
| 1 | 31:26 | Constant URB entry read length (256-bit units) |
| 1 | 25:20 | Constant URB entry read offset |
| 1 | 18 | Single program flow |
| 1 | 17 | Thread priority (0 before ILK) |
| 1 | 16 | Floating-point mode: 0 IEEE, 1 alternate |
| 1 | 13 | Illegal opcode exception enable |
| 1 | 11 | Mask stack exception enable |
| 1 | 7 | Software exception enable |
| 2 | 31:5 | Sampler state pointer |
| 2 | 4:2 | Sampler count / 4 |
| 3 | 31:5 | Binding table pointer, offset from the surface state base |
| 3 | 4:0 | Binding table entry count (at most 31) |

Note on GRF blocks: the field holds the number of 8-register blocks minus one, and the same PRM entry also says the lowest bit must
be zero so that registers are assigned in steps of 16. The two rules contradict each other (a multiple of 16 registers gives an odd
field value). The only value seen in a working driver is 15 (128 registers, the whole GRF), which intel-vaapi-driver writes for all MPEG-2 kernels;
use 15 unless a kernel is known to need less.

### 2.7 `MEDIA_STATE_POINTERS`

| Dword | Bits | Field |
|---|---|---|
| 1 | 31:5 | Extended state pointer: `VLD_STATE` in VLD mode, otherwise `VFE_STATE_EX` |
| 1 | 0 | Extended state present |
| 2 | 31:5 | `VFE_STATE` pointer |

### 2.8 `MEDIA_OBJECT`

| Dword | Bits | Field |
|---|---|---|
| 0 | 15:0 | Length - 2: VLD mode 4 (6 dwords); IS mode inline dwords + 2 with at least 10 inline dwords; generic mode inline + 2, at most 504 |
| 1 | 6:0 | Interface descriptor offset (ignored in VLD mode, where the VFE picks the kernel) |
| 2 | 28 | Retain URB entry for children (not on 965G) |
| 2 | 24 | Thread synchronisation (synchronised root thread); 0 in VLD mode |
| 2 | 16:0 | Indirect data length in bytes; 0 = no indirect data |
| 3 | 28:0 | Indirect data start, relative to the indirect object base (bits 31:29 zero) |
| 4.. | | Inline data |

Indirect data length rules: VLD mode at most 0x1FFE0 bytes (the PRM recommends splitting long slices, e.g. at 0x12000); IS mode dword
aligned; generic mode 32-byte aligned and at most 496 dwords. Inline plus indirect data must fit in 63 registers.

### 2.9 `MEDIA_OBJECT_EX` (G4X, ILK)

| Dword | Bits | Field |
|---|---|---|
| 1 | 31:28 | ILK: scoreboard mask bits for dependencies 4..7 (ANDed with `VFE_STATE_EX`); G4X: whole dword 0 |
| 1 | 27:26 | ILK: scoreboard colour |
| 1 | 24:16 | ILK: scoreboard Y |
| 1 | 15:12 | ILK: scoreboard mask bits for dependencies 0..3 |
| 1 | 8:0 | ILK: scoreboard X |
| 2 | 30:24 | Interface descriptor selector (before remapping) |
| 2 | 21 | ILK: use scoreboard |
| 2 | 20 | Thread synchronisation |
| 2 | 16:0 | Indirect data length in bytes: dword multiple in AVC-IT, VC1-IT and generic modes, 8-dword multiple in AVC-MC mode |
| 3 | 28:0 | Indirect data start, relative to the indirect object base |
| 4.. | | Inline data, always present |

In AVC-IT mode a `MEDIA_OBJECT_EX` describes one macroblock; the BSD writes these commands itself (section 4), so a driver for that
path never builds them. The per-macroblock inline and indirect layouts for AVC-IT, AVC-MC and VC1-IT, and the thread payloads they
produce, are in the Ironlake PRM Vol. 2 Part 2 sections 1.7.3.1 to 1.7.3.6 and 1.8.1.4 to 1.8.1.7; they matter only to the kernel
writer and are not transcribed here (Open gaps, main document).

### 2.10 Hardware scoreboard (ILK)

With the scoreboard enabled each thread carries an (X, Y) position and a colour. Before dispatch, the VFE checks the dependencies
selected by the mask: for each, the position (X + dX, Y + dY) of the same colour must have no thread in flight that was dispatched
earlier. The stalling type holds the dispatch until that thread ends. intel-vaapi-driver sets mask 0xFF with deltas (dX, dY): (-1, 0),
(0, -1), (1, -1), (-1, -1), (-1, 1), (0, -2), (1, -2), (-1, -2), which covers the H.264 intra and MBAFF neighbours, and runs an extra
kernel (`i965_avc_hw_scoreboard.c`) over the BSD's output to fill the scoreboard fields of each `MEDIA_OBJECT_EX` before executing
it. Errata: a sync flush through INSTPM (main document 5.1) must not be used while a scoreboard kernel is running.

## 3. MPEG-2 on the media pipeline

### 3.1 VLD mode (965GM, G4X, ILK)

The VFE parses macroblock headers and coefficients of one slice and spawns one thread per macroblock. The driver gives it one
`MEDIA_OBJECT` per slice.

`VLD_STATE` (memory, 4 dwords, pointed to by `MEDIA_STATE_POINTERS` dword 1 with the extended bit set):

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:28 | f_code[1][1] |
| 0 | 27:24 | f_code[1][0] |
| 0 | 23:20 | f_code[0][1] |
| 0 | 19:16 | f_code[0][0] |
| 0 | 15:14 | intra_dc_precision |
| 0 | 13:12 | picture_structure: 1 top field, 2 bottom field, 3 frame |
| 0 | 11 | top_field_first; for a field P picture that is the second field, the PRM redefines it as "the reference field of the opposite parity is in this frame" |
| 0 | 10 | frame_pred_frame_dct |
| 0 | 9 | concealment_motion_vectors |
| 0 | 8 | q_scale_type |
| 0 | 7 | intra_vlc_format |
| 0 | 6 | alternate_scan |
| 1 | 10:9 | picture_coding_type: 1 I, 2 P, 3 B |
| 2 | 31:0 | Kernel remap table, selectors 0..7, 4 bits each (selector 0 in bits 3:0) |
| 3 | 31:0 | Kernel remap table, selectors 8..15 (frame pictures only; reserved on 965GM per erratum) |

Kernel selection: the VFE derives a selector from the macroblock type and looks it up in the remap table to get the interface
descriptor index.

| Selector | Frame picture | Field picture |
|---|---|---|
| 0 | Intra | Intra |
| 1 | Forward, frame prediction | Forward, field prediction |
| 2 | Forward, field prediction | Forward, 16x8 |
| 3 | Dual prime | Dual prime |
| 4 | Backward, frame prediction | Backward, field |
| 5 | Backward, field prediction | Backward, 16x8 |
| 6 | Bidirectional, frame prediction | Bidirectional, field |
| 7 | Bidirectional, field prediction | Bidirectional, 16x8 |
| 8..15 | Same as 0..7 with field DCT (frame pictures only) | - |

The VFE handles skipped macroblocks itself (it spawns the right prediction thread), detects the second field, and converts dual-prime
prediction into ordinary bidirectional field prediction (two or four motion vectors), so no separate dual-prime kernel is needed.

`MEDIA_OBJECT` in VLD mode (6 dwords):

| Dword | Bits | Field |
|---|---|---|
| 2 | 16:0 | Slice data length in bytes, from the byte that holds the first macroblock bit |
| 3 | 28:0 | Slice data start (indirect object base relative) |
| 4 | 30:24 | Slice horizontal position (macroblocks) |
| 4 | 22:16 | Slice vertical position (macroblocks) |
| 4 | 14:8 | Macroblock count (intel-vaapi-driver writes 127: decode to the end of the slice) |
| 4 | 2:0 | Bit offset of the first macroblock in the first byte |
| 5 | 28:24 | quantiser_scale_code of the slice |

intel-vaapi-driver programs a slice as: length = slice size - (macroblock offset / 8), start = slice offset + (macroblock offset / 8),
bit offset = macroblock offset & 7. For field pictures on chips where it detects the need, it halves the vertical position.

Thread payload in VLD mode (one root thread per macroblock; registers of the kernel):

| Register | Bits | Content |
|---|---|---|
| R0.5 | 7:0 | Fixed-function thread ID (needed to end the thread) |
| R0.4 | | Binding table pointer |
| R0.2 | | Interface descriptor pointer |
| R1.0 | 31:28 | motion_vertical_field_select bits |
| R1.0 | 27 | Second field |
| R1.0 | 25:24 | Motion type |
| R1.0 | 21 | DCT type (field DCT) |
| R1.0 | 18, 17, 16 | Macroblock motion backward, forward, intra |
| R1.2 | 19:18 | Picture coding type |
| R1.2 | 17:16 | Picture structure |
| R1.2 | 14:13 | intra_dc_precision |
| R1.2 | 12 | Disable mismatch control |
| R1.2 | 11:6 | Coded block pattern |
| R1.2 | 5 | q_scale_type |
| R1.2 | 4:0 | quantiser_scale_code |
| R1.3 | 26:20 | Macroblock vertical position |
| R1.3 | 10:4 | Macroblock horizontal position |
| R1.4..R1.7 | | Motion vectors: field 0 forward, field 0 backward, field 1 forward, field 1 backward; vertical in 31:16, horizontal in 15:0 |
| R2.. | | DCT coefficients: 4 registers per coded block, blocks in the order Y0, Y1, Y2, Y3, Cb, Cr, each block 64 16-bit words in raster order |

If the interface descriptor asks for constants, they are delivered from R1 and everything above moves up by the constant read length.

### 3.2 What intel-vaapi-driver supplies around VLD mode

- Surfaces: the destination and reference pictures as three planes (Y, U, V), each a 2D `R8_SINT` surface; for field pictures the
  surface uses vertical line stride (every other line) and a vertical offset for the bottom field. Binding table: entries 0-2 the
  destination planes (with an extra entry for field pictures), then forward and backward references.
- Interface descriptors: 15 kernels (frame: intra, forward, backward, bidirectional, field prediction in frame forward/backward/
  bidirectional; field: intra, forward, forward 16x8, backward, backward 16x8, bidirectional, bidirectional 16x8; plus a library
  kernel) with constant read length 30 and offset 0.
- Constant buffer: intra quantiser matrix at byte 0 (64 bytes, converted from zigzag to raster order), non-intra matrix at 64, an IDCT
  table at 128, then 8 dwords holding the library kernel address.
- The kernels are binary EU programs shipped with intel-vaapi-driver; writing equivalents needs the EU ISA
  ([ExecutionUnitIsa.md](ExecutionUnitIsa.md)) and the payload above.

### 3.3 IS mode (all chips)

The driver decodes the bitstream on the CPU and gives the hardware one `MEDIA_OBJECT` per macroblock; the VFE only reorders the
coefficients (inverse scan) and builds the payload. Inline data (10 dwords from dword 4): dword 4 holds motion vertical field selects,
second field, motion type, DCT type and the motion/intra flags in the same bits as R1.0 above; dword 6 bits 11:6 the coded block
pattern; dwords 8-11 the four motion vectors; dword 12 picture coding type and structure; dword 13 vertical position in bits 26:20 and
horizontal in 10:4. Indirect data is a list of coefficient dwords: bits 31:16 the value, bits 6:1 the raster index, bit 0 "last
coefficient of the block". No open driver uses IS mode on these chips.

## 4. The BSD unit and H.264 (G4X hardware, used on ILK)

### 4.1 Overview

The BSD (bit-serial decoder) has its own command streamer, the video ring at MMIO 0x4000 (main document 13). It entropy-decodes an
H.264 slice (CABAC or CAVLC), predicts motion vectors and writes two buffers:

- an **AVC-IT command buffer**: one `MEDIA_OBJECT_EX` per macroblock (64 bytes each, AVC-IT mode inline data), and
- an **AVC-IT data buffer**: the macroblocks' motion vectors, weights and residual coefficients, the indirect data of those commands.

The render ring then executes the command buffer as a batch on the media pipeline (AVC-IT mode), where driver kernels do the inverse
transform, intra prediction and motion compensation; a second media pass runs the in-loop deblocking filter (ILDB) kernels.

MMIO on the video ring:

| Offset | Name | Fields |
|---|---|---|
| 0x4400 | AVC BSD error status | Bit 3 premature completion, bit 2 MPR (motion vector out of range), bit 1 VLD, bit 0 BSD; write 1 to clear |
| 0x4404 | AVC BSD error count | Bits 11:0, saturating |

### 4.2 Commands

Header: command type 3, pipeline 2, opcode 4, sub-opcode in bits 23:16: 0x74000000 + (sub << 16) + (length - 2).

| Command | Sub | Dwords |
|---|---|---|
| `AVC_BSD_IMG_STATE` | 0 | 6 |
| `AVC_BSD_QM_STATE` | 1 | 2 + matrices |
| `AVC_BSD_SLICE_STATE` | 2 | up to 114 |
| `AVC_BSD_BUF_BASE_STATE` | 3 | 74 |
| `BSD_IND_OBJ_BASE_ADDR` | 4 | 3 |
| `AVC_BSD_OBJECT` | 8 | G4X 8 (9 when encrypted); ILK 16 |

Sequence per picture (PRM section 2.6.1; intel-vaapi-driver `i965_avc_bsd_pipeline`):

1. `BSD_IND_OBJ_BASE_ADDR`: dword 1 bits 31:12 base of the bitstream buffer; dword 2 bits 31:12 upper bound (0 = no check; reads
   beyond the bound return 0).
2. `AVC_BSD_IMG_STATE`.
3. `AVC_BSD_QM_STATE` if the picture has scaling matrices.
4. Per slice: `AVC_BSD_SLICE_STATE` (not for I slices, and not when there are no weights to send), `AVC_BSD_BUF_BASE_STATE`,
   `AVC_BSD_OBJECT`.
5. A **phantom slice** after the last slice: `AVC_BSD_OBJECT` with length 0, start 0, all other dwords 0 except dword 6 = the
   picture's macroblock count (see 4.7). It lets the error concealment fill any macroblocks the real slices left out.
6. `MI_FLUSH`, then (as for any ring) a store-dword and user interrupt to mark completion.

### 4.3 `AVC_BSD_IMG_STATE`

| Dword | Bits | Field |
|---|---|---|
| 1 | 15:0 | Frame size in macroblocks (must be below 0x8000) |
| 2 | 23:16 | Frame height in macroblocks |
| 2 | 7:0 | Frame width in macroblocks |
| 3 | 28:24 | Second chroma QP offset |
| 3 | 20:16 | Chroma QP offset |
| 3 | 15 | ILDB data special scan order |
| 3 | 14 | AVC-IT command special scan order |
| 3 | 13 | AVC-IT data special scan order |
| 3 | 12 | Monochrome prediction weight table mode (intel-vaapi-driver always sets 1, citing a hardware requirement) |
| 3 | 10 | Scaling matrices present |
| 3 | 9:8 | Picture structure: 0 frame, 1 top field, 3 bottom field (2 invalid) |
| 3 | 7:0 | Frame store ID of the current picture (intel-vaapi-driver writes 16) |
| 4 | 31:24 | Residual data offset |
| 4 | 17 | Thread synchronisation overwrite |
| 4 | 16 | Thread synchronisation (make the generated objects synchronised root threads) |
| 4 | 12 | Enable 16 motion vectors per macroblock |
| 4 | 11:10 | chroma_format_idc: 0 monochrome, 1 4:2:0 (4:2:2 and 4:4:4 not supported) |
| 4 | 8 | ILDB data write enable |
| 4 | 7 | Entropy mode: 1 CABAC, 0 CAVLC |
| 4 | 6 | Non-reference picture |
| 4 | 5 | constrained_intra_pred |
| 4 | 4 | direct_8x8_inference |
| 4 | 3 | transform_8x8_mode |
| 4 | 2 | frame_mbs_only |
| 4 | 1 | MBAFF |
| 4 | 0 | field_pic |
| 5 | 31:0 | Header dword the BSD writes for each generated AVC-IT object (intel-vaapi-driver: `MEDIA_OBJECT_EX` with length 12 - 2) |

### 4.4 `AVC_BSD_QM_STATE`

Dword 1: bits 15:8 "use default" flags, bits 7:0 "list present" flags, one per list: 0 intra 4x4 Y, 1 and 2 intra 4x4 chroma
(the PRM's two descriptions swap Cb and Cr between these fields), 3 inter 4x4 Y, 4 and 5 inter 4x4 chroma, 6 intra 8x8 Y, 7 inter
8x8 Y. Then the matrices of the present lists in ascending list order: 16 bytes for each 4x4 list and 64 bytes for each 8x8 list, in
raster order. Length field at most 0x38.

### 4.5 `AVC_BSD_SLICE_STATE`

| Dword | Content |
|---|---|
| 1 | Bit 3 weight/offset list 1 present, bit 2 weight/offset list 0 present, bit 1 reference list 1 present, bit 0 reference list 0 present |
| 2-9 | Reference list 0, 32 entries of one byte |
| 10-17 | Reference list 1 |
| 18-65 | List 0 weight/offset table: 32 references x (Y, Cb, Cr), each a 16-bit value with the weight in the high byte and the offset in the low byte, two per dword |
| 66-113 | List 1 weight/offset table |

Reference entry byte: bit 7 non-existing, bit 6 long-term, bit 5 field (bottom), bits 4:0 frame store ID; a non-existing entry is
0xFF. Frame store IDs 0 and 1 denote the current picture. G4X erratum: a weight of exactly 128 does not fit the byte; the driver must
remap it (on ILK it passes the weight-128 bitmasks in `AVC_BSD_OBJECT` instead). Send only the lists that are present; the length
field is at most 0xD0.

### 4.6 `AVC_BSD_BUF_BASE_STATE` (74 dwords)

| Dword | Bits | Field |
|---|---|---|
| 1 | 31:6 | BSD row-store buffer (64-byte aligned). Size: 1.5 cache lines per macroblock column with MBAFF, 0.75 otherwise; 11520 bytes for a 120-macroblock-wide picture; intel-vaapi-driver allocates 0x3000 |
| 2 | 31:6 | MPR row-store buffer: 1 cache line per macroblock column with MBAFF, 0.5 otherwise (7680 bytes for 120 columns); intel-vaapi-driver allocates 0x2000 |
| 3 | 31:6 | AVC-IT command buffer (64-byte aligned): 1 cache line per macroblock (522240 bytes for 1920x1088) |
| 4 | 31:12 | AVC-IT data buffer base (4 KiB aligned): fixed-size slot per macroblock (16711680 bytes for 1920x1088, i.e. 2 KiB per macroblock); must equal the indirect object base the render pass uses |
| 4 | 11:6 | AVC-IT data write offset, in cache lines from that base; also used for dword 3 of each generated command |
| 5 | 31:6 | ILDB data buffer: 2 cache lines per macroblock (data in one, the second reserved for the kernels); 0 if ILDB data write is off |
| 6-37 | 31:6 | Direct-MV read buffers for reference frame stores 0..31 (top/bottom pairs in intel-vaapi-driver's use); each 557056 bytes for a 1088-line frame (the hardware assumes 128 macroblocks wide) |
| 38 | 31:6 | Direct-MV write buffer, current picture top field (or frame) |
| 39 | 31:6 | Direct-MV write buffer, current picture bottom field |
| 40-73 | 31:0 | POC list: 34 signed 32-bit picture order counts indexed by frame store ID * 2 + bottom; entries 0 and 1 are the current picture's top and bottom POC |

### 4.7 `AVC_BSD_OBJECT`

| Dword | Bits | Field |
|---|---|---|
| 0 | 15:0 | Length - 2: G4X 6 (or 7 with decryption); ILK: intel-vaapi-driver writes 14 (16 dwords); the PRM text says 0x0A, which does not match its own dword list (dwords 3..15) |
| 1 | 31 | Bitstream is AES-128 counter-mode encrypted |
| 1 | 30 | ILK: packet-based bitstream (only with encryption) |
| 1 | 29 | ILK: packet format, 1 = 192-byte packets (0 reserved) |
| 1 | 21:0 | Slice data length in bytes, from the byte holding the first macroblock's first bit to the last macroblock's last byte (no trailing zero bytes or next start code) |
| 2 | 28:0 | Slice data start, relative to the `BSD_IND_OBJ_BASE_ADDR` base (byte aligned) |
| 3 | 31 | Concealment method: 0 intra 16x16 prediction, 1 copy from the reference given in bits 21:16 |
| 3 | 30 | Initialise the current macroblock number from this slice (disables concealment) |
| 3 | 27:24 | Rewind count for concealment |
| 3 | 21:16 | Concealment picture: bit 21 field, bits 20:16 frame store |
| 3 | 14, 12, 10, 8 | Interrupt (1) or conceal silently (0) on: premature completion, MV out of range, entropy error, macroblock header error |
| 3 | 3:0 | Slice type: 0 P, 1 B, 2 I |
| 4 | 29:24 | num_ref_idx_l1 (B slices; else 0) |
| 4 | 21:16 | num_ref_idx_l0 (P and B slices; else 0) |
| 4 | 10:8 | chroma_log2_weight_denom |
| 4 | 2:0 | luma_log2_weight_denom |
| 5 | 31:30 | Weighted prediction: P slice 0 off / 1 explicit; B slice 0 default / 1 explicit / 2 implicit |
| 5 | 29 | Direct prediction: 0 temporal, 1 spatial |
| 5 | 28:27 | disable_deblocking_filter_idc |
| 5 | 25:24 | cabac_init_idc |
| 5 | 21:16 | Slice QP |
| 5 | 11:8 | slice_beta_offset_div2 (signed) |
| 5 | 3:0 | slice_alpha_c0_offset_div2 (signed) |
| 6 | 31:24 | Slice start vertical position (macroblocks) |
| 6 | 23:16 | Slice start horizontal position |
| 6 | 14:0 | First macroblock number (doubled for MBAFF) |
| 7 | 7 | Alternative skipped-macroblock decoding (for encoders that code skips as direct macroblocks with no coefficients); intel-vaapi-driver always sets it |
| 7 | 2:0 | Valid bits in the first byte minus 1: 7 - (bit offset of the first macroblock & 7). Always 7 for CABAC (byte aligned) |
| 8 | 31:0 | AES counter initial value (ILK always present; G4X only when encrypted) |
| 9-11 | | ILK: packet-based decryption parameters (bit vector start bit, total packet count, bit vector surface); 0 otherwise |
| 12 | 31:0 | ILK: luma list 0 weight-is-128 bitmask (bit i for reference i) |
| 13 | 31:0 | ILK: luma list 1 weight-is-128 bitmask |
| 14 | 31:0 | ILK: chroma list 0 weight-is-128 bitmask |
| 15 | 31:0 | ILK: chroma list 1 weight-is-128 bitmask |

Error detection: the only check is that each slice starts where the previous one ended. If it starts earlier, the hardware restarts
there; if later, it fills the gap from `current - rewind` with the concealment method.

Phantom slice dword 6: the PRM says "total macroblocks + 1"; intel-vaapi-driver writes the total macroblock count (halved for a field
picture) and works with that.

CABAC corner case: the hardware skips the slice-header padding itself except when the header ends in the last byte of a cache line;
the driver therefore passes the start of the first macroblock exactly (start = slice offset + header bits / 8).

Encryption: the 16-byte chunk containing the first slice byte must be 16-byte aligned and the data padded to a 16-byte multiple;
all surfaces of a protected context must be in protected memory. No open driver uses it.

### 4.8 Render pass for H.264 (ILK, intel-vaapi-driver `i965_media_h264.c`)

1. After the BSD batch, on the render ring: the media pipeline sequence of 2.2 with `VFE_STATE` mode AVC-IT, `VFE_STATE_EX` with
   the remap table (selectors 0 intra 16x16, 1 intra 8x8, 2 intra 4x4, 3 PCM, 4..15 the inter kernels for frame, field and MBAFF
   pictures), the residual and weight GRF offsets (residual GRF 6, weight GRF 4, sub-field "MV and weight/offset" for P/B pictures,
   "none" for I pictures) and, on ILK, the scoreboard.
2. Write `MI_BATCH_BUFFER_END` after the last command slot of the AVC-IT command buffer (the buffer is allocated with 8 spare
   bytes); with the scoreboard the first half of the buffer is reserved for the scoreboard kernel's output.
3. `MI_BATCH_BUFFER_START` (non-secure, GGTT) into the AVC-IT command buffer.
4. Then a second media pass with the ILDB kernels over the ILDB data buffer, writing the final picture.

The data buffer intel-vaapi-driver allocates is 2 KiB per macroblock (doubled for field pictures); the ILDB buffer 128 bytes per
macroblock.

## 5. Video ring bring-up

See main document 7.3 and 13: same register block as the render ring at 0x4000, `MI_FLUSH` plus `MI_NOOP` as the flush, no logical
contexts, no HWSTAM write. Reset with the media domain of the graphics reset (main document 15.1).
