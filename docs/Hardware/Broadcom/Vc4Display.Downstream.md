# Broadcom VC4/VC5/VC6 display: what the Raspberry Pi kernel adds

Companion to [Vc4Display.md](Vc4Display.md). The Raspberry Pi kernel ("downstream") carries a larger vc4 driver than mainline Linux. It
uses hardware that mainline leaves alone (GEN5 and GEN6 gamma and colour matrices, the GEN6 end-of-frame interrupts, vertical
decimation) and corrects several mainline calculations. Where the two drivers disagree, both are given and the one mainline follows is
named; a new driver should take the downstream behaviour where this file says the hardware needs it.

Source: raspberrypi/linux, files `drivers/gpu/drm/vc4/vc4_regs.h`, `vc4_hvs.c`, `vc4_plane.c`, `vc4_kms.c`, `vc4_crtc.c`, `vc4_txp.c`,
`vc4_dsi.c`, `vc4_hdmi.c`, `vc4_vec.c` at commit ca2c39bc467c8206359cc8029119d3a75e642a53 (abbreviated "raspberrypi-linux
<file>"). Mainline is Linux 7.4-rc7 as in [Vc4Display.md](Vc4Display.md).

## 1. Additional registers

### HVS GEN4/GEN5

| Offset | Register | Fields |
|---|---|---|
| 0x044 + 0x10 x | `SCALER_DISPBKGNDx` | fill colour R [23:16], G [15:8], B [7:0] (with FILL bit 24, GAMMA bit 29 as in the main document) |
| 0x048 + 0x10 x | `SCALER_DISPSTATx` | FIELD bit 27 (current field of an interlaced channel) |
| 0x080 + 0x10 x | `SCALER5_OLEDOFFS(x)` | GEN5 per-channel colour matrix: ENB bit 28 enables the matrix of channel x |
| 0x084/0x088/0x08c + 0x10 x | `SCALER5_OLEDCOEF0/1/2(x)` | GEN5 per-channel coefficients, same field positions as GEN4 `OLEDCOEF0..2` |
| 0x0c0, 0x0c8, 0x0d0 | `SCALER_DISPSLAVE0..2` | the header gives DISPSLAVE1 as 0x0c9 like mainline, a typo for 0x0c8 (Broadcom's BCM2708 `hvs.h`, main document section 5); fields ISSUE_VSTART 31, ISSUE_HSTART 30, EOL 26, EMPTY 25, VALID 24, RGB [23:0] |
| 0x2000 + 0x400 x | GEN5 gamma PWL of channel x | section 2 |

The GEN5 per-channel matrix replaces GEN4's single shared matrix with its `DISPFIFO` select: on GEN5 every channel has its own
`OLEDOFFS(x)`/`OLEDCOEF(x)` group at a 0x10 stride. Mainline writes only the GEN4 layout (offset 0x080 with `DISPFIFO`), which on GEN5 is
channel 0's group.

### HVS GEN6

| Register | C0 offset | D0 offset | Fields |
|---|---|---|---|
| `DISPx_CTRL1` | as main document | as main document | CSC_EN bit 2: enables the channel's output colour stage (matrix and, on D0, gamma) |
| `DISPx_BGND` | 0x038 + 0x20 x | - | A [31:24], R [23:16], G [15:8], B [7:0] |
| `DISPx_BGND0` | - | 0x108 + 0x40 x | G [31:20], B [15:4] (12-bit components) |
| `DISPx_BGND1` | - | 0x10c + 0x40 x | A [31:20], R [15:4] |
| `DISP_UPM_ISO0..2` | 0x200, 0x204, 0x208 | | names only; no field layout in any source |
| `DISP_LBM_ISO0..2` | 0x20c, 0x210, 0x214 | | names only |
| `DISP_COB_ISO0..2` | 0x218, 0x21c, 0x220 | | names only |
| `BAD_COB`, `BAD_LBM`, `BAD_UPM`, `BAD_AXI` | 0x224, 0x228, 0x22c, 0x230 | | names only |
| `CFC2(x)` per-channel output matrix | 0x8000 + 0x200 x | - | `NL_CSC_CTRL` +0x0 (MA_EN bit 15), `MA_LSHF` +0x4, `MA_COEFF(row, col)` +0x8 + (row * 4 + col) * 4 |
| `DISPX_CSC(x)` per-channel output matrix | - | 0x400 + 0x40 x | `MAT0(row)` +0x10 row: OFFS [28:16], RY [15:0]; `MAT1(row)` +0x10 row + 4: GU [31:16], BV [15:0]; `CLAMP(row)` +0x10 row + 8: HIGH [31:20], LOW [15:4]; `CFG` +0xc |
| `DITHERGAMMA` | - | 0x500 | per channel c: GAMMA enable bit 7 + 8 c, CSC enable bit 6 + 8 c |
| gamma PWL of channel x | - | 0x8800 + 0x200 x | section 2 |

The display-list `PTR2` word of a GEN6 plane that uses SAND128/256 holds LSKIP [31:29] (lines skipped between fetched lines, minus one;
section 4), FETCH_COUNT [26:16] and TILE_HEIGHT [16:0] (raspberrypi-linux `vc4_regs.h`; mainline has FETCH_COUNT and the height but no
LSKIP).

### Pixel formats 24..31 (GEN6)

The downstream header adds eight GEN6 `PIXEL_FORMAT` codes for YUV 4:2:0 stored in 16-bit containers. The hardware reads a 10-bit
sample from the bit range in the name; the 2-plane forms have one interleaved CbCr plane (NV12-like), the 3-plane forms separate Cb and
Cr planes. All are GEN6 only, with pixel order XYCBCR.

| Code | Name | Sample bits | Planes | DRM formats using it |
|---|---|---|---|---|
| 24 | YUV420_15_6_2PLANE | [15:6] | 2 | P010, P012, P016 (the top 10 bits of each sample) |
| 25 | YUV420_15_6_3PLANE | [15:6] | 3 | S016 |
| 26 | YUV420_13_4_2PLANE | [13:4] | 2 | none |
| 27 | YUV420_13_4_3PLANE | [13:4] | 3 | none |
| 28 | YUV420_11_2_2PLANE | [11:2] | 2 | none |
| 29 | YUV420_11_2_3PLANE | [11:2] | 3 | S012 |
| 30 | YUV420_9_0_2PLANE | [9:0] | 2 | none |
| 31 | YUV420_9_0_3PLANE | [9:0] | 3 | S010 |

### TXP (`TXP_DST_CTRL`, 0x0c), all fields

| Bits | Field | Meaning |
|---|---|---|
| 31:24 | PILOT | reads 0x54 |
| 23:22 | VERSION | reads 1 |
| 21 | POWERDOWN | powers down the internal memory |
| 20 | ALPHA_ENABLE | write the alpha component |
| 19:16 | BYTE_ENABLE | per-byte write enable of each pixel (0xf for all four) |
| 15 | VSTART_AT_EOF | |
| 14 | ABORT | abort the current frame |
| 13 | DITHER | |
| 12 | ALPHA_INVERT | |
| 11:8 | FORMAT | ABGR4444 0, ARGB4444 1, BGRA4444 2, RGBA4444 3, BGR565 6, RGB565 7, BGR888 8, RGB888 9, ABGR8888 12, ARGB8888 13, BGRA8888 14, RGBA8888 15 |
| 7 | LINEAR_UTILE | |
| 6 | TRANSPOSE | write the frame transposed (rows become columns) |
| 5 | TFORMAT | write T-tiled |
| 4 | TEST_MODE | |
| 3 | FIELD | |
| 2 | EI | interrupt enable |
| 1 | BUSY | |
| 0 | GO | start |

`DST_PTR` alignment: 4 bytes for raster output, 16 bytes (or a micro-tile) for T-format and linear-microtile output.

Transposed writeback (downstream only): offered as a 90-degree rotation property of the writeback connector; the output framebuffer must
be vdisplay pixels wide and hdisplay lines high, and 24-bit formats are refused while transposing.

### DSI0 (BCM2835/6/7, BCM2711)

| Item | DSI0 | DSI1 |
|---|---|---|
| `DISP1` PFORMAT | 0 = 16-bit, 1 = 16-bit adjusted, 2 = 24-bit (no 32-bit modes) | (field at bit 1) 0 = 16-bit, 1 = 24-bit, 2 = 32-bit little-endian, 3 = 32-bit big-endian |
| Command pixel-FIFO word | 3 bytes: a 24-bit command payload word is pix[2] \| pix[1] << 8 \| pix[0] << 16, sent with PFORMAT 24-bit | 4 bytes |
| Receive FIFO | none defined in either header: offset 0x24 is `DSI0_INT_STAT`, so a long read on DSI0 through the DSI1 offset reads the interrupt status. Both drivers still do that read; allowing only short reads (two bytes from `RXPKT1H` SHORT_0/SHORT_1) on DSI0 is this document's advice, not driver behaviour (unverified; where DSI0 long-read data appears needs a hardware test). | `RXPKT_FIFO` at 0x24 |
| `STAT` | 0x2c; the downstream header gives ERR_CONT_LP1 bit 6 and ERR_CONT_LP0 bit 5, the same positions as DSI0's `INT` bits. Only those two are named; the ULPS and STOP bits are not given for DSI0. | 0x38; full layout D3_ULPS 31 ... TXPKT1_END 0 in [Vc4Display.Registers.md](Vc4Display.Registers.md) |
| PHY analogue control | `AFEC0`, test monitor `TST_MON` 0x70, `ID` 0x74 | `PHY_AFEC0` 0x70, `AFEC1` 0x74, `ID` 0x8c |

Downstream DSI sequences that differ from mainline:

1. FIFO resets take effect only while the block is enabled: write `CTRL` = EN together with the FIFO reset bits, after the clocks are
   on.
2. On DSI0 set `CTRL.CLR_PBCF` (clear the pixel-buffer FIFO) at every vblank.
3. Disable: soft reset and FIFO reset, then power down the analogue front end (`AFEC0` = RESET | PD | PD_BG | PD of every data lane).
4. A host transfer times out after 500 ms. If it times out while video is off, clear `STAT.ERR_CONT_LP1`, pulse `DISP0_CTRL.ENABLE`
   (on 30 ms, off 30 ms) to recover the lanes, and retry once.

## 2. Gamma on GEN5 and GEN6 D0 (piecewise-linear tables)

GEN5 and GEN6 D0 have a per-channel piecewise-linear (PWL) gamma table instead of GEN4's 256-entry LUT. GEN6 C0 has none in either
driver.

**Layout.** 16 points per component, 8 bytes per point. Components in order B, G, R, then A (A only on channel 2). Channel x's table
starts at 0x2000 + 0x400 x (GEN5) or 0x8800 + 0x200 x (D0); each component follows the previous one (16 * 8 = 0x80 bytes per
component).

| Word | Fields |
|---|---|
| 0 | X [31:20] (start of the segment on the input axis, left-justified), C [15:0] (output at X) |
| 1 | GRAD [11:0] (slope of the segment) |

Output = GRAD * (input - X) + C within the segment. Number formats depend on the channel width: in a 12-bit pipeline X uses [31:20],
C is unsigned 12.4 and GRAD unsigned 4.8; in an 8-bit pipeline X uses [31:24] and C is unsigned 8.8 (GRAD unchanged).

**Linear table** (no correction): point i = X i << 8, C i << 12, GRAD 1 << 8.

**From a DRM gamma LUT** of n entries (n a multiple of 16): step = n / 16; for point i take start = LUT[i * step] and end =
LUT[(i + 1) * step - 1], each reduced to 12 bits; if end < start use end = start (no negative slopes); point i = X i << 8, C start << 4,
GRAD ((end - start) << 4) / (step - 1).

**Enable.** GEN5: keep `DISPBKGNDx.GAMMA` (bit 29) set and load a table (linear when no LUT is set). D0: `DITHERGAMMA.GAMMA(x)` plus
`DISPx_CTRL1.CSC_EN`.

**GEN5 loading rule.** BCM2711 drops PWL writes while the channel is scanning, more at low pixel clocks, and drops all of them while the
channel waits in vertical blanking. Write each word and read it back (compare under the field mask: X|C for word 0, GRAD for word 1);
retry for up to 10 ms per word. Between tries: if `DISPSTATx.FULL` is set and `DISPSTATx.LINE` is at or below the park line (COB
allocation of the channel / hdisplay), sleep 50 to 100 us; otherwise wait a random 0 to 200 ns so that retries do not stay in step with
the scanout. If a table load fails, retry it from a work item on each of the next 10 vblanks, then give up with a warning. On D0 plain
writes are used.

**GEN5 hazard.** Clearing `DISPBKGNDx.GAMMA` while the channel runs can stall the channel; never clear it on a running channel.

## 3. Output colour matrices (CTM)

All three generations convert the DRM S31.32 sign-magnitude coefficient by taking the magnitude, shifting to the target number of
fractional bits, saturating to the largest positive value of the field, negating if the sign bit is set, and storing the two's
complement in the field width.

| Hardware | Coefficient format | Limit checked | Registers |
|---|---|---|---|
| GEN4 (mainline and downstream) | sign-magnitude S0.9 in 10 bits | \|c\| <= 1.0 | `OLEDCOEF0..2` + `OLEDOFFS.DISPFIFO` (main document section 11) |
| GEN5 (downstream) | two's complement, 10 bits, 9 fractional bits (range -1.0 .. +0.998) | \|c\| <= 1.0 | `SCALER5_OLEDCOEF2(x)` = R_TO_R m[0], R_TO_G m[3], R_TO_B m[6]; `COEF1(x)` = m[1], m[4], m[7]; `COEF0(x)` = m[2], m[5], m[8] (same fields as GEN4); then `SCALER5_OLEDOFFS(x)` = ENB (offsets 0) |
| GEN6 C0 (downstream) | two's complement, 25 bits, 22 fractional bits | | `CFC2_MA_LSHF(x)` = 0; `MA_COEFF(x, row, col)` = m[row * 3 + col] for col 0..2, column 3 = 0; `NL_CSC_CTRL(x)` = MA_EN; `DISPx_CTRL1.CSC_EN` = 1 |
| GEN6 D0 (downstream) | two's complement 16 bits, 13 fractional bits (S2.13) | \|c\| < 4 | per row: `MAT0` RY = m[row * 3], `MAT1` GU = m[row * 3 + 1], BV = m[row * 3 + 2], `CLAMP` HIGH 0xfff LOW 0; `CFG` = 0; `DITHERGAMMA.CSC(x)` and `CTRL1.CSC_EN` |

Mainline offers a matrix on GEN4 only, and on GEN5 writes the GEN4 layout (section 1). The downstream GEN4 code is the same as mainline.

Rules (downstream):

- GEN5: clearing `OLEDOFFS(x).ENB` while the channel runs can stall it. When the matrix is removed from a running channel, load the
  identity matrix and leave ENB set; clear ENB only while the channel is stopped (at the next modeset).
- D0: the hardware applies gamma before the matrix. A state with both a gamma LUT and a matrix is rejected, because DRM defines the
  matrix as applied first.
- C0: no gamma; the matrix alone sets `CSC_EN`.

## 4. Plane programming changes

### Scaling choice

In addition to the rules in section 10.4 of the main document:

1. A source rectangle that starts at a fractional pixel forces PPF (never NONE) on channel 0 on that axis.
2. A source smaller than one chroma sample (width < hsub or height < vsub in whole pixels) is rejected.
3. GEN4: a chroma PPF down-scale of exactly 1.5 is switched to TPZ (the PPF places chroma wrongly at that ratio).
4. A TPZ up-scale (possible after the rules above) for a YUV plane, or with a fractional start, becomes PPF.
5. A TPZ ratio above the SCALE field maximum is rejected.
6. A TPZ that still up-scales writes SCALE = 0x10001 and RECIP = 0xffff. Mainline always writes scale = src / dst and recip =
   0xffffffff / scale.

### PPF phase with chroma siting

Downstream computes the initial phase in luma pixels and converts it to the channel, honouring a chroma-siting plane property (default
horizontal 0, vertical 0x8000, 16.16 luma pixels; only applied on a subsampled axis):

1. sub_shift = 1 when the channel is subsampled by 2 on this axis, else 0. scale = src / dst (16.16 / integer); channel 0 rounds scale
   down to even.
2. offset = ((xy & ((0x10000 << sub_shift) - 1)) >> 10) - (siting >> 10) - 32, then shifted right by sub_shift (arithmetic).
3. offset += scale >> 11 (half a destination pixel's worth of source, in 1/64 pixels).
4. offset2 = (src - dst * scale) >> 10; phase = offset + (offset2 >> 1); clamp to at most 63; keep bits [6:0].
5. PPF word = NOINTERP bit 31 (nearest-neighbour filtering) | AGC bit 30 | SCALE | IPHASE.

Mainline's phase (main document section 10.4) omits steps 2's siting term and 3, so its first output pixel samples half a destination
pixel early when scaling; downstream follows the sampling rule output r samples (r + 1/2) * scale - 1/2.

### Source span

The number of source pixels fetched on an axis is ceil((start + size) / 65536) - floor(start / 65536) with start and size in 16.16
(downstream `vc4_src_span`). This replaces mainline's edge adjustment (main document section 9) and is used for POS2, the LBM size and
the UPM size. POS2's width is checked against its field maximum.

### Vertical decimation ("vdownsample")

For a vertical TPZ down-scale stronger than 3:1 the HVS can skip source lines:

1. vds = ((src_h / (crtc_h * 3)) >> 16) + 1 (src_h in 16.16).
2. Limit vds: linear buffers: max_pitch / pitch (max_pitch = 0xffff on GEN4/5, 0x1ffff on GEN6); SAND64/128/256: the tile-skip maximum
   (8); T-format and other layouts: 1. For multi-plane formats also limit to the chroma ratio (src_h[1] / crtc_h) >> 16. Then clamp to
   at least 1.
3. Reject the plane if any TPZ channel's src_h / vds / crtc_h still exceeds the TPZ SCALE field.
4. Program: linear: pitch words multiplied by vds; SAND on GEN4/5: `SCALER_TILE_SKIP_0` [18:16] of the pitch word = vds - 1; SAND on
   GEN6: `PTR2.LSKIP` = vds - 1; POS2 height = height / vds; the vertical TPZ uses src_h / vds as its source size.

### LBM sizes

Downstream changes both formulas (raspberrypi-linux `vc4_plane.c`):

- GEN4/GEN5: as mainline, but pix_per_line uses the source span above when the horizontal filter is not TPZ.
- GEN6: no halving. Per channel with vertical scaling:
  1. width = source span for the chroma channel of a horizontally subsampled format; crtc_w if that channel's horizontal filter is TPZ
     (TPZ runs before the vertical scaler and expands the line); otherwise min(source span, crtc_w).
  2. Double the width for YUV444/YVU444 (matching the doubled POS2 width).
  3. width = round_up(ceil(width / hsub), 4).
  4. words per component: 4 for vertical PPF, 2 for vertical TPZ.
  5. components: YUV 1 (luma) or 2 (chroma); RGB with vertical TPZ 4; RGB whose format has alpha and whose plane alpha is opaque 4;
     otherwise 3.
  6. lines = ceil(width * words * components / (128 / hsub)).
  7. Size = max over the two channels for YUV, channel 0 otherwise.

  Mainline's GEN6 formula (main document section 9) halves when exactly one channel scales, but its test never fires; downstream removed
  the halving altogether. No source says what the hardware itself requires beyond these formulas.
- LBM allocations are reference-counted handles shared between plane states, so an unchanged plane keeps its allocation.

### UPM for SAND buffers (GEN6)

Before the raster formula of the main document section 9, replace the stride: for SAND128 the stride is align(fb width, 96) * 4 / 3
for P030 and align(fb width, 128) for NV12/NV21. For YUV444/YVU444 double plane 0's stride.

### Other plane changes

- GEN6 P030 SAND start offset: downstream follows the BCM2712 rule that address bits [31:5] point to the 256-bit word holding the first
  pixel and bits [4:0] give the pixel 0..23 inside it: r = src_x % 96, x_off = (r / 24) * 32 + r % 24. Mainline uses the GEN4/GEN5
  rule (12 pixels per 128-bit word: (r / 12) * 16 + r % 12) on GEN6 as well. The two disagree; downstream's comment cites the
  specification.
- GEN6 three-plane YVU formats: swap the Cb and Cr pointers.
- GEN6 YUV444 at unity scale still needs channel 0 scaling enabled: program PPF with the nearest-neighbour flag.
- GEN6 rejects VC4_T_TILED and SAND64 (mainline also rejects them).
- Formats RGBX8888, RGBA8888, BGRX8888, BGRA8888 are accepted on all generations.
- `CTL2` alpha (D0): ALPHA_MASK FIXED also when the blend mode is "none"; ALPHA_PREMULT only when the format has alpha.
- Asynchronous flip: the new pointer includes the plane's source offset (x, y), and D0 uses the C0 path (UPPER_ADDR in PTR0, low bits in
  PTR1). This corrects the mainline defect described in section 10.6 of the main document.
- Properties: scaling filter (default or nearest neighbour, the latter selecting the nearest-neighbour kernel or NOINTERP), chroma
  siting.
- The TXP (writeback) CRTC gets 32 overlay planes of its own; the normal overlays are not offered to it.

### PPF filter kernel

Downstream replaces mainline's kernel with a Mitchell-Netravali (B = C = 1/3) kernel tabulated at the hardware's 8 key phases, and adds a
nearest-neighbour kernel. Words are in [Vc4Display.Tables.md](Vc4Display.Tables.md). Coefficient order: 32 coefficients indexed tap * 8 +
phase, with the taps ordered +2, +1, 0, -1 relative to the sample point; the hardware interpolates the 64 phases from the 8 key phases.
The 11 words pack coefficients 0..16 three per word in ascending order (9-bit two's complement at bits [8:0], [17:9], [26:18]; word 5
holds c15, c16 and 0), then words 6..10 hold (c19, c18, c17), (c22, c21, c20), (c25, c24, c23), (c28, c27, c26), (c31, c30, c29). Each
phase's four taps sum to 256.

## 5. HVS operation changes

- **End-of-frame interrupts, GEN4/GEN5.** Enable `DISPCTRL.DSPEIEOF(x)`: GEN4 bit 7 + 2 x, GEN5 bit 7 + 4 x. The status bit
  `DISPSTAT.EOF(x)` is bit 8 + 8 x, write 1 to clear.
- **End-of-frame interrupts, GEN6.** Request the `ch0-eof`..`ch2-eof` lines (inputs of `disp_intr`, acknowledged there, main document
  section 4); nothing is acknowledged in the HVS. In the handler set or clear `DISPx_CTRL1.BGENB` from the background need recorded by
  the last commit, so that a change of background fill takes effect at a frame boundary, and free stale display lists.
- **Freeing old display lists.** Instead of freeing at the flip-done interrupt, tag each retired allocation with a target = the
  channel's 6-bit frame counter + 1 at retirement; free it once the counter has passed the target (compare with modulo-64 serial-number
  arithmetic), checked at each EOF. If the channel is not running, free at once.
- **Core clock.** On BCM2711 the 500 MHz minimum core clock is requested only around a modeset; plane-only updates no longer raise it.
- **Stereo frame packing** uses the doubled frame size from the mode's HV timing for the channel size.
- **Muxing (GEN4).** `DSP3_MUX` is set to the channel assigned to PV1 (any FIFO may feed it). When the TXP is fed, PANIC2 is set to 0,
  otherwise 2.
- **Resume from system suspend.** Run the HVS hardware set-up again (main document section 7.2/7.3), rewrite both filter kernels into
  their existing display-list allocations, and reprogram the COB split. The HVS is assumed to lose its state.
- **Bind.** Like mainline, downstream does not clear `SCALER_DISPSTAT` at bind.

## 6. Encoder changes

- **HDMI, BCM2711 and BCM2712.** Both ports of both chips are marked "unsupported_int_odd_h_timings": for an interlaced mode the same
  rule as mainline's BCM2711 odd-timing check applies. A double-clocked (pixel-repeated) mode first has an odd front porch or odd sync
  width shortened by one pixel; then the mode is rejected if hdisplay, hsync_start, hsync_end or htotal is odd. Mainline applies the
  check only on BCM2711 (`unsupported_odd_h_timings`, progressive and interlaced) and not on BCM2712.
- **HDMI audio.** The CTS value is computed from the CRTC's actual pixel clock. At prepare the MAI is reset (`MAI_CTL` = RESET | FLUSH |
  DLATE | ERRORE | ERRORF), which also recovers from an underrun. Channel counts are restricted to even numbers.
- **HDMI hot-plug override.** A module parameter can force the connector state to connected.
- **VEC.** Extra modes, both at 13.5 MHz pixel
  clock: 720x240 progressive (h 720/734/798/858, v 240/243/246/262) and 720x288 progressive (h 720/740/804/864, v 288/290/293/312). The downstream header
  also lists the `VEC_CONFIG1`, `VEC_CONFIG2` and interrupt register fields.
