# Raspberry Pi RP1 display outputs (DPI, DSI, composite VEC) for BCM2712 boards

Companion to [Vc4Display.md](Vc4Display.md). On the Raspberry Pi 5, Pi 500 and CM5 the BCM2712 drives only HDMI0, HDMI1 and the
MOP/MOPLET writeback itself. The parallel RGB (DPI), the two MIPI DSI ports and the composite video output (VEC) are in the RP1 I/O
controller, a separate chip reached over PCIe. They do not use the HVS: each RP1 output is a self-contained scanout engine that reads one
framebuffer from memory by DMA (no planes, no scaling, no blending). An OS drives them as independent single-plane display pipes.

Sources (all read as data): raspberrypi/linux branch rpi-6.12.y at commit d606a0f4ae279a0daa09986537c0f4a9e0bec0b6, files
`drivers/gpu/drm/rp1/rp1-dpi/rp1_dpi.c`, `rp1_dpi_hw.c`, `rp1_dpi_cfg.c`, `rp1_dpi_pio.c`; `drivers/gpu/drm/rp1/rp1-dsi/rp1_dsi.c`,
`rp1_dsi_dma.c`, `rp1_dsi_dsi.c`; `drivers/gpu/drm/rp1/rp1-vec/rp1_vec.c`, `rp1_vec_hw.c`, `rp1_vec_cfg.c`, `vec_regs.h`;
`arch/arm64/boot/dts/broadcom/rp1.dtsi`; `include/dt-bindings/mfd/rp1.h`. Abbreviated below as "rp1-dpi", "rp1-dsi", "rp1-vec" and
"rp1.dtsi". Mainline Linux has none of these drivers. No RP1 datasheet chapter for these blocks is public; the RP1 peripherals datasheet
does not cover them.

## 1. Blocks, addresses, interrupts, clocks

Addresses are in RP1's own address space as `rp1.dtsi` gives them (high word 0xc0, then 0x40xxxxxx); the RP1 PCIe driver translates
them to the CPU through the RP1 BAR. Interrupt numbers are RP1 interrupt-controller inputs (`rp1.h`), all level-high.

| Block | Compatible | Register windows | Interrupt | Clocks |
|---|---|---|---|---|
| DSI0 | `raspberrypi,rp1dsi` | DMA 0xc0_40118000, DSI host 0xc0_4011c000, MIPI config 0xc0_40120000 (0x1000 each) | 47 (MIPI0) | `cfgclk` (MIPI0_CFG, 25 MHz), `dpiclk` (MIPI0_DPI), `byteclk` (MIPI0_DSI_BYTECLOCK), `refclk` (the crystal, 50 MHz), `pllsys` (PLL_SYS) |
| DSI1 | `raspberrypi,rp1dsi` | DMA 0xc0_40130000, DSI host 0xc0_40134000, MIPI config 0xc0_40138000 | 48 (MIPI1) | as DSI0 with the MIPI1 clocks |
| VEC | `raspberrypi,rp1vec` | VEC 0xc0_40144000, VIDEO_OUT config 0xc0_40140000 | 49 (VIDEO_OUT) | `vec` clock; the DT sets PLL_VIDEO_CORE to 1188 MHz and PLL_VIDEO_SEC and the VEC clock to 108 MHz |
| DPI | `raspberrypi,rp1dpi` | DPI 0xc0_40148000, VIDEO_OUT config 0xc0_40140000 (shared with VEC) | 49 (VIDEO_OUT, shared with VEC) | `dpiclk` (CLK_DPI), `plldiv` (PLL_VIDEO), `pllcore` (PLL_VIDEO_CORE) |

The DPI and the VEC share the VIDEO_OUT configuration block, the interrupt line and the video PLL. Only one of them can be used at a
time (the DT enables one or the other).

## 2. The scanout DMA engine ("DPI DMA")

The DPI block and the front of each DSI port (its "DMA" window) are the same scanout engine with the same register layout. The VEC
front end is a relative with its own field layout (section 5). It reads lines from memory, converts each pixel to a 30-bit internal RGB word
(10 bits per component), and emits them with DPI timing.

| Offset | Register | Fields |
|---|---|---|
| 0x00 | CONTROL | ARM 0 (start on the next address write), AUTO_REPEAT 1 (repeat the frame until stopped), ALIGN16 2, HIGH_WATER [11:3] (FIFO level in words), DEN_POL 12, HSYNC_POL 13, VSYNC_POL 14 (1 = active low), COLORM 15, SHUTDN 16, HBP_EN 17, HFP_EN 18, VBP_EN 19, VFP_EN 20, HSYNC_EN 21, VSYNC_EN 22, FORCE_IMMED 23, FORCE_DRAIN 24, FORCE_EMPTY 25 |
| 0x04 | IRQ_EN | DMA_READY 0 (a new address was taken: the vblank event), UNDERFLOW 1, FRAME_START 2, AFIFO_EMPTY 3 (the engine has drained after a stop), TE 4, ERROR 5, MATCH 6 (line match), MATCH_LINE [27:16] |
| 0x08 | IRQ_FLAGS | the same bits; write 1 to clear |
| 0x0c | QOS | DQOS [3:0], ULEV [7:4], UQOS [11:8], LLEV [15:12], LQOS [19:16]: the AXI QoS used normally, above the upper FIFO level and below the lower level |
| 0x10 | DMA_ADDR_L | bits 31:0 of the frame address; writing it starts the DMA, or queues a flip at the next frame start |
| 0x14 | DMA_STRIDE | bytes per line |
| 0x18 | VISIBLE_AREA | ROWSM1 [11:0] = active lines - 1, COLSM1 [27:16] = active pixels - 1 |
| 0x1c | SYNC_WIDTH | same layout: sync width - 1 |
| 0x20 | BACK_PORCH | same layout: back porch - 1, where this "back porch" includes the sync width (total - sync_start - 1) |
| 0x24 | FRONT_PORCH | same layout: front porch - 1 |
| 0x28 | SHIFT | input MSB positions IR [4:0], IG [9:5], IB [14:10]; output MSB positions OR [19:15], OG [24:20], OB [29:25] |
| 0x2c | IMASK | input masks R [9:0], G [19:10], B [29:20] (10 bits each, left-justified) |
| 0x30 | OMASK | output masks, same layout |
| 0x34 | RGBSZ | R [3:0], G [7:4], B [11:8]: component widths used to scale a narrow component up to 10 bits (0 = no scaling); BPP [17:16] = bytes per pixel - 1 |
| 0x38 | PANICS | UPPER count [15:0], LOWER count [31:16] (QoS panic counters, for diagnostics) |
| 0x3c | STATUS | the engine is busy while any of bits 0xF8F is set |
| 0x40 | DMA_ADDR_H | bits 63:32 of the frame address |

Input formats (the same codes in all three engines, the VEC with its own field positions): per component the MSB position in the memory word and the 10-bit mask.

