# Arm Ethos-U65/U85: memory data formats

Companion to [EthosU.md](EthosU.md). This file describes the data the NPU reads from memory besides feature maps (which are
described in EthosU.md section 9.3): the per-channel bias/scale records, the order in which weights must be supplied, the compressed
weight bitstream, the U85 fast-weight format, lookup tables, and the formulas used to turn real-valued scales into the
multiplier/shift pairs the hardware consumes. Written from Mesa (commit 3a97c266): `ethosu_coefs.c`, `ethosu_encode.cpp`,
`ethosu_encode_support.h`, `mlw_codec/source/mlw_decode.cpp`, `mlw_encode.cpp`, `mlw_encode_fwd.cpp`, `ml_bit_buffer.hpp`,
`ml_encoder_internal.hpp`, `ethosu_ml.c`, `ethosu_cmd.c`, `ethosu_lower.c`. The weight codec is Arm's own (Apache-2.0) code shared
with the Vela compiler. Additions from Arm's sources name them beside the fact: Vela (`ethos-u-vela` commit bf3f0ace,
`regor/compiler/constant_propagation.cpp`, `regor/compiler/graphir_optimiser.cpp`,
`regor/architecture/ethosu85/ethos_u85_weight_encoder.cpp`, `ethos_u85_register_cs_generator.cpp`, `ethosu/vela/lut.py`), Arm's
register definitions (ethos-u-core-driver commit fe89c4ae) and the Ethos-U85 Technical Overview (102684 issues 02 and 03). Nothing here was
checked on hardware. The Ethos-U55 (no Mesa support) uses the U65 formats throughout; where it differs, the text names its source
(Vela `regor/architecture/ethosu55/ethos_u55_weight_encoder.cpp`, the Ethos-U55 TRM 102420 issue 02).

## 1. Bias/scale records

`SCALE_BASE`/`SCALE_LENGTH` point at an array of 10-byte records, one per output channel, in channel order. Bytes are
little-endian.

