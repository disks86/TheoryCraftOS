# NVIDIA NV50 (Tesla) PGRAPH context program and context image

Companion to [NV50Tesla.md](NV50Tesla.md). PGRAPH on the NV50 family saves and restores its state with a small microcode program
(the ctxprog) that the driver generates at load time and uploads through `0x400324`/`0x400328`. The same generator also fixes the
size of the per-channel context image and its initial contents (the ctxvals). This file describes both, chip by chip, as a
structured listing. It was produced by a script from the context generator of the Linux nouveau driver
(`nvkm/engine/gr/ctxnv50.c`), translated into the small layout language below so that no source code is reproduced.

The generator runs in two modes over the same description:

1. **Program mode** emits ctxprog instructions (`PROG` lines) into a buffer of at most 512 words. The result is uploaded once.
2. **Values mode** walks the same description again and writes the initial word values (`DEF`, `D`, `X` lines) into a newly
   allocated context image for each channel. The final position is the image size: size in bytes = final word position * 4.

Positions are counted in 32-bit words from the start of the context image:

- Word 1 (byte 4) holds a copy of PGRAPH register `0x400828`.
- The MMIO area starts at word 0x40 (byte 0x100). Every `MMIO r +n` line reserves n words for n consecutive registers starting at r
  and makes the ctxprog save and restore them with a CTX instruction. The `mmio_ddata` part follows in the same area.
- The first transfer area (xfer1) starts at the next multiple of 0x40 words. It holds 8 interleaved strands: word k of strand s is
  at `area_start + s + 8*k`. The area size is `8 * max_strand_length` words, rounded up to a multiple of 0x40.
- The second transfer area (xfer2) follows with the per-TP shader-processor (MPC) state in the same interleaved layout.
- 0x400 words of padding follow the program's state (`let pos += 0x400` at the end of `generate`); the reason is not known.

`SET_XFER_POINTER` takes the area start (in words, loaded with LOAD_SR), `SEEK_1`/`SEEK_2` take the strand length, and
`XFER_1`/`XFER_2` start the transfer of area 1 or 2.

Chip classes used in the conditions:

| Name | Chipsets |
|---|---|
| `chip == 0x50` | G80 |
| `chip < 0xa0` | G80, G84, G86, G92, G94, G96, G98 |
| `chip == 0xa0` | GT200 |
| `NVA3F` | GT215 (0xa3), GT216 (0xa5), GT218 (0xa8), MCP89 (0xaf) |
| `NVAAF` | MCP77/78 (0xaa), MCP79/7A (0xac) |

The ctxprog instruction encoding, the flag numbers and the upload sequence are described in the Firmware and Rendering sections of
the main document. In the `PROG` lines below, `bra FLAG, STATE, label` is a conditional branch, `set FLAG, STATE` sets or clears a
flag, `wait FLAG, STATE` waits for it, `out OP` emits one of the fixed control words (NEWCTX, ENABLE, END, ...), `lsr v` loads the
20-bit scratch register used by the next instruction, `pos n` moves the image position and `name x` defines a branch target.

## Listing

Layout language used below (one statement per line, indentation = nesting):

- `MMIO r +n`      the ctxprog saves/restores n consecutive PGRAPH registers starting at r; their n words follow in the
                   context image (the MMIO area, one word per register).
- `DEF r = v`      initial (default) value of register r inside the MMIO area most recently declared that covers r.
- `D n x v`        n words of the "ddata" block of the MMIO area, all with initial value v (0 when not written).
- `X n x v`        n words of the current xfer strand, initial value v. Strand words are 8 words apart in the image
                   (word k of strand s is at image word strand_base + s + 8*k).
- `strand s`       continue in strand s of the current xfer area (position = area offset + s).
- `call name`      insert the words of block `name` here.
- `PROG ...`       a ctxprog instruction is emitted at this point (see the main document for the encoding).
- `units`          the value of register 0x001540 (bits 0-15 TP enable, 16-23 ROP/partition enable, 24-27 MP enable).
- `chip`           the chipset number (0x50, 0x84, ... 0xaf); `NVA3F` = chip in 0xa3..0xa8 or 0xaf; `NVAAF` = 0xaa..0xac.
- `; text`         what the word holds (method or register name, and the meaningful bit mask where known).


### generate

```
PROG set STATE, RUNNING
PROG set XFER_SWITCH, ENABLE
PROG bra AUTO_SAVE, PENDING, cp_setup_save
PROG bra USER_SAVE, PENDING, cp_setup_save
PROG name cp_check_load
PROG bra AUTO_LOAD, PENDING, cp_setup_auto_load
PROG bra USER_LOAD, PENDING, cp_setup_load
PROG bra ALWAYS, TRUE, cp_prepare_exit
PROG name cp_setup_auto_load
PROG out DISABLE1
PROG out DISABLE2
PROG out ENABLE
PROG out NEXT_TO_SWAP
PROG set UNK01, SET
PROG name cp_setup_load
PROG out NEWCTX
PROG wait NEWCTX, BUSY
PROG set UNK1D, CLEAR
PROG set SWAP_DIRECTION, LOAD
PROG bra UNK0B, SET, cp_prepare_exit
PROG bra ALWAYS, TRUE, cp_swap_state
PROG name cp_setup_save
PROG set UNK1D, SET
PROG wait STATUS, BUSY
PROG wait INTR, PENDING
PROG bra STATUS, BUSY, cp_setup_save
PROG set UNK01, SET
PROG set SWAP_DIRECTION, SAVE
; general PGRAPH state
PROG name cp_swap_state
PROG set UNK03, SET
PROG pos 0x00004/4
MMIO 0x400828 +1
PROG pos 0x00100/4
call mmio
call xfer1
call xfer2
PROG bra SWAP_DIRECTION, SAVE, cp_check_load
PROG set UNK20, SET
PROG set SWAP_DIRECTION, SAVE
PROG lsr base_pos
PROG out SET_XFER_POINTER
PROG lsr 4
PROG out SEEK_1
PROG out XFER_1
PROG wait XFER, BUSY
PROG name cp_prepare_exit
PROG set UNK01, CLEAR
PROG set UNK03, CLEAR
PROG set UNK1D, CLEAR
PROG bra USER_SAVE, PENDING, cp_exit
PROG out NEXT_TO_CURRENT
PROG name cp_exit
PROG set USER_SAVE, NOT_PENDING
PROG set USER_LOAD, NOT_PENDING
PROG set XFER_SWITCH, DISABLE
PROG set STATE, STOPPED
PROG out END
let pos += 0x400
```

### mmio

```
units = MMIO[0x001540]
; 0800: DISPATCH
MMIO 0x400808 +7
DEF 0x400814 = 0x00000030
MMIO 0x400834 +0x32
if chip == 0x50:
  DEF 0x400834 = 0xff400040
  DEF 0x400838 = 0xfff00080
  DEF 0x40083c = 0xfff70090
  DEF 0x400840 = 0xffe806a8
DEF 0x400844 = 0x00000002
if NVA3F:
  DEF 0x400894 = 0x00001000
DEF 0x4008e8 = 0x00000003
DEF 0x4008ec = 0x00001000
if chip == 0x50:
  MMIO 0x400908 +0xb
elif chip < 0xa0:
  MMIO 0x400908 +0xc
else:
  MMIO 0x400908 +0xe
if chip >= 0xa0:
  MMIO 0x400b00 +0x1
if NVA3F:
  MMIO 0x400b10 +0x1
  DEF 0x400b10 = 0x0001629d
  MMIO 0x400b20 +0x1
  DEF 0x400b20 = 0x0001629d
call mmio_ddata
; 0C00: VFETCH
MMIO 0x400c08 +0x2
DEF 0x400c08 = 0x0000fe0c
; 1000
if chip < 0xa0:
  MMIO 0x401008 +0x4
  DEF 0x401014 = 0x00001000
elif not NVA3F:
  MMIO 0x401008 +0x5
  DEF 0x401018 = 0x00001000
else:
  MMIO 0x401008 +0x5
  DEF 0x401018 = 0x00004000
; 1400
MMIO 0x401400 +0x8
MMIO 0x401424 +0x3
if chip == 0x50:
  DEF 0x40142c = 0x0001fd87
else:
  DEF 0x40142c = 0x00000187
MMIO 0x401540 +0x5
DEF 0x401550 = 0x00001018
; 1800: STREAMOUT
MMIO 0x401814 +0x1
DEF 0x401814 = 0x000000ff
if chip == 0x50:
  MMIO 0x40181c +0xe
  DEF 0x401850 = 0x00000004
elif chip < 0xa0:
  MMIO 0x40181c +0xf
  DEF 0x401854 = 0x00000004
else:
  MMIO 0x40181c +0x13
  DEF 0x401864 = 0x00000004
; 1C00
MMIO 0x401c00 +0x1
select chip:
  case 0x50:
    DEF 0x401c00 = 0x0001005f
  case 0x84:
  case 0x86:
  case 0x94:
    DEF 0x401c00 = 0x044d00df
  case 0x92:
  case 0x96:
  case 0x98:
  case 0xa0:
  case 0xaa:
  case 0xac:
    DEF 0x401c00 = 0x042500df
  case 0xa3:
  case 0xa5:
  case 0xa8:
  case 0xaf:
    DEF 0x401c00 = 0x142500df
; 2000
; 2400
MMIO 0x402400 +0x1
if chip == 0x50:
  MMIO 0x402408 +0x1
else:
  MMIO 0x402408 +0x2
DEF 0x402408 = 0x00000600
; 2800: CSCHED
MMIO 0x402800 +0x1
if chip == 0x50:
  DEF 0x402800 = 0x00000006
; 2C00: ZCULL
MMIO 0x402c08 +0x6
if chip != 0x50:
  DEF 0x402c14 = 0x01000000
DEF 0x402c18 = 0x000000ff
if chip == 0x50:
  MMIO 0x402ca0 +0x1
else:
  MMIO 0x402ca0 +0x2
if chip < 0xa0:
  DEF 0x402ca0 = 0x00000400
elif not NVA3F:
  DEF 0x402ca0 = 0x00000800
else:
  DEF 0x402ca0 = 0x00000400
MMIO 0x402cac +0x4
; 3000: ENG2D
MMIO 0x403004 +0x1
DEF 0x403004 = 0x00000001
; 3400
if chip >= 0xa0:
  MMIO 0x403404 +0x1
  DEF 0x403404 = 0x00000001
; 5000: CCACHE
MMIO 0x405000 +0x1
select chip:
  case 0x50:
    DEF 0x405000 = 0x00300080
  case 0x84:
  case 0xa0:
  case 0xa3:
  case 0xa5:
  case 0xa8:
  case 0xaa:
  case 0xac:
  case 0xaf:
    DEF 0x405000 = 0x000e0080
  case 0x86:
  case 0x92:
  case 0x94:
  case 0x96:
  case 0x98:
    DEF 0x405000 = 0x00000080
MMIO 0x405014 +0x1
DEF 0x405014 = 0x00000004
MMIO 0x40501c +0x1
MMIO 0x405024 +0x1
MMIO 0x40502c +0x1
; 6000?
if chip == 0x50:
  MMIO 0x4063e0 +0x1
; 6800: M2MF
if chip < 0x90:
  MMIO 0x406814 +0x2b
  DEF 0x406818 = 0x00000f80
  DEF 0x406860 = 0x007f0080
  DEF 0x40689c = 0x007f0080
else:
  MMIO 0x406814 +0x4
  if chip == 0x98:
    DEF 0x406818 = 0x00000f80
  else:
    DEF 0x406818 = 0x00001f80
  if NVA3F:
    DEF 0x40681c = 0x00000030
  MMIO 0x406830 +0x3
; 7000: per-ROP group state
for i in 0 .. 8-1:
  if units & (1<<(i+16)):
    MMIO 0x407000 + (i<<8) +3
    if chip == 0x50:
      DEF 0x407000 + (i<<8) = 0x1b74f820
    elif chip != 0xa5:
      DEF 0x407000 + (i<<8) = 0x3b74f821
    else:
      DEF 0x407000 + (i<<8) = 0x7b74f821
    DEF 0x407004 + (i<<8) = 0x89058001
    if chip == 0x50:
      MMIO 0x407010 + (i<<8) +1
    elif chip < 0xa0:
      MMIO 0x407010 + (i<<8) +2
      DEF 0x407010 + (i<<8) = 0x00001000
      DEF 0x407014 + (i<<8) = 0x0000001f
    else:
      MMIO 0x407010 + (i<<8) +3
      DEF 0x407010 + (i<<8) = 0x00001000
      if chip != 0xa5:
        DEF 0x407014 + (i<<8) = 0x000000ff
      else:
        DEF 0x407014 + (i<<8) = 0x000001ff
    MMIO 0x407080 + (i<<8) +4
    if chip != 0xa5:
      DEF 0x407080 + (i<<8) = 0x027c10fa
    else:
      DEF 0x407080 + (i<<8) = 0x827c10fa
    if chip == 0x50:
      DEF 0x407084 + (i<<8) = 0x000000c0
    else:
      DEF 0x407084 + (i<<8) = 0x400000c0
    DEF 0x407088 + (i<<8) = 0xb7892080
    if chip < 0xa0:
      MMIO 0x407094 + (i<<8) +1
    elif not NVA3F:
      MMIO 0x407094 + (i<<8) +3
    else:
      MMIO 0x407094 + (i<<8) +4
      DEF 0x4070a0 + (i<<8) = 1
MMIO 0x407c00 +0x3
if chip < 0x90:
  DEF 0x407c00 = 0x00010040
elif chip < 0xa0:
  DEF 0x407c00 = 0x00390040
else:
  DEF 0x407c00 = 0x003d0040
DEF 0x407c08 = 0x00000022
if chip >= 0xa0:
  MMIO 0x407c10 +0x3
  MMIO 0x407c20 +0x1
  MMIO 0x407c2c +0x1
if chip < 0xa0:
  MMIO 0x407d00 +0x9
else:
  MMIO 0x407d00 +0x15
if chip == 0x98:
  DEF 0x407d08 = 0x00380040
else:
  if chip < 0x90:
    DEF 0x407d08 = 0x00010040
  elif chip < 0xa0:
    DEF 0x407d08 = 0x00390040
  else:
    if ram_type != GDDR5:
      DEF 0x407d08 = 0x003d0040
    else:
      DEF 0x407d08 = 0x003c0040
  DEF 0x407d0c = 0x00000022
; 8000+: per-TP state
for i in 0 .. 10-1:
  if units & (1<<i):
    if chip < 0xa0:
      let base = 0x408000 + (i<<12)
    else:
      let base = 0x408000 + (i<<11)
    if chip < 0xa0:
      let offset = base + 0xc00
    else:
      let offset = base + 0x80
    MMIO offset + 0x00 +1
    DEF offset + 0x00 = 0x0000ff0a
    MMIO offset + 0x08 +1
    ; per-MP state
    for j in 0 .. (chip < 0xa0 ? 2 : 4)-1:
      if not (units & (1 << (j+24))): skip
      if chip < 0xa0:
        let offset = base + 0x200 + (j<<7)
      else:
        let offset = base + 0x100 + (j<<7)
      MMIO offset +0x20
      DEF offset + 0x00 = 0x01800000
      DEF offset + 0x04 = 0x00160000
      DEF offset + 0x08 = 0x01800000
      DEF offset + 0x18 = 0x0003ffff
      select chip:
        case 0x50:
          DEF offset + 0x1c = 0x00080000
        case 0x84:
          DEF offset + 0x1c = 0x00880000
        case 0x86:
          DEF offset + 0x1c = 0x018c0000
        case 0x92:
        case 0x96:
        case 0x98:
          DEF offset + 0x1c = 0x118c0000
        case 0x94:
          DEF offset + 0x1c = 0x10880000
        case 0xa0:
        case 0xa5:
          DEF offset + 0x1c = 0x310c0000
        case 0xa3:
        case 0xa8:
        case 0xaa:
        case 0xac:
        case 0xaf:
          DEF offset + 0x1c = 0x300c0000
      DEF offset + 0x40 = 0x00010401
      if chip == 0x50:
        DEF offset + 0x48 = 0x00000040
      else:
        DEF offset + 0x48 = 0x00000078
      DEF offset + 0x50 = 0x000000bf
      DEF offset + 0x58 = 0x00001210
      if chip == 0x50:
        DEF offset + 0x5c = 0x00000080
      else:
        DEF offset + 0x5c = 0x08000080
      if chip >= 0xa0:
        DEF offset + 0x68 = 0x0000003e
    if chip < 0xa0:
      MMIO base + 0x300 +0x4
    else:
      MMIO base + 0x300 +0x5
    if chip == 0x50:
      DEF base + 0x304 = 0x00007070
    elif chip < 0xa0:
      DEF base + 0x304 = 0x00027070
    elif not NVA3F:
      DEF base + 0x304 = 0x01127070
    else:
      DEF base + 0x304 = 0x05127070
    if chip < 0xa0:
      MMIO base + 0x318 +1
    else:
      MMIO base + 0x320 +1
    if chip == 0x50:
      DEF base + 0x318 = 0x0003ffff
    elif chip < 0xa0:
      DEF base + 0x318 = 0x03ffffff
    else:
      DEF base + 0x320 = 0x07ffffff
    if chip < 0xa0:
      MMIO base + 0x324 +5
    else:
      MMIO base + 0x328 +4
    if chip < 0xa0:
      MMIO base + 0x340 +9
      let offset = base + 0x340
    elif not NVA3F:
      MMIO base + 0x33c +0xb
      let offset = base + 0x344
    else:
      MMIO base + 0x33c +0xd
      let offset = base + 0x344
    DEF offset + 0x0 = 0x00120407
    DEF offset + 0x4 = 0x05091507
    if chip == 0x84:
      DEF offset + 0x8 = 0x05100202
    else:
      DEF offset + 0x8 = 0x05010202
    DEF offset + 0xc = 0x00030201
    if chip == 0xa3:
      MMIO base + 0x36c +1
    MMIO base + 0x400 +2
    DEF base + 0x404 = 0x00000040
    MMIO base + 0x40c +2
    DEF base + 0x40c = 0x0d0c0b0a
    DEF base + 0x410 = 0x00141210
    if chip < 0xa0:
      let offset = base + 0x800
    else:
      let offset = base + 0x500
    MMIO offset +6
    DEF offset + 0x0 = 0x000001f0
    DEF offset + 0x4 = 0x00000001
    DEF offset + 0x8 = 0x00000003
    if chip == 0x50 or NVAAF:
      DEF offset + 0xc = 0x00008000
    DEF offset + 0x14 = 0x00039e00
    MMIO offset + 0x1c +2
    if chip == 0x50:
      DEF offset + 0x1c = 0x00000040
    else:
      DEF offset + 0x1c = 0x00000100
    DEF offset + 0x20 = 0x00003800
    if chip >= 0xa0:
      MMIO base + 0x54c +2
      if not NVA3F:
        DEF base + 0x54c = 0x003fe006
      else:
        DEF base + 0x54c = 0x003fe007
      DEF base + 0x550 = 0x003fe000
    if chip < 0xa0:
      let offset = base + 0xa00
    else:
      let offset = base + 0x680
    MMIO offset +1
    DEF offset = 0x00404040
    if chip < 0xa0:
      let offset = base + 0xe00
    else:
      let offset = base + 0x700
    MMIO offset +2
    if chip < 0xa0:
      DEF offset = 0x0077f005
    elif chip == 0xa5:
      DEF offset = 0x6cf7f007
    elif chip == 0xa8:
      DEF offset = 0x6cfff007
    elif chip == 0xac:
      DEF offset = 0x0cfff007
    else:
      DEF offset = 0x0cf7f007
    if chip == 0x50:
      DEF offset + 0x4 = 0x00007fff
    elif chip < 0xa0:
      DEF offset + 0x4 = 0x003f7fff
    else:
      DEF offset + 0x4 = 0x02bf7fff
    MMIO offset + 0x2c +1
    if chip == 0x50:
      MMIO offset + 0x50 +9
      DEF offset + 0x54 = 0x000003ff
      DEF offset + 0x58 = 0x00000003
      DEF offset + 0x5c = 0x00000003
      DEF offset + 0x60 = 0x000001ff
      DEF offset + 0x64 = 0x0000001f
      DEF offset + 0x68 = 0x0000000f
      DEF offset + 0x6c = 0x0000000f
    elif chip < 0xa0:
      MMIO offset + 0x50 +1
      MMIO offset + 0x70 +1
    else:
      MMIO offset + 0x50 +1
      MMIO offset + 0x60 +5
```