| Format | Bytes/pixel (BPP field) | R MSB, mask | G MSB, mask | B MSB, mask | RGBSZ widths |
|---|---|---|---|---|---|
| XRGB8888, ARGB8888 | 4 (3) | 23, 0x3fc | 15, 0x3fc | 7, 0x3fc | 0 |
| XBGR8888, ABGR8888 | 4 (3) | 7, 0x3fc | 15, 0x3fc | 23, 0x3fc | 0 |
| RGB888 | 3 (2) | 23, 0x3fc | 15, 0x3fc | 7, 0x3fc | 0 |
| BGR888 | 3 (2) | 7, 0x3fc | 15, 0x3fc | 23, 0x3fc | 0 |
| RGB565 | 2 (1) | 15, 0x3e0 | 10, 0x3f0 | 4, 0x3e0 | R 5, G 6, B 5 |

Sequences (the same in rp1-dpi and rp1-dsi; the VEC follows the same pattern with its own registers, section 5):

1. **Set-up.** Write IMASK, OMASK, SHIFT, RGBSZ and QOS (DQOS 0, ULEV 0xb, UQOS 2, LLEV 8, LQOS 7), the
   four timing registers, IRQ_FLAGS = all ones, IRQ_EN = AFIFO_EMPTY | UNDERFLOW | DMA_READY (plus MATCH where field flipping is used),
   then CONTROL = ARM (only if STATUS shows idle) | AUTO_REPEAT | HIGH_WATER 448 | the polarity bits | each porch and sync enable whose
   interval is non-zero. Nothing is fetched yet.
2. **Start or flip.** Write DMA_STRIDE, then DMA_ADDR_H, then DMA_ADDR_L (base + offset of the framebuffer). The first address write
   after set-up starts scanout at once; later writes take effect at the next frame start, and DMA_READY reports that the address was
   taken. Signal the page-flip event from DMA_READY.
3. **Interrupt.** Read IRQ_FLAGS, write the same value back, then: UNDERFLOW (log PANICS), DMA_READY (vblank), AFIFO_EMPTY (stop has
   completed), MATCH (field flip, below).
4. **Stop.** Clear ARM and AUTO_REPEAT in CONTROL, wait up to 100 ms for AFIFO_EMPTY, then IRQ_EN = 0. Do not use FORCE_DRAIN or
   FORCE_EMPTY: the Raspberry Pi drivers found that the engine may then not restart.
5. **Changing the input format** requires a stop and a new set-up.

Differences in rp1-dsi (`rp1_dsi_dma.c`): the DSI front end always writes CONTROL with all six porch and sync enables set and all
three polarity bits (and COLORM, SHUTDN) clear, since the DSI host reads the internal DPI bus; it never permutes the input components
for a BGR bus; and IRQ_EN carries MATCH_LINE 4095 with MATCH itself disabled. The DPI driver writes MATCH_LINE 32 and sets MATCH only
for interlaced modes.

## 3. VIDEO_OUT configuration block (shared by DPI and VEC)

| Offset | Register | Fields |
|---|---|---|
| 0x00 | SEL | VDAC_MUX 0 (1 = the VEC drives the video DAC, 0 = the DPI), PAD_MUX 1 (1 = the VEC drives the GPIO pads, 0 = the DPI), PCLK_INV 4 (invert the pixel clock on the pads) |
| 0x04 | VDAC_CFG | DAC0GC [5:0], DAC1GC [11:6], DAC2GC [17:12] (gain codes), ENEXTREF 18, ENVBG 19 (bandgap), ENDAC [22:20], ENSC [25:23], ENCTR [28:26]; reset value 0x0003ffff |
| 0x08 | VDAC_STATUS | CABLEOUT [2:0], ENCTR3 4 |
| 0x0c | MEM_PD | DPI 0, VEC 1: power down that engine's memories |
| 0x10 | TEST_OVERRIDE | RGBVAL [29:0], VDAC 30, PAD 31: force the outputs to RGBVAL |
| 0x14 | INTR | raw interrupt: DPI 1, VEC 0 |
| 0x18 | INTE | enable, same bits |
| 0x1c | INTF | force, same bits |
| 0x20 | INTS | status after masking and forcing |
| 0x24 | BLOCK_ID | 0x564f4346 ("VOCF") |
| 0x28 | INSTANCE_ID | [3:0] |
| 0x2c..0x3c | RSTSEQ_AUTO, _PARALLEL, _CTRL, _TRIG, _DONE | reset sequencer; bits BUSADAPTER 0, DPI 1, VEC 2 (reset values AUTO 7, PARALLEL 6) |

Selecting the DPI: MEM_PD = VEC (keep the VEC memories off), TEST_OVERRIDE = VDAC (park the DAC), SEL = PCLK_INV if the panel samples on
the falling edge else 0, VDAC_CFG = 0, INTE = DPI. Selecting the VEC: MEM_PD = DPI, TEST_OVERRIDE = 0, SEL = VDAC_MUX | PAD_MUX,
VDAC_CFG = 0x0019ffff (one DAC channel, bandgap on, 1.28 V swing), INTE = VEC. Power-off: INTE = 0, VDAC_CFG = 0, MEM_PD = 3.

The engine's own IRQ_FLAGS register is the one to acknowledge; the VIDEO_OUT interrupt bits follow it.

## 4. DPI (parallel RGB)

**Clock.** The DPI driver owns the video PLL. For a pixel clock fpix (clamped to 1..200 MHz): fdiv = fpix doubled until it is at least
100 MHz; fvco = fdiv * 2 * ceil(500 MHz / fdiv). Set PLL_VIDEO_CORE to fvco, PLL_VIDEO (the primary divider output) to fdiv, and CLK_DPI
to fpix; this keeps the VCO in 1..1.33 GHz and the divider output in 100..200 MHz. Then configure VIDEO_OUT (section 3), enable the
clocks and the pin state, and run the engine set-up.

**Pins.** The bus is on GPIO 0..27 through the DT pin configuration; HSYNC is GPIO 1, VSYNC GPIO 2 and DE GPIO 3 in the layouts the
driver's interlace and composite-sync helpers assume (rp1-dpi `rp1_dpi_pio.c`).

**Output formats.** The internal bus is 30 bits; bits 21:20, 11:10 and 1:0 never reach the pads, which forces the following choices
(output MSB positions OR/OG/OB and output masks):

