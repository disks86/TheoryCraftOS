# NV50 (Tesla) video and crypto engines: programming interface

Companion to [NV50Tesla.md](NV50Tesla.md), sections 8.2, 8.3 and 13. That document covers how the engines are found, reset, loaded
with microcode and how their interrupts are handled. This one covers what the driver and user space send to them: the host
registers of the VP2 xtensa engines, the user-mode method interfaces of the VP2 (G84-G96, GT200) and VP3/VP4 (G98, MCP77/79,
GT215-GT218) decoders, the PCIPHER class (G84-G96, GT200) and the SEC class (G98, MCP77/79).

Sources: Mesa `src/gallium/drivers/nouveau/nv50/nv84_video*.c` (VP2), `nv98_video*.c` and `../nouveau_vp3_video*.c` (VP3/VP4);
envytools `rnndb/vdec/vp2/xtensa.xml`, `docs/hw/vdec/vp2/xtensa.rst`, `rnndb/vdec/vp2/pcipher.xml` (registers) and
`rnndb/vdec/vp2/cipher_fifo.xml` (class methods), `docs/hw/fifo/puller.rst`; Linux `nvkm/engine/xtensa.c`, `cipher/g84.c`,
`msvld`, `mspdec`, `msppp`, `sec`, and `nvkm/engine/device/base.c` for which chip exposes which class. Values in the tables are the ones those sources write; where a field has no name in any of them it is
called unknown and Mesa's value is given.

The microcode of these engines (the `nv84_xuc*` xtensa images, the `nvXX_fuc08*` falcon images and the `vuc-*` VP3/VP4 kernels) is
NVIDIA's and is not in linux-firmware; nvkm and Mesa only name the files. The method interfaces below are therefore interfaces of that
microcode, not of hardware, and change if other microcode is loaded.

## 1. Engines, classes and channels

| Generation | Chips | Engine (address) | Class | Microcode |
|---|---|---|---|---|
| VP2 | G84, G86, G92, G94, G96, GT200 | PBSP (`0x103000`, xtensa) | 74b0 | `nouveau/nv84_xuc103` (host loads it, NV50Tesla.md 8.3) plus the user-space kernel `nouveau/nv84_bsp-h264` |
| VP2 | same | PVP (`0x00f000`, xtensa) | 7476 | `nouveau/nv84_xuc00f` plus `nv84_vp-h264-1`, `nv84_vp-h264-2`, `nv84_vp-mpeg12` |
| VP2 | same | PCIPHER (`0x102000`) | 74c1 | none (fixed-function) |
| VP3 | G98, MCP77, MCP79 | MSVLD (`0x084000`, falcon) | 88b1 | `nvXX_fuc084` + user-space `vuc-vp3-*` |
| VP3 | same | MSPDEC (`0x085000`) | 88b2 | `nvXX_fuc085` |
| VP3 | same | MSPPP (`0x086000`) | 88b3 | `nvXX_fuc086` |
| VP3 | same | SEC (`0x087000`) | 88b4 | built into nvkm (`sec/fuc/g98.fuc0s`, NV50Tesla.md 8.2); no file is loaded |
| VP4 | GT215, GT216, GT218 | MSVLD, MSPDEC, MSPPP | 85b1, 85b2, 85b3 | `nvXX_fuc08N` + user-space `vuc-*` |
| VP4 | MCP89 | MSVLD, MSPDEC, MSPPP | 86b1, 85b2, 85b3 | same |

(Classes as nvkm exposes them per chip; Mesa asks for whichever of the listed classes the kernel offers.)

Mesa picks the VP3 kernel files (`vuc-vp3-mpeg12-0`, `vuc-vp3-vc1-0`, `vuc-vp3-h264-0`) for chipsets below 0xa3 and for 0xaa and
0xac (MCP77, MCP79), and the VP4 files (`vuc-mpeg12-0`, `vuc-vc1-0`, `vuc-h264-0`) for 0xa3, 0xa5, 0xa8 and 0xaf.