### mmio_ddata

```
let base = pos
; tesla state
D 1 x 0  ; 00000001 UNK0F90
D 1 x 0  ; 00000001 UNK135C
; SRC_TIC state
D 1 x 0  ; 00000007 SRC_TILE_MODE_Z
D 1 x 2  ; 00000007 SRC_TILE_MODE_Y
D 1 x 1  ; 00000001 SRC_LINEAR #1
D 1 x 0  ; 000000ff SRC_ADDRESS_HIGH
D 1 x 0  ; 00000001 SRC_SRGB
if chip >= 0x94:
  D 1 x 0  ; 00000003 eng2d UNK0258
D 1 x 1  ; 00000fff SRC_DEPTH
D 1 x 0x100  ; 0000ffff SRC_HEIGHT
; turing state
D 1 x 0  ; 0000000f TEXTURES_LOG2
D 1 x 0  ; 0000000f SAMPLERS_LOG2
D 1 x 0  ; 000000ff CB_DEF_ADDRESS_HIGH
D 1 x 0  ; ffffffff CB_DEF_ADDRESS_LOW
D 1 x 0  ; ffffffff SHARED_SIZE
D 1 x 2  ; ffffffff REG_MODE
D 1 x 1  ; 0000ffff BLOCK_ALLOC_THREADS
D 1 x 1  ; 00000001 LANES32
D 1 x 0  ; 000000ff UNK370
D 1 x 0  ; 000000ff USER_PARAM_UNK
D 1 x 0  ; 000000ff USER_PARAM_COUNT
D 1 x 1  ; 000000ff UNK384 bits 8-15
D 1 x 0x3fffff  ; 003fffff TIC_LIMIT
D 1 x 0x1fff  ; 000fffff TSC_LIMIT
D 1 x 0  ; 0000ffff CB_ADDR_INDEX
D 1 x 1  ; 000007ff BLOCKDIM_X
D 1 x 1  ; 000007ff BLOCKDIM_XMY
D 1 x 0  ; 00000001 BLOCKDIM_XMY_OVERFLOW
D 1 x 1  ; 0003ffff BLOCKDIM_XMYMZ
D 1 x 1  ; 000007ff BLOCKDIM_Y
D 1 x 1  ; 0000007f BLOCKDIM_Z
D 1 x 4  ; 000000ff CP_REG_ALLOC_TEMP
D 1 x 1  ; 00000001 BLOCKDIM_DIRTY
if NVA3F:
  D 1 x 0  ; 00000003 UNK03E8
D 1 x 1  ; 0000007f BLOCK_ALLOC_HALFWARPS
D 1 x 1  ; 00000007 LOCAL_WARPS_NO_CLAMP
D 1 x 7  ; 00000007 LOCAL_WARPS_LOG_ALLOC
D 1 x 1  ; 00000007 STACK_WARPS_NO_CLAMP
D 1 x 7  ; 00000007 STACK_WARPS_LOG_ALLOC
D 1 x 1  ; 00001fff BLOCK_ALLOC_REGSLOTS_PACKED
D 1 x 1  ; 00001fff BLOCK_ALLOC_REGSLOTS_STRIDED
D 1 x 1  ; 000007ff BLOCK_ALLOC_THREADS
; compat 2d state
if chip == 0x50:
  D 4 x 0  ; 0000ffff clip X, Y, W, H
  D 1 x 1
  D 1 x 1
  D 1 x 0
  D 1 x 1
  D 1 x 0xa  ; ffffffff surf2d SRC_FORMAT
  D 1 x 0  ; ffffffff surf2d DMA_SRC
  D 1 x 0  ; 000000ff surf2d SRC_ADDRESS_HIGH
  D 1 x 0  ; ffffffff surf2d SRC_ADDRESS_LOW
  D 1 x 0x40  ; 0000ffff surf2d SRC_PITCH
  D 1 x 0  ; 0000000f surf2d SRC_TILE_MODE_Z
  D 1 x 2  ; 0000000f surf2d SRC_TILE_MODE_Y
  D 1 x 0x100  ; ffffffff surf2d SRC_HEIGHT
  D 1 x 1  ; 00000001 surf2d SRC_LINEAR
  D 1 x 0x100  ; ffffffff surf2d SRC_WIDTH
  D 1 x 0  ; 0000ffff gdirect CLIP_B_X
  D 1 x 0  ; 0000ffff gdirect CLIP_B_Y
  D 1 x 0  ; 0000ffff gdirect CLIP_C_X
  D 1 x 0  ; 0000ffff gdirect CLIP_C_Y
  D 1 x 0  ; 0000ffff gdirect CLIP_D_X
  D 1 x 0  ; 0000ffff gdirect CLIP_D_Y
  D 1 x 1
  D 1 x 0
  D 1 x 0  ; 0000ffff gdirect POINT_X
  D 1 x 0  ; 0000ffff gdirect POINT_Y
  D 1 x 0  ; 0000ffff blit SRC_Y
  D 1 x 0
  D 1 x 0
  D 1 x 0
  D 1 x 0
  D 1 x 4
  D 1 x 0
; m2mf state
D 1 x 0  ; ffffffff m2mf LINE_COUNT
D 1 x 0  ; ffffffff m2mf LINE_LENGTH_IN
D 2 x 0  ; ffffffff m2mf OFFSET_IN, OFFSET_OUT
D 1 x 1  ; ffffffff m2mf TILING_DEPTH_OUT
D 1 x 0x100  ; ffffffff m2mf TILING_HEIGHT_OUT
D 1 x 0  ; ffffffff m2mf TILING_POSITION_OUT_Z
D 1 x 1  ; 00000001 m2mf LINEAR_OUT
D 2 x 0  ; 0000ffff m2mf TILING_POSITION_OUT_X, Y
D 1 x 0x100  ; ffffffff m2mf TILING_PITCH_OUT
D 1 x 1  ; ffffffff m2mf TILING_DEPTH_IN
D 1 x 0x100  ; ffffffff m2mf TILING_HEIGHT_IN
D 1 x 0  ; ffffffff m2mf TILING_POSITION_IN_Z
D 1 x 1  ; 00000001 m2mf LINEAR_IN
D 2 x 0  ; 0000ffff m2mf TILING_POSITION_IN_X, Y
D 1 x 0x100  ; ffffffff m2mf TILING_PITCH_IN
if chip == 0x50:
  D 1 x 1
  D 1 x 0
  D 1 x 1
  D 1 x 0
  D 1 x 0  ; 0000000f sifm TILE_MODE_Z
  D 1 x 2  ; 0000000f sifm TILE_MODE_Y
  D 1 x 0  ; 000000ff sifm FORMAT_FILTER
  D 1 x 1  ; 000000ff sifm FORMAT_ORIGIN
  D 1 x 0  ; 0000ffff sifm SRC_PITCH
  D 1 x 1  ; 00000001 sifm SRC_LINEAR
  D 1 x 0  ; 000000ff sifm SRC_OFFSET_HIGH
  D 1 x 0
  D 1 x 0  ; 0000ffff sifm SRC_HEIGHT
  D 1 x 0  ; 0000ffff sifm SRC_WIDTH
  D 1 x 3
  D 1 x 0
  D 1 x 0
; tesla state
D 1 x 0  ; 0000000f GP_TEXTURES_LOG2
D 1 x 0  ; 0000000f GP_SAMPLERS_LOG2
D 1 x 0  ; 000000ff
D 1 x 0  ; ffffffff
D 1 x 4  ; 000000ff UNK12B0_0
D 1 x 0x70  ; 000000ff UNK12B0_1
D 1 x 0x80  ; 000000ff UNK12B0_3
D 1 x 0  ; 000000ff UNK12B0_2
D 1 x 0  ; 0000000f FP_TEXTURES_LOG2
D 1 x 0  ; 0000000f FP_SAMPLERS_LOG2
if NVA3F:
  D 1 x 0  ; ffffffff
  D 1 x 0  ; 0000007f MULTISAMPLE_SAMPLES_LOG2
else:
  D 1 x 0  ; 0000000f MULTISAMPLE_SAMPLES_LOG2
D 1 x 0xc  ; 000000ff SEMANTIC_COLOR.BFC0_ID
if chip != 0x50:
  D 1 x 0  ; 00000001 SEMANTIC_COLOR.CLMP_EN
D 1 x 8  ; 000000ff SEMANTIC_COLOR.COLR_NR
D 1 x 0x14  ; 000000ff SEMANTIC_COLOR.FFC0_ID
if chip == 0x50:
  D 1 x 0  ; 000000ff SEMANTIC_LAYER
  D 1 x 0  ; 00000001
else:
  D 1 x 0  ; 00000001 SEMANTIC_PTSZ.ENABLE
  D 1 x 0x29  ; 000000ff SEMANTIC_PTSZ.PTSZ_ID
  D 1 x 0x27  ; 000000ff SEMANTIC_PRIM
  D 1 x 0x26  ; 000000ff SEMANTIC_LAYER
  D 1 x 8  ; 0000000f SMENATIC_CLIP.CLIP_HIGH
  D 1 x 4  ; 000000ff SEMANTIC_CLIP.CLIP_LO
  D 1 x 0x27  ; 000000ff UNK0FD4
  D 1 x 0  ; 00000001 UNK1900
D 1 x 0  ; 00000007 RT_CONTROL_MAP0
D 1 x 1  ; 00000007 RT_CONTROL_MAP1
D 1 x 2  ; 00000007 RT_CONTROL_MAP2
D 1 x 3  ; 00000007 RT_CONTROL_MAP3
D 1 x 4  ; 00000007 RT_CONTROL_MAP4
D 1 x 5  ; 00000007 RT_CONTROL_MAP5
D 1 x 6  ; 00000007 RT_CONTROL_MAP6
D 1 x 7  ; 00000007 RT_CONTROL_MAP7
D 1 x 1  ; 0000000f RT_CONTROL_COUNT
D 8 x 0  ; 00000001 RT_HORIZ_UNK
D 8 x 0  ; ffffffff RT_ADDRESS_LOW
D 1 x 0xcf  ; 000000ff RT_FORMAT
D 7 x 0  ; 000000ff RT_FORMAT
if chip != 0x50:
  D 3 x 0  ; 1, 1, 1
else:
  D 2 x 0  ; 1, 1
D 1 x 0  ; ffffffff GP_ENABLE
D 1 x 0x80  ; 0000ffff GP_VERTEX_OUTPUT_COUNT
D 1 x 4  ; 000000ff GP_REG_ALLOC_RESULT
D 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
if NVA3F:
  D 1 x 3  ; 00000003
  D 1 x 0  ; 00000001 UNK1418. Alone.
if chip != 0x50:
  D 1 x 3  ; 00000003 UNK15AC
D 1 x 1  ; ffffffff RASTERIZE_ENABLE
D 1 x 0  ; 00000001 FP_CONTROL.EXPORTS_Z
if chip != 0x50:
  D 1 x 0  ; 00000001 FP_CONTROL.MULTIPLE_RESULTS
D 1 x 0x12  ; 000000ff FP_INTERPOLANT_CTRL.COUNT
D 1 x 0x10  ; 000000ff FP_INTERPOLANT_CTRL.COUNT_NONFLAT
D 1 x 0xc  ; 000000ff FP_INTERPOLANT_CTRL.OFFSET
D 1 x 1  ; 00000001 FP_INTERPOLANT_CTRL.UMASK.W
D 1 x 0  ; 00000001 FP_INTERPOLANT_CTRL.UMASK.X
D 1 x 0  ; 00000001 FP_INTERPOLANT_CTRL.UMASK.Y
D 1 x 0  ; 00000001 FP_INTERPOLANT_CTRL.UMASK.Z
D 1 x 4  ; 000000ff FP_RESULT_COUNT
D 1 x 2  ; ffffffff REG_MODE
D 1 x 4  ; 000000ff FP_REG_ALLOC_TEMP
if chip >= 0xa0:
  D 1 x 0  ; ffffffff
D 1 x 0  ; 00000001 GP_BUILTIN_RESULT_EN.LAYER_IDX
D 1 x 0  ; ffffffff STRMOUT_ENABLE
D 1 x 0x3fffff  ; 003fffff TIC_LIMIT
D 1 x 0x1fff  ; 000fffff TSC_LIMIT
D 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
if chip != 0x50:
  D 8 x 0  ; 00000001
if chip >= 0xa0:
  D 1 x 1  ; 00000007 VTX_ATTR_DEFINE.COMP
  D 1 x 1  ; 00000007 VTX_ATTR_DEFINE.SIZE
  D 1 x 2  ; 00000007 VTX_ATTR_DEFINE.TYPE
  D 1 x 0  ; 000000ff VTX_ATTR_DEFINE.ATTR
D 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
D 1 x 0x14  ; 0000001f ZETA_FORMAT
D 1 x 1  ; 00000001 ZETA_ENABLE
D 1 x 0  ; 0000000f VP_TEXTURES_LOG2
D 1 x 0  ; 0000000f VP_SAMPLERS_LOG2
if NVA3F:
  D 1 x 0  ; 00000001
D 1 x 2  ; 00000003 POLYGON_MODE_BACK
if chip >= 0xa0:
  D 1 x 0  ; 00000003 VTX_ATTR_DEFINE.SIZE - 1
D 1 x 0  ; 0000ffff CB_ADDR_INDEX
if chip >= 0xa0:
  D 1 x 0  ; 00000003
D 1 x 0  ; 00000001 CULL_FACE_ENABLE
D 1 x 1  ; 00000003 CULL_FACE
D 1 x 0  ; 00000001 FRONT_FACE
D 1 x 2  ; 00000003 POLYGON_MODE_FRONT
D 1 x 0x1000  ; 00007fff UNK141C
if chip != 0x50:
  D 1 x 0xe00  ; 7fff
  D 1 x 0x1000  ; 7fff
  D 1 x 0x1e00  ; 7fff
D 1 x 0  ; 00000001 BEGIN_END_ACTIVE
D 1 x 1  ; 00000001 POLYGON_MODE_???
D 1 x 1  ; 000000ff GP_REG_ALLOC_TEMP / 4 rounded up
D 1 x 1  ; 000000ff FP_REG_ALLOC_TEMP... without /4?
D 1 x 1  ; 000000ff VP_REG_ALLOC_TEMP / 4 rounded up
D 1 x 1  ; 00000001
D 1 x 0  ; 00000001
D 1 x 0  ; 00000001 VTX_ATTR_MASK_UNK0 nonempty
D 1 x 0  ; 00000001 VTX_ATTR_MASK_UNK1 nonempty
D 1 x 0x200  ; 0003ffff GP_VERTEX_OUTPUT_COUNT*GP_REG_ALLOC_RESULT
if NVA3F:
  D 1 x 0x200
D 1 x 0  ; 00000001
if chip < 0xa0:
  D 1 x 1  ; 00000001
  D 1 x 0x70  ; 000000ff
  D 1 x 0x80  ; 000000ff
  D 1 x 0  ; 000000ff
  D 1 x 0  ; 00000001
  D 1 x 1  ; 00000001
  D 1 x 0x70  ; 000000ff
  D 1 x 0x80  ; 000000ff
  D 1 x 0  ; 000000ff
else:
  D 1 x 1  ; 00000001
  D 1 x 0xf0  ; 000000ff
  D 1 x 0xff  ; 000000ff
  D 1 x 0  ; 000000ff
  D 1 x 0  ; 00000001
  D 1 x 1  ; 00000001
  D 1 x 0xf0  ; 000000ff
  D 1 x 0xff  ; 000000ff
  D 1 x 0  ; 000000ff
  D 1 x 9  ; 0000003f UNK114C.COMP,SIZE
; eng2d state
D 1 x 0  ; 00000001 eng2d COLOR_KEY_ENABLE
D 1 x 0  ; 00000007 eng2d COLOR_KEY_FORMAT
D 1 x 1  ; ffffffff eng2d DST_DEPTH
D 1 x 0xcf  ; 000000ff eng2d DST_FORMAT
D 1 x 0  ; ffffffff eng2d DST_LAYER
D 1 x 1  ; 00000001 eng2d DST_LINEAR
D 1 x 0  ; 00000007 eng2d PATTERN_COLOR_FORMAT
D 1 x 0  ; 00000007 eng2d OPERATION
D 1 x 0  ; 00000003 eng2d PATTERN_SELECT
D 1 x 0xcf  ; 000000ff eng2d SIFC_FORMAT
D 1 x 0  ; 00000001 eng2d SIFC_BITMAP_ENABLE
D 1 x 2  ; 00000003 eng2d SIFC_BITMAP_UNK808
D 1 x 0  ; ffffffff eng2d BLIT_DU_DX_FRACT
D 1 x 1  ; ffffffff eng2d BLIT_DU_DX_INT
D 1 x 0  ; ffffffff eng2d BLIT_DV_DY_FRACT
D 1 x 1  ; ffffffff eng2d BLIT_DV_DY_INT
D 1 x 0  ; 00000001 eng2d BLIT_CONTROL_FILTER
D 1 x 0xcf  ; 000000ff eng2d DRAW_COLOR_FORMAT
D 1 x 0xcf  ; 000000ff eng2d SRC_FORMAT
D 1 x 1  ; 00000001 eng2d SRC_LINEAR #2
let num = pos - base
let pos = base
if NVA3F:
  MMIO 0x404800 +num
else:
  MMIO 0x405400 +num
```