| Bus format | Output MSBs (R, G, B) | Output masks (R, G, B) | Notes |
|---|---|---|---|
| RGB565_1X16, framebuffer RGB565 | 19, 9, 0 with input MSBs 15, 7, 0 | 0x3fc, 0x3fc, 0 | input masks 0x3fc, 0x3fc, 0; RGBSZ widths 0: the 16 bits pass straight through |
| RGB565_1X16, other framebuffers | 19, 14, 6 | 0x3e0, 0x39c, 0x3e0 | input masks ANDed with 0x3e0, 0x380, 0x3e0, RGBSZ G = 5: green is effectively 3 bits (RGB535) |
| RGB666_1X18, BGR666_1X18 | 23, 15, 7 | 0x330, 0x3c0, 0x3c0 | input masks 0x3c0 each, RGBSZ R = 2: effectively RGB444 |
| RGB888_1X24, BGR888_1X24, RGB101010_1X30 | 29, 19, 9 | 0x3fc each | full 8 bits per component |
| RGB565_1X24_CPADHI | 26, 17, 6 | 0x3e0, 0x3f0, 0x3e0 | the legacy Raspberry Pi "mode 3" padding |
| RGB666_1X24_CPADHI, BGR666_1X24_CPADHI, other padded modes | 27, 17, 7 | 0x3f0 each | |

BGR bus formats are handled by permuting the input component codes, so that red always leaves on the highest-numbered pins. The
default bus format, when the panel gives none, is RGB666_1X18.

**Polarity.** HSYNC_POL and VSYNC_POL are 1 for negative sync; DEN_POL is 1 when the panel wants DE active low.

**Interlaced modes (experimental in the source).** The DPI has no interlace support. The driver runs it progressive at field rate:
VISIBLE_AREA rows = vdisplay / 2; vtot0 = vtotal / 2 (vtotal is odd); vfp0 = (vsync_start - vdisplay - 2) / 2 if that front porch is
at least 4 lines, else 1; vbp = vtot0 - vact - vfp0; SYNC_WIDTH rows = vtot0 - 2; BACK_PORCH rows = vbp - 1; FRONT_PORCH rows = vfp0 - 1.
IRQ_EN adds MATCH with MATCH_LINE 32. On each MATCH interrupt toggle the field: FRONT_PORCH rows = vfp0 - 1 + field (one line longer
for the lower field) and rewrite DMA_ADDR_H/L with the frame address plus one stride for the lower field; DMA_STRIDE is twice the
framebuffer pitch. The VSYNC pin is then wrong, so correct VSYNC (or composite sync) must be regenerated outside the engine; the
Raspberry Pi driver uses an RP1 PIO program that watches HSYNC (GPIO 1) and DE (GPIO 3).

## 5. VEC (composite video)

The RP1 VEC is a different design from the BCM283x/BCM2711 VEC in [Vc4Display.md](Vc4Display.md) section 12.13. A front end (system
clock domain) reads the framebuffer and converts it to YUV; a back end (the 108 MHz VDAC clock domain) upsamples by an integer rate,
adds sync, burst and pedestal and drives the DAC. Register map:

| Offset | Register | Fields |
|---|---|---|
| 0x00 | CONTROL | START_ARM 0, AUTO_REPEAT 1, BARS 2 (test bars) |
| 0x04 | IRQ_ENABLES | DMA 0 (address taken: vblank), UNDERFLOW 1, FRAME 2, DONE 3 (stopped and drained), ERROR 4, MATCH 5, MATCH_ROW [25:16] |
| 0x08 | IRQ_FLAGS | the same bits; write 1 to clear |
| 0x0c | QOS | DQOS [3:0], LLEV [7:4], LQOS [11:8], ULEV [15:12], UQOS [19:16] (different from the DPI order) |
| 0x10 | DMA_ADDR_L | bits 31:0 of the address |
| 0x14 | DMA_STRIDE | bytes per line |
| 0x18 | DMA_AREA | ROWS_PER_FIELD_MINUS1 [9:0], COLS_MINUS1 [25:16] |
| 0x1c | YUV_SCALING | S10_SCALE_V [9:0], S10_SCALE_U [19:10], U10_SCALE_Y [29:20] |
| 0x20 | BACK_PORCH | VBP_MINUS1 [9:0], HBP_MINUS1 [25:16] (padding in source pixels and lines) |
| 0x24 | FRONT_PORCH | VFP_MINUS1 [9:0], HFP_MINUS1 [25:16] |
| 0x28 | SHIFT | SHIFT_B [4:0], SHIFT_G [9:5], SHIFT_R [14:10] (input MSB positions) |
| 0x2c | IMASK | MASK_B [9:0], MASK_G [19:10], MASK_R [29:20] |
| 0x30 | MODE | FIRST_FIELD_ODD 0, FIELDS_PER_FRAME_MINUS1 1, HBP_EN 2, HFP_EN 3, VBP_EN 4, VFP_EN 5, ALIGN16 16, HIGH_WATER [24:17] |
| 0x34 | RGBSZ | SCALE_B [3:0], SCALE_G [7:4], SCALE_R [11:8], BYTES_PER_PIXEL_MINUS1 [17:16] |
| 0x38 | PANICS | LCOUNT [15:0], UCOUNT [31:16] |
| 0x3c | STATUS | bit 0 = pipeline busy; VERSION [31:24] |
| 0x40 | DMA_ADDR_H | bits 63:32 of the address |
| 0x44 | BURST_ADDR_L | |
| 0x48 | APB_TIMEOUT | TIMEOUT [9:0], SLVERR_EN 16 |
| 0x80 | DAC_80 | U14_DE_END [13:0], U14_DE_BGN [29:16]: active video window in 108 MHz clocks |
| 0x84 | DAC_84 | U13_ACTIVE_FALL [12:0], U13_ACTIVE_RISE [28:16] |
| 0x88 | DAC_88 | U13_HORZ_SYNC [12:0], U13_HALF_LINE_PERIOD [28:16] |
| 0x8c | DAC_8C | U13_BURST_FALL [12:0], U13_BURST_RISE [28:16] |
| 0x90 | DAC_90 | U14_VERT_SYNC [13:0], U13_VERT_EQ [28:16] |
| 0x94 | DAC_94 | U10_PRE_EQ_END [9:0], U10_PRE_EQ_BGN [25:16] |
| 0x98 | DAC_98 | U10_FIELD_SYNC_END [9:0], U10_FIELD_SYNC_BGN [25:16] |
| 0x9c | DAC_9C | U10_POST_EQ_END [9:0], U10_POST_EQ_BGN [25:16] |
| 0xa0..0xac | DAC_A0..AC | burst line window of fields 1..4: U10_FLDn_BURST_END [9:0], _BGN [25:16] |
| 0xb0 | DAC_B0 | U10_FLD24_FULL_LINE_END [9:0], _BGN [25:16] |
| 0xb4 | DAC_B4 | U10_FLD13_FULL_LINE_END [9:0], _BGN [25:16] |
| 0xb8 | DAC_B8 | U10_TOP_HALF_LINE [9:0], U10_BOT_HALF_LINE [25:16] |
| 0xbc | DAC_BC | U11_HALF_LINES_PER_FIELD [10:0], S11_PEDESTAL [26:16] |
| 0xc0 | DAC_C0 | DWC_TEST [9:0], DWC_MUX_0/1/2 [11:10]/[13:12]/[15:14], DWC_CABLE_CABLEOUT [18:16], DWC_CABLE_ENCTR3 19 (not wired in RP1; written 0) |
| 0xc4 | DAC_C4 | DAC gain and enable fields as VDAC_CFG (not wired in RP1; written 0x007bffff) |
| 0xc8 | DAC_C8 | U16_SCALE_LUMA [15:0], U16_SCALE_SYNC [31:16] |
| 0xcc | DAC_CC | S16_SCALE_CHROMA [15:0], S16_SCALE_BURST [31:16] |
| 0xd0 | DAC_D0 | S16_OFFSET_CHRO [15:0], S16_OFFSET_LUMA [31:16] (written 0x02000000) |
| 0xd4, 0xd8 | DAC_D4, DAC_D8 | NCO_FREQ, low and high 32 bits: subcarrier frequency * 2^64 / 108 MHz |
| 0xdc..0xe8 | DAC_DC..E8 | 7-tap symmetric FIR: luma coefficient [15:0] and chroma [31:16] of taps 0/6, 1/5, 2/4 and 3; written 0x00000000, 0x0be20200, 0x20f0f800, 0x265c7f00 |
| 0xec | DAC_EC | PAL_EN 0, FIELDS_PER_FRAME_MINUS1 1, INTERP_SHIFT_MINUS1 [5:2], INTERP_RATE_MINUS1 [9:6], U4_SEQ_MASK [13:10], U2_FLD_MASK [15:14], SEQ_EN 16, VERT_FULL_NOT_HALF 17, FIR_RMINUS1 [19:18], SLOW_CLOCK 20 |