VP2: Mesa opens one channel per engine (BSP and VP each get their own channel; the methods below are relative to the object bound on
it). VP3/VP4: one channel, with MSVLD on subchannel 5, MSPDEC on 6 and MSPPP on 7.

Methods 0x180-0x1fc of every class are "object" methods: PFIFO looks the data word up in the channel's RAMHT and passes the DMA
object's instance address to the engine instead of the handle (envytools `fifo/puller.rst`). All DMA slots below are filled that way.

## 2. VP2 xtensa host interface (PVP and PBSP)

Register offsets are relative to the engine base plus 0xc00 (PVP `0x00fc00`, PBSP `0x103c00`); NV50Tesla.md 8.3 gives the load sequence.

| Offset | Name | Meaning |
|---|---|---|
| 0x00c | UPARM_IDX | Index for UPARM |
| 0x010 | UPARM | User parameter word at UPARM_IDX (the 0x400-0x4fc methods land here, below) |
| 0x014, 0x018 | FIFO_MTHD, FIFO_DATA | Head of the method FIFO |
| 0x01c | FIFO_STATUS | Bit 0 = empty |
| 0x020 | INTR | W1C. Bit 2 X2H (the core signalled the host), 3 VM_FAULT, 4 WATCHDOG, 5 LIMIT_FAULT |
| 0x028, 0x02c | CHANNEL_CUR, CHANNEL_NEXT | Channel instance of the current and next context |
| 0x030 + 0xc × r, r < 16 | XT_REGION_BASE[r] | Window r base address >> 8 |
| 0x034 + 0xc × r | XT_REGION_SETUP[r] | Bits 3:0 DMA slot, bit 4 mode (0 = through a DMA object, 1 = physical), bits 6:5 physical target (0 VRAM), bits 9:8 endian swap size (0 none, 1 2 bytes, 2 4 bytes, 3 8 bytes), bit 10 swap enable |
| 0x038 + 0xc × r | XT_REGION_LIMIT[r] | Window r limit >> 8 |
| 0x0fc | HOST_IO_INDEX | Index register for host I/O |
| 0x104, 0x10c | (no name) | Read by nvkm's interrupt handler: when they read 0x10001 and 0x200, CHANNEL_CUR is not 0 and INTR is clear after the acknowledge, nvkm sets FIFO_CTRL (that is how the method FIFO is first opened after the microcode starts). Meaning of the values not documented |
| 0x108, 0x110 | (no name) | Written 0x0fffffff and 0x1fffffff at load; meaning not documented |
| 0x124 | XT_INTR_TRIGGER | Bit 0 NMI to the core, bit 1 H2X (host-to-core interrupt) |
| 0x128 | CG | Clock gating (G80_CG layout, NV50Tesla.md 8.3 step 3) |
| 0x130, 0x134 | XT_REG_ADDR, XT_REG_DATA | Access to the core's registers from the host |
| 0x138 | XT_PC | Program counter |
| 0x13c | LIMIT_FAULT_ADDR | Address that raised LIMIT_FAULT |
| 0x148 + 0xc × i, i < 5 | SCRATCH[i] | Scratch words |
| 0x184 | INTR_EN | Host interrupt enables (same bits as INTR) |
| 0x18c, 0x190 | TIME_LOW, TIME_HIGH | Time stamp |
| 0x194 | FIFO_CTRL | PVP: bit 0 UPARM_PULL_ENABLE, bit 4 unknown, bit 8 PFIFO_ACCESS. PBSP: bit 0 UPARM_PULL_ENABLE, bits 4 and 8 unknown, bit 12 PFIFO_ACCESS (envytools `pvp2.xml`, `pbsp.xml`). nvkm writes 0x111 / 0x1111 |
| 0x19c | XT_REGION_SCRATCH | |
| 0x1dc | SCRATCH_X2H | Word from the core to the host |
| 0x1e0 | SCRATCH_H2X | Word from the host to the core (nvkm puts the PMC BOOT_0 value here) |