### xfer1

```
let size = 0
units = MMIO[0x001540]
let offset = (pos+0x3f)&~0x3f
let base_pos = offset
if chip < 0xa0:
  ; Strand 0
  strand 0
  call gene_dispatch
  call gene_m2mf
  call gene_unk24xx
  call gene_clipid
  call gene_zcull
  ; Strand 1
  strand 0x1
  call gene_vfetch
  call gene_eng2d
  call gene_csched
  call gene_ropm1
  call gene_ropm2
  ; Strand 2
  strand 0x2
  call gene_ccache
  call gene_unk1cxx
  call gene_strmout
  call gene_unk14xx
  call gene_unk10xx
  call gene_unk34xx
  ; Strand 3: per-ROP group state
  strand 3
  for i in 0 .. 6-1:
    if units & (1 << (i + 16)):
      call gene_ropc
  ; Strands 4-7: per-TP state
  for i in 0 .. 4-1:
    let pos = offset + 4 + i
    if units & (1 << (2 * i)):
      call xfer_tp
    if units & (1 << (2 * i + 1)):
      call xfer_tp
else:
  ; Strand 0
  strand 0
  call gene_dispatch
  call gene_m2mf
  call gene_unk34xx
  call gene_csched
  call gene_unk1cxx
  call gene_strmout
  ; Strand 1
  strand 1
  call gene_unk10xx
  ; Strand 2
  strand 2
  if chip == 0xa0:
    call gene_unk14xx
  call gene_unk24xx
  ; Strand 3
  strand 3
  call gene_vfetch
  ; Strand 4
  strand 4
  call gene_ccache
  ; Strand 5
  strand 5
  call gene_ropm2
  call gene_ropm1
  ; per-ROP context
  for i in 0 .. 8-1:
    if units & (1<<(i+16)):
      call gene_ropc
  ; Strand 6
  strand 6
  call gene_zcull
  call gene_clipid
  call gene_eng2d
  if units & (1 << 0):
    call xfer_tp
  if units & (1 << 1):
    call xfer_tp
  if units & (1 << 2):
    call xfer_tp
  if units & (1 << 3):
    call xfer_tp
  ; Strand 7
  strand 7
  if chip == 0xa0:
    if units & (1 << 4):
      call xfer_tp
    if units & (1 << 5):
      call xfer_tp
    if units & (1 << 6):
      call xfer_tp
    if units & (1 << 7):
      call xfer_tp
    if units & (1 << 8):
      call xfer_tp
    if units & (1 << 9):
      call xfer_tp
  else:
    call gene_unk14xx
let pos = offset + size * 8
let pos = (pos+0x3f)&~0x3f
PROG lsr offset
PROG out SET_XFER_POINTER
PROG lsr size
PROG out SEEK_1
PROG out XFER_1
PROG wait XFER, BUSY
```

### gene_dispatch

```
; start of strand 0
; SEEK
if chip == 0x50:
  X 5 x 0
elif not NVA3F:
  X 6 x 0
else:
  X 4 x 0
; SEEK
if chip == 0x50:
  X 8*3 x 0
else:
  X 0x100*3 x 0
X 3 x 0
if NVA3F:
  X 3 x 0
; SEEK
X 9 x 0
; SEEK
X 9 x 0
; SEEK
X 9 x 0
; SEEK
X 9 x 0
; SEEK
if chip < 0x90:
  X 4 x 0
; SEEK
X 2 x 0
; SEEK
X 6*2 x 0
X 2 x 0
; SEEK
X 2 x 0
; SEEK
X 6*2 x 0
X 2 x 0
; SEEK
if chip == 0x50:
  X 0x1c x 0
elif chip < 0xa0:
  X 0x1e x 0
else:
  X 0x22 x 0
; SEEK
X 0x15 x 0
```

### gene_m2mf