**Mode choice.** The driver supports only these TV systems, chosen from the DRM mode: vtotal 405 or 819 selects System A or E
(interlaced only); otherwise a mode whose vtotal (halved when 500 or more) is at least 272 lines is 625-line PAL; a 525-line mode is
PAL-M when the TV-standard property is PAL or PAL-M, else NTSC. A progressive mode with vtotal of 500 or more is a "fake 31 kHz" mode:
the engine shows alternate lines of the framebuffer on alternate fields. The base timing table (values at 108 MHz, generated from
rp1-vec `rp1_vec_hw.c`) is in section 9.

**Set-up** (rp1-vec `rp1vec_hw_setup`):

1. IMASK, SHIFT and RGBSZ from the input format table (section 2).
2. rate = 16 if the pixel clock (halved for fake 31 kHz modes) is below 108 MHz / 16, else max(4, (108000 + 256) / clock_kHz).
   wmax = min((de_end - de_bgn) / rate, 1020); w = min(hdisplay, wmax); h = vdisplay (halved for interlaced or fake modes), capped at
   max_rows_per_field. Horizontal padding centres the picture: ref_mid = (de_bgn + de_end) / rate + 4 (FIR delay); user_mid = (2 *
   (htotal - hsync_start) + w) * 2 * (the half-line period, upper half of DAC_88) / (rate * htotal); hpad_r = clamp((wmax - w + ref_mid
   - user_mid) / 2, 0, wmax - w). vpad_b = clamp((vsync_start - ref_vfp) >> interlace - h, 0, max_rows - h).
3. APB_TIMEOUT = 0x38. QOS: DQOS 0, ULEV 8, UQOS 2, LLEV 4, LQOS 7. DMA_AREA = (w - 1, h - 1).
4. YUV_SCALING: each of scale_y, scale_u, scale_v from the mode table multiplied by the CIC gain correction for the rate (Q12 table in
   section 9), rounded: (scale * corr + 2048) >> 12.
5. BACK_PORCH = (wmax - w - hpad_r - 1, max_rows - h - vpad_b - 1); FRONT_PORCH = (hpad_r - 1, vpad_b - 1); MODE = HIGH_WATER 0xe0,
   ALIGN16 when both w and hdisplay are multiples of 16, and each porch enable whose padding is non-zero.
6. Back end: DAC_80 = (de_bgn, de_bgn + wmax * rate); 0x84..0xb8 from the mode table; DAC_C0 = 0; DAC_C4 = 0x007bffff; DAC_BC =
   (half_lines_per_field, plus 2 when it is 524 and the mode has 263 lines per field; pedestal); DAC_C8 = (scale_luma, scale_sync);
   DAC_CC = scale_burst_chroma, or 0 for SECAM and the vintage systems (no colour); DAC_D0 = 0x02000000.
7. Subcarrier: NTSC-4.43 or PAL60 on a 525-line mode: NCO = 0x0a8262b2_cc48c1d1 (4433618.75 Hz) and SEQ_EN cleared; PAL-N on a 625-line
   mode: NCO = 0x087da511_9ce075f7 (3582056.25 Hz); NTSC-J: pedestal 0x00a and scale_luma 0x9400; otherwise the table value.
8. DAC_EC = misc from the table | the rate/shift pair for the rate (section 9); FIR words at 0xdc..0xe8.
9. IRQ_FLAGS = all ones; IRQ_ENABLES = DONE | DMA | (MATCH with MATCH_ROW 32 for interlaced modes); CONTROL = START_ARM (only if
   STATUS bit 0 is clear) | AUTO_REPEAT.

**Fields.** The driver never uses the engine's native interlace (FIELDS_PER_FRAME_MINUS1), which can only change buffers once per frame.
It sends single fields: for interlaced and fake 31 kHz modes DMA_STRIDE = 2 * pitch and the address is advanced by one pitch for the
lower field (fake modes always show the odd lines). Interlaced modes flip the field from the MATCH interrupt: toggle the field flag and
rewrite DMA_ADDR_H/L with base, or base + pitch for the lower field. The first field is the odd one where the table says so.

**Pixel clock and mode limits** (rp1-vec `rp1vec_mode_valid`). The VEC clock itself stays at 108 MHz and the front end is upsampled
by the integer rate of step 2, so the mode's pixel clock need not divide 108 MHz exactly. The driver accepts a mode when its pixel
clock (halved for the fake 31 kHz modes) is 6.75..21.6 MHz and, counting both fields (a plain progressive mode doubled), either:
total lines 524..526, at most 486 active lines, htotal * lines between 32 and 34 times the pixel clock in kHz (about 60 Hz) and an
active line of at most 54 us; or, with htotal * lines between 39 and 41 times the pixel clock in kHz (about 50 Hz), total lines
624..626 with at most 576 active and at most 54 us active; 405 lines with at most 380 active and at most 81.6 us; or 819 lines with
at most 738 active and at most 40 us.

**Stop.** CONTROL = 0, wait up to 100 ms for DONE, IRQ_ENABLES = 0.

## 6. DSI

Each RP1 DSI port is a Synopsys DesignWare MIPI DSI host controller fed by a DPI DMA engine (section 2) through an internal DPI bus, with
a Synopsys D-PHY, and a small MIPI configuration block.

### MIPI configuration block