When FIFO_CTRL bit 0 is set on the host side and the core has also written its own UPARM_PULL_ENABLE register (below), methods
0x400-0x4fc are not queued in the FIFO but written straight into UPARM[(method - 0x400) / 4], which is how the parameter words of
section 3 reach the microcode.

The same engine seen from the core (envytools domains NV_PVP2_XLMI and NV_PBSP_XLMI, offsets in the core's XLMI register space):

| Offset | Name | Meaning |
|---|---|---|
| 0x38000 | UPARM[0x40] | Parameter words |
| 0x38100 + 0x10 × r | XT_REGION_BASE[r], then SETUP (+4), LIMIT (+8), SCRATCH (+0xc) | The 16 windows, same fields as on the host side |
| 0x38208, 0x3820c | CHANNEL_CUR, CHANNEL_NEXT | |
| 0x38210 | DMAOBJ_LOAD | Write-only: bits 15:0 DMA object instance, bits 19:16 DMA slot to load it into |
| 0x38218 | LIMIT_FAULT_ADDR | |
| 0x3821c | INTR | PVP: 4, 5 unknown, 6 VM_FAULT, 7 LIMIT_FAULT, 10, 11 unknown, 12 WATCHDOG, 13 H2X. PBSP: 0 VLD, 1 VUC, 2 MEMIF, 3 LIMIT_FAULT, 4 unknown, 5 WATCHDOG, 6 H2X, 7 unknown, 8 VM_FAULT, 9 unknown |
| 0x38220, 0x38224, 0x38228 | FIFO_DATA, FIFO_MTHD, FIFO_EMPTY | The method FIFO |
| 0x38268 | X2H_INTR | Any write raises the host's X2H interrupt; reads 1 while the host INTR bit is set |
| 0x3826c | X2H_INTR_SCRATCH | |
| 0x38270 | UPARM_PULL_ENABLE | Write-only |
| 0x382b8 | SCRATCH[5] | |
| 0x382cc | PM_SIGNAL | Eight 2-bit fields, each controlling one performance signal (0 nothing, 1 clear, 2 pulse, 3 set): fields 0-3, 6 and 7 unnamed, field 4 PM_TRIGGER, field 5 WRCACHE_FLUSH |
| 0x382d4, 0x382d8 | TIME_LOW, TIME_HIGH | |
| 0x382dc | FIFO_CTRL | As on the host side |
| 0x382e0, 0x382e4 | SCRATCH_X2H, SCRATCH_H2X | |

The core (envytools `vp2/xtensa.rst`): an Xtensa LX processor with windowed registers, 10 interrupts, a 12 KiB instruction cache, a
4 KiB data cache, reset vector 0xc0000020 and an XLMI window of 256 KiB at 0xcffc0000 through which it reaches its engine's
registers (table above).

## 3. VP2 user interface (Mesa `nv84_video*.c`)

### 3.1 Setup, on each engine's channel

1. Method 0x0000: bind the object (class 74b0 on the BSP channel, 7476 on the VP channel).
2. Methods 0x180-0x1a8 (11 words): the VRAM DMA object for every DMA slot; method 0x1b8: the same.
3. Methods 0x600, 0x604, 0x608: address bits 39:32, bits 31:0 and size in bytes of the user-space kernel (BSP: `nv84_bsp-h264`;
   VP: `nv84_vp-h264-1` followed by `nv84_vp-h264-2` at the next 256-byte boundary, or `nv84_vp-mpeg12`).
4. Methods 0x628, 0x62c: a 0x40000-byte scratch buffer: address >> 8 and size.

### 3.2 Per-frame commands

Synchronisation uses the channel semaphore methods of NV50Tesla.Methods.md (0x0010-0x001c) on a fence word in VRAM, plus the
engine's own semaphore write:

| Method | Meaning |
|---|---|
| 0x010-0x01c | PFIFO semaphore: address, value, trigger 1 = acquire (wait until the word equals the value) |
| 0x400-0x4fc | Parameter words for the kernel (UPARM) |
| 0x620, 0x624 | Kernel entry: offset bits 39:32 and 31:0 inside the loaded kernel image (0 for the first kernel, the offset of `-2` for the second H.264 VP pass) |
| 0x300 | Execute (data 0) |
| 0x610, 0x614, 0x618 | Engine semaphore: address high, low, value |
| 0x304 | 0x101 = write the engine semaphore and raise an interrupt |

H.264 frame, as Mesa runs it (the 3D channel first writes 1 to the fence with a query):

- BSP channel: acquire fence == 1; 20 parameter words at 0x400 (bitstream buffer >> 8, the same + 7, bitstream length, the same + 6,
  1, MBRING address >> 8 and frame size, address of the second half of MBRING, VPRING address >> 8 and half size, residual size,
  control size, 0, residual size, residual + control, deblock size, address of the area after them >> 8, 0x654321, 0, 0x100008);
  0x620/0x624 = 0; execute; engine semaphore := 2; 0x304 = 0x101.
- VP channel, pass 1: acquire fence == 2; 15 words at 0x400 (1, macroblock count, 0x3987654, 0x55001, parameter buffer >> 8, VPRING
  residual address >> 8, control size, VPRING >> 8, bitstream length, the last 0x2000 bytes of MBRING >> 8, deblock area >> 8, 0,
  0x100008, output surface >> 8, 0); entry 0; execute.
- VP channel, pass 2: 5 words at 0x400 (0x54530201, parameter buffer >> 8 + 4, deblock area >> 8, output surface >> 8 twice); if
  the frame is a reference, 0x414 = full-frame surface >> 8; entry = offset of the second kernel; execute; engine semaphore := 1;
  0x304 = 0x101.

Buffers: the bitstream buffer (system memory, two halves) starts with a 0x530-byte parameter block, has a second 0x40-word block at
+0x600, and the slice data from +0x700, terminated by the words 0x0b010000, 0, 0x0b010000, 0. VP pass 1 reads a 0x218-byte parameter
structure and pass 2 a 0x38-byte one at +0x400 of a 0x2000-byte parameter buffer (the output format field holds 'NV12' =
0x3231564e). Sizes for a frame of m macroblocks (Mesa): deblock = align(0x30 × m, 0x100), residual = 0x2000 + max(0x32000, 0x600 × m),
control = max(0x10000, align(0x1080 + 0x144 × m, 0x100)); VPRING = 2 × (deblock + residual + control + 0x1000); MBRING = (references +
1) × m × 0x40 + m × 0x100 + 0x2000. Decoder output surfaces use tile mode 0x20 (NV50Tesla.md 9.6).

MPEG-1/2 (VP only, `nv84_vp-mpeg12`): a 0x100-byte header followed by 32 bytes of macroblock information per macroblock, then the
coefficient data (6 × 64 × 8 bytes per macroblock at most). 9 words at 0x400: 0x543210, 0x555001, header address >> 8, macroblock
information >> 8, coefficient data >> 8, output, first and second reference surface >> 8, coefficient data size; entry 0; execute.

The layouts of the parameter structures are in Mesa's `nv84_video_bsp.c` and `nv84_video_vp.c`; most of their fields are named
there only by the value written. The meaning of constants such as 0x654321, 0x3987654 and 0x55001 (Mesa: probably DMA slot numbers,
one per nibble) is not documented.

## 4. VP3/VP4 user interface (Mesa `nv98_video*.c`, `nouveau_vp3_video*.c`)

### 4.1 Setup

1. Bind MSVLD on subchannel 5, MSPDEC on 6, MSPPP on 7.
2. DMA slots at 0x180: 5 words (MSVLD), 6 (MSPDEC), 5 (MSPPP), all the VRAM DMA object.
3. Method 0x200 on each: codec (MSVLD and MSPDEC: 1 MPEG-1/2, 2 VC-1, 3 H.264; MSPPP: 2 for VC-1, 3 otherwise); method 0x204:
   watchdog timeout (Mesa writes 0).
4. Fence: methods 0x240, 0x244, 0x248 = fence address bits 39:32, 31:0, sequence (MSVLD at the fence buffer, MSPDEC at +0x10, MSPPP
   at +0x20); method 0x304 = 0 writes the sequence once (Mesa uses it to test the fence).

### 4.2 Per frame

A per-frame buffer (one of a small ring) holds: 0x000-0x0ff the MSVLD picture parameters, 0x200-0x4ff the MSPDEC picture
parameters, 0x500-0x6ff the "comm" area through which the engines report progress, and the bitstream from 0x700. The bitstream ends
with the end marker twice, each followed by a zero word: 0xb7010000 (MPEG-1/2), 0x0a010000 (VC-1), 0x0b010000 (H.264). Slice
parameters take 0x200 bytes per slice.

MSVLD (bitstream decode):

| Method | Data |
|---|---|
| 0x700 | Command: bits 15:4 slice count (MPEG: number of slices), low bits codec-specific (MPEG: 1 for MPEG-2; VC-1: 2; H.264: 3, bit 20 = slice count bit 12), bit 16 reset the comm area, bit 17 watchdog enable (Mesa sets it), bit 18 report errors to MSPDEC, bit 19 encrypted input |
| 0x704 | Buffer >> 8, plus 1 (stream parameters) |
| 0x708 | Buffer >> 8, plus 7 (bitstream) |
| 0x70c | Comm area >> 8 |
| 0x710 | Sequence |
| 0x400-0x41c | MPEG/VC-1 (5 or 7 words): picture parameters >> 8, intermediate parameters, intermediate data, data size << 8, VC-1 bit-plane buffer and its size (0x400), 0. H.264 (8 words): picture parameters, intermediate parameters, their size << 8, intermediate data, its size << 8, bucket, bucket size << 8, 0 |
| 0x240-0x248 | Fence address and sequence |
| 0x300 | Execute: 0 = run, 1 = run and write the fence when done |

MSPDEC (picture decode): 0x700 caps, 0x704 sequence, 0x708 0 (ignored on these chips), 0x70c kernel sizes (header size << 16 | code
size: header 0x2e0 MPEG, 0x3ac VC-1, 0x370 H.264), 0x710 picture parameters (buffer + 0x200) >> 8, 0x714 intermediate parameters,
0x718 intermediate data, 0x71c and 0x720 (VC-1 and H.264) temporary image >> 8 and bucket, 0x724 comm >> 8, 0x728 kernel image >> 8,
then, by position in Mesa's increasing-method packet, 0x72c the output picture and 0x730, 0x734 the first two reference pictures
(Mesa's comments label them 0x734, 0x72c, 0x730; the packet order decides); 0x400 onward the remaining references (H.264: up to
14 more), 0x438 the slice count (H.264); fence at 0x240-0x248; 0x300 = 1 to run and write the fence.

MSPPP (post-processing, writes the final NV12 planes): 0x700 output stride (bits 31:24 and 23:16) | mode (0x1410 | MPEG-2 for MPEG,
0x1412 VC-1, 0x1413 H.264), 0x704 input stride (31:24, 23:16) | height in macroblocks (15:8) | width in macroblocks (7:0), 0x708-0x714
input luma, second luma field, chroma, second chroma field >> 8, 0x718-0x724 the two output planes (luma and chroma of each field
surface) >> 8; VC-1: 0x400 = quantiser << 11; 0x734 sequence, 0x738 caps (0x10); fence; 0x300 = 1.

The kernel image (`vuc-*`) is up to 0x3f00 bytes, a multiple of 256; trailing words equal to the last word are padding. Its first
part is a header of the size given above. The layout of the comm area (positions and status per slice for MSVLD at 0x000, per
picture for MSPDEC at 0x100) is in Mesa's `nouveau_vp3_video.h`; the picture-parameter structures are in `nouveau_vp3_video_bsp.c`
and `nouveau_vp3_video_vp.c`.

## 5. PCIPHER (G84-G96, GT200): class 74c1

A block cipher engine used for content protection; no free driver uses it beyond nvkm creating the object and handling its
interrupts. Methods (envytools `rnndb/vdec/vp2/cipher_fifo.xml`):

| Method | Name | Data |
|---|---|---|
| 0x100 | NOP | |
| 0x140 | PM_TRIGGER | Performance monitor trigger |
| 0x180, 0x184, 0x188 | DMA_QUERY, DMA_SRC, DMA_DST | DMA objects |
| 0x200-0x20c | KEY[4] | 128-bit key |
| 0x210-0x21c | IV[4] | 128-bit initial vector |
| 0x300 | CRYPT_MODE | Bits 2:0: 1 ECB, 2 CTR, 4 CBC; bit 16 unknown |
| 0x304 | LENGTH | Bytes |
| 0x308, 0x30c | SRC_ADDRESS_HIGH, SRC_ADDRESS_LOW | |
| 0x310, 0x314 | DST_ADDRESS_HIGH, DST_ADDRESS_LOW | |
| 0x318 | LAUNCH | Bits 1:0: 0 COPY, 1 ENCRYPT, 2 DECRYPT; bits 5:4 query: 0 none, 1 write, 2 write and raise an interrupt; bit 8 unknown; bit 12 RESET_TMP (restart the chaining state) |
| 0x31c, 0x320 | QUERY_ADDRESS_HIGH, QUERY_ADDRESS_LOW | |
| 0x324 | QUERY_SEQUENCE | |
| 0x328 | QUERY_GET | Bit 0 = raise an interrupt |

Registers at `0x102000` (envytools `rnndb/vdec/vp2/pcipher.xml`): `0x10200c` (unnamed; nvkm writes 0x10 at init and after
each interrupt), `0x102108` VALID (which state words have been set: bits 1:0, bit 4 DMA_QUERY, ...), `0x102130` INTR and
`0x102140` INTR_EN (bit 0 INVALID_STATE, 1 ILLEGAL_MTHD, 2 ILLEGAL_CLASS, 3, 5 and 6 unknown, 7 QUERY, 8 FAULT), `0x102180`
INSTANCE, `0x102188`/`0x10218c` CHAN_CUR/CHAN_NEXT, `0x102190`/`0x102194` FIFO_MTHD/FIFO_DATA (the failing method), and the current
method state: `0x102244` CRYPT_MODE, `0x102248`-`0x102250` DMA_QUERY/SRC/DST, `0x102254`/`0x102258` query address low/high,
`0x10225c`-`0x102268` source and destination addresses (low, high), `0x102284` QUERY_SEQUENCE, `0x102288` LENGTH, `0x10228c`
LAUNCH. The context image (256 bytes, envytools G84_CRCTX) holds the key, IV and chaining state in an obfuscated form at 0x00-0x3f,
then DMA_QUERY 0x40, CRYPT_MODE 0x44, INSTANCE 0x48, VALID 0x4c, query address 0x50/0x54, DMA_DST 0x58, DMA_SRC 0x5c, destination
address 0x60/0x64, source address 0x68/0x6c, QUERY_SEQUENCE 0x78, LENGTH 0x7c.

## 6. SEC (G98, MCP77, MCP79): class 88b4

SEC replaces PCIPHER on the VP3 chips. Unlike the video engines its microcode is open: nvkm builds it into the driver from
`nvkm/engine/sec/fuc/g98.fuc0s` (Linux; written for nouveau, not NVIDIA's), so the method interface below is that of nvkm's microcode
and is read from its dispatch tables. Another microcode could define other methods.

Methods (a method's data word is checked against a mask of bits that must be 0; a violation raises INVALID_BITFIELD):

| Method | Name | Data |
|---|---|---|
| 0x000, 0x100 | object bind, NOP | Ignored by the microcode |
| 0x140 | PM_TRIGGER | Pulse the engine's PM_TRIGGER performance signal |
| 0x180, 0x184, 0x188 | DMA_QUERY, DMA_SRC, DMA_DST | DMA objects (falcon DMA slots 0, 1, 2) |
| 0x200 | QUERY_ADDRESS_HIGH | Bits 7:0 (address bits 39:32 inside DMA_QUERY) |
| 0x204 | QUERY_ADDRESS_LOW | 16-byte aligned |
| 0x208 | QUERY_COUNTER | Sequence value written by QUERY_GET |
| 0x20c | QUERY_GET | Write 16 bytes at the query address: the sequence, 0, and the 64-bit PTIMER time (low, high word). Bit 0 = then raise the QUERY interrupt (below) |
| 0x210, 0x214 | COND_ADDRESS_HIGH, COND_ADDRESS_LOW | Conditional-execution query address (bits 7:0; 16-byte aligned), in DMA_QUERY |
| 0x218 | COND_MODE | 0 never execute, 1 always, 2 execute if the second word of the query at the cond address is not 0, 3 execute if the two queries at the cond address and +0x10 have equal first and second words, 4 execute if they differ; 5 and above INVALID_ENUM. Only LENGTH is affected |
| 0x21c | WRCACHE_FLUSH | Pulse the engine's write-cache flush |
| 0x300-0x30c | KEY[4] | 128-bit AES key |
| 0x310-0x31c | IV[4] | 128-bit initial vector / chaining value |
| 0x320, 0x324 | SRC_ADDRESS_HIGH, SRC_ADDRESS_LOW | Source in DMA_SRC (bits 7:0; 16-byte aligned) |
| 0x328, 0x32c | DST_ADDRESS_HIGH, DST_ADDRESS_LOW | Destination in DMA_DST (same) |
| 0x330 | MODE | 0 COPY, 1 STORE (write the chaining value to each 16-byte destination block; reads no source), 2 ECB encrypt, 3 ECB decrypt, 4 CBC encrypt, 5 CBC decrypt, 6 PCBC encrypt, 7 PCBC decrypt, 8 CFB encrypt, 9 CFB decrypt, 0xa OFB, 0xb CTR (128-bit counter in IV, +1 per block), 0xc CBC-MAC, 0xd CMAC final step with a complete last block, 0xe CMAC final step with a padded partial last block (one or two sub-key doublings); 0xf and above INVALID_ENUM |
| 0x334 | LENGTH | Bits 27:4 (a multiple of 16 bytes); 0 does nothing. Writing it runs the operation over LENGTH bytes, then advances SRC and DST by LENGTH and keeps the final chaining value as the new IV, so a long buffer can be processed in several LENGTH writes. The MAC modes (0xc-0xe) only read the source; their result is the chaining value, which a following STORE of 16 bytes writes out |

Errors: the microcode puts (method index << 16 | subchannel << 27 | code) in `0x087040` and the data in `0x087044` and raises
falcon interrupt line 6, then waits until the host acknowledges it; codes 0 ILLEGAL_MTHD (any method not listed), 1 INVALID_BITFIELD,
2 INVALID_ENUM, 3 QUERY (the requested QUERY_GET interrupt, not an error). nvkm logs them (NV50Tesla.md 13.5).

Context: 128 bytes, saved and loaded by the microcode on channel switches, the first 128 bytes of the microcode's data segment: words 0x00-0x08 DMA_QUERY,
DMA_SRC, DMA_DST, 0x0c-0x14 query address high/low and counter, 0x18-0x20 cond address high/low and the derived "skip" flag,
0x24-0x30 source and destination address high/low, 0x34 MODE, 0x40-0x4c KEY, 0x50-0x5c IV (`g98.fuc0s`). The host never reads it.