```
; Strand 0, right after dispatch
let smallm2mf = 0
if chip < 0x92 or chip == 0x98:
  let smallm2mf = 1
; SEEK
X 1 x 0  ; DMA_NOTIFY instance >> 4
X 1 x 0  ; DMA_BUFFER_IN instance >> 4
X 1 x 0  ; DMA_BUFFER_OUT instance >> 4
X 1 x 0  ; OFFSET_IN
X 1 x 0  ; OFFSET_OUT
X 1 x 0  ; PITCH_IN
X 1 x 0  ; PITCH_OUT
X 1 x 0  ; LINE_LENGTH
X 1 x 0  ; LINE_COUNT
X 1 x 0x21  ; FORMAT: bits 0-4 INPUT_INC, bits 5-9 OUTPUT_INC
X 1 x 1  ; LINEAR_IN
X 1 x 0x2  ; TILING_MODE_IN: bits 0-2 y tiling, bits 3-5 z tiling
X 1 x 0x100  ; TILING_PITCH_IN
X 1 x 0x100  ; TILING_HEIGHT_IN
X 1 x 1  ; TILING_DEPTH_IN
X 1 x 0  ; TILING_POSITION_IN_Z
X 1 x 0  ; TILING_POSITION_IN
X 1 x 1  ; LINEAR_OUT
X 1 x 0x2  ; TILING_MODE_OUT: bits 0-2 y tiling, bits 3-5 z tiling
X 1 x 0x100  ; TILING_PITCH_OUT
X 1 x 0x100  ; TILING_HEIGHT_OUT
X 1 x 1  ; TILING_DEPTH_OUT
X 1 x 0  ; TILING_POSITION_OUT_Z
X 1 x 0  ; TILING_POSITION_OUT
X 1 x 0  ; OFFSET_IN_HIGH
X 1 x 0  ; OFFSET_OUT_HIGH
; SEEK
if smallm2mf:
  X 0x40 x 0  ; 20 * ffffffff, 3ffff
else:
  X 0x100 x 0  ; 80 * ffffffff, 3ffff
X 4 x 0  ; 1f/7f, 0, 1f/7f, 0 [1f for smallm2mf, 7f otherwise]
; SEEK
if smallm2mf:
  X 0x400 x 0  ; ffffffff
else:
  X 0x800 x 0  ; ffffffff
X 4 x 0  ; ff/1ff, 0, 0, 0 [ff for smallm2mf, 1ff otherwise]
; SEEK
X 0x40 x 0  ; 20 * bits ffffffff, 3ffff
X 0x6 x 0  ; 1f, 0, 1f, 0, 1f, 0
```

### gene_ccache

```
X 2 x 0  ; RO
X 0x800 x 0  ; ffffffff
select chip:
  case 0x50:
  case 0x92:
  case 0xa0:
    X 0x2b x 0
  case 0x84:
    X 0x29 x 0
  case 0x94:
  case 0x96:
  case 0xa3:
    X 0x27 x 0
  case 0x86:
  case 0x98:
  case 0xa5:
  case 0xa8:
  case 0xaa:
  case 0xac:
  case 0xaf:
    X 0x25 x 0
X 0x100 x 0  ; ffffffff CB_DEF
X 1 x 0  ; 0000007f CB_ADDR_BUFFER
X 1 x 0  ; 0
X 0x30 x 0  ; ff SET_PROGRAM_CB
X 1 x 0  ; 3f last SET_PROGRAM_CB
X 4 x 0  ; RO
X 0x100 x 0  ; ffffffff
X 8 x 0  ; 1f, 0, 0, ...
X 8 x 0  ; ffffffff
X 4 x 0  ; ffffffff
X 1 x 0  ; 3
X 1 x 0  ; ffffffff
X 1 x 0  ; 0000ffff DMA_CODE_CB
X 1 x 0  ; 0000ffff DMA_TIC
X 1 x 0  ; 0000ffff DMA_TSC
X 1 x 0  ; 00000001 LINKED_TSC
X 1 x 0  ; 000000ff TIC_ADDRESS_HIGH
X 1 x 0  ; ffffffff TIC_ADDRESS_LOW
X 1 x 0x3fffff  ; 003fffff TIC_LIMIT
X 1 x 0  ; 000000ff TSC_ADDRESS_HIGH
X 1 x 0  ; ffffffff TSC_ADDRESS_LOW
X 1 x 0x1fff  ; 000fffff TSC_LIMIT
X 1 x 0  ; 000000ff VP_ADDRESS_HIGH
X 1 x 0  ; ffffffff VP_ADDRESS_LOW
X 1 x 0  ; 00ffffff VP_START_ID
X 1 x 0  ; 000000ff CB_DEF_ADDRESS_HIGH
X 1 x 0  ; ffffffff CB_DEF_ADDRESS_LOW
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0  ; 000000ff GP_ADDRESS_HIGH
X 1 x 0  ; ffffffff GP_ADDRESS_LOW
X 1 x 0  ; 00ffffff GP_START_ID
X 1 x 0  ; 000000ff FP_ADDRESS_HIGH
X 1 x 0  ; ffffffff FP_ADDRESS_LOW
X 1 x 0  ; 00ffffff FP_START_ID
```

### gene_unk10xx

```
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x80  ; 0000ffff GP_VERTEX_OUTPUT_COUNT
X 1 x 4  ; 000000ff GP_REG_ALLOC_RESULT
X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
X 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
if chip == 0x50:
  X 1 x 0x3ff
else:
  X 1 x 0x7ff  ; 000007ff
X 1 x 0  ; 111/113
X 1 x 0  ; ffffffff tesla UNK1A30
for i in 0 .. 8-1:
  select chip:
    case 0x50:
    case 0x86:
    case 0x98:
    case 0xaa:
    case 0xac:
      X 0xa0 x 0  ; ffffffff
    case 0x84:
    case 0x92:
    case 0x94:
    case 0x96:
      X 0x120 x 0
    case 0xa5:
    case 0xa8:
      X 0x100 x 0  ; ffffffff
    case 0xa0:
    case 0xa3:
    case 0xaf:
      X 0x400 x 0  ; ffffffff
  X 4 x 0  ; 3f, 0, 0, 0
  X 4 x 0  ; ffffffff
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x80  ; 0000ffff GP_VERTEX_OUTPUT_COUNT
X 1 x 4  ; 000000ff GP_REG_ALLOC_TEMP
X 1 x 1  ; 00000001 RASTERIZE_ENABLE
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0x27  ; 000000ff UNK0FD4
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0x26  ; 000000ff SEMANTIC_LAYER
X 1 x 0  ; ffffffff tesla UNK1A30
```

### gene_unk34xx

```
X 1 x 0  ; 00000001 VIEWPORT_CLIP_RECTS_EN
X 1 x 0  ; 00000003 VIEWPORT_CLIP_MODE
X 0x10 x 0x04000000  ; 07ffffff VIEWPORT_CLIP_HORIZ*8, VIEWPORT_CLIP_VERT*8
X 1 x 0  ; 00000001 POLYGON_STIPPLE_ENABLE
X 0x20 x 0  ; ffffffff POLYGON_STIPPLE
X 2 x 0  ; 00007fff WINDOW_OFFSET_XY
X 1 x 0  ; ffff0ff3
X 1 x 0x04e3bfdf  ; ffffffff UNK0D64
X 1 x 0x04e3bfdf  ; ffffffff UNK0DF4
X 1 x 0  ; 00000003 WINDOW_ORIGIN
X 1 x 0  ; 00000007
X 1 x 0x1fe21  ; 0001ffff tesla UNK0FAC
if chip >= 0xa0:
  X 1 x 0x0fac6881
if NVA3F:
  X 1 x 1
  X 3 x 0
```

### gene_unk14xx

```
if chip != 0x50:
  X 5 x 0  ; ffffffff
  X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
  X 1 x 0  ; 00000001
  X 1 x 0  ; 000003ff
  X 1 x 0x804  ; 00000fff SEMANTIC_CLIP
  X 1 x 0  ; 00000001
  X 2 x 4  ; 7f, ff
  X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x10  ; 7f/ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 000000ff VP_CLIP_DISTANCE_ENABLE
if chip != 0x50:
  X 1 x 0  ; 3ff
X 1 x 0  ; 000000ff tesla UNK1940
X 1 x 0  ; 00000001 tesla UNK0D7C
X 1 x 0x804  ; 00000fff SEMANTIC_CLIP
X 1 x 1  ; 00000001 VIEWPORT_TRANSFORM_EN
X 1 x 0x1a  ; 0000001f POLYGON_MODE
if chip != 0x50:
  X 1 x 0x7f  ; 000000ff tesla UNK0FFC
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 1  ; 00000001 SHADE_MODEL
X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x10  ; 7f/ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 00000001 tesla UNK0D7C
X 1 x 0  ; 00000001 tesla UNK0F8C
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 1  ; 00000001 VIEWPORT_TRANSFORM_EN
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 4 x 0  ; ffffffff NOPERSPECTIVE_BITMAP
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0  ; 0000000f
if chip == 0x50:
  X 1 x 0x3ff  ; 000003ff tesla UNK0D68
else:
  X 1 x 0x7ff  ; 000007ff tesla UNK0D68
X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
X 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
X 0x30 x 0  ; ffffffff VIEWPORT_SCALE: X0, Y0, Z0, X1, Y1, ...
X 3 x 0  ; f, 0, 0
X 3 x 0
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 1  ; 00000001 VIEWPORT_TRANSFORM_EN
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0  ; 00000001 tesla UNK1924
X 1 x 0x10  ; 000000ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 00000001
X 0x30 x 0  ; ffffffff VIEWPORT_TRANSLATE
X 3 x 0  ; f, 0, 0
X 3 x 0  ; ffffffff
X 1 x 0  ; ffffffff tesla UNK1A30
X 2 x 0x88  ; 000001ff tesla UNK19D8
X 1 x 0  ; 00000001 tesla UNK1924
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 4  ; 0000000f CULL_MODE
X 2 x 0  ; 07ffffff SCREEN_SCISSOR
X 2 x 0  ; 00007fff WINDOW_OFFSET_XY
X 1 x 0  ; 00000003 WINDOW_ORIGIN
X 0x10 x 0  ; 00000001 SCISSOR_ENABLE
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0x26  ; 000000ff SEMANTIC_LAYER
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0  ; 0000000f
X 1 x 0x3f800000  ; ffffffff LINE_WIDTH
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0  ; 00000001 LINE_SMOOTH_ENABLE
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
if NVA3F:
  X 1 x 0  ; 00000001
X 1 x 0x1a  ; 0000001f POLYGON_MODE
X 1 x 0x10  ; 000000ff VIEW_VOLUME_CLIP_CTRL
if chip != 0x50:
  X 1 x 0  ; ffffffff
  X 1 x 0  ; 00000001
  X 1 x 0  ; 000003ff
X 0x20 x 0  ; 10xbits ffffffff, 3fffff. SCISSOR_*
X 1 x 0  ; f
X 1 x 0  ; 0?
X 1 x 0  ; ffffffff
X 1 x 0  ; 003fffff
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0x52  ; 000001ff SEMANTIC_PTSZ
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0x26  ; 000000ff SEMANTIC_LAYER
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x1a  ; 0000001f POLYGON_MODE
X 1 x 0  ; 00000001 LINE_SMOOTH_ENABLE
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0x00ffff00  ; 00ffffff LINE_STIPPLE_PATTERN
X 1 x 0  ; 0000000f
```

### gene_zcull

```
; SEEK
X 1 x 0x3f  ; 0000003f UNK1590
X 1 x 0  ; 00000001 ALPHA_TEST_ENABLE
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 00000007 STENCIL_BACK_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_REF
X 1 x 0  ; 000000ff STENCIL_BACK_MASK
X 3 x 0  ; 00000007 STENCIL_BACK_OP_FAIL, ZFAIL, ZPASS
X 1 x 2  ; 00000003 tesla UNK143C
X 2 x 0x04000000  ; 07ffffff tesla UNK0D6C
X 1 x 0  ; ffff0ff3
X 1 x 0  ; 00000001 CLIPID_ENABLE
X 2 x 0  ; ffffffff DEPTH_BOUNDS
X 1 x 0  ; 00000001
X 1 x 0  ; 00000007 DEPTH_TEST_FUNC
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 4  ; 0000000f CULL_MODE
X 1 x 0  ; 0000ffff
X 1 x 0  ; 00000001 UNK0FB0
X 1 x 0  ; 00000001 POLYGON_STIPPLE_ENABLE
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; ffffffff
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0  ; 000000ff CLEAR_STENCIL
X 1 x 0  ; 00000007 STENCIL_FRONT_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_REF
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 3 x 0  ; 00000007 STENCIL_FRONT_OP_FAIL, ZFAIL, ZPASS
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 0  ; ffffffff CLEAR_DEPTH
X 1 x 0  ; 00000007
if chip != 0x50:
  X 1 x 0  ; 00000003 tesla UNK1108
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0x1001  ; 00001fff ZETA_ARRAY_MODE
; SEEK
X 4 x 0xffff  ; 0000ffff MSAA_MASK
X 0x10 x 0  ; 00000001 SCISSOR_ENABLE
X 0x10 x 0  ; ffffffff DEPTH_RANGE_NEAR
X 0x10 x 0x3f800000  ; ffffffff DEPTH_RANGE_FAR
X 1 x 0x10  ; 7f/ff/3ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 00000001 VIEWPORT_CLIP_RECTS_EN
X 1 x 3  ; 00000003 FP_CTRL_UNK196C
X 1 x 0  ; 00000003 tesla UNK1968
if chip != 0x50:
  X 1 x 0  ; 0fffffff tesla UNK1104
X 1 x 0  ; 00000001 tesla UNK151C
```

### gene_clipid

```
; SEEK
X 1 x 0  ; 00000007 UNK0FB4
; SEEK
X 4 x 0  ; 07ffffff CLIPID_REGION_HORIZ
X 4 x 0  ; 07ffffff CLIPID_REGION_VERT
X 2 x 0  ; 07ffffff SCREEN_SCISSOR
X 2 x 0x04000000  ; 07ffffff UNK1508
X 1 x 0  ; 00000001 CLIPID_ENABLE
X 1 x 0x80  ; 00003fff CLIPID_WIDTH
X 1 x 0  ; 000000ff CLIPID_ID
X 1 x 0  ; 000000ff CLIPID_ADDRESS_HIGH
X 1 x 0  ; ffffffff CLIPID_ADDRESS_LOW
X 1 x 0x80  ; 00003fff CLIPID_HEIGHT
X 1 x 0  ; 0000ffff DMA_CLIPID
```

### gene_unk24xx

