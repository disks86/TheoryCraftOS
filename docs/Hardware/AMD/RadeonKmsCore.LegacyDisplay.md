# Radeon KMS core: legacy display programming (R100 to RS480)

Companion to [RadeonKmsCore.md](RadeonKmsCore.md) sections 12.3, 12.4 and 12.11. It gives the register-level procedures of the
pre-AVIVO display engine: the two CRTCs, panel scaling, the second pixel PLL, every legacy encoder (LVDS, primary DAC, TV DAC,
internal and external TMDS), load detection, TV-out and the hardware I2C engines of R100 to R500. Register offsets and every field of
the legacy header are in [RadeonKmsCore.LegacyRegisters.md](RadeonKmsCore.LegacyRegisters.md); the values that a procedure depends on
are repeated here. "PLL n" means the PLL-indexed register n reached through CLOCK_CNTL_INDEX/DATA (section 6.2 of the main document).

Sources (Linux 7.4-rc7, `linux/drivers/gpu/drm/radeon/`): `radeon_legacy_crtc.c`, `radeon_legacy_encoders.c`, `radeon_legacy_tv.c`,
`radeon_i2c.c`, `radeon_reg.h`, `radeon_mode.h`. The fbdev driver `linux/drivers/video/fbdev/aty/radeon_base.c` (radeonfb) and
`aty128fb.c` are cited where they differ; both are mainline Linux too.

## 1. CRTC timing