U65 and U55 (Vela's U55 encoder writes the same record):

| Bytes | Field |
|-------|-------|
| 0-4 | bias, signed 40-bit two's complement |
| 5-8 | scale multiplier, unsigned 32-bit |
| 9 | bits 5:0 shift (0-63); bits 7:6 zero |

Table length: `align(channels * 10, 16)` bytes, zero padded.

U85:

| Bytes | Field |
|-------|-------|
| 0-3 | bias, signed 32-bit |
| 4-7 | scale multiplier, unsigned 31-bit (bit 31 of the little-endian word is 0) |
| 8 | bits 5:0 shift |
| 9 | 0 |

Table length: `align(channels, 16) * 10` bytes, zero padded (the U85 reads scales in groups of 16 channels).

Per-channel scale: `conv_scale = ifm_scale * weight_scale[c] / ofm_scale` (Mesa multiplies in single precision for unsigned
inputs or float weight scales, in double precision for signed int8), quantised with the algorithm of section 5.1 (not reduced).
The output is `((acc + bias) * multiplier) >> shift`, rounded as selected by the operation (section 5.4), plus the OFM zero point
and clamped to the activation range.

## 2. Weight ordering

The NPU consumes weights in a fixed traversal order that depends on the device, the traversal mode (`KERNEL_STRIDE` bit 2 and the
operation type) and the block configuration. Before compression each weight has its zero point subtracted
(`w - weight_zero_point`; the result must lie in -255..255): for normal convolutions the zero point is indexed by the input
channel, for depthwise by the output channel (Mesa uses one per-tensor zero point). Source weights are indexed as OHWI (output
channel, kernel y, kernel x, input channel); depthwise weights are IHWO (stride of O and I swapped). Positions outside the real
tensor produce 0.

Traversals: **depth-first** (`KERNEL_STRIDE` bit 2 = 0), **part-kernel-first** (bit 2 = 1), **depthwise** (`NPU_OP_DEPTHWISE`).

### 2.1 U65 and U55 order

The Ethos-U55 uses the same order (Vela's U65 back end reuses the U55 weight encoder) with one difference: `ofm_ublock_depth` is
the configuration's OFM micro-block depth, 4 on the U55-32 and 8 on the other U55 configurations; in the loop below, the step of
`ofm_ub` and the range of `oz` are then 4. The U55 TRM (4.7.5) describes the same orders with a micro-block depth of 4 or 8 and a
kernel split size of 4 or 8 (the `kernel_decomposition` enumeration); Vela always splits at 8, divided by the dilation.

Parameters: `ofm_block_depth` (the `OFM_BLK_DEPTH` of the operation), `ofm_ublock_depth` = 8, `ifm_ublock_depth` = 8,
`ifm_block_depth` = 16 for part-kernel or 16-bit IFMs, else 32. Sub-kernels are at most `8/dilation_x` wide and `8/dilation_y`
high. `round` = 4 for depthwise, 4 for part-kernel (2 for 16-bit IFMs), 1 for depth-first. Single core (one stream).

```
for ofm_block_z in 0, ofm_block_depth, ... < OFM depth:
  for ifm_block_z in 0, ifm_block_depth, ... < (depthwise ? 1 : IFM depth):
    ifm_blk = depthwise ? 8 : part_kernel ? min(ifm_block_depth, IFM depth - ifm_block_z) : ifm_block_depth
    for sub_y in 0, 8/dil_y, ... < kernel height:            # sub-kernel rows first
      for sub_x in 0, 8/dil_x, ... < kernel width:
        sub_w = min(kernel width - sub_x, 8/dil_x); sub_h = min(kernel height - sub_y, 8/dil_y)
        elements = round_up(sub_w * sub_h, round)           # padded kernel elements
        for ifm_outer in 0, 8, ... < (part_kernel ? ifm_blk : 1):
          for ofm_ub in 0, 8, ... < min(ofm_block_depth, OFM depth - ofm_block_z):
            for e in 0 .. elements-1:
              kx = e % sub_w; ky = e / sub_w
              for ifm_inner in 0, 8, ... < (part_kernel ? 1 : ifm_blk):
                for oz in 0 .. 7:
                  for iz in 0 .. (depthwise ? 0 : 7):
                    o = ofm_block_z + ofm_ub + oz
                    i = ifm_block_z + ifm_outer + ifm_inner + iz
                    emit (o < OFM depth and i < IFM depth and ky < sub_h) ? w[o, sub_y+ky, sub_x+kx, i] - zp : 0
```

### 2.2 U85 order

Parameters: `ofm_block_depth`, `ifm_block_depth` (from the block configuration), `ofm_ublock_depth` (the chosen micro-block
depth: 8 or 16), MACs = 256, interleave depth 4, one stream. Settings per traversal (8-bit IFM, not sparse unless stated):

| Traversal | stride used | sub-kernel round | ifm_ublock_depth | inner IFM step |
|-----------|-------------|------------------|------------------|----------------|
| depth-first | 1 x 1 | 1 | ifm_block_depth | 8 (16 if sparse) |
| part-kernel | the convolution stride | 5 (10 for 16-bit or sparse) | ifm_block_depth (8 for 16-bit non-sparse) | 8 (16 if sparse) |
| depthwise | 1 x 1 | 10 | 1 | 1 |

Depthwise padding count `dw_pad` = 0 for 8-bit IFMs with at most 256 MACs, 2 for at most 512 MACs, else 6.

```
ifm_dir = +ifm_block_depth (flips sign every OFM block: IFM blocks are walked forwards, then backwards)
for ofm_block_z in 0, ofm_block_depth, ... < OFM depth:
  ifm_dir = -ifm_dir
  for ifm_block_z from the current position, stepping ifm_dir, while 0 <= ifm_block_z < (depthwise ? 1 : IFM depth):
    ifm_blk = min(ifm_block_depth, IFM depth - ifm_block_z)
    for sub_x in 0, 8/dil_x, ... < kernel width:             # sub-kernel columns first
      for sub_y in 0, 8/dil_y, ... < kernel height:
        sub_w, sub_h as for U65
        for ifm_outer in 0, ifm_ublock_depth, ... < (depthwise ? 1 : ifm_blk):
          for ofm_outer in 0, ofm_ublock_depth, ... < min(ofm_block_depth, OFM depth - ofm_block_z):
            remaining = round_up(sub_w * sub_h, round)
            for sy in 0 .. stride_y-1:
              for sx in 0 .. stride_x-1:
                kh = ceil((sub_h - sy) / stride_y); kw = ceil((sub_w - sx) / stride_x)
                for ky in 0 .. kh-1:
                  for kx' in 0 .. kw-1:
                    kx = (ky even) ? kx' : kw-1-kx'                 # serpentine
                    remaining -= 1
                    for ifm_inner in 0, step, ... < ifm_ublock_depth:
                      for oz_outer in 0, 4, ... < ofm_ublock_depth:
                        for oz_inner in 0 .. 3:
                          for iz in 0 .. step-1:
                            wx = sub_x + sx + kx*stride_x; wy = sub_y + sy + ky*stride_y
                            i = ifm_block_z + ifm_outer + ifm_inner + iz
                            o = ofm_block_z + ofm_outer + oz_outer + oz_inner
                            emit (i < IFM depth and o < OFM depth) ? w[o, wy, wx, i] - zp : 0
                    if depthwise and remaining % round == 0:
                      emit dw_pad * ofm_ublock_depth zeros
            if remaining > 0:
              emit (remaining + (depthwise ? dw_pad : 0)) * ifm_ublock_depth * ofm_ublock_depth zeros
```

**2:4 sparsity** (U85, `WEIGHT_FORMAT.sparsity` = 1): only allowed when, for every kernel position, the IFM depth is a multiple of
4, every weight is within -127..127, and every group of 4 consecutive input channels has at least two zeros. Mesa pads the input
depth of the weights to a multiple of 4 to test this. Sparse weights are stored in the dense order with the zeros still present;
the only differences in the ordering are the inner IFM step of 16 shown above, a sub-kernel rounding of 10 (as for 16-bit IFMs) and
an IFM micro-block depth equal to the IFM block depth (Vela `ethos_u85_weight_encoder.cpp`, which Mesa's order matches). The
compression is the normal one; Vela only switches off the palette lookup table when a fast-weight stream is also sparse
(`MLW_ENCODE_NO_PALETTE_LUT`). The MAC array skips the two zero weights of each group of four, which doubles the IFM depth it
processes per cycle (U85 overview 2.5). Sparse weights are not allowed with depthwise convolution (Vela asserts this).

## 3. Compressed weight stream (MLW, "standard" format)

The ordered values are compressed into a bitstream that `WEIGHT_BASE`/`WEIGHT_LENGTH` points at. Mesa encodes the whole weight set
of an operation as one stream (on both devices; the U85 `WEIGHT1..3` streams are not used).

### 3.1 Bit order

Bits are packed least-significant first into little-endian 32-bit words: the first field of the stream occupies the lowest bits of
byte 0. A field of n bits is read as the next n bits, its first bit being the field's least significant bit.

### 3.2 Value mapping

Each weight w (after zero-point subtraction, -255..255) is folded to an unsigned value `v = (|w| << 1) | (w < 0)` (so
0 -> 0, 1 -> 2, -1 -> 3, ...). Folded values must be below 512. A slice may define a **palette**: the decoder maps a coded index
`idx` to `palette[idx]` if `idx < palsize`, else to `idx - palsize + direct_offset`; the result is a folded value, which is
unfolded as `sign = v & 1`, `w = sign ? -(v >> 1) : (v >> 1)`. Zeros may be removed from the weight sequence and coded as
**zero runs** instead.

### 3.3 Slice header

The stream is a sequence of slices. Each starts with:

| Field | Bits | Meaning |
|-------|------|---------|
| ZDIV | 3 | zero-run Golomb-Rice divisor 0-3; 6 = no zero runs in this slice; 7 = end of stream |
| SLICELEN | 15 | number of non-zero-run weight symbols in the slice, minus 1 |
| WDIV | 3 | weight Golomb-Rice divisor 0-5; 7 = uncompressed |
| WTRUNC | 1 | truncated unary for weight quotients |
| NEWPAL | 1 | 1 = a new palette follows; 0 = keep the previous one |
| DIROFS | 5 | if NEWPAL: direct offset |
| PALSIZE | 5 | if NEWPAL: palette size - 1, or 0 for no palette |
| PALBITS | 3 | if NEWPAL: bits per palette entry - 2 |
| PALETTE | PALBITS+2 each | if NEWPAL: palsize entries (folded values) |

Switching between "zero runs" and "no zero runs" requires a new palette (the palette excludes the zero value when zero runs are
used).

When ZDIV = 7 the decoder aligns to the next byte; if the stream continues, another slice header follows. If fewer than 3 bits
remain in the stream, they must all be 1 and the stream ends.

Uncompressed mode (WDIV = 7): weight quotients are absent and each weight is a plain index of `u` bits, where `u` is the smallest
number with `(1 << u) >= palsize` when a palette exists, or PALBITS+2 when it does not.

### 3.4 Slice body

Let `w_cnt` = SLICELEN + 1 and `z_cnt` = `w_cnt + 1` when NEWPAL = 1, else `w_cnt` (with a new palette the slice starts with a zero
run before the first weight). `use_z` = (ZDIV != 6). `z_unary_len` = 12 if ZDIV < 3 else 8. Weight and zero-run symbols are coded
as Golomb-Rice values: quotient in unary, then the remainder in DIV bits; value = (quotient << DIV) + remainder.

Decode in chunks:

```
w_pos = z_pos = 0; previous-chunk lists empty; wq = zq = 0
repeat:
  balance = use_z ? w_pos - z_pos : 0
  w_en = (balance < 8 or not use_z) and w_pos < w_cnt
  z_en = use_z and balance >= 0 and z_pos < z_cnt
  if w_en: WUNARY0 = read(12) unless uncompressed (then 0)
  if z_en:
     ZUNARY = read(z_unary_len)
     for each bit b of ZUNARY, LSB first: if b = 1: zq += 1 else: append zq to z_symbols; zq = 0
     z_pos += number of z_symbols this chunk
  if w_en:
     max = (uncompressed and WDIV-bits > 5) ? 8 : 12
     WUNARY1 = read(number of 1 bits among the low max bits of WUNARY0)
     for i in 0 .. max-1 while symbols < w_cnt - w_pos:
        code = bit i of WUNARY0 ? 1 + next bit of WUNARY1 (LSB first) : 0
        wq += code
        if code < 2 or WTRUNC: append wq to w_symbols; wq = 0
     w_pos += number of w_symbols this chunk
  # remainders of the PREVIOUS chunk's symbols, weights first:
  for each previous w symbol q: value = (q << wdiv) + read(wdiv)      (wdiv = u in uncompressed mode)
  for each previous z symbol q: value = (q << ZDIV) + (ZDIV ? read(ZDIV) : 0)
until the previous chunk had neither w_en nor z_en
```

Output: if NEWPAL = 1 and `use_z`, first emit `z[0]` zeros. Then for each weight i: emit the unfolded weight, then (if `use_z`)
`z[i + NEWPAL]` zeros.

### 3.5 End of stream and padding

After the last slice the encoder writes ZDIV = 7, pads to a byte boundary with 1 bits, then pads with 0xff bytes to a multiple of
16 bytes (128 bits). `WEIGHT_LENGTH` is the padded length.

## 4. Fast weight format (FWD, U85)

The codec also implements a "fast weight decoder" syntax, which Mesa does not use (`WEIGHT_FORMAT.format` is always 0). It is
selected by `WEIGHT_FORMAT.format` = 1 (Arm's enumeration `weight_format`: 0 = SWD, the standard decoder; 1 = FWD; Vela writes 1
for fast-format weights). The U85 overview (2.4) describes the trade-off: the standard format compresses better, FWD decodes
faster. Issue 03 of the overview (2.4) adds: one standard decoder reads up to 64 bits of weights per cycle (larger configurations
have several, `CONFIG.num_wd`), the FWD up to 256 bits per cycle; the FWD handles convolutions but not depthwise convolutions;
its modes are raw 8-bit weights and table modes of 4 or 2 bits per weight indexing a table of 16 or 4 weights (the LUT and
small-LUT modes below). A fast-weight stream always uses the `WEIGHT` stream alone, even on configurations with several weight decoders (Vela).
Layout of one FWD stream:

| Bits | Field |
|------|-------|
| 0 | raw mode flag |
| 1 | small-LUT flag |
| 2-103 | 0 |
| 104-111 | zero adjust (signed 8-bit) |
| 112-255 | 16 LUT entries of 9 bits each (folded values, section 3.2) |
| 256- | body |

Body: small-LUT mode (at most 4 distinct values): 2-bit LUT indices; LUT mode (at most 16): 4-bit indices; raw mode: 8-bit values
`(w + zero_adjust) & 0xff` (zero adjust brings the range into -128..127; the weight range must be below 256). The stream is padded
with 0 bits to a multiple of 256 bits.

## 5. Scale computations

### 5.1 Quantising a real scale

To turn a positive real `s` into (multiplier, shift) with `s ~= multiplier * 2^-shift`:

1. Split `s = m * 2^e` with 0.5 <= m < 1 (`frexp`).
2. `multiplier = round(m * 2^31)`, `shift = 31 - e`.
3. Reduced variant (16-bit multipliers): `multiplier = (multiplier >> 16) + ((multiplier >> 15) & 1)`, capped at 0x7fff;
   `shift -= 16`.
4. If `shift > 63`: if `multiplier > 2^(shift-63)`, shift the multiplier right by `shift - 63` and set shift = 63; otherwise set
   both to 0.
5. If `shift < 0` and `multiplier < 2^(shift+32)`: shift the multiplier left by `-shift` and set shift = 0.

### 5.2 Average pooling (also SUM pooling on U85 and the U65 unit pass-through)

With `k` = kernel elements, `r = ifm_scale / ofm_scale`, `scale_bits` = 32 on U65 and 31 on U85:

1. `rescale_bits` = `floor(log2(ceil(r))) + 2` if r > 1; `-floor(log2(ceil(1/r)))` if r < 1; else 0.
2. `exp` = the binary exponent of `k - 1` as returned by `frexp` (0 for k = 1).
3. `n = scale_bits - 1 - rescale_bits`; `shift = n + exp`.
4. `multiplier = ceil(r * floor((2^(n+exp) + 2^exp) / k))`.

SUM pooling uses the same formula and additionally sets `OFM_SCALE.round_mode` = 1.

Other pooling modes: MAX/MIN: multiplier 1, shift 0. ARGMAX (U85): multiplier 1, shift 16. REDUCE_SUM: quantise `r` (5.1).
Pass-through copies: quantise `r`; on U65, if the result is exactly 1.0 (multiplier a power of two equal to `2^shift`), use the
average-pool formula instead.

### 5.3 Elementwise

ADD/SUB, U65 ("advanced" mode), with `input_shift` = 20 for 8-bit:

1. `max = max(ifm_scale, ifm2_scale)`, `min = min(...)`. The operand with the smaller scale is rescaled: OP_A (IFM) if
   `ifm_scale < ifm2_scale`, else OP_B; swapped if the operands are reversed. Write the choice into `IFM_PRECISION.scale_mode`.
2. `input_rescale = min * 2^20 / (2 * max)`; `OPA_SCALE` = quantise(input_rescale), with the shift in the parameter.
3. `OPB_SCALE` = 0 (multiplier 0, shift 0).
4. `OFM_SCALE` = quantise(`2 * max / (ofm_scale * 2^20)`).

ADD/SUB, U85 ("simplified" mode), `input_shift` = 20 (8-bit inputs; Mesa always uses 20 here):

1. `in1 = ifm_scale * 2^20 / (2*max)`, `in2 = ifm2_scale * 2^20 / (2*max)`.
2. `OPA_SCALE` = quantise(in1) with `dbl_rnd` = 20; `OPB_SCALE` = quantise(in2) with `dbl_rnd` = 20.
3. `OFM_SCALE` = quantise(`2*max / (ofm_scale * 2^20)`); `scale_mode` is not used.

Identity ADD/SUB (equal scales): OPA = OPB = multiplier 1 (on U85 with `dbl_rnd` = 20 for 8-bit, 15 for 16-bit operands),
OFM = multiplier 1.

MUL: `OFM_SCALE` = quantise(`ifm_scale * ifm2_scale / ofm_scale`) (the product computed in single precision); on U85 OPA and OPB
are set to multiplier 1, shift 0.

MIN/MAX: OFM multiplier 1 (U85 also OPA = OPB = 1). CLZ/SHR/SHL: OFM multiplier 1, shift 0.

On U85 every `OFM_SCALE` carries `round_mode` = 1 when the operation asks for natural rounding.

### 5.4 Rounding modes

How a scaled value is rounded (Vela's software model of the hardware, `regor/compiler/constant_propagation.cpp`, which Vela uses to
precompute constant operations bit-exactly). Let `v = x * multiplier` (64-bit), `s` = shift and `r` = 2^(s-1). If s = 0 the value
is not rounded. Otherwise the result is `(v + a) >> s` (arithmetic shift), where the added amount `a` is:

| Mode | U85 `round_mode_ofm` | U65 `round_mode` | a |
|------|----------------------|------------------|---|
| natural (round half up) | 1 | 2 | r |
| symmetric (round half away from zero) | 3 | - | r, minus 1 if v < 0 |
| truncate towards zero | 4 | 1 | 0 if v >= 0, else 2^s - 1 |
| truncate towards minus infinity | 5 | - | 0 |
| double symmetric (TFLite's double rounding) | 0 | 0 | r + D if v >= 0, r - D if v < 0 |
| double asymmetric | 2 | - | r + D |

`D` = 2^(30 - dbl_rnd) when s > 31 - dbl_rnd, otherwise 0, where `dbl_rnd` is the `OFM_SCALE` field (bits 10:6; the U65 has no such
field, and Vela's model then uses 0). With `dbl_rnd` = 0 and s > 31 this reproduces TFLite's two-step rounding: a first rounding of the 64-bit
product to 31 bits, then a rounding shift by s - 31. The OFM zero point is added after the shift, then the value is clamped to the
activation range. The U85 IFM/IFM2 input scaling offers modes 0 and 1 only (`round_mode_ifm`). Mesa uses double symmetric (0)
everywhere except where an operation asks for natural rounding (1).

## 6. Lookup tables

An 8-bit LUT is 256 bytes. Entry `i` holds the output for input value `q_min + i`, where `q_min` = -128 for signed and 0 for
unsigned inputs (so for signed int8 the entry for -128 comes first). Mesa computes an entry as
`clamp(round(ofm_zp + f(ifm_scale * (x - ifm_zp)) / ofm_scale), q_min, q_max)` for sigmoid, tanh, exp, and with dedicated
fixed-point routines for hard-swish, leaky ReLU and rsqrt (ported from TFLite Micro). Softmax uses a 256-entry table of 32-bit
values (1 KiB). Tables are stored in region 0 at 16-byte aligned offsets and copied into internal memory with a DMA (EthosU.md
sections 10.5 and 11.5).

### 6.1 16-bit tables (piecewise linear)

A 16-bit to 16-bit LUT is 2048 bytes: 512 entries of 32 bits. Each entry holds a 16-bit base in bits 15:0 and a 16-bit slope in
bits 31:16, both two's complement. The hardware selects the entry with the top 9 bits of the 16-bit input and interpolates between
base and base + slope with the low 7 bits (U85 overview 2.6.2; the exact rounding of the interpolation is not documented). Vela
builds such tables in `ethosu/vela/lut.py` (`create_lut_int16_op`): entry i covers the input range from
-32768 + 128 i (entry 0 is the most negative input); its base is the function value at the start of the range, scaled to the output
type and corrected by half the interpolation error at the midpoint, and its slope is the next entry's base minus this base,
clamped to -32768..32767. A 16-bit table fills the whole LUT (table 0 on U85, the whole 2 KiB LUT area of the U65 SHRAM). The
Python Vela builds these tables for U55/U65; Vela's U85 back end uses 2048-byte tables for `LUT_S16_S16` and for the tanh and
sigmoid functions (EthosU.md section 11.5). Mesa does not build 16-bit tables.

What the interpolation computes, as Vela's C++ back end models it (`regor/compiler/graphir_optimiser.cpp`, `RewriteTable`, and
`regor/architecture/ethosu85/ethos_u85_register_cs_generator.cpp`); none of this is stated by an Arm hardware document:

- A TOSA int16 `TABLE` (513 entries t[0..512]) becomes 512 table entries with base = t[i] and slope = t[i+1] - t[i]. The entry
  index is the input plus 32768, shifted right by 7 (the top 9 bits of the biased input, so entry 0 covers -32768..-32641), and
  the fraction f is the low 7 bits (the TOSA specification's definition of int16 `TABLE`, which Vela implements).
- With an int32 OFM the U85 uses `LUT_S16_S32` (9) on such a table, unscaled, so Vela relies on the output being exactly
  `base * 128 + slope * f`, the TOSA int16 TABLE result.
- With an int16 OFM it uses `LUT_S16_S16` (8) and requires an output scale of multiplier 1, shift 7 with natural rounding, which
  is that same 32-bit value divided by 128 and rounded half up.
- On devices where Vela cannot use the table natively, it rebuilds the same result from three 16-bit lookups (base, slope and a
  table that returns f) and an elementwise multiply and add; that construction assumes a 16-bit lookup returns
  `base + slope * f / 128`, consistent with the formula above.

Whether the hardware's s16 -> s16 mode rounds `slope * f / 128` in this way is not documented (EthosU.md section 19).