```
; SEEK
X 0x33 x 0
; SEEK
X 2 x 0
; SEEK
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
; SEEK
if NVA3F:
  X 4 x 0  ; RO
  X 0xe10 x 0  ; 190 * 9: 8*ffffffff, 7ff
  X 1 x 0  ; 1ff
  X 8 x 0  ; 0?
  X 9 x 0  ; ffffffff, 7ff
  X 4 x 0  ; RO
  X 0xe10 x 0  ; 190 * 9: 8*ffffffff, 7ff
  X 1 x 0  ; 1ff
  X 8 x 0  ; 0?
  X 9 x 0  ; ffffffff, 7ff
else:
  X 0xc x 0  ; RO
  ; SEEK
  X 0xe10 x 0  ; 190 * 9: 8*ffffffff, 7ff
  X 1 x 0  ; 1ff
  X 8 x 0  ; 0?
  ; SEEK
  X 0xc x 0  ; RO
  ; SEEK
  X 0xe10 x 0  ; 190 * 9: 8*ffffffff, 7ff
  X 1 x 0  ; 1ff
  X 8 x 0  ; 0?
; SEEK
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
if chip != 0x50:
  X 1 x 3  ; 00000003 tesla UNK1100
; SEEK
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 0  ; 0000000f VP_GP_BUILTIN_ATTR_EN
X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
X 1 x 1  ; 00000001
; SEEK
if chip >= 0xa0:
  X 2 x 4  ; 000000ff
X 1 x 0x80c14  ; 01ffffff SEMANTIC_COLOR
X 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
X 1 x 0  ; 00000001 POINT_SPRITE_ENABLE
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 0x27  ; 000000ff SEMANTIC_PRIM_ID
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0  ; 0000000f
X 1 x 1  ; 00000001
for i in 0 .. 10-1:
  ; SEEK
  X 0x40 x 0  ; ffffffff
  X 0x10 x 0  ; 3, 0, 0....
  X 0x10 x 0  ; ffffffff
; SEEK
X 1 x 0  ; 00000001 POINT_SPRITE_CTRL
X 1 x 1  ; 00000001
X 1 x 0  ; ffffffff
X 4 x 0  ; ffffffff NOPERSPECTIVE_BITMAP
X 0x10 x 0  ; 00ffffff POINT_COORD_REPLACE_MAP
X 1 x 0  ; 00000003 WINDOW_ORIGIN
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
if chip != 0x50:
  X 1 x 0  ; 000003ff
```

### gene_vfetch

```
let acnt = 0x10, rep, i
if NVA3F:
  let acnt = 0x20
; SEEK
if chip >= 0xa0:
  X 1 x 0  ; ffffffff tesla UNK13A4
  X 1 x 1  ; 00000fff tesla UNK1318
X 1 x 0  ; ffffffff VERTEX_BUFFER_FIRST
X 1 x 0  ; 00000001 PRIMITIVE_RESTART_ENABLE
X 1 x 0  ; 00000001 UNK0DE8
X 1 x 0  ; ffffffff PRIMITIVE_RESTART_INDEX
X 1 x 0xf  ; ffffffff VP_ATTR_EN
X (acnt/8)-1 x 0  ; ffffffff VP_ATTR_EN
X acnt/8 x 0  ; ffffffff VTX_ATR_MASK_UNK0DD0
X 1 x 0  ; 0000000f VP_GP_BUILTIN_ATTR_EN
X 1 x 0x20  ; 0000ffff tesla UNK129C
X 1 x 0  ; 000000ff turing UNK370???
X 1 x 0  ; 0000ffff turing USER_PARAM_COUNT
X 1 x 0  ; ffffffff tesla UNK1A30
; SEEK
if NVA3F:
  X 0xb x 0  ; RO
elif chip >= 0xa0:
  X 0x9 x 0  ; RO
else:
  X 0x8 x 0  ; RO
; SEEK
X 1 x 0  ; 00000001 EDGE_FLAG
X 1 x 0  ; 00000001 PROVOKING_VERTEX_LAST
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0x1a  ; 0000001f POLYGON_MODE
; SEEK
X 0xc x 0  ; RO
; SEEK
X 1 x 0  ; 7f/ff
X 1 x 4  ; 7f/ff VP_REG_ALLOC_RESULT
X 1 x 4  ; 7f/ff VP_RESULT_MAP_SIZE
X 1 x 0  ; 0000000f VP_GP_BUILTIN_ATTR_EN
X 1 x 4  ; 000001ff UNK1A28
X 1 x 8  ; 000001ff UNK0DF0
X 1 x 0  ; 00000001 GP_ENABLE
if chip == 0x50:
  X 1 x 0x3ff  ; 3ff tesla UNK0D68
else:
  X 1 x 0x7ff  ; 7ff tesla UNK0D68
if chip == 0xa8:
  X 1 x 0x1e00  ; 7fff
; SEEK
X 0xc x 0  ; RO or close
; SEEK
X 1 x 0xf  ; ffffffff VP_ATTR_EN
X (acnt/8)-1 x 0  ; ffffffff VP_ATTR_EN
X 1 x 0  ; 0000000f VP_GP_BUILTIN_ATTR_EN
if chip > 0x50 and chip < 0xa0:
  X 2 x 0  ; ffffffff
else:
  X 1 x 0  ; ffffffff
X 1 x 0  ; 00000003 tesla UNK0FD8
; SEEK
if NVA3F:
  X 0x10 x 0  ; 0?
  X 2 x 0  ; weird...
  X 2 x 0  ; RO
else:
  X 8 x 0  ; 0?
  X 1 x 0  ; weird...
  X 2 x 0  ; RO
; SEEK
X 1 x 0  ; ffffffff VB_ELEMENT_BASE
X 1 x 0  ; ffffffff UNK1438
X acnt x 0  ; 1 tesla UNK1000
if chip >= 0xa0:
  X 1 x 0  ; ffffffff tesla UNK1118?
; SEEK
X acnt x 0  ; ffffffff VERTEX_ARRAY_UNK90C
X 1 x 0  ; f/1f
; SEEK
X acnt x 0  ; ffffffff VERTEX_ARRAY_UNK90C
X 1 x 0  ; f/1f
; SEEK
X acnt x 0  ; RO
X 2 x 0  ; RO
; SEEK
X 1 x 0  ; ffffffff tesla UNK111C?
X 1 x 0  ; RO
; SEEK
X 1 x 0  ; 000000ff UNK15F4_ADDRESS_HIGH
X 1 x 0  ; ffffffff UNK15F4_ADDRESS_LOW
X 1 x 0  ; 000000ff UNK0F84_ADDRESS_HIGH
X 1 x 0  ; ffffffff UNK0F84_ADDRESS_LOW
; SEEK
X acnt x 0  ; 00003fff VERTEX_ARRAY_ATTRIB_OFFSET
X 3 x 0  ; f/1f
; SEEK
X acnt x 0  ; 00000fff VERTEX_ARRAY_STRIDE
X 3 x 0  ; f/1f
; SEEK
X acnt x 0  ; ffffffff VERTEX_ARRAY_LOW
X 3 x 0  ; f/1f
; SEEK
X acnt x 0  ; 000000ff VERTEX_ARRAY_HIGH
X 3 x 0  ; f/1f
; SEEK
X acnt x 0  ; ffffffff VERTEX_LIMIT_LOW
X 3 x 0  ; f/1f
; SEEK
X acnt x 0  ; 000000ff VERTEX_LIMIT_HIGH
X 3 x 0  ; f/1f
; SEEK
if NVA3F:
  X acnt x 0  ; f
  X 3 x 0  ; f/1f
; SEEK
if NVA3F:
  X 2 x 0  ; RO
else:
  X 5 x 0  ; RO
; SEEK
X 1 x 0  ; ffff DMA_VTXBUF
; SEEK
if chip < 0xa0:
  X 0x41 x 0  ; RO
  ; SEEK
  X 0x11 x 0  ; RO
elif not NVA3F:
  X 0x50 x 0  ; RO
else:
  X 0x58 x 0  ; RO
; SEEK
X 1 x 0xf  ; ffffffff VP_ATTR_EN
X (acnt/8)-1 x 0  ; ffffffff VP_ATTR_EN
X 1 x 1  ; 1 UNK0DEC
; SEEK
X acnt*4 x 0  ; ffffffff VTX_ATTR
X 4 x 0  ; f/1f, 0, 0, 0
; SEEK
if NVA3F:
  X 0x1d x 0  ; RO
else:
  X 0x16 x 0  ; RO
; SEEK
X 1 x 0xf  ; ffffffff VP_ATTR_EN
X (acnt/8)-1 x 0  ; ffffffff VP_ATTR_EN
; SEEK
if chip < 0xa0:
  X 8 x 0  ; RO
elif NVA3F:
  X 0xc x 0  ; RO
else:
  X 7 x 0  ; RO
; SEEK
X 0xa x 0  ; RO
if chip == 0xa0:
  let rep = 0xc
else:
  let rep = 4
for i in 0 .. rep-1:
  ; SEEK
  if NVA3F:
    X 0x20 x 0  ; ffffffff
  X 0x200 x 0  ; ffffffff
  X 4 x 0  ; 7f/ff, 0, 0, 0
  X 4 x 0  ; ffffffff
; SEEK
X 1 x 0  ; 113/111
X 1 x 0xf  ; ffffffff VP_ATTR_EN
X (acnt/8)-1 x 0  ; ffffffff VP_ATTR_EN
X acnt/8 x 0  ; ffffffff VTX_ATTR_MASK_UNK0DD0
X 1 x 0  ; 0000000f VP_GP_BUILTIN_ATTR_EN
X 1 x 0  ; ffffffff tesla UNK1A30
; SEEK
if NVA3F:
  X 7 x 0  ; weird...
else:
  X 5 x 0  ; weird...
```

### gene_eng2d

```
; SEEK
X 2 x 0  ; 0001ffff CLIP_X, CLIP_Y
X 2 x 0  ; 0000ffff CLIP_W, CLIP_H
X 1 x 0  ; 00000001 CLIP_ENABLE
if chip < 0xa0:
  X 2 x 0  ; 0000ffff IFC_CLIP_X, Y
  X 2 x 1  ; 0000ffff IFC_CLIP_W, H
  X 1 x 0  ; 00000001 IFC_CLIP_ENABLE
X 1 x 1  ; 00000001 DST_LINEAR
X 1 x 0x100  ; 0001ffff DST_WIDTH
X 1 x 0x100  ; 0001ffff DST_HEIGHT
X 1 x 0x11  ; 3f[NV50]/7f[NV84+] DST_FORMAT
X 1 x 0  ; 0001ffff DRAW_POINT_X
X 1 x 8  ; 0000000f DRAW_UNK58C
X 1 x 0  ; 000fffff SIFC_DST_X_FRACT
X 1 x 0  ; 0001ffff SIFC_DST_X_INT
X 1 x 0  ; 000fffff SIFC_DST_Y_FRACT
X 1 x 0  ; 0001ffff SIFC_DST_Y_INT
X 1 x 0  ; 000fffff SIFC_DX_DU_FRACT
X 1 x 1  ; 0001ffff SIFC_DX_DU_INT
X 1 x 0  ; 000fffff SIFC_DY_DV_FRACT
X 1 x 1  ; 0001ffff SIFC_DY_DV_INT
X 1 x 1  ; 0000ffff SIFC_WIDTH
X 1 x 1  ; 0000ffff SIFC_HEIGHT
X 1 x 0xcf  ; 000000ff SIFC_FORMAT
X 1 x 2  ; 00000003 SIFC_BITMAP_UNK808
X 1 x 0  ; 00000003 SIFC_BITMAP_LINE_PACK_MODE
X 1 x 0  ; 00000001 SIFC_BITMAP_LSB_FIRST
X 1 x 0  ; 00000001 SIFC_BITMAP_ENABLE
X 1 x 0  ; 0000ffff BLIT_DST_X
X 1 x 0  ; 0000ffff BLIT_DST_Y
X 1 x 0  ; 000fffff BLIT_DU_DX_FRACT
X 1 x 1  ; 0001ffff BLIT_DU_DX_INT
X 1 x 0  ; 000fffff BLIT_DV_DY_FRACT
X 1 x 1  ; 0001ffff BLIT_DV_DY_INT
X 1 x 1  ; 0000ffff BLIT_DST_W
X 1 x 1  ; 0000ffff BLIT_DST_H
X 1 x 0  ; 000fffff BLIT_SRC_X_FRACT
X 1 x 0  ; 0001ffff BLIT_SRC_X_INT
X 1 x 0  ; 000fffff BLIT_SRC_Y_FRACT
X 1 x 0  ; 00000001 UNK888
X 1 x 4  ; 0000003f UNK884
X 1 x 0  ; 00000007 UNK880
X 1 x 1  ; 0000001f tesla UNK0FB8
X 1 x 0x15  ; 000000ff tesla UNK128C
X 2 x 0  ; 00000007, ffff0ff3
X 1 x 0  ; 00000001 UNK260
X 1 x 0x4444480  ; 1fffffff UNK870
; SEEK
X 0x10 x 0
; SEEK
X 0x27 x 0
```

### gene_csched

```
; SEEK
X 2 x 0
X 1 x 0  ; 00000001 tesla UNK1924
X 1 x 0  ; 00000003 WINDOW_ORIGIN
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 0  ; 000003ff
; SEEK
X 1 x 0  ; ffffffff turing UNK364
X 1 x 0  ; 0000000f turing UNK36C
X 1 x 0  ; 0000ffff USER_PARAM_COUNT
X 1 x 0x100  ; 00ffffff turing UNK384
X 1 x 0  ; 0000000f turing UNK2A0
X 1 x 0  ; 0000ffff GRIDID
X 1 x 0x10001  ; ffffffff GRIDDIM_XY
X 1 x 0  ; ffffffff
X 1 x 0x10001  ; ffffffff BLOCKDIM_XY
X 1 x 1  ; 0000ffff BLOCKDIM_Z
X 1 x 0x10001  ; 00ffffff BLOCK_ALLOC
X 1 x 1  ; 00000001 LANES32
X 1 x 4  ; 000000ff FP_REG_ALLOC_TEMP
X 1 x 2  ; 00000003 REG_MODE
; SEEK
X 0x40 x 0  ; ffffffff USER_PARAM
select chip:
  case 0x50:
  case 0x92:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0x80 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 0x10*2 x 0  ; ffffffff, 1f
  case 0x84:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0x60 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 0xc*2 x 0  ; ffffffff, 1f
  case 0x94:
  case 0x96:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0x40 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 8*2 x 0  ; ffffffff, 1f
  case 0x86:
  case 0x98:
    X 4 x 0  ; f, 0, 0, 0
    X 0x10 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 2*2 x 0  ; ffffffff, 1f
  case 0xa0:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0xf0 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 0x1e*2 x 0  ; ffffffff, 1f
  case 0xa3:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0x60 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 0xc*2 x 0  ; ffffffff, 1f
  case 0xa5:
  case 0xaf:
    X 8 x 0  ; 7, 0, 0, 0, ...
    X 0x30 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 6*2 x 0  ; ffffffff, 1f
  case 0xaa:
    X 0x12 x 0
  case 0xa8:
  case 0xac:
    X 4 x 0  ; f, 0, 0, 0
    X 0x10 x 0  ; fff
    X 2 x 0  ; ff, fff
    X 2*2 x 0  ; ffffffff, 1f
X 1 x 0  ; 0000000f
X 1 x 0  ; 00000000
X 1 x 0  ; ffffffff
X 1 x 0  ; 0000001f
X 4 x 0  ; ffffffff
X 1 x 0  ; 00000003 turing UNK35C
X 1 x 0  ; ffffffff
X 4 x 0  ; ffffffff
X 1 x 0  ; 00000003 turing UNK35C
X 1 x 0  ; ffffffff
X 1 x 0  ; 000000ff
```