| Offset | Register | Use |
|---|---|---|
| 0x00 | CLK2FC | |
| 0x04 | CFG | 0 selects DSI (rather than CSI-2) |
| 0x08 | TE | |
| 0x10 | DPHY_MONITOR | |
| 0x14..0x24 | DPHY_CTRL_0..4 | |
| 0x28, 0x2c, 0x30, 0x34 | INTR, INTE, INTF, INTS | bit 1 = the DSI DMA engine |
| 0x38, 0x3c | BLOCK_ID, INSTANCE_ID | |
| 0x40..0x50 | RSTSEQ_AUTO, _PARALLEL, _CTRL, _TRIG, _DONE | |
| 0x54 | DFTSS | |

At probe: CFG = 0, INTE = DSI DMA. The DMA engine's IRQ_FLAGS is what the handler acknowledges.

### DSI host registers used (offsets in the host window)

| Offset | Register | Offset | Register |
|---|---|---|---|
| 0x000 | VERSION | 0x064 | EDPI_CMD_SIZE |
| 0x004 | PWR_UP (bit 0) | 0x068 | CMD_MODE_CFG |
| 0x008 | CLKMGR_CFG (timeout clock divider from bit 8, escape clock divider from bit 0) | 0x06c | GEN_HDR |
| 0x00c | DPI_VCID | 0x070 | GEN_PLD_DATA |
| 0x010 | DPI_COLOR_CODING | 0x074 | CMD_PKT_STATUS |
| 0x014 | DPI_CFG_POL | 0x078 | TO_CNT_CFG (HS timeout from bit 16, LP receive timeout from bit 0) |
| 0x018 | DPI_LP_CMD_TIM (outvact from bit 16) | 0x07c..0x08c | HS_RD, LP_RD, HS_WR, LP_WR, BTA timeouts |
| 0x01c..0x028 | DBI_VCID, DBI_CFG, DBI_PARTITIONING_EN, DBI_CMDSIZE | 0x090 | SDF_3D |
| 0x02c | PCKHDL_CFG (EOTP_TX_EN 0, BTA_EN 2) | 0x094 | LPCLK_CTRL (bit 0 HS clock request, bit 1 automatic clock-lane stop) |
| 0x030 | GEN_VCID | 0x098 | PHY_TMR_LPCLK_CFG (LP to HS from bit 0, HS to LP from bit 16) |
| 0x034 | MODE_CFG (0 video, 1 command) | 0x09c | PHY_TMR_CFG (same layout, data lanes) |
| 0x038 | VID_MODE_CFG (mode [1:0]: 0 sync pulses, 1 sync events, 2 burst; LP_VSA_EN 8, LP_VBP_EN 9, LP_VFP_EN 10, LP_VACT_EN 11, LP_HBP_EN 12, LP_HFP_EN 13, FRAME_BTA_ACK_EN 14, LP_CMD_EN 15) | 0x0a0 | PHYRSTZ (SHUTDOWNZ 0, RSTZ 1, ENABLECLK 2, FORCEPLL 3) |
| 0x03c | VID_PKT_SIZE | 0x0a4 | PHY_IF_CFG (lanes - 1) |
| 0x040 | VID_NUM_CHUNKS | 0x0a8, 0x0ac | PHY_ULPS_CTRL, PHY_TX_TRIGGERS |
| 0x044 | VID_NULL_SIZE | 0x0b0 | PHY_STATUS (bits below) |
| 0x048 | VID_HSA_TIME | 0x0b4 | PHY_TST_CTRL0 (TESTCLR 0, TESTCLK 1) |
| 0x04c | VID_HBP_TIME | 0x0b8 | PHY_TST_CTRL1 (TESTDIN [7:0], TESTDOUT [15:8], TESTEN 16) |
| 0x050 | VID_HLINE_TIME | 0x0bc, 0x0c0 | INT_ST0, INT_ST1 |
| 0x054 | VID_VSA_LINES | 0x0c4, 0x0c8 | INT_MASK0_CFG, INT_MASK1_CFG |
| 0x058 | VID_VBP_LINES | 0x0cc | PHY_CAL |
| 0x05c | VID_VFP_LINES | 0x0d8, 0x0dc | INT_FORCE0, INT_FORCE1 |
| 0x060 | VID_VACTIVE_LINES | 0x0e0..0x0f4 | AUTO_ULPS_MODE, _ENTRY_DELAY, _WAKEUP_TIME, EDPI_ADV_FEATURES, DSC_PARAMETER, PHY_TMR_RD_CFG |

0x100 is VID_SHADOW_CTRL, 0x104/0x108 HEXP_NPKT_CLR/SIZE, and 0x10c..0x190 hold read-only "active" copies of the video registers.

PHY_STATUS bits the driver waits on: bit 0 PLL locked; bit 4 data lane 0 in stop state; bit 7 lane 1, bit 9 lane 2, bit 11 lane 3.
CMD_PKT_STATUS: the generic command and payload write FIFOs are both empty when bits [3:0] read 0b0101; bit 4 = read payload FIFO
empty, bit 6 = read in progress.

### D-PHY test interface

A PHY register is written by a test transaction: PHY_TST_CTRL1 = code | TESTEN; PHY_TST_CTRL0 = 0 (TESTCLK low latches the code);
PHY_TST_CTRL1 = data; PHY_TST_CTRL0 = TESTCLK (rising edge writes the data). Codes used:

| Code | Use |
|---|---|
| 0x10 | PLL bias (VCO range [5:3], bit 7 use the programmed range) |
| 0x11, 0x12 | PLL charge pump, loop filter |
| 0x17 | PLL input divider: N - 1 |
| 0x18 | PLL loop divider: written twice, first 0x80 \| ((M - 1) >> 5), then (M - 1) & 0x1f |
| 0x19 | PLL divider control: 0x30 = take M and N from the registers |
| 0x35, 0x45, 0x55, 0x85, 0x95 | P/N swap of the clock lane and data lanes 0..3 (1 = swapped) |
| 0x44 | HS RX control of lane 0: hsfreqrange << 1 |

PLL: fvco = M / N * refclk (50 MHz crystal); N in 1..100 with refclk / N in 5..40 MHz; M even, 2..300 (the D-PHY limits the driver
quotes). fvco is the lane bit rate. The driver searches N from 1 + refclk / 40 MHz while refclk / N stays at least 5 MHz and N < 100,
takes for each N the nearest even M below 300, keeps the pair with the smallest error (stopping at an exact match) and rejects a
result 1/64 or more off.

### Enable sequence (rp1-dsi)

1. Lane bit rate: byte_clock = bpp * min(pixel clock kHz, 200000) * 125 / lanes (Hz), clamped to 10..187.5 MHz; the lane rate is 8 *
   byte_clock.
2. PHY_IF_CFG = lanes - 1; DPI_CFG_POL = 0; GEN_VCID = virtual channel; DPI_COLOR_CODING: RGB565 0x000, RGB666 packed 0x003, RGB666
   loosely packed 0x104, RGB888 0x005.