All horizontal values are in pixels of the mode (the CRTC's own timing, after any double-scan or interlace adjustment).

| Register (CRTC 1 / CRTC 2) | Value written |
|---|---|
| CRTC_H_TOTAL_DISP 0x0200 / CRTC2_H_TOTAL_DISP 0x0300 | bits 9:0 = htotal / 8 - 1; bits 24:16 = hdisplay / 8 - 1 |
| CRTC_H_SYNC_STRT_WID 0x0204 / 0x0304 | bits 12:0 = hsync_start - 8; bits 21:16 = (hsync_end - hsync_start) / 8, replaced by 1 when it is 0; bit 23 = 1 for a negative horizontal sync |
| CRTC_V_TOTAL_DISP 0x0208 / 0x0308 | bits 15:0 = vtotal - 1; bits 31:16 = vdisplay - 1 |
| CRTC_V_SYNC_STRT_WID 0x020c / 0x030c | bits 11:0 = vsync_start - 1; bits 20:16 = vsync_end - vsync_start, replaced by 1 when it is 0; bit 23 = 1 for a negative vertical sync |

The KMS driver subtracts a flat 8 pixels from the horizontal sync start for every pixel format. radeonfb instead subtracts 8 and adds
a per-depth correction (for CRT outputs 0x12 at 8 bpp, 9 at 15 and 16 bpp, 6 at 24 bpp, 5 at 32 bpp; for panel outputs 2, 0, 0, 5 and
5) and clamps the sync width to 0x3f. The mainline KMS driver, which is what current hardware support follows, uses the flat 8.

Pixel format code (bits 11:8 of CRTC_GEN_CNTL and CRTC2_GEN_CNTL): 2 = 8 bpp, 3 = 15 bpp (x1r5g5b5), 4 = 16 bpp (r5g6b5),
5 = 24 bpp packed, 6 = 32 bpp.

CRTC 1 control:

| Register | Bits written by a mode set |
|---|---|
| CRTC_GEN_CNTL 0x0050 | keep only bits 0x00718000 of the old value (the clock and VGA bits), then set EXT_DISP_EN (0x01000000), the format code << 8, DISP_REQ_EN_B (0x04000000, display requests off until DPMS on), DBL_SCAN (0x1) for double-scan modes, CSYNC_EN (0x10) for composite sync, INTERLACE_EN (0x2) for interlaced modes. RS400 and RS480 also set CRTC_EN (0x02000000) here |
| CRTC_EXT_CNTL 0x0054 | set VGA_XCRT_CNT_EN (0x40), and the three blanking bits VSYNC_DIS (0x200), HSYNC_DIS (0x100), DISPLAY_DIS (0x400) |
| DISP_MERGE_CNTL 0x0d60 | clear bit 8 (the "grph merge" select) |
| FP_H_SYNC_STRT_WID / FP_V_SYNC_STRT_WID | written by the RMX step (section 3), not by this one |

CRTC 2 control:

| Register | Bits written by a mode set |
|---|---|
| CRTC2_GEN_CNTL 0x03f8 | keep only bits 0x00718080 of the old value, then set the format code << 8, CRTC2_VSYNC_DIS (0x20000000), CRTC2_HSYNC_DIS (0x10000000), CRTC2_DISP_DIS (0x00800000) and CRTC2_DISP_REQ_EN_B (0x04000000); CRTC2_DBL_SCAN_EN (0x1) for double scan, CRTC2_CSYNC_EN (0x08000000) for composite sync, CRTC2_INTERLACE_EN (0x2) for interlace. RS400 and RS480 also set CRTC2_EN (0x02000000) |
| DISP2_MERGE_CNTL 0x0d68 | clear bit 8 |
| FP_H2_SYNC_STRT_WID 0x03c4, FP_V2_SYNC_STRT_WID 0x03c8 | the CRTC 2 sync values |

When the output on a CRTC is the TV encoder, the timing values are replaced by those of the TV mode table (section 9.7).

Overscan: OVR_CLR (0x0230), OVR_WID_LEFT_RIGHT (0x0234) and OVR_WID_TOP_BOTTOM (0x0238) are written 0 on every mode set.

### 1.1 CRTC on and off

| Action | CRTC 1 | CRTC 2 |
|---|---|---|
| On | CRTC_GEN_CNTL: set CRTC_EN (0x02000000), clear DISP_REQ_EN_B; CRTC_EXT_CNTL: clear DISPLAY_DIS, VSYNC_DIS, HSYNC_DIS; on a single-CRTC chip also set CRTC_CRT_ON (0x8000) there | CRTC2_GEN_CNTL: set CRTC2_EN, clear DISP_DIS, VSYNC_DIS, HSYNC_DIS and DISP_REQ_EN_B together |
| Off (standby, suspend, off) | clear CRTC_EN, set DISP_REQ_EN_B; set DISPLAY_DIS, VSYNC_DIS, HSYNC_DIS in CRTC_EXT_CNTL | set the four bits, clear CRTC2_EN |

Vertical-blank interrupts of the CRTC are released when it goes off and taken again after it comes on.

## 2. Scan-out surface

1. The frame buffer must lie in the first 128 MiB of VRAM: the CRTC offset field is 27 bits. Pin the buffer below that limit.
2. base = buffer GPU address - VRAM start (an offset inside VRAM).
3. CRTC_PITCH (0x022c, CRTC 2 0x032c): pitch_in_8_pixel_units = (pitch_pixels * bytes_per_pixel + bytes_per_pixel * 8 - 1) /
   (bytes_per_pixel * 8), stored in bits 10:0 and repeated in bits 26:16.
4. CRTC_OFFSET_CNTL (0x0228 / 0x0328): start with GUI_TRIG_OFFSET_LEFT_EN (0x10000000). For a macro-tiled buffer set, on R300
   class chips, X_Y_MODE_EN (0x200), MICRO_TILE_BUFFER_DIS (0x0c00) and MACRO_TILE_EN (0x8000); on older chips TILE_EN (0x8000).
   Micro-tiled surfaces cannot be scanned out.
5. Address of the first visible pixel (x, y):
   - R300 class, tiled: CRTC_TILE_X0_Y0 (0x0350 / 0x0358) = x | y << 16; the base keeps only its 2 KiB-aligned part
     (clear bits 10:0).
   - Older chips, tiled: with s = bits_per_pixel >> 4 (0 for 8 bpp, 1 for 16, 2 for 32), tile address =
     (((y >> 3) * pitch_pixels + x) >> (8 - s)) << 11; base += tile address + ((x << s) mod 256) + ((y mod 8) << 8); and the low four
     bits of CRTC_OFFSET_CNTL get y mod 16.
   - Untiled: base += (y * pitch_pixels + x) * bytes_per_pixel.
6. Clear bits 2:0 of the base (8-byte alignment).
7. CRTC_GEN_CNTL / CRTC2_GEN_CNTL: write the format into bits 11:8 and clear the VSTAT mode bits 18:17.
8. Write, in this order: DISPLAY_BASE_ADDR (0x023c, CRTC 2 DISPLAY2_BASE_ADDR 0x033c) = VRAM start, CRTC_TILE_X0_Y0 (R300 class),
   CRTC_OFFSET_CNTL, CRTC_OFFSET (0x0224 / 0x0324) = base, CRTC_PITCH.

## 3. Panel scaling (RMX, CRTC 1 only)

Registers: FP_CRTC_H_TOTAL_DISP 0x0250, FP_CRTC_V_TOTAL_DISP 0x0254, FP_HORZ_VERT_ACTIVE 0x0278, CRTC_MORE_CNTL 0x027c,
FP_HORZ_STRETCH 0x028c, FP_VERT_STRETCH 0x0290, FP_H_SYNC_STRT_WID 0x02c4, FP_V_SYNC_STRT_WID 0x02c8.

FP_HORZ_STRETCH fields: ratio bits 15:0 (4096 = 1.0), panel size bits 24:16 (in 8-pixel units minus 1), STRETCH_ENABLE 0x02000000,
STRETCH_BLEND 0x04000000, AUTO_RATIO 0x08000000, FP_LOOP_STRETCH bits 30:28, AUTO_RATIO_INC 0x80000000. FP_VERT_STRETCH: ratio bits
11:0, panel size bits 23:12 (lines minus 1), STRETCH_ENABLE 0x02000000, STRETCH_BLEND 0x04000000, AUTO_RATIO_EN 0x08000000, reserved
0x71000000, AUTO_RATIO_INC 0x80000000.

1. Read FP_HORZ_STRETCH and keep only FP_LOOP_STRETCH and AUTO_RATIO_INC; read FP_VERT_STRETCH and keep only the reserved bits and
   AUTO_RATIO_INC. CRTC_MORE_CNTL starts from 0 (not read back); on RS100 and RS200 set H_CUTOFF_ACTIVE_EN (0x10), which some
   firmware leaves unset. FP_HORZ_VERT_ACTIVE starts from 0. FP_CRTC_H_TOTAL_DISP, FP_CRTC_V_TOTAL_DISP, FP_H_SYNC_STRT_WID and
   FP_V_SYNC_STRT_WID start as the CRTC values of section 1 (same fields and the same flat -8 on the sync start); only centre mode
   replaces them.
2. Native panel size (nh, nv) comes from the panel (BIOS or EDID); the source is (xres, yres) = the mode's hdisplay and vdisplay,
   clamped to the panel size. An axis is scaled only when the panel has a size and the source is smaller on that axis.
3. Full screen and aspect modes (aspect is achieved by the mode's own borders, not by different register values):
   - Horizontal, scaled: inc = 1 if the kept AUTO_RATIO_INC bit is set, else 0; ratio = ((xres + inc) * 4096) / nh + 1, masked to
     16 bits; FP_HORZ_STRETCH |= ratio | STRETCH_BLEND | STRETCH_ENABLE | ((nh / 8 - 1) << 16).
   - Horizontal, not scaled: FP_HORZ_STRETCH |= (xres / 8 - 1) << 16.
   - Vertical, scaled: inc from the vertical AUTO_RATIO_INC; ratio = ((yres + inc) * 4096) / nv + 1, masked to 12 bits;
     FP_VERT_STRETCH |= ratio | STRETCH_ENABLE | STRETCH_BLEND | ((nv - 1) << 12).
   - Vertical, not scaled: FP_VERT_STRETCH |= (yres - 1) << 12.
4. Centre mode: FP_HORZ_STRETCH |= (xres / 8 - 1) << 16, FP_VERT_STRETCH |= (yres - 1) << 12; CRTC_MORE_CNTL |=
   AUTO_HORZ_CENTER_EN (0x4) | AUTO_VERT_CENTER_EN (0x8); FP_CRTC_H_TOTAL_DISP = min((hblank_end - hblank_start) / 8, 110) |
   ((hdisplay / 8 - 1) << 16); FP_H_SYNC_STRT_WID start field = (hsync_start - hblank_start) / 8 with the usual width and polarity;
   FP_CRTC_V_TOTAL_DISP = (vblank_end - vblank_start) | ((vdisplay - 1) << 16); FP_V_SYNC_STRT_WID start = vsync_start -
   vblank_start, with width and polarity.
5. No scaling: only the size fields of step 3 ("not scaled") are written.
6. Centre mode only: FP_HORZ_VERT_ACTIVE = (nv & 0xfff) | (((nh / 8) & 0x1ff) << 16); every other mode leaves it 0.
7. Write FP_HORZ_STRETCH, FP_VERT_STRETCH, CRTC_MORE_CNTL, FP_HORZ_VERT_ACTIVE, FP_H_SYNC_STRT_WID, FP_V_SYNC_STRT_WID,
   FP_CRTC_H_TOTAL_DISP, FP_CRTC_V_TOTAL_DISP.

## 4. Second pixel PLL (P2PLL)

P1PLL is in section 12.3 of the main document. P2PLL uses PLL registers P2PLL_CNTL (0x2a), P2PLL_REF_DIV (0x2b), P2PLL_DIV_0 (0x2c)
and HTOTAL2_CNTL (0x2e), and is selected in PIXCLKS_CNTL (PLL 0x2d):

1. PIXCLKS_CNTL bits 1:0 (PIX2CLK_SRC_SEL) = 0: the second pixel clock runs from the CPU clock during the change.
2. P2PLL_CNTL: set reset (bit 0) and atomic-update enable (bit 16), and the gain in bits 13:11 (same gain rule as P1PLL).
3. P2PLL_REF_DIV bits 9:0 = reference divider.
4. P2PLL_DIV_0: feedback divider in bits 10:0, post-divider code in bits 18:16.
5. Atomic update: wait for P2PLL_REF_DIV bit 15 to read 0, set it, poll up to 10000 times for it to clear.
6. HTOTAL2_CNTL = htotal & 7 (0 for a COMBIOS panel that gives its own dividers; the TV-out value on TV).
7. P2PLL_CNTL: clear reset, sleep (bit 1) and atomic-update enable.
8. Wait 50 ms; PIXCLKS_CNTL bits 1:0 = 3 (P2PLL clock).

The first wait of step 5 (and of the P1PLL sequence) has no bound in the KMS driver nor in radeonfb (`radeon_base.c`). radeonfb bounds
the second wait at 10000 reads and notes that the bit never clears on some R300 revisions. aty128fb (Rage 128, same PLL design) gives
both waits a 10 ms limit and continues after a time-out. A new driver should bound the first wait the same way and continue; the time
the hardware needs is not documented (see the hardware tests in section 19 of the main document).

## 5. LVDS (internal panel encoder)

Registers: LVDS_GEN_CNTL 0x02d0, LVDS_PLL_CNTL 0x02d4, LVDS_SS_GEN_CNTL 0x02ec, DISP_PWR_MAN 0x0d08, PIXCLKS_CNTL (PLL 0x2d).

LVDS_GEN_CNTL bits: ON 0x1, DISPLAY_DIS 0x2, PANEL_TYPE 0x4, PANEL_FORMAT 0x8, grey-level frame modulation (NO_FM 0, 2_GREY 0x10,
4_GREY 0x20), RST_FM 0x40, EN 0x80, backlight level bits 15:8, BL_MOD_EN 0x10000, BL_CLK_SEL 0x20000, DIGON 0x40000, BLON 0x80000,
FP_POL_LOW 0x100000, LP_POL_LOW 0x200000, DTM_POL_LOW 0x400000, SEL_CRTC2 0x800000, FPDI_EN 0x8000000, HSYNC_DELAY bits 31:28.
LVDS_PLL_CNTL: LVDS_PLL_EN 0x10000, LVDS_PLL_RESET 0x20000; R300 class source select bits 19:18 (CRTC 1 = 0, CRTC 2 = 0x40000,
RMX = 0x80000). LVDS_SS_GEN_CNTL: power-sequence delay 1 (digital on) in bits 19:16 and delay 2 (backlight on) in bits 23:20.

Power on:

1. DISP_PWR_MAN: set AUTO_PWRUP_EN (0x04000000).
2. LVDS_PLL_CNTL: set LVDS_PLL_EN; wait 1 ms; clear LVDS_PLL_RESET.
3. LVDS_GEN_CNTL: clear DISPLAY_DIS and the backlight level field; set ON, EN, DIGON, BLON and the stored backlight level << 8 (the
   level last set through the backlight device, else the value already in the register). On the Mac laptop boards (connector tables
   IBOOK, POWERBOOK_EXTERNAL, POWERBOOK_INTERNAL and POWERBOOK_VGA of the COMBIOS companion) also set BL_MOD_EN.
4. Wait the panel power delay (from LCD_INFO; 200 ms when the registers supplied the panel; 2000 ms when the encoder has no panel
   record at all).
5. Write LVDS_GEN_CNTL.

Power off:

1. PIXCLKS_CNTL: clear PIXCLK_LVDS_ALWAYS_ONb (0x4000), so the LVDS clock keeps running for the sequencer.
2. LVDS_GEN_CNTL: set DISPLAY_DIS.
3. Mac laptop boards (as above): clear BL_MOD_EN, write, then clear ON and EN. Otherwise write, then clear ON, BLON, EN and DIGON.
4. Wait the panel power delay, write LVDS_GEN_CNTL, restore PIXCLKS_CNTL, wait the delay again.

Mode set (CRTC programmed, encoder off):

1. LVDS_PLL_CNTL: clear LVDS_PLL_EN.
2. LVDS_SS_GEN_CNTL: write the digital-on delay into bits 19:16 and the backlight-on delay into bits 23:20 (4-bit values from the
   BIOS).
3. LVDS_GEN_CNTL = the BIOS panel value (format, type, polarities, frame modulation) | DISPLAY_DIS, with ON, BLON, EN and RST_FM
   cleared. (On an ATOM-BIOS board the value instead comes from running the LVDS encoder control table first and reading the
   register back.)
4. CRTC routing: R300 class through the LVDS_PLL_CNTL source select (RMX when scaling is active on CRTC 1, CRTC 2 for CRTC 2); older
   chips through LVDS_GEN_CNTL SEL_CRTC2.
5. Write LVDS_GEN_CNTL, LVDS_PLL_CNTL and LVDS_SS_GEN_CNTL. On RV410, write CLOCK_CNTL_INDEX = 0 afterwards (the driver works around a PLL index side effect there).

Backlight level: bits 15:8 of LVDS_GEN_CNTL, 0 to 255. Some panels are wired inverted ("negative"): the driver reads the field at
start-up; 0 means negative, 255 means positive (the firmware left the panel at full brightness); any other value is negative except on
RV200, RV250, RV280 and RV350, which are positive, and on PowerBook4,3, PowerBook6,3 and PowerBook6,5, which are negative. A negative
panel gets 255 - level. Native backlight control on these chips is only enabled by default on PowerPC Macs (section 4 of
[RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md)).

## 6. Primary DAC (CRT 1)

Registers: CRTC_EXT_CNTL 0x0054, DAC_CNTL 0x0058, DAC_CNTL2 0x007c, DAC_EXT_CNTL 0x0280, DAC_MACRO_CNTL 0x0d04, DISP_OUTPUT_CNTL
0x0d64, VCLK_ECP_CNTL (PLL 0x08).

| Action | Writes |
|---|---|
| On | CRTC_EXT_CNTL set CRTC_CRT_ON (0x8000); DAC_CNTL clear DAC_PDWN (0x8000); DAC_MACRO_CNTL clear DAC_PDWN_R (0x10000), DAC_PDWN_G (0x20000), DAC_PDWN_B (0x40000) |
| Off | the reverse: clear CRT_ON, set the four power-down bits. On single-CRTC chips CRTC_EXT_CNTL is left to the CRTC on/off step (1.1) |
| Mode set, source | R200 and R300 class: DISP_OUTPUT_CNTL bits 1:0 (DAC source) = 0 for CRTC 1, 1 for CRTC 2. Others: DAC_CNTL2 bit 0 (DAC_CLK_SEL) = 0 for CRTC 1, 1 for CRTC 2 |
| Mode set, DAC_CNTL | keep the range control (bits 1:0) and blanking (bit 2) fields; set DAC_MASK_ALL (0xff000000), DAC_VGA_ADR_EN (0x2000) and DAC_8BIT_EN (0x100) |
| Mode set, DAC_MACRO_CNTL | the whole register = the BIOS `ps2_pdac_adj` value (bandgap << 8 \| DAC adjust; the register's current value when there is no BIOS data) with DAC_PDWN_R, _G and _B set; the DAC stays powered down until the "on" step |

Load detection:

1. Save VCLK_ECP_CNTL, CRTC_EXT_CNTL, DAC_EXT_CNTL, DAC_CNTL and DAC_MACRO_CNTL.
2. VCLK_ECP_CNTL: clear PIXCLK_ALWAYS_ONb and PIXCLK_DAC_ALWAYS_ONb (bits 7:6).
3. CRTC_EXT_CNTL: set CRTC_CRT_ON.
4. DAC_EXT_CNTL = DAC_FORCE_BLANK_OFF_EN (0x10) | DAC_FORCE_DATA_EN (0x20) | DAC_FORCE_DATA_SEL_RGB (0xc0) | data << 8, data = 0x1b6
   on R300 class, 0x1ac on RV100, RV200, RS100, RS200, RV250, RV280 and RS300, 0x180 otherwise (R100, R200).
5. DAC_CNTL: range control = PS2 (2), set DAC_CMP_EN (0x8), clear DAC_PDWN.
6. DAC_MACRO_CNTL: clear the three power-down bits.
7. Wait 2 ms. A monitor is present when DAC_CNTL bit 7 (DAC_CMP_OUTPUT) reads 1.
8. Restore everything. The RN50 server variant always reports a monitor (its DAC feeds a KVM).

## 7. TV DAC (CRT 2 and TV)

Registers: TV_DAC_CNTL 0x088c, DAC_CNTL 0x0058, DAC_CNTL2 0x007c, DAC_EXT_CNTL 0x0280, DISP_OUTPUT_CNTL 0x0d64 (R300 class),
DISP_HW_DEBUG 0x0d14 (before R300, not R200), DISP_TV_OUT_CNTL 0x0d6c (R200 and later), GPIOPAD_A 0x019c (R300 class).

TV_DAC_CNTL fields: NBLANK 0x1, NHOLD 0x2, PEDESTAL 0x4, MONITOR_DETECT_EN 0x10, CMPOUT 0x20, BGSLEEP 0x40, standard bits 9:8 (PAL 0,
NTSC 0x100, PS2 0x200, RS343 0x300), bandgap adjust bits 19:16, DAC adjust bits 23:20, R/G/B power-down 0x01000000/0x02000000/
0x04000000, R/G/B detect 0x20000000/0x40000000/0x80000000. R420, R423 and RV410 use a 5-bit DAC adjust (bits 24:20) and move the
power-down bits to 0x02000000/0x04000000/0x08000000, with a TV enable bit at 0x10000000.

On R200 there is no TV DAC: the second analogue output is an external DAC on the DVO port, driven through FP2_GEN_CNTL.

| Action | Writes |
|---|---|
| On | R200: FP2_GEN_CNTL set FP2_ON (0x4) and FP2_DVO_EN (0x02000000). Others: TV output: TV_MASTER_CNTL set TV_ON (0x80000000); CRT: CRTC2_GEN_CNTL set CRTC2_CRT2_ON (0x80) (skipped on single-CRTC chips, where the CRTC code does it); TV_DAC_CNTL clear the three power-down bits and BGSLEEP (R420-group bits on R420, R423, RV410) |
| Off | the reverse |
| Mode set, TV_DAC_CNTL (not R200) | clear the standard, bandgap, DAC-adjust and power-down fields (and the R420 TV enable); set NBLANK and NHOLD; TV: NTSC, NTSC-J, PAL-M and PAL-60 take the BIOS `ntsc_tvdac_adj`, others `pal_tvdac_adj`, and the standard bits are NTSC for NTSC and NTSC-J, PAL otherwise; CRT: standard PS2 and `ps2_tvdac_adj` |
| Mode set, routing for TV | DAC_CNTL clear DAC_TVO_EN (0x400); R300 class: GPIOPAD_A bit 0 = 0; DAC_CNTL2 clear DAC2_CLK_SEL (0x2); CRTC 1: R300 class DISP_OUTPUT_CNTL TV DAC source (bits 3:2) = CRTC (0) and TV source CRTC (0x10000); R200 and later DISP_TV_OUT_CNTL clear PATH_SRC_CRTC2 (0x10000); older DISP_HW_DEBUG set CRT2_DISP1_SEL (0x20). CRTC 2: R300 class TV DAC source 0 with TV source CRTC; DISP_TV_OUT_CNTL set PATH_SRC_CRTC2; older clear CRT2_DISP1_SEL |
| Mode set, routing for CRT | DAC_CNTL2 set DAC2_CLK_SEL; CRTC 1: R300 class TV DAC source CRTC (0); R200 FP2_GEN_CNTL clear the source select (bits 11:10) and FP2_DVO_RATE_SEL_SDR; older set CRT2_DISP1_SEL. CRTC 2: R300 class TV DAC source CRTC2 (0x4); R200 FP2 source CRTC2 (0x400); older clear CRT2_DISP1_SEL. R300 class: GPIOPAD_A bit 0 = 1 |

The TV path then runs the TV-out mode set (section 9).

### 7.1 Load detection on the TV DAC

The TV DAC is probed only when CRTC 2 is idle or already drives this encoder, and only for the kind of connector asked: TV connectors
run the TV probe, VGA/DVI-I connectors the CRT probe.

CRT probe (not R200):

1. Save PIXCLKS_CNTL, CRTC_EXT_CNTL (single-CRTC) or CRTC2_GEN_CNTL with GPIOPAD_A and DISP_OUTPUT_CNTL (R300 class) or
   DISP_HW_DEBUG, plus TV_DAC_CNTL, DAC_EXT_CNTL and DAC_CNTL2.
2. PIXCLKS_CNTL: clear PIX2CLK_ALWAYS_ONb (0x40) and PIX2CLK_DAC_ALWAYS_ONb (0x80).
3. Single-CRTC: CRTC_EXT_CNTL set CRT_ON. Otherwise CRTC2_GEN_CNTL: pixel width 2 (8 bpp) in bits 11:8 and CRT2_ON; R300 class
   GPIOPAD_A bit 0 = 1 and TV DAC source CRTC 2; older chips clear CRT2_DISP1_SEL.
4. TV_DAC_CNTL = NBLANK | NHOLD | MONITOR_DETECT_EN | standard PS2.
5. DAC_EXT_CNTL = DAC2_FORCE_BLANK_OFF_EN (0x1) | DAC2_FORCE_DATA_EN (0x2) | data select RGB (0xc0, or G only, 0x40, for a
   monochrome probe) | data << 8 with data 0x1b6 on R300 class and 0x180 otherwise.
6. DAC_CNTL2 set DAC2_CLK_SEL and DAC2_CMP_EN (0x80).
7. Wait 10 ms. Present when DAC_CNTL2 bit 10 (DAC2_CMP_OUT_B) is set on R300 class, bit 11 (DAC2_CMP_OUTPUT) otherwise.
8. Restore.

R200 (external DAC on DVO): save GPIO_MONID, FP2_GEN_CNTL, DISP_OUTPUT_CNTL, CRTC2_GEN_CNTL, DISP_LIN_TRANS_GRPH_A..F (0x0d80 to
0x0d94) and the four CRTC 2 timing registers. Clear GPIO_MONID bit 0 (A_0). FP2_GEN_CNTL = FP2_ON | FP2_PANEL_FORMAT | source
"transform unit" (0xc00) | FP2_DVO_EN | DVO rate SDR (R200 bit 0x08000000). DISP_OUTPUT_CNTL = DAC source RMX (0x2) | transform
matrix graphics (0x10). CRTC2_GEN_CNTL = CRTC2_EN | CRTC2_DISP_REQ_EN_B. Linear transform A, C, E = 0; B, D, F = 0x3f0. CRTC 2
timing: H_TOTAL_DISP 0x01000008, H_SYNC_STRT_WID 0x00000800, V_TOTAL_DISP 0x00080001, V_SYNC_STRT_WID 0x00000080. Poll GPIO_MONID
bit 8 (Y_0) every 1 ms, at most 200 times: set means a monitor. Restore everything.

TV probe, R300 class:

1. Save GPIOPAD_A, DAC_CNTL2, CRTC2_GEN_CNTL, DAC_EXT_CNTL, TV_DAC_CNTL, DISP_OUTPUT_CNTL.
2. GPIOPAD_A bit 0 = 0; DAC_CNTL2 = DAC2_CLK_SEL; CRTC2_GEN_CNTL = CRT2_ON | VSYNC_TRISTAT (0x40); DISP_OUTPUT_CNTL TV DAC source
   CRTC 2.
3. DAC_EXT_CNTL = DAC2_FORCE_BLANK_OFF_EN | DAC2_FORCE_DATA_EN | select RGB | 0xec << 8.
4. TV_DAC_CNTL = standard NTSC | bandgap 8 << 16 | DAC adjust 6 << 20; read back; wait 4 ms.
5. TV_DAC_CNTL = NBLANK | NHOLD | MONITOR_DETECT_EN | NTSC | 8 << 16 | 6 << 20; read back; wait 6 ms.
6. A TV is present when the G detect (0x40000000) or the B detect (0x80000000) bit is set (S-video luma or composite on green, chroma
   on blue).
7. Restore.

TV probe, older chips:

1. Save DAC_CNTL2, TV_MASTER_CNTL, TV_DAC_CNTL, CONFIG_CNTL (0x00e0), TV_PRE_DAC_MUX_CNTL (0x0888).
2. DAC_CNTL2 clear DAC2_CLK_SEL.
3. TV_MASTER_CNTL: set TV_ON, TV_FIFO_ASYNC_RST and CRT_ASYNC_RST; clear TV_ASYNC_RST, RESTART_PHASE_FIX, CRT_FIFO_CE_EN,
   TV_FIFO_CE_EN and the re-sync select field (bits 15:14).
4. TV_DAC_CNTL = NBLANK | NHOLD | MONITOR_DETECT_EN | NTSC | bandgap 8 << 16 | DAC adjust 4 << 20 when CONFIG_CNTL bits 19:16
   (revision) are non-zero, 8 << 20 when they are zero.
5. TV_PRE_DAC_MUX_CNTL = C_GRN_EN (0x2) | CMP_BLU_EN (0x4) | force-data on red, green and blue muxes (0x60, 0x600, 0x6000) |
   0x109 << 16.
6. Wait 3 ms; present when the G or B detect bit is set.
7. Restore.

RS400 and RS480 give many false positives on the TV probe; the driver disables TV load detection on them.

## 8. TMDS encoders

### 8.1 Internal TMDS

Registers: FP_GEN_CNTL 0x0284, TMDS_PLL_CNTL 0x02a8, TMDS_TRANSMITTER_CNTL 0x02a4.

| Action | Writes |
|---|---|
| On | FP_GEN_CNTL set FP_FPON (0x1) and FP_TMDS_EN (0x4) |
| Off | clear both |

Mode set:

1. Read TMDS_PLL_CNTL, keep its low 20 bits as the default. On RV280 bit 22 of this register reads back inverted: flip it in both the
   read value and the value to be written.
2. Choose the table entry: walk the TMDS PLL table (4 entries of maximum frequency in 10 kHz units and register value) until an entry
   with frequency 0; take the first whose frequency is above the pixel clock / 10.
3. R300 class and RV280: if the chosen value has any of bits 31:20 set it replaces the register; otherwise it is merged into the low
   20 bits and the register's upper 12 bits are kept. Others: the value replaces the register.
4. TMDS_TRANSMITTER_CNTL: clear TMDS_PLLRST (0x2); TMDS_PLLEN (0x1) is cleared on R100, R200 and R300 class and set on the other
   chips.
5. FP_GEN_CNTL: clear FP_FPON and FP_TMDS_EN; set FP_CRTC_DONT_SHADOW_VPAR (0x10000) and FP_CRTC_DONT_SHADOW_HEND (0x20000); clear
   FP_RMX_HVSYNC_CONTROL_EN (0x100000), FP_DFP_SYNC_SEL (0x200000), FP_CRT_SYNC_SEL (0x800000), FP_CRTC_LOCK_8DOT (0x400000),
   FP_USE_SHADOW_EN (0x1000000), FP_CRTC_USE_SHADOW_VEND (0x40000), FP_CRT_SYNC_ALT (0x4000000); set FP_PANEL_FORMAT (0x8, 24-bit
   panel).
6. Source: R200 and R300 class use the 2-bit source field bits 11:10 (CRTC 1 = 0 or RMX = 0x800 when scaling, CRTC 2 = 0x400);
   others use FP_SEL_CRTC2 (0x2000).
7. Write the three registers.

Default TMDS PLL tables used when the BIOS has none (pairs of "below this clock in 10 kHz" and value; 0xffffffff means "any"):

| Family | Entries |
|---|---|
| R100, RV100, RS200 | (12000, 0xa1b), (any, 0xa3f) |
| RV200, R200 | (15000, 0xa1b), (any, 0xa3f) |
| RV250 | (15500, 0x81b), (any, 0x83f) |
| RV280 | (13000, 0x400f4), (15000, 0x400f7), (any, 0x40111) |
| R300, R350, R420, R423, RV410 | (any, 0xb01cb) |
| RV350, RV380 | (15000, 0xb0155), (any, 0xb01cb) |
| RS100, RS300, RS400, RS480 | none (all zero) |

(`radeon_combios.c`; the BIOS table layout is in [RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md).)

### 8.2 External TMDS (DVO)

Register FP2_GEN_CNTL 0x0288: BLANK_EN 0x2, ON 0x4, PANEL_FORMAT 0x8, source bits 11:10 on R200 and later (CRTC 1 0, CRTC 2 0x400,
RMX 0x800, transform unit 0xc00) or SRC_SEL bits 14:13 before, PAD_FLOP_EN 0x400000, DVO_EN 0x02000000, DVO_RATE_SEL_SDR
0x04000000 (R200: 0x08000000), R300 DVO_CLOCK_MODE_SINGLE 0x10000000, R300 DVO_DUAL_CHANNEL_EN 0x20000000.

| Action | Writes |
|---|---|
| On | clear BLANK_EN; set ON; R200 and later also DVO_EN |
| Off | set BLANK_EN; clear ON and DVO_EN |

Mode set: set PANEL_FORMAT; clear ON, DVO_EN and DVO_RATE_SEL_SDR; on R300 class set PAD_FLOP_EN and DVO_CLOCK_MODE_SINGLE (the
board with device 0x4850 and subsystem 1028:2001 must not get PAD_FLOP_EN); set the source as for the internal TMDS. Then run the
COMBIOS external TMDS script, or the built-in SiI 164 set-up when the BIOS has none (the formats are in
[RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md) section 6).

Built-in SiI 164 initialisation (7-bit slave address 0x38, through the DDC bus the BIOS or the Mac table names): write register 0x08 =
0x30, 0x09 = 0x00, 0x0a = 0x90, 0x0c = 0x89, then 0x08 = 0x3b. A dual-link SiI 1178 is listed by the driver but has no set-up sequence
(the driver's comment holds an untested one); boards with it fall back to the BIOS script.

### 8.3 Output-lock flag

Every legacy encoder sets the "driver critical" flag in BIOS scratch 6 (0x8000000 in COMBIOS terms, section 7 of the COMBIOS
companion) before a mode set. The internal TMDS and TV DAC encoders set it again in their "commit" step instead of clearing it,
unlike the other encoders; the flag stays set. This is the mainline behaviour; a new driver should clear it in commit, as the LVDS,
primary DAC and external TMDS encoders do.

## 9. TV-out (RV100 and later, not R200)

Source: `radeon_legacy_tv.c`. TV output is 800x600 only, with four timing sets chosen by the TV standard and by the pixel PLL
reference clock (27 MHz, value 2700, or 14.318 MHz, any other value). TV encoding runs from its own PLL (TV PLL, PLL registers 0x21
and 0x22); the CRTC timing and pixel PLL are overridden by the TV mode.

### 9.1 Standard constants

| Constant | NTSC value | PAL value |
|---|---|---|
| TV clock period constant (horizontal size) | 233 | 188 |
| frame total (TV_FTOTAL) | 1 | 3 |
| lines per frame | 525 | 625 |
| zero horizontal size | 479166 | 473200 |
| horizontal size unit | 9478 | 9360 |

TV PLL dividers (M, N, P):

| Standard and reference | M | N | P |
|---|---|---|---|
| NTSC, 27 MHz | 22 | 175 | 5 |
| PAL, 27 MHz | 113 | 668 | 3 |
| NTSC, 14.318 MHz | 33 | 693 | 7 |
| PAL, 14.318 MHz | 19 | 353 | 5 |

The driver does not group the standards the same way for every value. Which standards take the NTSC value of each item (all others
take the PAL value):

| Item | NTSC value for |
|---|---|
| TV PLL dividers, TV_DAC standard bits, RESTART_PHASE_FIX, modulator levels and burst | NTSC, NTSC-J |
| mode table set (0 or 2), horizontal position offset (-50 and table entries 6/8 taken from the NTSC table), horizontal size constants (clock period, zero size, size unit) | NTSC, NTSC-J, PAL-M |
| frame total, lines per frame (vertical position, vert_space, flicker), loaded code tables, TV DAC adjust (`ntsc_tvdac_adj`) | NTSC, NTSC-J, PAL-M, PAL-60 |

So PAL-60 loads the NTSC code tables but adjusts entries 6 and 8 from the PAL values; this is the mainline behaviour, reproduced as
it is.

### 9.2 Mode table

| Set | Used for | H total | V total | H start | H sync start | V sync start | Default restart | CRTC PLL N | CRTC PLL M | CRTC post divider | pixels per TV clock x 1000 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | NTSC, NTSC-J, PAL-M at 27 MHz | 990 | 740 | 813 | 824 | 632 | 625592 | 592 | 91 | 4 | 1022 |
| 1 | other standards at 27 MHz | 1144 | 706 | 812 | 824 | 669 | 696700 | 1382 | 231 | 4 | 759 |
| 2 | NTSC, NTSC-J, PAL-M at 14.318 MHz | 1018 | 727 | 813 | 840 | 633 | 630627 | 347 | 14 | 8 | 1022 |
| 3 | other standards at 14.318 MHz | 1131 | 742 | 813 | 840 | 633 | 708369 | 211 | 9 | 8 | 759 |

All four sets are 800x600.

### 9.3 Horizontal and vertical code tables

Loaded into the TV encoder's internal RAM through the host FIFO. Values in order; a 0 ends the table.

| Table | Values |
|---|---|
| Horizontal, NTSC | 0x0007, 0x003f, 0x0263, 0x0a24, 0x2a6b, 0x0a36, 0x126d, 0x1bfe, 0x1a8f, 0x1ec7, 0x3863, 0x1bfe, 0x1bfe, 0x1a2a, 0x1e95, 0x0e31, 0x201b, 0 |
| Vertical, NTSC | 0x2001, 0x200d, 0x1006, 0x0c06, 0x1006, 0x1818, 0x21e3, 0x1006, 0x0c06, 0x1006, 0x1817, 0x21d4, 0x0002, 0 |
| Horizontal, PAL | 0x0007, 0x0058, 0x027c, 0x0a31, 0x2a77, 0x0a95, 0x124f, 0x1bfe, 0x1b22, 0x1ef9, 0x387c, 0x1bfe, 0x1bfe, 0x1b31, 0x1eb5, 0x0e43, 0x201b, 0 |
| Vertical, PAL | 0x2001, 0x200c, 0x1005, 0x0c05, 0x1005, 0x1401, 0x1821, 0x2240, 0x1005, 0x0c05, 0x1005, 0x1401, 0x1822, 0x2230, 0x0002, 0 |

Entries 6 and 8 (counting from 0) of the horizontal table set the picture position: with h_pos in -5..5, offset = h_pos * 10, minus
50 more for NTSC, NTSC-J and PAL-M; entry 6 = original entry 6 + offset and entry 8 = original entry 8 - offset, the originals taken
as described in 9.1. (The driver keeps 32-entry buffers for both tables.)

### 9.4 Restart values (picture position)

1. offset_crtc = offset (from 9.3) * pixels-per-TV-clock / 1000.
2. v_offset = (V total * H total * 2 * v_pos) / lines per frame, v_pos in -5..5.
3. restart = default restart - v_offset - offset_crtc.
4. TV_HRESTART (0x0838) = restart mod H total; restart /= H total; TV_VRESTART (0x083c) = restart mod V total; restart /= V total;
   TV_FRESTART (0x0834) = restart mod (frame total + 1).
5. Horizontal size: h_inc = (800 * 4096 * clock period constant) / (h_size * size unit + zero size), h_size in -5..5; it goes into
   bits 11:0 of TV_TIMING_CNTL.

### 9.5 Derived register values

| Register | Value |
|---|---|
| TV_MASTER_CNTL (0x0800) | VIN_ASYNC_RST (0x20) \| CRT_FIFO_CE_EN (0x200) \| TV_FIFO_CE_EN (0x400) \| TV_ON (0x80000000); before R300 also TVCLK_ALWAYS_ONb (0x40000000); NTSC and NTSC-J also RESTART_PHASE_FIX (0x8) |
| TV_MODULATOR_CNTL1 (0x0870) | SLEW_RATE_LIMIT (0x800000) \| SYNC_TIP_LEVEL (0x80) \| YFLT_EN (0x4) \| UVFLT_EN (0x8) \| 6 << 28 (chroma filter blend); NTSC and NTSC-J: set-up level 0x46 << 16 and blank level 0x3b << 8; SCART-PAL: ALT_PHASE_EN (0x40) only; others: ALT_PHASE_EN, set-up 0x3b << 16, blank 0x3b << 8 |
| TV_MODULATOR_CNTL2 (0x0874) | U burst level (bits 8:0, two's complement) and V burst level (bits 24:16): NTSC/NTSC-J -111 and 0; SCART-PAL 0 and 0; others -78 and 62 |
| TV_RGB_CNTL (0x0804) | RGB_DITHER_EN (0x20) \| TVOUT_SCALE_EN (0x4000000) \| 0x0b << 16 (UV RAM read margin) \| 0x07 << 20 (FIFO RAM read margin) \| attenuation select 3 << 24 \| attenuation value 0xc << 28; source bits 9:8: CRTC 2 = 0x200, CRTC 1 through RMX = 0x100, CRTC 1 = 0 |
| TV_VSCALER_CNTL1 (0x084c) | keep bits 0xe3ff0000 of the current value; low 16 bits (UV_INC) = vert_space * 16384 / 10000 where vert_space = V total * 2 * 10000 / lines per frame; set RESTART_FIELD (0x20000000) with a 27 MHz reference; Y delay bits 28:26 = 2 (4 for a 1024-wide mode, not used) |
| TV_VSCALER_CNTL2 (0x0854) | keep bits 0x00fffff0; set 0x10 << 24, DITHER_MODE (0x1), Y_OUTPUT_DITHER_EN (0x2), UV_OUTPUT_DITHER_EN (0x4), UV_TO_BUF_DITHER_EN (0x8) |
| TV_TIMING_CNTL (0x0850) | ((16384 * 256 * 10 / UV_INC + 5) / 10) << 24 \| 0x000b0000, then the h_inc of 9.4 in bits 11:0 |
| TV_DAC_CNTL | `ntsc_tvdac_adj` (NTSC family) or `pal_tvdac_adj` \| NBLANK \| NHOLD \| standard NTSC (NTSC, NTSC-J) or PAL |
| TV_PLL_CNTL (PLL 0x21) | M bits 7:0 and M bits 10:8 at 20:18; N bits 8:0 at 16:8 and N bits 10:9 at 22:21; P at bits 27:24 |
| TV_UV_ADR (0x08ac) | 0xc8 |
| TV_FTOTAL | frame total of the standard |

Flicker filter: flicker = round(V total * 2 / lines per frame), at least 3. The slope tables are indexed by the first i with
flicker = slope limit {6, 5, 4, 3, 2}; slope values {1, 2, 2, 4, 8}, Y coefficient {2, 2, 0, 4, 0}, Y coefficient enable
{1, 1, 0, 1, 0}. All four modes give flicker 3, so i = 2 (slope 2, coefficient 0, enable 0). The driver does not handle a flicker value
absent from the table (it would index past the end); restrict the computation to the table. With F = 2^13:

- TV_Y_SAW_TOOTH_CNTL (0x0860) = ((vert_space * slope * F + 5001) / 10000 / 8) | ((slope * F / 8) << 16).
- TV_Y_FALL_CNTL (0x0858) = (enable << 17) | ((coefficient * 256 / 8) << 24) | Y_FALL_PING_PONG (0x10000) |
  ((272 * slope / 8) * F / 1024).
- TV_Y_RISE_CNTL (0x085c) = Y_RISE_PING_PONG (0x10000) | ((flicker * 1024 - 272) * slope / 8 * F / 1024).

### 9.6 Write order

1. TV_MASTER_CNTL = value | TV_ASYNC_RST (0x1) | CRT_ASYNC_RST (0x2) | TV_FIFO_ASYNC_RST (0x10).
2. TV_DAC_CNTL: clear NBLANK; set BGSLEEP and the three power-down bits.
3. TV PLL: TV_PLL_CNTL1 (PLL 0x22) clear TVCLK_SRC_SEL_TVPLL (0x40000000); TV_PLL_CNTL = dividers; TV_PLL_CNTL1 set TVPLL_RESET
   (0x2); wait for lock (200 tests, 800 loops, threshold 135); clear TVPLL_RESET; wait for lock (300, 160, 27); wait for lock (200,
   800, 135); clear bits 3:0; set TVCLK_SRC_SEL_TVPLL; set the TVPDC field (bits 15:14) to 1; clear TVPLL_SLEEP (0x8).
4. TV_RGB_CNTL; TV_HTOTAL (0x080c) = H total - 1; TV_HDISP (0x0810) = 799; TV_HSTART (0x0818) = H start; TV_VTOTAL (0x0820) =
   V total - 1; TV_VDISP (0x0824) = 599; TV_FTOTAL (0x082c); TV_VSCALER_CNTL1; TV_VSCALER_CNTL2; TV_Y_FALL_CNTL; TV_Y_RISE_CNTL;
   TV_Y_SAW_TOOTH_CNTL.
5. TV_MASTER_CNTL = value | TV_ASYNC_RST | CRT_ASYNC_RST.
6. TV_FRESTART, TV_HRESTART, TV_VRESTART.
7. Code tables (9.8).
8. TV_MASTER_CNTL = value | TV_ASYNC_RST.
9. TV_SYNC_CNTL (0x0808) = SYNC_PUB (0x8) | TV_SYNC_IO_DRIVE (0x20); TV_TIMING_CNTL; TV_MODULATOR_CNTL1; TV_MODULATOR_CNTL2;
   TV_PRE_DAC_MUX_CNTL (0x0888) = Y_RED_EN (0x1) | C_GRN_EN (0x2) | CMP_BLU_EN (0x4) | DAC_DITHER_EN (0x8); TV_CRC_CNTL (0x0890) = 0.
10. TV_MASTER_CNTL = value.
11. TV_GAIN_LIMIT_SETTINGS (0x0868) = 0x17f << 16 | 0x5ff; TV_LINEAR_GAIN_SETTINGS (0x086c) = 0x100 << 16 | 0x100.
12. TV_DAC_CNTL = the mode value.

TV PLL lock test (tests T, loops L, threshold C): TEST_DEBUG_MUX (0x0124) = (value & 0xffff60ff) | 0x100; PLL_TEST_CNTL (PLL 0x13):
clear PLL_MASK_READ_B (0x200); select PLL 0x13 in CLOCK_CNTL_INDEX; then T times: write 0 to byte 3 of CLOCK_CNTL_DATA and read
that byte up to L times until it is at least C. Restore PLL_TEST_CNTL and clear bits 12:8 of TEST_DEBUG_MUX. The test counts PLL
cycles; a time-out is not an error.

### 9.7 CRTC and pixel PLL for a TV output

- CRTC timing: H_TOTAL_DISP = ((H total / 8 - 1)) | ((800 / 8 - 1) << 16); H sync start: character field (bits 12:3) =
  H sync start / 8 - 1, pixel field (bits 2:0) = H sync start & 7, width unchanged; V_TOTAL_DISP = (V total - 1) | (599 << 16);
  V sync start (bits 11:0) = V sync start - 1.
- P1PLL (CRTC 1): HTOTAL_CNTL = (H total & 7) | HTOT_CNTL_VGA_EN; PPLL_REF_DIV = CRTC PLL M; PPLL_DIV_3 = (N & 0x7ff) | post-divider
  code << 16; PIXCLKS_CNTL: clear PIX2CLK_SRC_SEL and PIXCLK_TV_SRC_SEL, then select the P2PLL clock for PIX2CLK.
- P2PLL (CRTC 2): HTOTAL2_CNTL = H total & 7; P2PLL_REF_DIV = M; P2PLL_DIV_0 as above; PIXCLKS_CNTL: PIX2CLK source P2PLL and
  PIXCLK_TV_SRC_SEL set.
- Post-divider codes: 1 → 0, 2 → 1, 3 → 4, 4 → 2, 6 → 6, 8 → 3, 12 → 7, 16 (and anything else) → 5.

### 9.8 Host FIFO and code-table addresses

Write one word: TV_HOST_WRITE_DATA (0x0844) = value; TV_HOST_RD_WT_CNTL (0x0848) = address; then address | HOST_FIFO_WT (0x4000);
poll up to 10000 times until HOST_FIFO_WT_ACK (0x8000) reads 0; write 0 to TV_HOST_RD_WT_CNTL. A read uses HOST_FIFO_RD (0x1000)
and RD_ACK (0x2000) and returns TV_HOST_READ_DATA (0x0840); the driver does not read.

Table addresses from TV_UV_ADR: horizontal table select = bits 26:25: 0 → 0x1ff (top of the internal FIFO), 1 → (bits 15:8) * 2,
2 → (bits 23:16) * 2. Vertical table select = bits 28:27: 0 → (bits 7:0) * 2 + 1, 1 → (bits 15:8) * 2 + 1, 2 → (bits 23:16) * 2 + 1.
With TV_UV_ADR = 0xc8 both selects are 0: horizontal at 0x1ff, vertical at 0x191.

Loading: the horizontal table is written two entries per word, (entry[2k] << 14) | entry[2k + 1], at decreasing addresses starting
at the horizontal address; the vertical table as (entry[2k + 1] << 14) | entry[2k] at increasing addresses from the vertical
address. Stop after the word that contains a 0 entry.

## 10. Hardware I2C engines (R100 to R580)

Section 12.11 of the main document gives the bit-banged method and the ATOM table. The engines below are used only when the user
asks for hardware I2C. The "MM" bus that the COMBIOS thermal and DVO tables can name always uses the I2C_CNTL engine, but the
driver creates that bus only when hardware I2C is enabled; with the option off (the default) a device placed on it gets no bus.

Which engine:

| Family | Engine |
|---|---|
| R100 to RS480 (all legacy) | the I2C_CNTL engine |
| RV515 to R580 | the R500 DC_I2C engine; the MM bus still uses the I2C_CNTL engine |
| RS600, RS690, RS740 | none implemented in any driver read (bit-banging only) |
| R600, RV610, RV630, RV670 | none implemented (bit-banging only) |
| RV620 and later DCE3 chips | the ATOM ProcessI2cChannelTransaction table |

### 10.1 I2C_CNTL engine

Registers: I2C_CNTL_0 0x0090, I2C_CNTL_1 0x0094, I2C_DATA 0x0098 for the MM bus; DVI_I2C_CNTL_0 0x02e0, DVI_I2C_CNTL_1 0x02e4,
DVI_I2C_DATA 0x02e8 for the DDC lines.

I2C_CNTL_0: DONE 0x1, NACK 0x2, HALT 0x4, SOFT_RST 0x20, DRIVE_EN 0x40, DRIVE_SEL 0x80, START 0x100, STOP 0x200, RECEIVE 0x400,
ABORT 0x800, GO 0x1000, pin select bits 4:3 (R200 and later), prescale bits 31:16. I2C_CNTL_1: data count bits 3:0, address count
bits 7:4 (written as data byte counts), EN 0x20000, time limit bits 31:24.

Prescale (engine clock `sclk` in 10 kHz units, the current engine clock):

| Families | Prescale |
|---|---|
| R100, RV100, RS100, RV200, RS200, R200, RV250, RS300, RV280, R300, R350, RV350 | nm = sclk * 10 / (60 * 4); loop = the first value from 1 upwards with nm / loop < loop (at most 254); n = loop - 1, m = loop - 2; prescale = m \| n << 8 |
| RV380, RS400, RS480, R420, R423, RV410, and RV515, RV530, RV560, RV570, R580 | (((sclk * 10) / (4 * 128 * 100) + 1) << 8) + 128 |
| R520 | (127 << 8) + (sclk * 10) / (4 * 127 * 50) |
| RS600 to Evergreen | not defined in any source read (0) |

The first formula targets a 60 kHz bus, the R520 formula 50 kHz (the constants say so; no source states the resulting bus speed of
the 128-based formula).

A non-mainline source has a fourth formula: xf86-video-ati 6.14.6 (`xf86-video-ati-6.14.6/src/radeon_atombios.c`, the last
user-mode-setting release) builds the prescale for the ATOM ReadEDIDFromHWAssistedI2C table with the R520 and 128-based formulas above
and, for R600 and later, (reference clock in 10 kHz * 10) / 50. That function is never called in that release, and the mainline
driver never runs that table, so the formula is untested; it is recorded only as a lead for the RS600/R600 gap in section 19 of the
main document.

Pin select (value of bits 4:3) per family and DDC register:

| Families | 0x60 VGA_DDC | 0x64 DVI_DDC | 0x68 MONID | 0x6c CRT2_DDC |
|---|---|---|---|---|
| R100, RV100, RS100, RV200, RS200, RS300 | not usable | engine's only line (no select) | not usable | not usable |
| R200 | not usable | 0 | 2 | not usable |
| RV250, RV280 | 1 | 0 | not usable | 2 |
| R300, R350 | 0 | 2 | not usable | not usable |
| RV350, RV380, R420, R423, RV410, RS400, RS480 | 0 | 1 | 2 | not usable |

The COMBIOS code marks which lines may use the engine at all: R100 class only DVI_DDC; R200 DVI_DDC and MONID; RV250/RV280 VGA, DVI
and CRT2; R300/R350 VGA and DVI; RV350, RV380, RS400, RS480 VGA and DVI (not MONID, which the driver found unreliable with the
engine).

Transfer (both register sets behave the same):

1. Take the hardware-I2C lock and the power-management lock (the engine clock must not change during the transfer); on ATOM boards set
   ATOM_S6_HW_I2C_BUSY_STATE in BIOS scratch 6.
2. Start word = prescale << 16 | DRIVE_EN | START | STOP | GO, plus the pin select for a DDC line. Reset word = DONE | NACK | HALT |
   SOFT_RST.
3. Probe (a single message of length 0): I2C_CNTL_0 = reset word; I2C_DATA = 7-bit address << 1; I2C_DATA = 0; I2C_CNTL_1 = one data
   byte | one address byte << 4 | EN | 48 << 24; I2C_CNTL_0 = start word. Poll: up to 32 times, wait 10 µs and read I2C_CNTL_0; while
   GO is set keep polling; when GO is clear, DONE means success, anything else is an error (write the read value | ABORT back and
   fail).
4. Data: every byte is its own transaction. Write byte: reset word, I2C_DATA = address << 1, I2C_DATA = byte, I2C_CNTL_1 as in the
   probe, I2C_CNTL_0 = start word, poll. Read byte: reset word, I2C_DATA = (address << 1) | 1, I2C_CNTL_1 as in the probe,
   I2C_CNTL_0 = start word | RECEIVE, poll, then the byte is I2C_DATA & 0xff.
5. Finish (also after an error): I2C_CNTL_0 = 0, I2C_CNTL_1 = 0, I2C_CNTL_0 = reset word; clear the BIOS scratch busy flag; release
   the locks.

If all 32 polls still see GO set, the reference driver goes on as if the byte had completed (no error is returned). A new driver
should treat that as a time-out.

### 10.2 R500 DC_I2C engine (RV515 to R580)

Registers (`r500_reg.h`):

| Register | Offset | Fields |
|---|---|---|
| DC_I2C_STATUS1 | 0x7d30 | DONE 0x1, NACK 0x2, HALT 0x4, GO 0x8 |
| DC_I2C_RESET | 0x7d34 | SOFT_RESET 0x1, ABORT 0x100 |
| DC_I2C_CONTROL1 | 0x7d38 | START 0x1, STOP 0x2, RECEIVE 0x4, EN 0x100, pin select bits 17:16 (DDC1 0, DDC2 1, DDC3 2) |
| DC_I2C_CONTROL2 | 0x7d3c | address count bits 7:0, data count bits 15:8, prescale bits 31:16 |
| DC_I2C_CONTROL3 | 0x7d40 | DATA_DRIVE_EN 0x1, DATA_DRIVE_SEL 0x2, CLK_DRIVE_EN 0x80, read intra-byte delay bits 15:8, write intra-byte delay bits 23:16 (both left 0), time limit bits 31:24 |
| DC_I2C_DATA | 0x7d44 | one byte per access (a 15-byte buffer) |
| DC_I2C_INTERRUPT_CONTROL | 0x7d48 | STATUS 0x1, ACK 0x100, ENABLE 0x10000 |
| DC_I2C_ARBITRATION | 0x7d50 | SW_WANTS_TO_USE_I2C 0x1, SW_CAN_USE_I2C 0x2, SW_DONE_USING_I2C 0x100, HW_NEEDS_I2C 0x200, ABORT_HDCP_I2C 0x10000, HW_USING_I2C 0x20000 |

The DDC lines are the R500 GPIO pairs DC_GPIO_DDC1 (mask register 0x7e40), DDC2 (0x7e50) and DDC3 (0x7e60); other lines cannot use
the engine.

1. Take the locks. Clear the line's clock and data bits in its mask, A and enable registers (reading back after each write). Set
   ATOM_S6_HW_I2C_BUSY_STATE in BIOS scratch 6. Save DC_I2C_CONTROL1 and the register at 0x494, then set bit 0 of 0x494.
2. DC_I2C_ARBITRATION = SW_WANTS_TO_USE_I2C; poll up to 50 times, 1 µs apart, for SW_CAN_USE_I2C; fail with "busy" otherwise.
3. Control word = START | STOP | EN | pin select << 16.
4. Probe: STATUS1 = DONE | NACK | HALT (clear); RESET = SOFT_RESET, wait 1 µs, RESET = 0; DATA = address << 1; DATA = 0; CONTROL3 =
   48 << 24; CONTROL2 = 1 | 1 << 8 | prescale << 16; CONTROL1 = control word; STATUS1 = GO. Poll up to 200 times, 50 µs apart: GO set
   keeps polling; GO clear with DONE is success; otherwise RESET = ABORT and fail.
5. Read message: in chunks of at most 15 bytes: clear STATUS1 and soft-reset as above; DATA = (address << 1) | 1; CONTROL3 = 48 << 24;
   CONTROL2 = 1 | count << 8 | prescale << 16; CONTROL1 = control word | RECEIVE; STATUS1 = GO; poll; then read count bytes from DATA.
6. Write message: in chunks of at most 15 bytes: clear and reset; DATA = address << 1, then each data byte; CONTROL3, CONTROL2 as for
   reads; CONTROL1 = control word; STATUS1 = GO; poll.
7. Finish (also on error): clear STATUS1, soft-reset, DC_I2C_ARBITRATION = SW_DONE_USING_I2C, restore DC_I2C_CONTROL1 and 0x494,
   clear the BIOS scratch busy flag, release the locks.

Every chunk is sent with START and STOP, so a write-then-read (register address, then data) becomes two separate transactions with a
STOP between them, not a repeated start. Both I2C engines behave this way in the reference driver.