### gene_unk1cxx

```
X 2 x 0  ; 00007fff WINDOW_OFFSET_XY
X 1 x 0x3f800000  ; ffffffff LINE_WIDTH
X 1 x 0  ; 00000001 LINE_SMOOTH_ENABLE
X 1 x 0  ; 00000001 tesla UNK1658
X 1 x 0  ; 00000001 POLYGON_SMOOTH_ENABLE
X 3 x 0  ; 00000001 POLYGON_OFFSET_*_ENABLE
X 1 x 4  ; 0000000f CULL_MODE
X 1 x 0x1a  ; 0000001f POLYGON_MODE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 0  ; 00000001 POINT_SPRITE_ENABLE
X 1 x 1  ; 00000001 tesla UNK165C
X 0x10 x 0  ; 00000001 SCISSOR_ENABLE
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0x00ffff00  ; 00ffffff LINE_STIPPLE_PATTERN
X 1 x 0  ; ffffffff POLYGON_OFFSET_UNITS
X 1 x 0  ; ffffffff POLYGON_OFFSET_FACTOR
X 1 x 0  ; 00000003 tesla UNK1668
X 2 x 0  ; 07ffffff SCREEN_SCISSOR
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0x11  ; 0000007f RT_FORMAT
X 7 x 0  ; 0000007f RT_FORMAT
X 8 x 0  ; 00000001 RT_HORIZ_LINEAR
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; 00000001 ALPHA_TEST_ENABLE
X 1 x 0  ; 00000007 ALPHA_TEST_FUNC
if NVA3F:
  X 1 x 3  ; 00000003 UNK16B4
elif chip >= 0xa0:
  X 1 x 1  ; 00000001 UNK16B4
X 1 x 0  ; 00000003 MULTISAMPLE_CTRL
X 1 x 0  ; 00000003 tesla UNK0F90
X 1 x 2  ; 00000003 tesla UNK143C
X 2 x 0x04000000  ; 07ffffff tesla UNK0D6C
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 5  ; 0000000f UNK1408
X 1 x 0x52  ; 000001ff SEMANTIC_PTSZ
X 1 x 0  ; ffffffff POINT_SIZE
X 1 x 0  ; 00000001
X 1 x 0  ; 00000007 tesla UNK0FB4
if chip != 0x50:
  X 1 x 0  ; 3ff
  X 1 x 1  ; 00000001 tesla UNK1110
if NVA3F:
  X 1 x 0  ; 00000003 tesla UNK1928
X 0x10 x 0  ; ffffffff DEPTH_RANGE_NEAR
X 0x10 x 0x3f800000  ; ffffffff DEPTH_RANGE_FAR
X 1 x 0x10  ; 000000ff VIEW_VOLUME_CLIP_CTRL
X 0x20 x 0  ; 07ffffff VIEWPORT_HORIZ, then VIEWPORT_VERT. (W&0x3fff)<<13 | (X&0x1fff).
X 1 x 0  ; ffffffff tesla UNK187C
X 1 x 0  ; 00000003 WINDOW_ORIGIN
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 0  ; 000000ff STENCIL_BACK_MASK
X 1 x 0x8100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 5  ; 0000000f tesla UNK1220
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 000000ff tesla UNK1A20
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
X 4 x 0xffff  ; 0000ffff MSAA_MASK
if chip != 0x50:
  X 1 x 3  ; 00000003 tesla UNK1100
if chip < 0xa0:
  X 0x1c x 0  ; RO
elif NVA3F:
  X 0x9 x 0
X 1 x 0  ; 00000001 UNK1534
X 1 x 0  ; 00000001 LINE_SMOOTH_ENABLE
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0x00ffff00  ; 00ffffff LINE_STIPPLE_PATTERN
X 1 x 0x1a  ; 0000001f POLYGON_MODE
X 1 x 0  ; 00000003 WINDOW_ORIGIN
if chip != 0x50:
  X 1 x 3  ; 00000003 tesla UNK1100
  X 1 x 0  ; 3ff
if chip < 0xa0:
  X 0x25 x 0
else:
  X 0x3b x 0
```

### gene_strmout

```
X 1 x 0x102  ; 0000ffff STRMOUT_BUFFER_CTRL
X 1 x 0  ; ffffffff STRMOUT_PRIMITIVE_COUNT
X 4 x 4  ; 000000ff STRMOUT_NUM_ATTRIBS
if chip >= 0xa0:
  X 4 x 0  ; ffffffff UNK1A8C
  X 4 x 0  ; ffffffff UNK1780
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 4  ; 0000007f VP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 GP_ENABLE
if chip == 0x50:
  X 1 x 0x3ff  ; 000003ff tesla UNK0D68
else:
  X 1 x 0x7ff  ; 000007ff tesla UNK0D68
X 1 x 0  ; ffffffff tesla UNK1A30
; SEEK
X 1 x 0x102  ; 0000ffff STRMOUT_BUFFER_CTRL
X 1 x 0  ; ffffffff STRMOUT_PRIMITIVE_COUNT
X 4 x 0  ; 000000ff STRMOUT_ADDRESS_HIGH
X 4 x 0  ; ffffffff STRMOUT_ADDRESS_LOW
X 4 x 4  ; 000000ff STRMOUT_NUM_ATTRIBS
if chip >= 0xa0:
  X 4 x 0  ; ffffffff UNK1A8C
  X 4 x 0  ; ffffffff UNK1780
X 1 x 0  ; 0000ffff DMA_STRMOUT
X 1 x 0  ; 0000ffff DMA_QUERY
X 1 x 0  ; 000000ff QUERY_ADDRESS_HIGH
X 2 x 0  ; ffffffff QUERY_ADDRESS_LOW QUERY_COUNTER
X 2 x 0  ; ffffffff
X 1 x 0  ; ffffffff tesla UNK1A30
; SEEK
X 0x20 x 0  ; ffffffff STRMOUT_MAP
X 1 x 0  ; 0000000f
X 1 x 0  ; 00000000?
X 2 x 0  ; ffffffff
```

### gene_ropm1

```
X 1 x 0x4e3bfdf  ; ffffffff UNK0D64
X 1 x 0x4e3bfdf  ; ffffffff UNK0DF4
X 1 x 0  ; 00000007
X 1 x 0  ; 000003ff
if NVA3F:
  X 1 x 0x11  ; 000000ff tesla UNK1968
X 1 x 0  ; ffffffff tesla UNK1A3C
```

### gene_ropm2

```
; SEEK
X 1 x 0  ; 0000ffff DMA_QUERY
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 2 x 0  ; ffffffff
X 1 x 0  ; 000000ff QUERY_ADDRESS_HIGH
X 2 x 0  ; ffffffff QUERY_ADDRESS_LOW, COUNTER
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 0  ; 7
; SEEK
X 1 x 0  ; 0000ffff DMA_QUERY
X 1 x 0  ; 000000ff QUERY_ADDRESS_HIGH
X 2 x 0  ; ffffffff QUERY_ADDRESS_LOW, COUNTER
X 1 x 0x4e3bfdf  ; ffffffff UNK0D64
X 1 x 0x4e3bfdf  ; ffffffff UNK0DF4
X 1 x 0  ; 00000001 eng2d UNK260
X 1 x 0  ; ff/3ff
X 1 x 0  ; 00000007
if NVA3F:
  X 1 x 0x11  ; 000000ff tesla UNK1968
X 1 x 0  ; ffffffff tesla UNK1A3C
```

### gene_ropc

```
if chip == 0x50:
  let magic2 = 0x00003e60
elif not NVA3F:
  let magic2 = 0x001ffe67
else:
  let magic2 = 0x00087e67
X 1 x 0  ; f/7 MUTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 00000007 STENCIL_BACK_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_BACK_MASK
X 3 x 0  ; 00000007 STENCIL_BACK_OP_FAIL, ZFAIL, ZPASS
X 1 x 2  ; 00000003 tesla UNK143C
X 1 x 0  ; ffff0ff3
X 1 x magic2  ; 001fffff tesla UNK0F78
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000007 DEPTH_TEST_FUNC
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x 0  ; 00000007 STENCIL_FRONT_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 3 x 0  ; 00000007 STENCIL_FRONT_OP_FAIL, ZFAIL, ZPASS
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
if chip >= 0xa0 and not NVAAF:
  X 1 x 0x15  ; 000000ff
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 0x10  ; 3ff/ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; ffffffff CLEAR_DEPTH
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A3C
if chip == 0x86 or chip == 0x92 or chip == 0x98 or chip >= 0xa0:
  X 3 x 0
  X 1 x 4  ; 7
  X 1 x 0x400  ; fffffff
  X 1 x 0x300  ; ffff
  X 1 x 0x1001  ; 1fff
  if chip != 0xa0:
    if NVA3F:
      X 1 x 0  ; 0000000f UNK15C8
    else:
      X 1 x 0x15  ; ff
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 00000007 STENCIL_BACK_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_MASK
X 1 x 0  ; ffff0ff3
X 1 x 2  ; 00000003 tesla UNK143C
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000007 DEPTH_TEST_FUNC
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0  ; 00000007 STENCIL_FRONT_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_MASK
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 0x10  ; 7f/ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A3C
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 00000001 tesla UNK1900
X 1 x 0  ; 00000007 STENCIL_BACK_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_REF
X 2 x 0  ; ffffffff DEPTH_BOUNDS
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000007 DEPTH_TEST_FUNC
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0  ; 0000000f
X 1 x 0  ; 00000001 tesla UNK0FB0
X 1 x 0  ; 00000007 STENCIL_FRONT_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_REF
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 0x10  ; 7f/ff VIEW_VOLUME_CLIP_CTRL
X 0x10 x 0  ; ffffffff DEPTH_RANGE_NEAR
X 0x10 x 0x3f800000  ; ffffffff DEPTH_RANGE_FAR
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000007 STENCIL_BACK_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_BACK_FUNC_REF
X 1 x 0  ; 000000ff STENCIL_BACK_MASK
X 3 x 0  ; 00000007 STENCIL_BACK_OP_FAIL, ZFAIL, ZPASS
X 2 x 0  ; ffffffff DEPTH_BOUNDS
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000007 DEPTH_TEST_FUNC
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0  ; 000000ff CLEAR_STENCIL
X 1 x 0  ; 00000007 STENCIL_FRONT_FUNC_FUNC
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_MASK
X 1 x 0  ; 000000ff STENCIL_FRONT_FUNC_REF
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 3 x 0  ; 00000007 STENCIL_FRONT_OP_FAIL, ZFAIL, ZPASS
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 1 x 0x10  ; 7f/ff VIEW_VOLUME_CLIP_CTRL
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 0x3f  ; 0000003f UNK1590
X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 2 x 0  ; ffff0ff3, ffff
X 1 x 0  ; 00000001 tesla UNK0FB0
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; ffffffff CLEAR_DEPTH
X 1 x 1  ; 00000001 tesla UNK19CC
if chip >= 0xa0:
  X 2 x 0
  X 1 x 0x1001
  X 0xb x 0
else:
  X 1 x 0  ; 00000007
  X 1 x 0  ; 00000001 tesla UNK1534
  X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
  X 8 x 0  ; 00000001 BLEND_ENABLE
  X 1 x 0  ; ffff0ff3
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x 0x11  ; 3f/7f
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
if chip != 0x50:
  X 1 x 0  ; 0000000f LOGIC_OP
  X 1 x 0  ; 000000ff
X 1 x 0  ; 00000007 OPERATION
X 1 x 0  ; ff/3ff
X 1 x 0  ; 00000003 UNK0F90
X 2 x 1  ; 00000007 BLEND_EQUATION_RGB, ALPHA
X 1 x 1  ; 00000001 UNK133C
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_RGB
X 1 x 1  ; 0000001f BLEND_FUNC_DST_RGB
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_ALPHA
X 1 x 1  ; 0000001f BLEND_FUNC_DST_ALPHA
X 1 x 0  ; 00000001
X 1 x magic2  ; 001fffff tesla UNK0F78
X 1 x 0  ; ffffffff tesla UNK1A3C
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
if NVA3F:
  X 1 x 0  ; 00000001 tesla UNK12E4
  X 8 x 1  ; 00000007 IBLEND_EQUATION_RGB
  X 8 x 1  ; 00000007 IBLEND_EQUATION_ALPHA
  X 8 x 1  ; 00000001 IBLEND_UNK00
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_RGB
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_RGB
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_ALPHA
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_ALPHA
  X 1 x 0  ; 00000001 tesla UNK1140
  X 2 x 0  ; 00000001
  X 1 x 1  ; 0000001f tesla UNK169C
  X 1 x 0  ; 0000000f
  X 1 x 0  ; 00000003
  X 1 x 0  ; ffffffff
  X 2 x 0  ; 00000001
  X 1 x 1  ; 0000001f tesla UNK169C
  X 1 x 0  ; 00000001
  X 1 x 0  ; 000003ff
elif chip >= 0xa0:
  X 2 x 0  ; 00000001
  X 1 x 0  ; 00000007
  X 1 x 0  ; 00000003
  X 1 x 0  ; ffffffff
  X 2 x 0  ; 00000001
else:
  X 1 x 0  ; 00000007 MULTISAMPLE_SAMPLES_LOG2
  X 1 x 0  ; 00000003 tesla UNK1430
  X 1 x 0  ; ffffffff tesla UNK1A3C
X 4 x 0  ; ffffffff CLEAR_COLOR
X 4 x 0  ; ffffffff BLEND_COLOR A R G B
X 1 x 0  ; 00000fff eng2d UNK2B0
if chip >= 0xa0:
  X 2 x 0  ; 00000001
X 1 x 0  ; 000003ff
X 8 x 0  ; 00000001 BLEND_ENABLE
X 1 x 1  ; 00000001 UNK133C
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_RGB
X 1 x 1  ; 0000001f BLEND_FUNC_DST_RGB
X 1 x 1  ; 00000007 BLEND_EQUATION_RGB
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_ALPHA
X 1 x 1  ; 0000001f BLEND_FUNC_DST_ALPHA
X 1 x 1  ; 00000007 BLEND_EQUATION_ALPHA
X 1 x 0  ; 00000001 UNK19C0
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
X 1 x 0  ; 0000000f LOGIC_OP
if chip >= 0xa0:
  X 1 x 0  ; 00000001 UNK12E4? NVA3+ only?
if NVA3F:
  X 8 x 1  ; 00000001 IBLEND_UNK00
  X 8 x 1  ; 00000007 IBLEND_EQUATION_RGB
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_RGB
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_RGB
  X 8 x 1  ; 00000007 IBLEND_EQUATION_ALPHA
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_ALPHA
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_ALPHA
  X 1 x 0  ; 00000001 tesla UNK15C4
  X 1 x 0  ; 00000001
  X 1 x 0  ; 00000001 tesla UNK1140
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 1  ; 00000001 DST_LINEAR
X 1 x 0  ; 00000007 PATTERN_COLOR_FORMAT
X 2 x 0  ; ffffffff PATTERN_MONO_COLOR
X 1 x 0  ; 00000001 PATTERN_MONO_FORMAT
X 2 x 0  ; ffffffff PATTERN_MONO_BITMAP
X 1 x 0  ; 00000003 PATTERN_SELECT
X 1 x 0  ; 000000ff ROP
X 1 x 0  ; ffffffff BETA1
X 1 x 0  ; ffffffff BETA4
X 1 x 0  ; 00000007 OPERATION
X 0x50 x 0
```