3. VID_MODE_CFG = LP_HFP | LP_HBP | LP_VACT | LP_VFP | LP_VBP | LP_VSA, plus LP_CMD when the panel wants commands in LP; mode 2 (burst)
   when the panel asks for burst; else mode 1 (sync events) unless it asks for sync pulses (mode 0), in which case LP_HBP is cleared when
   8 * lanes > bpp. Do not set the burst and sync-event codes together: on this host that selects sync pulses.
4. CMD_MODE_CFG = 0x010f7f00 (all command types in LP) when the panel wants LP commands, else 0. PCKHDL_CFG = BTA_EN, plus EOTP_TX_EN
   unless the panel forbids EoT packets. MODE_CFG = 1 (command mode).
5. Timeouts: TO_CNT_CFG = ((bpp * htotal * vdisplay) / (7 * 0x50 * lanes), or 0 if above 0xffff) << 16 | 0x40; BTA_TO_CNT = 0xd00;
   escape divider = max(2, 1 + byte_clock / 20 MHz); CLKMGR_CFG = 0x50 << 8 | divider.
6. Video timing in byte clocks: VID_PKT_SIZE = hdisplay; NUM_CHUNKS = NULL_SIZE = 0; HSA = bpp * hsync / (8 * lanes); HBP = bpp *
   (htotal - hsync_end) / (8 * lanes); HLINE = bpp * htotal / (8 * lanes); VSA, VBP, VFP, VACTIVE in lines.
7. PHY: PHYRSTZ = 0; TST_CTRL0 = TESTCLK; TST_CTRL1 = 0; TST_CTRL0 = TESTCLK | TESTCLR; wait 1 us; TST_CTRL0 = TESTCLK; wait 1 us. PLL
   (codes 0x44 with the hsfreqrange for the lane rate, 0x19, 0x17, 0x18 twice), lane swaps; PHYRSTZ = SHUTDOWNZ; then SHUTDOWNZ | RSTZ.
8. PHY_TMR_LPCLK_CFG and PHY_TMR_CFG from the hsfreqrange table (section 9). DPI_LP_CMD_TIM: cmd = htotal (minus the sync width for sync
   pulses); cmd = (bpp * cmd - 64) / (8 * lanes) - data HS-to-LP - data LP-to-HS; cmd = cmd / escape divider - 24; outvact = max(0, cmd
   >> 4); write outvact << 16.
9. Poll PHY_STATUS bit 0 (PLL lock), 10..50 us apart, up to 16384 times. LPCLK_CTRL = 3 for a non-continuous clock, else 1;
   PHY_TST_CTRL0 = TESTCLK; PWR_UP = 1.
10. Start the DPI clock: if bpp >= 8 * lanes, parent it on the DSI byte clock (an exact ratio); otherwise on PLL_SYS; rate = 4 * lanes *
    byte_clock / (bpp / 2). Wait for all used lanes to reach stop state (PHY_STATUS bits 4, 7, 9, 11), up to 1024 polls.
11. Panel commands may now be sent (command mode). To start video: MODE_CFG = 0, then the DMA engine set-up and first address (section 2),
    with the DSI pixel format as the DPI output format: RGB565 output MSBs 15, 10, 4 masks 0x3e0, 0x3f0, 0x3e0; RGB666 packed 17, 11, 5
    masks 0x3f0; RGB666 21, 13, 5 masks 0x3f0; RGB888 23, 15, 7 masks 0x3fc. RGBSZ keeps the input widths only for RGB888 output.

Disable: stop the DMA engine, MODE_CFG = 1; after the panel is off, MODE_CFG = 1, LPCLK_CTRL = 2, PWR_UP = 0, PHYRSTZ = 0, stop the DPI
clock.

### Commands

Send: wait (100..150 us steps, 256 tries) for CMD_PKT_STATUS[3:0] = 0b0101; set or clear VID_MODE_CFG.LP_CMD_EN and write CMD_MODE_CFG
= (0x010f7f00 for LP) | (bit 1 when an acknowledge is wanted); write the payload to GEN_PLD_DATA in little-endian 32-bit words, then
the 32-bit packet header to GEN_HDR; wait for both FIFOs empty again. Receive: wait until CMD_PKT_STATUS bits 6 and 4 are both clear,
then read GEN_PLD_DATA words while bit 4 (read FIFO empty) stays clear.

## 7. Clocks (RP1 clock generator)

Source: raspberrypi/linux rpi-6.12.y `drivers/clk/clk-rp1.c` at the same commit ("rp1-clk"), and the `rp1_clocks` node of `rp1.dtsi`.
Mainline Linux 7.4 has the same clock driver (`drivers/clk/clk-rp1.c`) with the same offsets and fields for the registers below.
The clock generator is at RP1 address 0xc0_40018000 (window 0x10038 bytes); offsets below are from that base. The crystal (xosc) is
50 MHz. The DPI and VEC drivers own the video PLL; the DT fixes PLL_SYS_CORE at 1 GHz, PLL_SYS at 200 MHz and PLL_SYS_PRI_PH at 100 MHz.

PLLs (`PLL_VIDEO` block at 0x10000; `PLL_SYS` at 0x08000 has the same layout):

| Offset | Register | Fields |
|---|---|---|
| +0x00 | CS | REFDIV from bit 0 (width not given; the driver always ORs in 1), LOCK bit 31 (the driver polls it) |
| +0x04 | PWR | PD 0, DACPD 1, DSMPD 2 (set when the fraction is 0), POSTDIVPD 3, 4PHASEPD 4, VCOPD 5 |
| +0x08 | FBDIV_INT | integer feedback divider |
| +0x0c | FBDIV_FRAC | 24-bit fractional feedback divider |
| +0x10 | PRIM | primary output divider: DIV1 [18:16], DIV2 [14:12] (each 1..7, output = VCO / (DIV1 * DIV2)); phase output enable bit 4, phase [1:0] |
| +0x14 | SEC | secondary output divider: DIV [12:8] (8..19; other codes act as 19), RST bit 16 (hold the divider in reset), IMPL bit 31 (read-only, set when the output exists) |

VCO (PLL core) programming: fvco = xosc * (FBDIV_INT + FBDIV_FRAC / 2^24). To set a rate: write FBDIV_INT = FBDIV_FRAC = 0; compute the
32.32 ratio fvco / xosc rounded to nearest, add 2^7 and take the integer part and the top 24 fraction bits; write PWR = 0 if the
fraction is non-zero else DSMPD, then FBDIV_INT and FBDIV_FRAC; set CS bit 0 (REFDIV = 1). The reference must be at most fvco / 16. To
power up from an unlocked state: PWR = 0x3f, FBDIV_INT = 20, FBDIV_FRAC = 0, CS = 1 (reset to a known state), then PWR = 0 or DSMPD as
above and poll CS.LOCK for up to 100 ms. The driver's power-off writes PWR = 0, which by the bit names powers the PLL up rather than down; a driver that keeps the PLL running needs no power-off (unverified which is intended).