### xfer_unk84xx

```
select chip:
  case 0x50:
    let magic3 = 0x1000
  case 0x86:
  case 0x98:
  case 0xa8:
  case 0xaa:
  case 0xac:
  case 0xaf:
    let magic3 = 0x1e00
  default:
    let magic3 = 0
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 7f/ff[NVA0+] VP_REG_ALLOC_RESULT
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 111/113[NVA0+]
if NVA3F:
  X 0x1f x 0  ; ffffffff
elif chip >= 0xa0:
  X 0x0f x 0  ; ffffffff
else:
  X 0x10 x 0  ; fffffff VP_RESULT_MAP_1 up
X 2 x 0
X 1 x 4  ; 7f/ff VP_REG_ALLOC_RESULT
X 1 x 4  ; 7f/ff VP_RESULT_MAP_SIZE
if chip >= 0xa0:
  X 1 x 0x03020100  ; ffffffff
else:
  X 1 x 0x00608080  ; fffffff VP_RESULT_MAP_0
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A30
X 2 x 0  ; 111/113, 7f/ff
X 1 x 4  ; 7f/ff VP_RESULT_MAP_SIZE
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 000000ff GP_REG_ALLOC_RESULT
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 0x80  ; 0000ffff GP_VERTEX_OUTPUT_COUNT
if magic3:
  X 1 x magic3  ; 00007fff tesla UNK141C
X 1 x 4  ; 7f/ff VP_RESULT_MAP_SIZE
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 111/113
X 0x1f x 0  ; ffffffff GP_RESULT_MAP_1 up
X 1 x 0  ; 0000001f
X 1 x 0  ; ffffffff
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 000000ff GP_REG_ALLOC_RESULT
X 1 x 0x80  ; 0000ffff GP_VERTEX_OUTPUT_COUNT
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 0x03020100  ; ffffffff GP_RESULT_MAP_0
X 1 x 3  ; 00000003 GP_OUTPUT_PRIMITIVE_TYPE
if magic3:
  X 1 x magic3  ; 7fff tesla UNK141C
X 1 x 4  ; 7f/ff VP_RESULT_MAP_SIZE
X 1 x 0  ; 00000001 PROVOKING_VERTEX_LAST
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 111/113
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 3  ; 00000003 GP_OUTPUT_PRIMITIVE_TYPE
X 1 x 0  ; 00000001 PROVOKING_VERTEX_LAST
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 00000003 tesla UNK13A0
X 1 x 4  ; 7f/ff VP_REG_ALLOC_RESULT
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A30
X 1 x 0  ; 111/113
if chip == 0x94 or chip == 0x96:
  X 0x1020 x 0  ; 4 x (0x400 x 0xffffffff, ff, 0, 0, 0, 4 x ffffffff)
elif chip < 0xa0:
  X 0xa20 x 0  ; 4 x (0x280 x 0xffffffff, ff, 0, 0, 0, 4 x ffffffff)
elif not NVA3F:
  X 0x210 x 0  ; ffffffff
else:
  X 0x410 x 0  ; ffffffff
X 1 x 0  ; 00000001 GP_ENABLE
X 1 x 4  ; 000000ff GP_RESULT_MAP_SIZE
X 1 x 3  ; 00000003 GP_OUTPUT_PRIMITIVE_TYPE
X 1 x 0  ; 00000001 PROVOKING_VERTEX_LAST
X 1 x 0  ; ffffffff tesla UNK1A30
```

### xfer_tprop

```
if chip == 0x50:
  let magic1 = 0x3ff
  let magic2 = 0x00003e60
elif not NVA3F:
  let magic1 = 0x7ff
  let magic2 = 0x001ffe67
else:
  let magic1 = 0x7ff
  let magic2 = 0x00087e67
X 1 x 0  ; 00000007 ALPHA_TEST_FUNC
X 1 x 0  ; ffffffff ALPHA_TEST_REF
X 1 x 0  ; 00000001 ALPHA_TEST_ENABLE
if NVA3F:
  X 1 x 1  ; 0000000f UNK16A0
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 000000ff STENCIL_BACK_MASK
X 3 x 0  ; 00000007 STENCIL_BACK_OP_FAIL, ZFAIL, ZPASS
X 4 x 0  ; ffffffff BLEND_COLOR
X 1 x 0  ; 00000001 UNK19C0
X 1 x 0  ; 00000001 UNK0FDC
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
X 1 x 0  ; ff[NV50]/3ff[NV84+]
X 1 x 4  ; 00000007 FP_CONTROL
X 4 x 0xffff  ; 0000ffff MSAA_MASK
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 3 x 0  ; 00000007 STENCIL_FRONT_OP_FAIL, ZFAIL, ZPASS
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000001 STENCIL_BACK_ENABLE
X 2 x 0  ; 00007fff WINDOW_OFFSET_XY
X 1 x 1  ; 00000001 tesla UNK19CC
X 1 x 0  ; 7
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; ffffffff COLOR_KEY
X 1 x 0  ; 00000001 COLOR_KEY_ENABLE
X 1 x 0  ; 00000007 COLOR_KEY_FORMAT
X 2 x 0  ; ffffffff SIFC_BITMAP_COLOR
X 1 x 1  ; 00000001 SIFC_BITMAP_WRITE_BIT0_ENABLE
X 1 x 0  ; 00000007 ALPHA_TEST_FUNC
X 1 x 0  ; 00000001 ALPHA_TEST_ENABLE
if NVA3F:
  X 1 x 3  ; 00000003 tesla UNK16B4
  X 1 x 0  ; 00000003
  X 1 x 0  ; 00000003 tesla UNK1298
elif chip >= 0xa0:
  X 1 x 1  ; 00000001 tesla UNK16B4
  X 1 x 0  ; 00000003
else:
  X 1 x 0  ; 00000003 MULTISAMPLE_CTRL
X 1 x 0  ; 00000001 tesla UNK1534
X 8 x 0  ; 00000001 BLEND_ENABLE
X 1 x 1  ; 0000001f BLEND_FUNC_DST_ALPHA
X 1 x 1  ; 00000007 BLEND_EQUATION_ALPHA
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_ALPHA
X 1 x 1  ; 0000001f BLEND_FUNC_DST_RGB
X 1 x 1  ; 00000007 BLEND_EQUATION_RGB
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_RGB
if NVA3F:
  X 1 x 0  ; 00000001 UNK12E4
  X 8 x 1  ; 00000007 IBLEND_EQUATION_RGB
  X 8 x 1  ; 00000007 IBLEND_EQUATION_ALPHA
  X 8 x 1  ; 00000001 IBLEND_UNK00
  X 8 x 2  ; 0000001f IBLEND_SRC_RGB
  X 8 x 1  ; 0000001f IBLEND_DST_RGB
  X 8 x 2  ; 0000001f IBLEND_SRC_ALPHA
  X 8 x 1  ; 0000001f IBLEND_DST_ALPHA
  X 1 x 0  ; 00000001 UNK1140
X 1 x 1  ; 00000001 UNK133C
X 1 x 0  ; ffff0ff3
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
X 1 x 0  ; ff/3ff
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; 00000003 UNK0F90
X 1 x 0  ; 00000001 FRAMEBUFFER_SRGB
X 1 x 0  ; 7
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 1  ; 00000001 DST_LINEAR
X 1 x 0  ; 00000007 OPERATION
X 1 x 0xcf  ; 000000ff SIFC_FORMAT
X 1 x 0xcf  ; 000000ff DRAW_COLOR_FORMAT
X 1 x 0xcf  ; 000000ff SRC_FORMAT
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x 0  ; ffffffff tesla UNK1A3C
X 1 x 0  ; 7/f[NVA3] MULTISAMPLE_SAMPLES_LOG2
X 8 x 0  ; 00000001 BLEND_ENABLE
X 1 x 1  ; 0000001f BLEND_FUNC_DST_ALPHA
X 1 x 1  ; 00000007 BLEND_EQUATION_ALPHA
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_ALPHA
X 1 x 1  ; 0000001f BLEND_FUNC_DST_RGB
X 1 x 1  ; 00000007 BLEND_EQUATION_RGB
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_RGB
X 1 x 1  ; 00000001 UNK133C
X 1 x 0  ; ffff0ff3
X 8 x 1  ; 00000001 UNK19E0
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x magic2  ; 001fffff tesla UNK0F78
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 1  ; 00000001 DST_LINEAR
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
if chip == 0x50:
  X 1 x 0  ; ff
else:
  X 3 x 0  ; 1, 7, 3ff
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; 00000003 UNK0F90
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 00000007
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; ffffffff tesla UNK1A3C
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; ffff0ff3
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 1  ; 00000001 DST_LINEAR
X 1 x 0  ; 000fffff BLIT_DU_DX_FRACT
X 1 x 1  ; 0001ffff BLIT_DU_DX_INT
X 1 x 0  ; 000fffff BLIT_DV_DY_FRACT
X 1 x 1  ; 0001ffff BLIT_DV_DY_INT
X 1 x 0  ; ff/3ff
X 1 x magic1  ; 3ff/7ff tesla UNK0D68
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0  ; 00000007
X 1 x 0  ; ffffffff tesla UNK1A3C
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 8 x 0  ; 0000ffff DMA_COLOR
X 1 x 0  ; 0000ffff DMA_GLOBAL
X 1 x 0  ; 0000ffff DMA_LOCAL
X 1 x 0  ; 0000ffff DMA_STACK
X 1 x 0  ; ff/3ff
X 1 x 0  ; 0000ffff DMA_DST
X 1 x 0  ; 7
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; ffff0ff3
X 8 x 0  ; 000000ff RT_ADDRESS_HIGH
X 8 x 0  ; ffffffff RT_LAYER_STRIDE
X 8 x 0  ; ffffffff RT_ADDRESS_LOW
X 8 x 8  ; 0000007f RT_TILE_MODE
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 8 x 0x400  ; 0fffffff RT_HORIZ
X 8 x 0x300  ; 0000ffff RT_VERT
X 1 x 1  ; 00001fff RT_ARRAY_MODE
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x 0x20  ; 00000fff DST_TILE_MODE
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 0x100  ; 0001ffff DST_HEIGHT
X 1 x 0  ; 000007ff DST_LAYER
X 1 x 1  ; 00000001 DST_LINEAR
X 1 x 0  ; ffffffff DST_ADDRESS_LOW
X 1 x 0  ; 000000ff DST_ADDRESS_HIGH
X 1 x 0x40  ; 0007ffff DST_PITCH
X 1 x 0x100  ; 0001ffff DST_WIDTH
X 1 x 0  ; 0000ffff
X 1 x 3  ; 00000003 tesla UNK15AC
X 1 x 0  ; ff/3ff
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0  ; 00000003 UNK0F90
X 1 x 0  ; 00000007
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x magic2  ; 001fffff tesla UNK0F78
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; ffff0ff3
X 1 x 2  ; 00000003 tesla UNK143C
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0  ; 0000ffff DMA_ZETA
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 2 x 0  ; ffff, ff/3ff
X 1 x 0  ; 0001ffff GP_BUILTIN_RESULT_EN
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 0  ; 000000ff STENCIL_FRONT_MASK
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 0  ; 00000007
X 1 x 0  ; ffffffff ZETA_LAYER_STRIDE
X 1 x 0  ; 000000ff ZETA_ADDRESS_HIGH
X 1 x 0  ; ffffffff ZETA_ADDRESS_LOW
X 1 x 4  ; 00000007 ZETA_TILE_MODE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
X 1 x 0x400  ; 0fffffff ZETA_HORIZ
X 1 x 0x300  ; 0000ffff ZETA_VERT
X 1 x 0x1001  ; 00001fff ZETA_ARRAY_MODE
X 1 x 0  ; ffffffff tesla UNK1A3C
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
if NVA3F:
  X 1 x 0  ; 00000001
X 1 x 0  ; ffff0ff3
X 1 x 0x11  ; 3f/7f RT_FORMAT
X 7 x 0  ; 3f/7f RT_FORMAT
X 1 x 0x0fac6881  ; 0fffffff RT_CONTROL
X 1 x 0xf  ; 0000000f COLOR_MASK
X 7 x 0  ; 0000000f COLOR_MASK
X 1 x 0  ; ff/3ff
X 8 x 0  ; 00000001 BLEND_ENABLE
X 1 x 0  ; 00000003 UNK0F90
X 1 x 0  ; 00000001 FRAMEBUFFER_SRGB
X 1 x 0  ; 7
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
if NVA3F:
  X 1 x 0  ; 00000001 UNK1140
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 UNK1534
X 1 x 0  ; ffff0ff3
if chip >= 0xa0:
  X 1 x 0x0fac6881  ; fffffff
X 1 x magic2  ; 001fffff tesla UNK0F78
X 1 x 0  ; 00000001 DEPTH_BOUNDS_EN
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE_ENABLE
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 0  ; 00000001 tesla UNK0FB0
X 1 x 0  ; ff/3ff
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; 00000001 STENCIL_FRONT_ENABLE
X 1 x 1  ; 00000001 tesla UNK15B4
X 1 x 1  ; 00000001 tesla UNK19CC
X 1 x 0  ; 00000007
X 1 x 0  ; 00000001 SAMPLECNT_ENABLE
X 1 x 0  ; 0000000f ZETA_FORMAT
X 1 x 1  ; 00000001 ZETA_ENABLE
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
  X 1 x 0  ; 0000000f tesla UNK15C8
X 1 x 0  ; ffffffff tesla UNK1A3C
if chip >= 0xa0:
  X 3 x 0  ; 7/f, 1, ffff0ff3
  X 1 x 0xfac6881  ; fffffff
  X 4 x 0  ; 1, 1, 1, 3ff
  X 1 x 4  ; 7
  X 1 x 0  ; 1
  X 2 x 1  ; 1
  X 2 x 0  ; 7, f
  X 1 x 1  ; 1
  X 1 x 0  ; 7/f
  if NVA3F:
    X 0x9 x 0  ; 1
  else:
    X 0x8 x 0  ; 1
  X 1 x 0  ; ffff0ff3
  X 8 x 1  ; 1
  X 1 x 0x11  ; 7f
  X 7 x 0  ; 7f
  X 1 x 0xfac6881  ; fffffff
  X 1 x 0xf  ; f
  X 7 x 0  ; f
  X 1 x 0x11  ; 7f
  X 1 x 1  ; 1
  X 5 x 0  ; 1, 7, 3ff, 3, 7
  if NVA3F:
    X 1 x 0  ; 00000001 UNK1140
    X 1 x 1  ; 0000001f tesla UNK169C
```

### xfer_tex

```
X 2 x 0  ; 1 LINKED_TSC. yes, 2.
if chip != 0x50:
  X 1 x 0  ; 3
X 1 x 1  ; 1ffff BLIT_DU_DX_INT
X 1 x 0  ; fffff BLIT_DU_DX_FRACT
X 1 x 1  ; 1ffff BLIT_DV_DY_INT
X 1 x 0  ; fffff BLIT_DV_DY_FRACT
if chip == 0x50:
  X 1 x 0  ; 3 BLIT_CONTROL
else:
  X 2 x 0  ; 3ff, 1
X 1 x 0x2a712488  ; ffffffff SRC_TIC_0
X 1 x 0  ; ffffffff SRC_TIC_1
X 1 x 0x4085c000  ; ffffffff SRC_TIC_2
X 1 x 0x40  ; ffffffff SRC_TIC_3
X 1 x 0x100  ; ffffffff SRC_TIC_4
X 1 x 0x10100  ; ffffffff SRC_TIC_5
X 1 x 0x02800000  ; ffffffff SRC_TIC_6
X 1 x 0  ; ffffffff SRC_TIC_7
if chip == 0x50:
  X 1 x 0  ; 00000001 turing UNK358
  X 1 x 0  ; ffffffff tesla UNK1A34?
  X 1 x 0  ; 00000003 turing UNK37C tesla UNK1690
  X 1 x 0  ; 00000003 BLIT_CONTROL
  X 1 x 0  ; 00000001 turing UNK32C tesla UNK0F94
elif not NVAAF:
  X 1 x 0  ; ffffffff tesla UNK1A34?
  X 1 x 0  ; 00000003
  X 1 x 0  ; 000003ff
  X 1 x 0  ; 00000003
  X 1 x 0  ; 000003ff
  X 1 x 0  ; 00000003 tesla UNK1664 / turing UNK03E8
  X 1 x 0  ; 00000003
  X 1 x 0  ; 000003ff
else:
  X 0x6 x 0
X 1 x 0  ; ffffffff tesla UNK1A34
X 1 x 0  ; 0000ffff DMA_TEXTURE
X 1 x 0  ; 0000ffff DMA_SRC
```

### xfer_unk8cxx

```
X 1 x 0  ; 00000001 UNK1534
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 2 x 0  ; 7, ffff0ff3
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE
X 1 x 0x04e3bfdf  ; ffffffff UNK0D64
X 1 x 0x04e3bfdf  ; ffffffff UNK0DF4
X 1 x 1  ; 00000001 UNK15B4
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0x00ffff00  ; 00ffffff LINE_STIPPLE_PATTERN
X 1 x 1  ; 00000001 tesla UNK0F98
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x 0  ; 00000003 tesla UNK1668
X 1 x 0  ; 00000001 LINE_STIPPLE_ENABLE
X 1 x 0x00ffff00  ; 00ffffff LINE_STIPPLE_PATTERN
X 1 x 0  ; 00000001 POLYGON_SMOOTH_ENABLE
X 1 x 0  ; 00000001 UNK1534
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 1 x 0  ; 00000001 tesla UNK1658
X 1 x 0  ; 00000001 LINE_SMOOTH_ENABLE
X 1 x 0  ; ffff0ff3
X 1 x 0  ; 00000001 DEPTH_TEST_ENABLE
X 1 x 0  ; 00000001 DEPTH_WRITE
X 1 x 1  ; 00000001 UNK15B4
X 1 x 0  ; 00000001 POINT_SPRITE_ENABLE
X 1 x 1  ; 00000001 tesla UNK165C
X 1 x 0x30201000  ; ffffffff tesla UNK1670
X 1 x 0x70605040  ; ffffffff tesla UNK1670
X 1 x 0xb8a89888  ; ffffffff tesla UNK1670
X 1 x 0xf8e8d8c8  ; ffffffff tesla UNK1670
X 1 x 0  ; 00000001 VERTEX_TWO_SIDE_ENABLE
X 1 x 0x1a  ; 0000001f POLYGON_MODE
```

### xfer_tp

```
if chip < 0xa0:
  call xfer_unk84xx
  call xfer_tprop
  call xfer_tex
  call xfer_unk8cxx
else:
  call xfer_tex
  call xfer_tprop
  call xfer_unk8cxx
  call xfer_unk84xx
```

### xfer_mpc

```
let i, mpcnt = 2
select chip:
  case 0x98:
  case 0xaa:
    let mpcnt = 1
  case 0x50:
  case 0x84:
  case 0x86:
  case 0x92:
  case 0x94:
  case 0x96:
  case 0xa8:
  case 0xac:
    let mpcnt = 2
  case 0xa0:
  case 0xa3:
  case 0xa5:
  case 0xaf:
    let mpcnt = 3
for i in 0 .. mpcnt-1:
  X 1 x 0  ; ff
  X 1 x 0x80  ; ffffffff tesla UNK1404
  X 1 x 0x80007004  ; ffffffff tesla UNK12B0
  X 1 x 0x04000400  ; ffffffff
  if chip >= 0xa0:
    X 1 x 0xc0  ; 00007fff tesla UNK152C
  X 1 x 0x1000  ; 0000ffff tesla UNK0D60
  X 1 x 0  ; ff/3ff
  X 1 x 0  ; ffffffff tesla UNK1A30
  if chip == 0x86 or chip == 0x98 or chip == 0xa8 or NVAAF:
    X 1 x 0xe00  ; 7fff
    X 1 x 0x1e00  ; 7fff
  X 1 x 1  ; 000000ff VP_REG_ALLOC_TEMP
  X 1 x 0  ; 00000001 LINKED_TSC
  X 1 x 0  ; 00000001 GP_ENABLE
  if chip == 0x50:
    X 2 x 0x1000  ; 7fff tesla UNK141C
  X 1 x 1  ; 000000ff GP_REG_ALLOC_TEMP
  X 1 x 0  ; 00000001 GP_ENABLE
  X 1 x 4  ; 000000ff FP_REG_ALLOC_TEMP
  X 1 x 2  ; 00000003 REG_MODE
  if NVAAF:
    X 0xb x 0  ; RO
  elif chip >= 0xa0:
    X 0xc x 0  ; RO
  else:
    X 0xa x 0  ; RO
X 1 x 0x08100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 0  ; ff/3ff
if chip >= 0xa0:
  X 1 x 0x1fe21  ; 0003ffff tesla UNK0FAC
X 3 x 0  ; 7fff, 0, 0
X 1 x 0  ; 00000001 tesla UNK1534
X 1 x 0  ; 7/f MULTISAMPLE_SAMPLES_LOG2
X 4 x 0xffff  ; 0000ffff MSAA_MASK
X 1 x 1  ; 00000001 LANES32
X 1 x 0x10001  ; 00ffffff BLOCK_ALLOC
X 1 x 0x10001  ; ffffffff BLOCKDIM_XY
X 1 x 1  ; 0000ffff BLOCKDIM_Z
X 1 x 0  ; ffffffff SHARED_SIZE
X 1 x 0x1fe21  ; 1ffff/3ffff[NVA0+] tesla UNk0FAC
X 1 x 0  ; ffffffff tesla UNK1A34
if NVA3F:
  X 1 x 1  ; 0000001f tesla UNK169C
X 1 x 0  ; ff/3ff
X 1 x 0  ; 1 LINKED_TSC
X 1 x 0  ; ff FP_ADDRESS_HIGH
X 1 x 0  ; ffffffff FP_ADDRESS_LOW
X 1 x 0x08100c12  ; 1fffffff FP_INTERPOLANT_CTRL
X 1 x 4  ; 00000007 FP_CONTROL
X 1 x 0  ; 000000ff FRAG_COLOR_CLAMP_EN
X 1 x 2  ; 00000003 REG_MODE
X 1 x 0x11  ; 0000007f RT_FORMAT
X 7 x 0  ; 0000007f RT_FORMAT
X 1 x 0  ; 00000007
X 1 x 0xfac6881  ; 0fffffff RT_CONTROL
X 1 x 0  ; 00000003 MULTISAMPLE_CTRL
if NVA3F:
  X 1 x 3  ; 00000003 tesla UNK16B4
X 1 x 0  ; 00000001 ALPHA_TEST_ENABLE
X 1 x 0  ; 00000007 ALPHA_TEST_FUNC
X 1 x 0  ; 00000001 FRAMEBUFFER_SRGB
X 1 x 4  ; ffffffff tesla UNK1400
X 8 x 0  ; 00000001 BLEND_ENABLE
X 1 x 0  ; 00000001 LOGIC_OP_ENABLE
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_RGB
X 1 x 1  ; 0000001f BLEND_FUNC_DST_RGB
X 1 x 1  ; 00000007 BLEND_EQUATION_RGB
X 1 x 2  ; 0000001f BLEND_FUNC_SRC_ALPHA
X 1 x 1  ; 0000001f BLEND_FUNC_DST_ALPHA
X 1 x 1  ; 00000007 BLEND_EQUATION_ALPHA
X 1 x 1  ; 00000001 UNK133C
if NVA3F:
  X 1 x 0  ; 00000001 UNK12E4
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_RGB
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_RGB
  X 8 x 1  ; 00000007 IBLEND_EQUATION_RGB
  X 8 x 2  ; 0000001f IBLEND_FUNC_SRC_ALPHA
  X 8 x 1  ; 0000001f IBLEND_FUNC_DST_ALPHA
  X 8 x 1  ; 00000007 IBLEND_EQUATION_ALPHA
  X 8 x 1  ; 00000001 IBLEND_UNK00
  X 1 x 0  ; 00000003 tesla UNK1928
  X 1 x 0  ; 00000001 UNK1140
X 1 x 0  ; 00000003 tesla UNK0F90
X 1 x 4  ; 000000ff FP_RESULT_COUNT
if chip == 0x50:
  X 0x3a0 x 0
elif chip < 0x94:
  X 0x3a2 x 0
elif chip == 0x98 or chip == 0xaa:
  X 0x39f x 0
else:
  X 0x3a3 x 0
X 1 x 0x11  ; 3f/7f DST_FORMAT
X 1 x 0  ; 7 OPERATION
X 1 x 1  ; 1 DST_LINEAR
X 0x2d x 0
```

### xfer2

```
units = MMIO[0x001540]
let size = 0
let offset = (pos+0x3f)&~0x3f
if chip < 0xa0:
  for i in 0 .. 8-1:
    strand i
    if i == 0:
      X 1 x 0x08100c12  ; FP_INTERPOLANT_CTRL
    if units & (1 << i):
      call xfer_mpc
else:
  ; Strand 0: TPs 0, 1
  strand 0
  X 1 x 0x08100c12  ; FP_INTERPOLANT_CTRL
  if units & (1 << 0):
    call xfer_mpc
  if units & (1 << 1):
    call xfer_mpc
  ; Strand 1: TPs 2, 3
  strand 1
  if units & (1 << 2):
    call xfer_mpc
  if units & (1 << 3):
    call xfer_mpc
  strand 2
  if units & (1 << 4):
    call xfer_mpc
  if units & (1 << 5):
    call xfer_mpc
  if units & (1 << 6):
    call xfer_mpc
  strand 3
  if units & (1 << 7):
    call xfer_mpc
  if units & (1 << 8):
    call xfer_mpc
  if units & (1 << 9):
    call xfer_mpc
let pos = offset + size * 8
let pos = (pos+0x3f)&~0x3f
PROG lsr offset
PROG out SET_XFER_POINTER
PROG lsr size
PROG out SEEK_2
PROG out XFER_2
PROG wait XFER, BUSY
```