Primary divider: the driver searches DIV1 = 1..7 and DIV2 = 1..DIV1 for the pair whose rounded VCO / (DIV1 * DIV2) is nearest the
target, stopping at an exact match, and rewrites only those two fields of PRIM. Secondary divider: DIV = clamp(ceil(fvco / rate), 8,
19); write it with RST set, then clear RST (the driver notes that about ten VCO cycles should pass in between). The VEC set-up uses
PLL_VIDEO_CORE 1188 MHz and PLL_VIDEO_SEC 108 MHz (DIV 11).

Clock channels (`CTRL`, `DIV_INT`, optional `DIV_FRAC`, `SEL`):

| Clock | CTRL | DIV_INT | DIV_FRAC | SEL | Sources (AUXSRC value) | Limit |
|---|---|---|---|---|---|---|
| CLK_VEC | 0x4000 | 0x4004 | - | 0x400c | 0 PLL_SYS_PRI_PH, 1 PLL_VIDEO_SEC, 2 PLL_VIDEO, 3..7 GP clock sources 0..4 | 108 MHz |
| CLK_DPI | 0x4010 | 0x4014 | - | 0x401c | 0 PLL_SYS, 1 PLL_VIDEO_SEC, 2 PLL_VIDEO, 3..7 GP sources 0..4 | 200 MHz |
| CLK_MIPI0_DPI | 0x4020 | 0x4024 | 0x4028 | 0x402c | 0 PLL_SYS, 1 PLL_VIDEO_SEC, 2 PLL_VIDEO, 3 MIPI0 DSI byte clock, 4..7 GP sources 0..3 | 200 MHz |
| CLK_MIPI1_DPI | 0x4030 | 0x4034 | 0x4038 | 0x403c | as MIPI0, with the MIPI1 DSI byte clock at 3 | 200 MHz |
| CLK_MIPI0_CFG | 0x0c4 | 0x0c8 | - | 0x0d0 | 0 xosc | 50 MHz (the DT sets 25 MHz) |
| CLK_MIPI1_CFG | 0x0d4 | 0x0d8 | - | 0x0e0 | 0 xosc | (the DT sets 25 MHz) |

CTRL fields: ENABLE bit 11, AUXSRC [9:5] (the source of the table), SRC from bit 0 (none of these clocks has a standard source to
choose, so only AUXSRC is written). SEL is one-hot and shows the selected source (the driver only reads it; 0 means the clock has not switched yet). Divider: rate = parent * 65536 /
(DIV_INT * 65536 + DIV_FRAC >> 16), with DIV_INT 0 meaning 65536; DIV_INT is 8 bits for these clocks and DIV_FRAC holds the 16-bit
fraction in its top half. Choose div = round(parent * 65536 / rate) (or round(parent / rate) * 65536 without a fraction register),
clamped to 1.0..255.0. Enable by setting CTRL.ENABLE, disable by clearing it. The DSI byte clocks are generated by the D-PHY and only
declared to the clock driver.

## 8. Open gaps for RP1

- No register documentation exists beyond the driver headers. Fields the drivers never use (DPI COLORM, SHUTDN, TE, FORCE_IMMED, VEC
  BURST_ADDR_L, most of the MIPI configuration block, PHY codes 0x10..0x12) have names only; their effect is unknown. Settling them
  needs experiments on a Pi 5 (for example toggling COLORM and SHUTDN with a known test pattern and observing the DPI pins).
- The DSI host and D-PHY are Synopsys DesignWare designs whose databooks are not public: field widths of the timing registers
  (PHY_TMR_CFG, DPI_LP_CMD_TIM, CLKMGR_CFG, TO_CNT_CFG) are known only from the shifts the driver uses.
- The RP1 clock generator's other clocks, its frequency counter and the ARM-side register fields beyond those in section 7 are not
  described; a display driver does not need them. The PLL lock time is not documented (the clock driver polls up to 100 ms).
- DPI interlace and composite sync need RP1 PIO programs; the PIO block is not described here.

All of these except the PIO are hardware internals that a display driver does not need: the drivers work without them. The PIO
programs (rp1-dpi `rp1_dpi_pio.c`) are needed only for interlaced or composite-sync DPI output, which the source itself marks
experimental; progressive DPI, DSI and the VEC need no PIO. The one RP1 behaviour that
would need a hardware run, the PLL power-off value of section 7, does not affect a driver that leaves the PLL running.

## 9. Generated tables

Generated by a script from rp1-dsi `rp1_dsi_dsi.c` and rp1-vec `rp1_vec_hw.c`.

### D-PHY hsfreqrange and LP/HS transition times (byte clocks) by lane rate

Use the first row whose maximum is at least the lane rate; above 1500 Mbit/s the last row. The driver reports an error below 80 or
above 1500 Mbit/s.

| max lane rate (Mbit/s) | hsfreqrange | clk LP to HS | clk HS to LP | data LP to HS | data HS to LP |
|---|---|---|---|---|---|
| 89 | 0x00 | 32 | 20 | 26 | 13 |
| 99 | 0x10 | 35 | 23 | 28 | 14 |
| 109 | 0x20 | 32 | 22 | 26 | 13 |
| 129 | 0x01 | 31 | 20 | 27 | 13 |
| 139 | 0x11 | 33 | 22 | 26 | 14 |
| 149 | 0x21 | 33 | 21 | 26 | 14 |
| 169 | 0x02 | 32 | 20 | 27 | 13 |
| 179 | 0x12 | 36 | 23 | 30 | 15 |
| 199 | 0x22 | 40 | 22 | 33 | 15 |
| 219 | 0x03 | 40 | 22 | 33 | 15 |
| 239 | 0x13 | 44 | 24 | 36 | 16 |
| 249 | 0x23 | 48 | 24 | 38 | 17 |
| 269 | 0x04 | 48 | 24 | 38 | 17 |
| 299 | 0x14 | 50 | 27 | 41 | 18 |
| 329 | 0x05 | 56 | 28 | 45 | 18 |
| 359 | 0x15 | 59 | 28 | 48 | 19 |
| 399 | 0x25 | 61 | 30 | 50 | 20 |
| 449 | 0x06 | 67 | 31 | 55 | 21 |
| 499 | 0x16 | 73 | 31 | 59 | 22 |
| 549 | 0x07 | 79 | 36 | 63 | 24 |
| 599 | 0x17 | 83 | 37 | 68 | 25 |
| 649 | 0x08 | 90 | 38 | 73 | 27 |
| 699 | 0x18 | 95 | 40 | 77 | 28 |
| 749 | 0x09 | 102 | 40 | 84 | 28 |
| 799 | 0x19 | 106 | 42 | 87 | 30 |
| 849 | 0x29 | 113 | 44 | 93 | 31 |
| 899 | 0x39 | 118 | 47 | 98 | 32 |
| 949 | 0x0a | 124 | 47 | 102 | 34 |
| 999 | 0x1a | 130 | 49 | 107 | 35 |
| 1049 | 0x2a | 135 | 51 | 111 | 37 |
| 1099 | 0x3a | 139 | 51 | 114 | 38 |
| 1149 | 0x0b | 146 | 54 | 120 | 40 |
| 1199 | 0x1b | 153 | 57 | 125 | 41 |
| 1249 | 0x2b | 158 | 58 | 130 | 42 |
| 1299 | 0x3b | 163 | 58 | 135 | 44 |
| 1349 | 0x0c | 168 | 60 | 140 | 45 |
| 1399 | 0x1c | 172 | 64 | 144 | 47 |
| 1449 | 0x2c | 176 | 65 | 148 | 48 |
| 1500 | 0x3c | 181 | 66 | 153 | 50 |

### VEC base modes (108 MHz back-end clock)

Rows 0x84..0xb8 are the back-end timing registers of section 5 in order. `misc` is DAC_EC without the rate and shift fields. `nco_freq` is the 64-bit DAC_D8:DAC_D4 value.

| field | NTSC-525 progressive | NTSC-525 interlaced | PAL-625 progressive | PAL-625 interlaced | PAL-525 (PAL-M) progressive | PAL-525 (PAL-M) interlaced | System A (405 lines) | System E (819 lines) |
|---|---|---|---|---|---|---|---|---|
| max_rows_per_field | 240 | 243 | 288 | 288 | 240 | 243 | 190 | 369 |
| ref_vfp | 2 | 3 | 2 | 5 | 2 | 3 | 0 | 6 |
| interlaced | false | true | false | true | false | true | true | true |
| first_field_odd | false | true | false | false | false | true | true | true |
| scale_v | 0x0cf | 0x0cf | 0x0e0 | 0x0e0 | 0x0e0 | 0x0e0 | 0 | 0 |
| scale_u | 0x074 | 0x074 | 0x07e | 0x07e | 0x07e | 0x07e | 0 | 0 |
| scale_y | 0x107 | 0x107 | 0x11c | 0x11c | 0x11c | 0x11c | 0x11c | 0x11c |
| de_end | 0x1a4f | 0x1a4f | 0x1ab6 | 0x1ab6 | 0x1a4f | 0x1a4f | 0x2920 | 0x145f |
| de_bgn | 0x038f | 0x038f | 0x03f6 | 0x03f6 | 0x038f | 0x038f | 0x06a0 | 0x03a7 |
| half_lines_per_field | 524 | 525 | 624 | 625 | 524 | 525 | 405 | 819 |
| pedestal | 0x04c | 0x04c | 0x00a | 0x00a | 0x00a | 0x00a | 0x00a | 0x0010 |
| scale_luma | 0x8c9a | 0x8c9a | 0x89d8 | 0x89d8 | 0x89d8 | 0x89d8 | 0x89d8 | 0x89d8 |
| scale_sync | 0x3851 | 0x3851 | 0x3c00 | 0x3c00 | 0x3851 | 0x3851 | 0x3c00 | 0x3b13 |
| scale_burst_chroma | 0x11195561 | 0x11195561 | 0x0caf53b5 | 0x0caf53b5 | 0x0d5c53b5 | 0x0d5c53b5 | 0 | 0 |
| misc | 0x00090c00 | 0x00094c00 | 0x00091c01 | 0x0009dc01 | 0x00091c01 | 0x0009dc01 | 0x00084000 | 0x00084000 |
| nco_freq | 0x087c1f07c1f07c1f | 0x087c1f07c1f07c1f | 0x0a8262b2cc48c1d1 | 0x0a8262b2cc48c1d1 | 0x0879bbf8d6d33ea8 | 0x0879bbf8d6d33ea8 | 0 | 0 |
| 0x84 | 0x03e10cc6 | 0x03e10cc6 | 0x04660cee | 0x04660cee | 0x03e10cc6 | 0x03e10cc6 | 0x06f01430 | 0x03c10a08 |
| 0x88 | 0x0d6801fb | 0x0d6801fb | 0x0d8001fb | 0x0d8001fb | 0x0d6801fb | 0x0d6801fb | 0x14d503cc | 0x0a4d0114 |
| 0x8c | 0x023d034c | 0x023d034c | 0x025c034f | 0x025c034f | 0x023c034c | 0x023c034c | 0x00000000 | 0x00000000 |
| 0x90 | 0x00f80b6d | 0x00f80b6d | 0x00fd0b84 | 0x00fd0b84 | 0x00f80b6e | 0x00f80b6e | 0x000010de | 0x000008a6 |
| 0x94 | 0x00000005 | 0x0207020c | 0x026c0270 | 0x026c0270 | 0x00000005 | 0x0207020c | 0x03000300 | 0x00000000 |
| 0x98 | 0x0006000b | 0x00000005 | 0x00000004 | 0x00000004 | 0x0006000b | 0x00000005 | 0x018d0194 | 0x00000000 |
| 0x9c | 0x000c0011 | 0x0006000b | 0x00050009 | 0x00050009 | 0x000c0011 | 0x0006000b | 0x03000300 | 0x00000000 |
| 0xa0 | 0x000a0106 | 0x00070104 | 0x00070135 | 0x00070135 | 0x000a0106 | 0x00090103 | 0x00000000 | 0x00000000 |
| 0xa4 | 0x00000000 | 0x010e020a | 0x00000000 | 0x013f026d | 0x00000000 | 0x010f0209 | 0x00000000 | 0x00000000 |
| 0xa8 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00060136 | 0x00000000 | 0x00080102 | 0x00000000 | 0x00000000 |
| 0xac | 0x00000000 | 0x00000000 | 0x00000000 | 0x0140026e | 0x00000000 | 0x010e020a | 0x00000000 | 0x00000000 |
| 0xb0 | 0x00000000 | 0x0119020a | 0x00000000 | 0x0150026e | 0x00000000 | 0x0119020a | 0x00d50191 | 0x01c10330 |
| 0xb4 | 0x00170106 | 0x00120103 | 0x00170136 | 0x00180136 | 0x00170106 | 0x00120103 | 0x000a00c6 | 0x00270196 |
| 0xb8 | 0x00000000 | 0x01040118 | 0x00000000 | 0x026f0017 | 0x00000000 | 0x01040118 | 0x00c700d4 | 0x019701c0 |

### VEC upsampling rate, CIC gain correction and DAC_EC rate/shift fields

| rate | scale (Q12) | INTERP_RATE_MINUS1 | INTERP_SHIFT_MINUS1 |
|---|---|---|---|
| 4 | 4096 | 3 | 7 |
| 5 | 6711 | 4 | 9 |
| 6 | 6473 | 5 | 10 |
| 7 | 6988 | 6 | 11 |
| 8 | 4096 | 7 | 11 |
| 9 | 5114 | 8 | 12 |
| 10 | 6711 | 9 | 13 |
| 11 | 4584 | 10 | 13 |
| 12 | 6473 | 11 | 14 |
| 13 | 4699 | 12 | 14 |
| 14 | 6988 | 13 | 15 |
| 15 | 5302 | 14 | 15 |
| 16 | 4096 | 15 | 15 |
