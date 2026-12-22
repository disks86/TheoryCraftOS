# AMD Display Core: programming sequences

Companion to [DisplayCore.md](DisplayCore.md). It gives, step by step, the sequences that the main document only
names: the 128b/132b DisplayPort and HDMI FRL encoders, display writeback, the DCN 3+ colour LUTs, PSR, Replay and
IPS, firmware-assisted memory clock switching (FAMS, SubVP), USB4 DisplayPort tunnelling (DPIA) and the DCE pixel PLL
divider search. Register and field names are those of the register companions
([DisplayCore.RegistersDcn31.md](DisplayCore.RegistersDcn31.md) and the others); DMUB command layouts are in
[DisplayCore.DmubInterface.md](DisplayCore.DmubInterface.md). Unless a section says otherwise the reference is Linux
7.4-rc7 (`drivers/gpu/drm/amd/display/`); the files are listed in section 9.

Conventions: "wait X = v (a × b)" means poll the field every a until it reads v, at most b times. Instance numbers
(`<n>`) are the engine instance of the block named.

## 1. DisplayPort 128b/132b (HPO DP, DCN 3.1+)

### 1.1 Blocks and clocks

- One HPO DP link encoder per 128b/132b link (`DP_LINK_ENC_*`, `DP_DPHY_SYM32_*`) and up to four HPO DP stream
  encoders (`DP_STREAM_ENC_*`, `DP_SYM32_ENC_*`, `DP_STREAM_MAPPER_*`); counts per version are in
  [DisplayCore.Tables.md](DisplayCore.Tables.md) section 1.
- The OTG drives the HPO DP path when `OTG_CONTROL.OTG_OUT_MUX` = 2.
- Clocks for a stream (DCCG, done by the hardware sequencer when the stream is enabled):
  1. Select DTBCLK0 as the OTG's DTBCLK_P source.
  2. Program the DTBCLK DTO for the OTG (pixel rate, [DisplayCore.md](DisplayCore.md) section 12.7).
  3. DPSTREAMCLK: DCN 3.1 sets `DPSTREAMCLK_CNTL.DPSTREAMCLK_PIPE<otg>_EN` = 1. DCN 3.1.4 and later select the DTBCLK_P
     source first, then set `DPSTREAMCLK<hpo>_EN` = 1 and `DPSTREAMCLK<hpo>_SRC_SEL` = OTG instance.
  4. `SYMCLK32_SE_CNTL` {`SYMCLK32_SE<n>_SRC_SEL` = PHYD32CLK index of the PHY (A..G = 0..6), `SYMCLK32_SE<n>_EN` = 1}.
     On Yellow Carp B0 the PHY mux remaps C to F and D to G, so those PHYs use indices 5 and 6. Disable writes
     SRC_SEL 0 and EN 0.
- The per-link `SYMCLK32_LE_CNTL` {`SYMCLK32_LE<n>_SRC_SEL`, `SYMCLK32_LE<n>_EN`} exists, but the 7.4 driver never
  writes it; the link-side symbol clock comes up through the VBIOS transmitter call. Optional clock gating bits are in
  `DCCG_GATE_DISABLE_CNTL3`.

### 1.2 Link encoder

PHY: the VBIOS `DIG1TransmitterControl` ([AtomBios.md](AtomBios.md)) with action ENABLE, signal DP MST, the lane
count, `pixel_clock` = link rate × 1000 (link rate in units of 10 Mb/s per lane, so UHBR10 = 1000), and
`hpo_engine_id` = HPO_DP_0 + link encoder instance. SET_VOLTAGE_AND_PREEMPHASIS carries the TX FFE preset per lane in
the lane settings; DISABLE turns the PHY off.

Encoder enable (the helper exists in 7.4 but the PHY path above does the PHY part):

1. Read `DP_DPHY_SYM32_STATUS.STATUS` (whether the DPHY is already running).
2. `DP_LINK_ENC_CLOCK_CONTROL.DP_LINK_ENC_CLOCK_EN` = 1.
3. If it was not running, pulse `DP_DPHY_SYM32_CONTROL.DPHY_RESET` 1 then 0.
4. `DP_DPHY_SYM32_CONTROL` {`DPHY_ENABLE` = 1, `PRECODER_ENABLE` = 1, `NUM_LANES` = 0, 1 or 3 for 1, 2 or 4 lanes}.

Disable: `DPHY_ENABLE` = 0, then the clock enable = 0.

Training and test patterns (`DP_DPHY_SYM32_CONTROL.MODE`): 0 = TPS1 training, 1 = TPS2 training, 2 = link active,
3 = test pattern. In mode 3 each lane takes `DP_DPHY_SYM32_TP_CONFIG.TP_SELECT<lane>`: 0 TPS1, 1 TPS2, 2 PRBS,
3 custom, 4 square wave; for PRBS `TP_PRBS_SEL<lane>`: 0 PRBS7, 1 PRBS9, 2 PRBS11, 3 PRBS15, 4 PRBS23, 5 PRBS31. The
264-bit custom pattern goes into `DP_DPHY_SYM32_TP_CUSTOM0..10`, three bytes per register, least significant byte
first. The square wave uses `DP_DPHY_SYM32_TP_SQ_PULSE.TP_SQ_PULSE_WIDTH`.

On USB-C ports, `RDPCSTX_PHY_CNTL6.RDPCS_PHY_DPALT_DISABLE` = 0 means the PHY is in DP alternate mode.

### 1.3 Stream encoder

Enable:

1. `DP_STREAM_ENC_CLOCK_CONTROL.DP_STREAM_ENC_CLOCK_EN` = 1.
2. `DP_SYM32_ENC_CONTROL.DP_SYM32_ENC_RESET` = 1; wait `DP_SYM32_ENC_RESET_DONE` = 1 (1 µs × 10); RESET = 0; wait
   RESET_DONE = 0.
3. `DP_SYM32_ENC_CONTROL.DP_SYM32_ENC_ENABLE` = 1.
4. Map the stream to its link: `DP_STREAM_MAPPER_CONTROL<se>.DP_STREAM_LINK_TARGET` = HPO link encoder instance.

Unblank (after the link is trained and the payload allocated, section 1.6):

1. `DP_STREAM_ENC_INPUT_MUX_CONTROL.DP_STREAM_ENC_INPUT_MUX_PIXEL_STREAM_SOURCE_SEL` = OTG instance.
2. `DP_SYM32_ENC_VID_STREAM_CONTROL.VID_STREAM_ENABLE` = 1.
3. Pixel-to-symbol FIFO: `DP_SYM32_ENC_VID_FIFO_CONTROL.PIXEL_TO_SYMBOL_FIFO_RESET` = 1, wait `..._RESET_DONE` = 1;
   RESET = 0, wait RESET_DONE = 0; `PIXEL_TO_SYMBOL_FIFO_ENABLE` = 1.
4. Clock-ramp-adjuster FIFO (`DP_STREAM_ENC_CLOCK_RAMP_ADJUSTER_FIFO_STATUS_CONTROL0`): the same reset pulse with its
   own RESET/RESET_DONE pair.
5. Enable the CRC if wanted; then the ramp-adjuster `FIFO_ENABLE` = 1.

Blank: `VID_STREAM_ENABLE` = 0; wait `VID_STREAM_STATUS` = 0 (10 µs × 5000); `SDP_STREAM_ENABLE` = 0;
`PIXEL_TO_SYMBOL_FIFO_ENABLE` = 0; ramp-adjuster FIFO enable = 0. (Stopping only the info packets, which clears the
continuous-transmission bits of GSP slots 0, 2 and 3, leaves `SDP_STREAM_ENABLE` on while any audio packet type,
ASP/ATP/AIP/ACM, is still enabled in `DP_SYM32_ENC_SDP_AUDIO_CONTROL0`.)
Disable: `DP_SYM32_ENC_ENABLE` = 0, then the clock enable = 0.

Pixel format (`DP_SYM32_ENC_VID_PIXEL_FORMAT`): `PIXEL_ENCODING_TYPE` = 1 for a DSC-compressed stream, else 0;
`UNCOMPRESSED_PIXEL_ENCODING` 0 = RGB or YCbCr 4:4:4, 1 = 4:2:2, 2 = 4:2:0, 3 = Y-only; `UNCOMPRESSED_COMPONENT_DEPTH`
0..3 = 6, 8, 10, 12 bpc. The MSA and pixel-format double-buffer enables (`DP_SYM32_ENC_VID_PIXEL_FORMAT_DOUBLE_BUFFER_
CONTROL`, `DP_SYM32_ENC_VID_MSA_DOUBLE_BUFFER_CONTROL`) are set only when the format of a running stream changes.

Hblank: `DP_SYM32_ENC_HBLANK_CONTROL.HBLANK_MINIMUM_SYMBOL_WIDTH` = floor(h_blank_time / MTP_time × avg_slots), where
MTP_time = 64 × 128 / link bandwidth (kb/s, giving ms) and avg_slots the average slots per MTP (section 1.6).

### 1.4 MSA

The main stream attributes go into nine registers `DP_SYM32_ENC_VID_MSA0..8`; each holds one byte per lane, lane 0
in [7:0], lane 1 in [15:8], lane 2 in [23:16], lane 3 in [31:24]:

| Register | Lane 0 | Lane 1 | Lane 2 | Lane 3 |
|---|---|---|---|---|
| MSA0 | 0 | 0 | 0 | VFREQ[47:40] |
| MSA1 | 0 | 0 | 0 | VFREQ[39:32] |
| MSA2 | 0 | 0 | 0 | VFREQ[31:24] |
| MSA3 | Htotal[15:8] | Hstart[15:8] | Hwidth[15:8] | VFREQ[23:16] |
| MSA4 | Htotal[7:0] | Hstart[7:0] | Hwidth[7:0] | VFREQ[15:8] |
| MSA5 | Vtotal[15:8] | Vstart[15:8] | Vheight[15:8] | VFREQ[7:0] |
| MSA6 | Vtotal[7:0] | Vstart[7:0] | Vheight[7:0] | MISC0 |
| MSA7 | HSP << 7 \| HSW[14:8] | VSP << 7 \| VSW[14:8] | 0 | MISC1 |
| MSA8 | HSW[7:0] | VSW[7:0] | 0 | 0 |

- VFREQ is the pixel clock in Hz. Hstart = hsync width + back porch; Vstart = v_total - borders - v_active - v_front.
  HSP/VSP = 1 for negative sync polarity. Interlaced timings are not supported on this path.
- MISC0: [7:5] component depth code, bit 1 = 4:2:2, bit 2 = YCbCr 4:4:4, bit 3 = limited range / YCbCr, bit 4 = BT.709.
- MISC1: bit 6 = colorimetry carried in the VSC SDP (used for 4:2:0 and extended colorimetry), bit 7 = Y-only.

### 1.5 Secondary data packets

Generic SDP slots (GSP): 0 VSC, 2 SPD, 3 HDR static metadata (unless the firmware owns it), 4 the "immediate" slot,
5 adaptive-sync (`DP_SYM32_ENC_SDP_GSP_CONTROL5` {`GSP_SOF_REFERENCE` = 1, `GSP_TRANSMISSION_LINE_NUMBER`}). A slot is
sent every frame when `GSP_VIDEO_CONTINUOUS_TRANSMISSION_ENABLE` is set in its `GSP_CONTROL<n>`; `SDP_STREAM_ENABLE`
= 1 in `DP_SYM32_ENC_SDP_CONTROL` turns packet transmission on.

DSC PPS: `DP_SYM32_ENC_SDP_GSP_CONTROL11.GSP_PAYLOAD_SIZE` = 3 (128 bytes over four slots); header bytes HB0..3 = 0,
0x10 (PPS), 127, 0; slots 11 to 14 hold PPS bytes 0..31, 32..63, 64..95, 96..127; transmission line 2;
`DP_SYM32_ENC_VID_VBID_CONTROL` {`VBID_6_COMPRESSEDSTREAM_FLAG_SOF_REFERENCE` = 0, `..._LINE_NUMBER` = 3} (the VB-ID
"compressed" flag must come after the PPS); continuous transmission = 1; `SDP_STREAM_ENABLE` = 1. Disable: continuous =
0, payload size = 0.

Audio: `DP_STREAM_ENC_AUDIO_CONTROL` {`DP_STREAM_ENC_INPUT_MUX_AUDIO_STREAM_SOURCE_SEL` = Azalia stream instance,
`DP_STREAM_ENC_APG_CLOCK_EN` = 1 where the field exists (it is absent on DCN 3.1.2)}; enable ASP, ATP and AIP in `DP_SYM32_ENC_SDP_AUDIO_CONTROL0`; `SDP_STREAM_ENABLE` = 1.

### 1.6 Bandwidth, VC payload and ACT

- Link bandwidth (kb/s) = link rate (10 Mb/s units) × 10000 × lanes × 0.9671 (128b/132b efficiency).
- SST: average slots per MTP = stream bandwidth / (link bandwidth / 64); slot count = ceil(average), at most 64.
- MST: PBN per slot = (link bandwidth kb/s / 8000) / 54; a stream's PBN = kb/s × 64 / (54 × 8 × 1000).

Allocation order for SST on 128b/132b (MST uses the same steps with the topology's payload table):

1. Sink payload table: write DPCD 0x2C0 (PAYLOAD_TABLE_UPDATE_STATUS) = 1 (clear "updated"); write 0x1C0 = VC id 1,
   0x1C1 = start slot 0, 0x1C2 = slot count; poll 0x2C0 bit 0 (table updated) every 5 ms, 30 times.
2. Source time-slot table: `DP_DPHY_SYM32_SAT_VC<k>` {`SAT_STREAM_SOURCE<k>` = HPO stream encoder instance,
   `SAT_SLOT_COUNT<k>` = slots}; `DP_DPHY_SYM32_SAT_UPDATE.SAT_UPDATE` = 1 (1 = apply with the next ACT, 2 = apply at
   once); wait `DP_DPHY_SYM32_STATUS.SAT_UPDATE_PENDING` = 0 (100 µs × 200; measured 109 to 868 µs).
3. ACT: poll DPCD 0x2C0 bit 1 (ACT handled) every 5 ms, 30 times; stop early if clock recovery, channel equalisation,
   symbol lock or interlane alignment is lost.
4. VC rate: `DP_DPHY_SYM32_VC_RATE_CNTL<se>` {`STREAM_VC_RATE_X` = floor(average slots), `STREAM_VC_RATE_Y` =
   ceil(fraction × 2^25)}; if Y overflows 25 bits, carry into X. Wait `DP_DPHY_SYM32_STATUS.RATE_UPDATE_PENDING` = 0 (1 µs × 10).
5. Hblank minimum symbol width (section 1.3).

## 2. HDMI 2.1 FRL (HPO FRL, DCN 3.0+ except 3.0.1)

### 2.1 SCDC registers used (I2C address 0x54)

| Offset | Name | Fields used |
|---|---|---|
| 0x01 | Sink version | 0 = sink without FRL |
| 0x02 | Source version | written 1 when the sink version is 1 |
| 0x10 | Update flags 0 | STATUS_UPDATE 0, CED_UPDATE 1, RR_TEST 2, SOURCE_TEST_UPDATE 3, FRL_START 4, FLT_UPDATE 5, RSED_UPDATE 6; a flag is cleared by writing 1 to it |
| 0x20 | TMDS configuration | (TMDS scrambling, not used with FRL) |
| 0x21 | Scrambler status | |
| 0x30 | Configuration 0 | RR_ENABLE 0, FLT_NO_RETRAIN 1 |
| 0x31 | Configuration 1 | FRL_RATE [3:0], FFE_LEVELS [7:4] |
| 0x35 | Source test request | TXFFE_PRESHOOT 1, TXFFE_DEEMPHASIS 2, TXFFE_NOFFE 3, FLT_NO_TIMEOUT 5, DSC_FRL_MAX 6, FRL_MAX 7 |
| 0x40 | Status flags 0 | CLOCK_DETECTED 0, CH0/1/2_LOCKED 1..3, LANE3_LOCKED 4, FLT_READY 6, DSC_DECODE_FAIL 7 |
| 0x41, 0x42 | Link training pattern request | four bits per lane: lane 0 = 0x41 [3:0], lane 1 = 0x41 [7:4], lane 2 = 0x42 [3:0], lane 3 = 0x42 [7:4] |
| 0x50.. | Character error detection | |
| 0xC0 | Test configuration | |
| 0xD0.., 0xDB.. | Manufacturer OUI, device id | |

### 2.2 Rates

| FRL_RATE | Rate | Lanes | Link (character) clock, kHz |
|---|---|---|---|
| 0 | FRL off | - | - |
| 1 | 3 Gb/s | 3 | 166667 |
| 2 | 6 Gb/s | 3 | 333333 |
| 3 | 6 Gb/s | 4 | 333333 |
| 4 | 8 Gb/s | 4 | 444444 |
| 5 | 10 Gb/s | 4 | 555555 |
| 6 | 12 Gb/s | 4 | 666667 |
| 7 | 16 Gb/s | 4 | 888889 |
| 8 | 20 Gb/s | 4 | 1111111 |
| 9 | 24 Gb/s | 4 | 1333333 |

The link capability is the lower of the encoder's flags (`IS_FRL_8G_CAPABLE` .. `IS_FRL_20G_CAPABLE` from the
encoder caps) and the sink's maximum FRL rate from the HDMI Forum EDID block; if the sink maximum is below 6 Gb/s × 4
the link uses 3 lanes.

### 2.3 Link bring-up order

1. VBIOS `DIG1TransmitterControl` ENABLE with signal HDMI FRL, the combo PHY PLL of the transmitter (UNIPHY A..F =
   COMBO_PHY_PLL0..5), the link clock of section 2.2, the lane count and the HPO engine id.
2. HPO FRL link encoder setup:
   1. On parts with IPS v2: `HDMI_FRL_ENC_MEM_CTRL.METERBUFFER_MEM_PWR_DIS` = 1, wait `METERBUFFER_MEM_PWR_STATE`
      = 0.
   2. `HDMI_LINK_ENC_CLK_CTRL.HDMI_LINK_ENC_CLOCK_EN` = 1.
   3. `HDMI_FRL_ENC_CONFIG.HDMI_LINK_LANE_COUNT` = 0 for 3 lanes, 1 for 4.
   4. `HDMI_LINK_ENC_CONTROL` {`HDMI_LINK_ENC_ENABLE` = 0, `HDMI_LINK_ENC_SOFT_RESET` = 1}; then SOFT_RESET = 0; then
      ENABLE = 1.
3. Link training (section 2.4).
4. Program the DTBCLK DTO for the pixel rate.
5. Enable the output: `HDMI_FRL_ENC_CONFIG.HDMI_LINK_TRAINING_ENABLE` = 0. If the sink's EDID asks for it (the
   HF-VSDB "RC compression" workaround) set `HDMI_FRL_ENC_CONFIG2.HDMI_LINK_RC_COMPRESS_DISABLE` = 1.
6. Wait for FRL start (unless FLT_NO_TIMEOUT is set): poll SCDC 0x10 every 2 ms, 100 times; on FRL_START clear it and
   go on; on FLT_UPDATE clear it and stop polling as well (the retrain is then left to the HPD RX handling below). If
   neither flag appears within the 100 polls the driver goes on regardless.
7. HDMISTREAMCLK: DCN 3.1 `HDMISTREAMCLK_CNTL` {`HDMISTREAMCLK0_SRC_SEL` = 1 (DTBCLK0; 0 = reference clock),
   `HDMISTREAMCLK0_DTO_FORCE_DIS` = 1}; DCN 3.2 and later select the OTG's DTBCLK_P source, then
   {`HDMISTREAMCLK0_EN` = 1, `HDMISTREAMCLK0_SRC_SEL` = OTG instance, `HDMISTREAMCLK0_DTO_FORCE_DIS` = 1}.
8. Stream encoder enable (section 2.5).

The DCCG has a helper for `HDMICHARCLK<n>_CLOCK_CNTL` {`HDMICHARCLK<n>_EN` = 1, `HDMICHARCLK<n>_SRC_SEL` = PHY PLL}
with `PHY<x>SYMCLK_CLOCK_CNTL` {`FORCE_EN` = 1, `FORCE_SRC_SEL` = 1}, but 7.4 never calls it; the VBIOS transmitter
call sets the character clock up.

Link encoder disable: `HDMI_FRL_ENC_CONFIG` {`HDMI_LINK_TRAINING_ENABLE` = 1, all lane patterns 0};
`HDMI_LINK_ENC_ENABLE` = 0; `HDMI_LINK_ENC_CLOCK_EN` = 0; `HDMI_LINK_RC_COMPRESS_DISABLE` = 0.

### 2.4 Training

One attempt at a rate:

1. If SCDC 0x35 has FLT_NO_TIMEOUT set and the driver's no-timeout test flag is on, run the test mode instead (the
   sink drives the patterns without time limits).
2. If SCDC 0x31 FRL_RATE is not 0, write 0. Read the sink version (0x01): 0 means no FRL, fall back to TMDS. If it is
   1, write 1 to the source version (0x02).
3. Poll 0x40 FLT_READY every 2 ms for up to 220 ms. Then clear FLT_UPDATE in 0x10 and start with FFE level 0, the TX
   FFE type taken from the 0x35 TXFFE bits.
4. Write 0x31 = rate | max_ffe << 4. The maximum FFE level is 7 above 12 Gb/s, else 3 (a debug option can lower it).
5. Poll 0x10 every 2 ms for up to 220 ms (320 ms at 16 Gb/s and above). Whenever FLT_UPDATE is set: read 0x41/0x42,
   clear FLT_UPDATE, and act on the four lane requests:
   - all lanes 0 (on 3 lanes, lane 3 counts as satisfied): success;
   - any lane 0xF: give up this rate (drop rate);
   - any lane 0xE: move to the next FFE level (back to 0 past the maximum) and keep the patterns; with an FFE limit
     of 0, drop the rate;
   - any lane 3: keep going with the current patterns;
   - otherwise for each lane with a request 1..8: `HDMI_FRL_ENC_CONFIG.HDMI_LINK_LANE<n>_TRAINING_PATTERN` = request -
     1, with `HDMI_LINK_TRAINING_ENABLE` = 1.
6. On timeout: write 0x31 = 0 and report a timeout.

Retries and fallback: up to 3 attempts (or the platform's preferred count) 200 ms apart; after a failure drop one rate
step, switching to 3 lanes below 6 Gb/s × 4, and disable the link output between attempts.

At run time, an HPD RX (or a poll) reads 0x10: FRL_START is cleared; FLT_UPDATE starts a retrain (0xE requests adjust
FFE only); SOURCE_TEST_UPDATE re-reads 0x35.

### 2.5 Stream encoder

Enable:

1. `HDMI_STREAM_ENC_CLOCK_CONTROL.HDMI_STREAM_ENC_CLOCK_EN` = 1.
2. `HDMI_TB_ENC_CONTROL` {`HDMI_RESET` = 1, `HDMI_TB_ENC_EN` = 0}; wait `HDMI_RESET_DONE` = 1 (10 µs × 100);
   `HDMI_RESET` = 0.
3. Enable the CRC (`HDMI_TB_ENC_CRC_CNTL` {`HDMI_CRC_EN` = 1, `HDMI_CRC_CONT_EN` = 1}).
4. `HDMI_STREAM_ENC_CLOCK_RAMP_ADJUSTER_FIFO_STATUS_CONTROL2.FIFO_DB_DISABLE` = 1 (not on DCN 4.0.1);
   `HDMI_TB_ENC_DB_CONTROL.HDMI_DB_DISABLE` = 1.
5. `HDMI_STREAM_ENC_INPUT_MUX_CONTROL.HDMI_STREAM_ENC_INPUT_MUX_SOURCE_SEL` = OTG instance.

Attributes:

- `HDMI_TB_ENC_PIXEL_FORMAT` {`HDMI_PIXEL_ENCODING` 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0; `HDMI_DEEP_COLOR_DEPTH` 0/1/2 =
  8/10/12 bpc; `HDMI_DEEP_COLOR_ENABLE` = 1 for 10 and 12 bpc except with 4:2:2, 0 for 8 bpc}; the ramp-adjuster FIFO's `FIFO_PIXEL_ENCODING` matches.
- `FIFO_ODM_COMBINE_MODE` (and `HDMI_ODM_COMBINE_MODE` where present) = 0, 1 or 3 for 1, 2 or 4 ODM segments.
- `HDMI_TB_ENC_H_ACTIVE_BLANK` {`HDMI_H_ACTIVE`, `HDMI_H_BLANK`}, both halved for 4:2:0 and 4:2:2.
- `HDMI_TB_ENC_MODE.HDMI_BORROW_MODE` (0 none, 1 borrow from active, 2 borrow from blank),
  `HDMI_TB_ENC_PACKET_CONTROL.HDMI_MAX_PACKETS_PER_LINE` and `HDMI_TB_ENC_HC_ACTIVE_BLANK` {`HDMI_HC_ACTIVE`, `HDMI_HC_BLANK`}: the tribyte
  targets from the FRL capacity computation (HDMI 2.1 section 7.7 model, done by the driver's FRL capacity helper).
- General control: GC continuous and send = 1, ACP send = 0, audio info frame send = 1 on line 2, AVMUTE = 0. With DSC
  the GCP deep-colour fields are 0.

Unblank: ramp FIFO_ENABLE = 0; FIFO_RESET = 1, wait FIFO_RESET_DONE = 1 (10 µs × 1000); FIFO_RESET = 0, wait
RESET_DONE = 0; `HDMI_TB_ENC_EN` = 1; FIFO_ENABLE = 1. The unblank pixel clock is the pixel clock divided by 4 for
four-OPP ODM and by 2 for two-pixel-per-clock or two-way ODM.

Blank: FIFO_ENABLE = 0 and FIFO_ODM_COMBINE_MODE = 0; `HDMI_TB_ENC_EN` = 0; stream clock off.

Info packets (VPG slots, each with `HDMI_GENERIC<n>_CONT`/`_SEND` in `HDMI_TB_ENC_GENERIC_PACKET_CONTROL0` for slots
0..7 and `..._CONTROL1` for 8..14, and the line number `HDMI_GENERIC<n>_LINE` = 2):

| Slot | Packet |
|---|---|
| 0 | AVI info frame |
| 1 | HDMI vendor info frame |
| 2 | gamut metadata |
| 3 | SPD |
| 4 | HDR static metadata (Dynamic Range and Mastering) |
| 5..10 | DSC PPS as CVTEM (section 2.6) |
| 11 | HDMI Forum vendor info frame |
| 12 | VTEM (variable refresh) |

DCN 4.0.1 adds dynamic metadata fetched from memory: `DME_CONTROL` {`METADATA_HUBP_REQUESTOR_ID` = HUBP,
`METADATA_STREAM_TYPE` = 1 for Dolby Vision, else 0}; `HDMI_TB_ENC_METADATA_PACKET_CONTROL`
{`HDMI_METADATA_PACKET_ENABLE` = 1, `HDMI_METADATA_PACKET_LINE_REFERENCE` = 0, `HDMI_METADATA_PACKET_LINE` = 2}; then
`DME_CONTROL.METADATA_ENGINE_EN` = 1. Disable clears the engine enable, then the packet enable.

Audio clock regeneration: `HDMI_TB_ENC_ACR_PACKET_CONTROL` {`HDMI_ACR_AUTO_SEND` = 1, `HDMI_ACR_SOURCE` = 0,
`HDMI_ACR_AUDIO_PRIORITY` = 0}. N and CTS follow the FRL character clock (the table also matches the clocks 1 kHz
away: 166666, 333334, 444445, 555556, 666666):

| Character clock (kHz) | N 32 kHz | CTS 32 kHz | N 44.1 kHz | CTS 44.1 kHz | N 48 kHz | CTS 48 kHz |
|---|---|---|---|---|---|---|
| 166667 | 4224 | 171875 | 5292 | 156250 | 5760 | 156250 |
| 333333 | 4032 | 328125 | 5292 | 312500 | 6048 | 328125 |
| 444444 | 4032 | 437500 | 3969 | 312500 | 6048 | 437500 |
| 555555 | 3456 | 468750 | 3969 | 390625 | 5184 | 468750 |
| 666667 | 3072 | 500000 | 3969 | 468750 | 4752 | 515625 |

The values go into `HDMI_TB_ENC_ACR_32_0.HDMI_ACR_CTS_32`, `HDMI_TB_ENC_ACR_32_1.HDMI_ACR_N_32` and the `_44_` and
`_48_` pairs. Every row satisfies CTS = character clock × N / (128 × audio rate), the usual ACR relation. The 7.4 table has no entry
for the 16, 20 and 24 Gb/s character clocks (888889, 1111111 and 1333333 kHz); the driver hits a debug break there and
programs N = CTS = 0. The recommended N values for those rates are in the HDMI 2.1 specification, which is not public
(section 19 of [DisplayCore.md](DisplayCore.md)).


### 2.6 DSC over FRL: PPS in CVTEM packets

With DSC, `FIFO_DSC_MODE` and `HDMI_DSC_MODE` = 1 for 4:4:4 or simple 4:2:2, 2 for native 4:2:0 or 4:2:2, and the
128-byte PPS plus the timing the sink needs travel as a compressed-video transport extended metadata packet (CVTEM)
in generic slots 5..10. Every packet has HB0 = 0x7F. Packet *i* goes into slot 5 + *i*:

| Packet | HB1 | HB2 | Payload bytes |
|---|---|---|---|
| 0 | bit 7 (First) | 0 | SB0 = bit 1 Sync, bit 2 VFR, bit 7 New; SB2 = Organization_ID 1 (VESA); SB4 = Data_Set_Tag low byte 2; SB6 = Data_Set_Length low byte 136; SB7..SB27 = PPS bytes 0..20 |
| 1 | 0 | 1 | SB0..SB27 = PPS bytes 21..48 |
| 2 | 0 | 2 | PPS bytes 49..76 |
| 3 | 0 | 3 | PPS bytes 77..104 |
| 4 | 0 | 4 | SB0..SB22 = PPS bytes 105..127; SB23/SB24 = Hfront low/high; SB25/SB26 = Hsync low/high; SB27 = Hback low |
| 5 | bit 6 (Last) | 5 | SB0 = Hback high; SB1/SB2 = HCactive_bytes low/high |

- Hback = h_total - (h_addressable + borders) - h_sync - h_front.
- HCactive_bytes = slices per line × ceil(slice width × bits per pixel (×16 units) / 8 / 16).
- SB1, SB3 and SB5 (reserved, Data_Set_Tag high byte, Data_Set_Length high byte) are 0. The 7.4 driver builds all six
  packets in one buffer without clearing it, so packet 5 carries leftover bytes of packet 4 in SB3..SB27, and the
  rewrite of packet 0 below carries leftover bytes in SB1, SB3 and SB5; a new driver should send zeros there.
- Write all six packets with New set in packet 0, then rewrite packet 0 with New cleared, so the sink sees one "new"
  marker per change.

## 3. Display writeback (DWB and MMHUBBUB/MCIF_WB)

### 3.1 Order

DCN 2.0, 2.1:

1. `OPTC DWB_SOURCE_SELECT` {`OPTC_DWB0_SOURCE_SELECT` or `OPTC_DWB1_SOURCE_SELECT`} = OTG instance, in the source
   OTG's registers.
2. MCIF_WB buffers (section 3.4), then arbitration (section 3.5).
3. `MCIF_WB_BUFMGR_SW_CONTROL.MCIF_WB_BUFMGR_ENABLE` = 1.
4. DWB enable (section 3.2).

DCN 3.0 and later:

1. Warm up the memory cache (section 3.6).
2. `MPC_DWB<n>_MUX.MPC_DWB0_MUX` = MPCC instance (the tree output to capture); 0xF disconnects.
3. MCIF_WB buffers and arbitration.
4. MCIF_WB enable.
5. DWB enable (section 3.3).

Update: (DCN 3.0+) MPC mux, buffers, arbitration, then the DWB update. Disable: DWB disable, MCIF_WB enable = 0,
then (DCN 3.0+) the MPC mux = 0xF.

### 3.2 DCN 2.0 DWB

The DCN 2.0 DWB cannot scale except for chroma subsampling: the destination size must equal the source size.

Enable:

1. `WB_ENABLE.WB_ENABLE` = 1 (not double buffered; capture still off).
2. Converter: `CNV_SOURCE_SIZE` {`CNV_SOURCE_WIDTH`, `CNV_SOURCE_HEIGHT`}; cropping `CNV_MODE.CNV_WINDOW_CROP_EN` with
   `CNV_WINDOW_START` {X, Y} and `CNV_WINDOW_SIZE` {W, H}; `CNV_MODE.CNV_FRAME_CAPTURE_RATE` (0 every frame, 1 every
   second, 2 every third, 3 every fourth); `CNV_MODE.CNV_OUT_BPC` (0 = 8, 1 = 10 bpc).
3. Scaler: `WBSCL_MODE` {`WBSCL_MODE` = output mode (0 bypass 4:4:4, 1 RGB 4:4:4, 2 YUV 4:4:4, 3 YUV 4:2:0),
   `WBSCL_OUT_BIT_DEPTH` (0 = 8, 1 = 10 bpc)}. Unless bypassed: `WBSCL_DEST_SIZE`; `WBSCL_ROUND_OFFSET`
   {`_Y_RGB` = 0x40, `_CBCR` = 0x200}; clamps `WBSCL_CLAMP_Y_RGB` and `WBSCL_CLAMP_CBCR` {upper 0x3FE, lower 0x1};
   `WBSCL_OUTSIDE_PIX_STRATEGY` = 1 (repeat edge pixels; 0 = black); horizontal and vertical filters from the cropped
   or source size to the destination (filter type select: 0 luma vertical, 1 chroma vertical, 2 luma horizontal, 3
   chroma horizontal; vertical chroma phase from the subsampling position, 0 interstitial, 1 co-sited). Where
   `WBSCL_COEF_RAM_SEL` exists, write the coefficients into the bank not in use and then swap it.
4. `CNV_MODE.CNV_FRAME_CAPTURE_EN` = 1 (double buffered).
5. `WB_WARM_UP_MODE_CTL1.GMC_WARM_UP_ENABLE` = 0.

Update: if `CNV_UPDATE.CNV_UPDATE_LOCK` is not already held, set it; program steps 2 and 3; release the lock if this
update took it. Stereo: `CNV_MODE` {`CNV_STEREO_TYPE` (0 frame packing, 3 frame sequential), `CNV_EYE_SELECTION` (1
left, 2 right; 0 when stereo is off), `CNV_STEREO_POLARITY`}. `CNV_MODE.CNV_NEW_CONTENT` flags new content.

Disable: `CNV_FRAME_CAPTURE_EN` = 0; `WB_ENABLE` = 0; pulse `WB_SOFT_RESET.WB_SOFT_RESET` 1 then 0.

### 3.3 DCN 3.0 DWB

Capabilities: 2 DWB pipes, output gamma and scaler present, no output CSC, stereo supported.

Enable:

1. `DWB_ENABLE_CLK_CTRL.DWB_ENABLE` = 1 (not double buffered).
2. Frame capture configuration: `FC_SOURCE_SIZE` {`FC_SOURCE_WIDTH`, `FC_SOURCE_HEIGHT`}; cropping
   `FC_MODE_CTRL.FC_WINDOW_CROP_EN`, `FC_WINDOW_START` {X, Y}, `FC_WINDOW_SIZE` {W, H}; `FC_MODE_CTRL.
   FC_FRAME_CAPTURE_RATE`; stereo `FC_MODE_CTRL` {`FC_EYE_SELECTION`, `FC_STEREO_EYE_POLARITY`} (0 when off).
3. HDR multiplier `DWB_HDR_MULT_COEF` (S1.6.12 floating point).
4. Gamut remap (`DWB_GAMUT_REMAP_*`, section 4.7).
5. Output gamma (`DWB_OGAM_*`, section 4.7).
6. Denormalisation: `DWB_OUT_CTRL` {`OUT_FORMAT` (0 32-bit ARGB, 1 32-bit RGBA, 2 64-bit ARGB, 3 64-bit RGBA); for the
   32-bit formats also `OUT_DENORM` (0 10 bpc, 1 8 bpc, 2 bypass), `OUT_MAX`, `OUT_MIN` (clamp)}.
7. `FC_MODE_CTRL.FC_FRAME_CAPTURE_EN` = 1 (double buffered).
8. `FC_FLOW_CTRL.FC_FIRST_PIXEL_DELAY_COUNT` = 96.

Update: take `DWB_UPDATE_CTRL.DWB_UPDATE_LOCK` if not already held, program, release. Disable: capture enable = 0,
then `DWB_ENABLE` = 0. `FC_MODE_CTRL.FC_NEW_CONTENT` flags new content.

### 3.4 MCIF_WB buffers

Addresses are given as: low register = (address bits [39:0] + 0xFE) >> 8; high register = address >> 40. The + 0xFE
(not 0xFF) means an address whose low byte is 1 is rounded down and any other unaligned address up, so buffers should
be 256-byte aligned.

1. `MCIF_WB_BUFMGR_SW_CONTROL.MCIF_WB_BUFMGR_SW_LOCK` = lock mask (one bit per buffer, normally 0).
2. For each of the four buffers *b* = 1..4: `MCIF_WB_BUF_<b>_ADDR_Y` / `_HIGH` (packed data or planar luma),
   `MCIF_WB_BUF_<b>_ADDR_C` / `_HIGH` (planar chroma); DCN 2.0 also writes the right-eye offsets
   `MCIF_WB_BUF_<b>_ADDR_Y_OFFSET` and `_C_OFFSET` = 0.
3. `MCIF_WB_BUF_LUMA_SIZE` = (luma pitch >> 8) × destination height; `MCIF_WB_BUF_CHROMA_SIZE` likewise with the chroma
   pitch (both in 256-byte units).
4. `MCIF_WB_BUFMGR_SW_CONTROL.MCIF_WB_BUF_ADDR_FENCE_EN` = 1.
5. `MCIF_WB_BUF_PITCH` {`MCIF_WB_BUF_LUMA_PITCH` = pitch >> 8, `MCIF_WB_BUF_CHROMA_PITCH` = pitch >> 8}.
6. DCN 2.0: `MCIF_WB_WARM_UP_CNTL.MCIF_WB_PITCH_SIZE_WARMUP` = warm-up pitch in 256-byte units (0x10 = 4 KiB).

Interrupts (`MCIF_WB_BUFMGR_SW_CONTROL` {`MCIF_WB_BUFMGR_SW_INT_EN`, `_SW_SLICE_INT_EN`, `_SW_OVERRUN_INT_EN`},
`MCIF_WB_BUFMGR_VCE_CONTROL` {`MCIF_WB_BUFMGR_VCE_INT_EN`, `_VCE_SLICE_INT_EN` where present}).

### 3.5 MCIF_WB arbitration

1. `MCIF_WB_ARBITRATION_CONTROL.MCIF_WB_TIME_PER_PIXEL`: DCN 2.0 writes 16 × 1000 / (pixel clock MHz) (4 fractional
   bits); DCN 3.0 writes (10^6 << 6) / pixel clock in kHz (6.6 fixed point).
2. Urgent watermarks A..D: select set *k* with `MCIF_WB_CLI_WATERMARK_MASK` = *k* (DCN 2.0 in `MCIF_WB_SCLK_CHANGE`,
   DCN 3.0 in `MCIF_WB_WATERMARK`), then write `MCIF_WB_WATERMARK.MCIF_WB_CLI_WATERMARK` = the writeback urgent
   watermark from the bandwidth model in ns (µs × 1000; formula in [DisplayCore.Dml.md](DisplayCore.Dml.md) section 7.1).
3. P-state watermarks A..D: `NB_PSTATE_CHANGE_WATERMARK_MASK` = *k* (DCN 2.0 in `MCIF_WB_NB_PSTATE_CONTROL`, DCN 3.0 in
   `MCIF_WB_NB_PSTATE_LATENCY_WATERMARK`), then `MCIF_WB_NB_PSTATE_LATENCY_WATERMARK.
   NB_PSTATE_CHANGE_REFRESH_WATERMARK` = the writeback DRAM clock change watermark in ns (DisplayCore.Dml.md section
   7.1; DCN 4.0.1 also programs the FCLK-type sets, section 7.4 there).
4. DCN 3.0: `MCIF_WB_DRAM_SPEED_CHANGE_DURATION_VBI` = the model's writeback DRAM-change end position (µs) × reference
   clock (MHz).
5. `MULTI_LEVEL_QOS_CTRL.MAX_SCALED_TIME_TO_URGENT` = buffer capacity time - urgent watermark, where:
   - DCN 2.0: time per byte = time per pixel / 4 (packed 4:4:4), × 1 (planar 4:2:0 8-bit) or × 819/1024 (P010);
     entries = 0x200 + 0x140 for packed, 0x140 for planar; capacity = entries × time per byte × 32 / 16.
   - DCN 3.0: time per byte = time per pixel / 4 (32-bit) or / 8 (64-bit); entries 0xB40; capacity = entries × time
     per byte × 32 >> 6.
   - A time per byte of 0 is replaced by 1.
6. `MCIF_WB_BUFMGR_VCE_CONTROL.MCIF_WB_BUFMGR_SLICE_SIZE` = 32 - 1 (slices of 32 lines).
7. `MCIF_WB_ARBITRATION_CONTROL.MCIF_WB_CLIENT_ARBITRATION_SLICE` = 2 (0 = 512, 1 = 1024, 2 = 2048 bytes).

### 3.6 DCN 3.0 cache warm-up

Skipped while any DWB is in an EFC transition or DRC, and when the buffers use VMID 0 (warm-up is only for buffers
in a GPU virtual address space). Either one region given by the caller (increment = region size, or the VM page size
if that is 0), or one per buffer (start = luma address, size = luma pitch × destination height, increment = VM page
size):

1. `MMHUBBUB_WARMUP_BASE_ADDR_HIGH` / `_LOW` = start address >> 5.
2. `MMHUBBUB_WARMUP_ADDR_REGION` = size >> 5.
3. `MMHUBBUB_WARMUP_CONTROL_STATUS` {`MMHUBBUB_WARMUP_EN` = 1, `MMHUBBUB_WARMUP_SW_INT_EN` = 1,
   `MMHUBBUB_WARMUP_INC_ADDR` = increment >> 5}.
4. Wait `MMHUBBUB_WARMUP_SW_INT_STATUS` = 1 (20 µs × 100); `MMHUBBUB_WARMUP_SW_INT_ACK` = 1; `MMHUBBUB_WARMUP_EN` = 0.

## 4. DCN 3.0+ colour LUTs

### 4.1 Common rules

- Every RAM LUT has two banks (A and B). Program the bank not in use, then switch to it; the switch is double
  buffered and takes effect at the next update. "In use" is read from the block's `_MODE_CURRENT`/`_SELECT_CURRENT`
  fields.
- Memory power: when the driver runs with CM memory low-power enabled, power a LUT RAM up before writing (`*_MEM_PWR_FORCE`
  = 0, wait `*_MEM_PWR_STATE` = 0, 1 µs × 5) and power it down again only after the next optimisation pass.
- PWL curves (region layout, start/end/slope registers, custom float formats) are described in
  [DisplayCore.md](DisplayCore.md) section 11.2. The DCN 3 curve helper uses, for PQ, gamma 2.2 and HLG, 32 regions of
  8 points from 2^-25 to 2^7; for other curves 12 regions of 16 points from 2^-12 to 2^0 plus one region of 2 points.
  The degamma helper uses 9 regions below 1.0 with 2^(k-1) points in region *k* (one point in the darkest).

### 4.2 DPP blend gamma (`CM_BLNDGAM_*`)

1. Next bank = A if the current mode is bypass or bank B, else B.
2. `CM_BLNDGAM_LUT_CONTROL` {`CM_BLNDGAM_LUT_WRITE_COLOR_MASK` = 7, `CM_BLNDGAM_LUT_HOST_SEL` = 0 for A, 1 for B};
   `CM_BLNDGAM_LUT_INDEX` = 0.
3. Region registers of that bank: `CM_BLNDGAM_RAM<x>_START_CNTL_B/G/R`, `_START_SLOPE_CNTL_B/G/R`, `_END_CNTL1/2_B/G/R`,
   `_REGION_0_1` .. `_REGION_32_33`.
4. Data `CM_BLNDGAM_LUT_DATA` [17:0]: base values only (no deltas). If the three channels are identical, write each
   point once with mask 7, then one extra entry = last base + last delta. Otherwise, per channel: index = 0, mask = 4
   (red), the points and the extra entry; then index = 0, mask = 2 (green); then index = 0, mask = 1 (blue).
5. `CM_BLNDGAM_CONTROL` {`CM_BLNDGAM_MODE` = 2 (RAM), `CM_BLNDGAM_SELECT` = 0 for A, 1 for B}. Bypass: `CM_BLNDGAM_MODE`
   = 0.

### 4.3 DPP shaper (`CM_SHAPER_*`)

1. Next bank = B if the current mode (`CM_SHAPER_MODE_CURRENT`: 0 bypass, 1 A, 2 B) is bypass or A, else A.
2. `CM_SHAPER_LUT_WRITE_EN_MASK` {`CM_SHAPER_LUT_WRITE_EN_MASK` = 7, `CM_SHAPER_LUT_WRITE_SEL` = 0 for A, 1 for B};
   `CM_SHAPER_LUT_INDEX` = 0.
3. Bank region registers: `CM_SHAPER_RAM<x>_START_CNTL_B/G/R` {`_EXP_REGION_START` = custom-float start x,
   `_EXP_REGION_START_SEGMENT` = 0}; `_END_CNTL_B/G/R` {`_EXP_REGION_END` = end x, `_EXP_REGION_END_BASE` = end y};
   `_REGION_0_1` .. `_REGION_32_33` {offset and log2 segment count for two regions each}.
4. Data: for each point write three words to `CM_SHAPER_LUT_DATA` [23:0], red, green, blue, each = (delta & 0x3FF) <<
   14 | (base & 0x3FFF): base U0.14, delta U0.10 (delta = next point - this point, clamped).
5. `CM_SHAPER_CONTROL.CM_SHAPER_LUT_MODE` = 1 for A, 2 for B. Bypass: 0.

### 4.4 DPP 3D LUT (`CM_3DLUT_*`)

Sizes: 17×17×17 (4913 entries) or 9×9×9 (729). The cube is split over four RAMs by entry index: entry *i* goes to RAM
*i* mod 4 at position *i* / 4, so RAM 0 holds 1229 (17³) or 183 (9³) entries and RAMs 1..3 hold 1228 or 182.
The Linux colour pipeline passes the cube in the DRM order (red index changing fastest: index = R + n × (G + n × B))
without reordering.

1. Next bank = A if `CM_3DLUT_MODE.CM_3DLUT_MODE_CURRENT` (0 bypass, 1 A, 2 B) is bypass or B, else B.
2. `CM_3DLUT_READ_WRITE_CONTROL` {`CM_3DLUT_RAM_SEL` = 0 for A, 1 for B; `CM_3DLUT_30BIT_EN` = 1 for 10-bit entries, 0
   for 12-bit}.
3. For each RAM *r* = 0..3: `CM_3DLUT_READ_WRITE_CONTROL.CM_3DLUT_WRITE_EN_MASK` = 1 << *r*; `CM_3DLUT_INDEX` = 0;
   then the entries:
   - 12-bit: two entries per three writes of `CM_3DLUT_DATA` {`CM_3DLUT_DATA0` [15:0], `CM_3DLUT_DATA1` [31:16]}: red
     of entries *k* and *k*+1 (each value << 4), then green, then blue.
   - 10-bit: one write of `CM_3DLUT_DATA_30BIT` per entry, field at [31:2] = red << 20 | green << 10 | blue (so red
     lands in [31:22], green in [21:12], blue in [11:2]).
4. `CM_3DLUT_MODE` {`CM_3DLUT_MODE` = 1 for A, 2 for B; `CM_3DLUT_SIZE` = 0 for 17³, 1 for 9³}. Bypass: mode 0.

The DCN 3.0 sequencer programs, per plane: pre-degamma or the gamma-correction (degamma) RAM, then the blend gamma,
then shaper and 3D LUT together.

### 4.5 MPC colour management, DCN 3.2+ ("MCM")

DCN 3.2 and later move the shaper, 3D LUT and a post-blend 1D LUT into the MPC, one set per MPCC
(`MPCC_MCM_SHAPER_*`, `MPCC_MCM_3DLUT_*`, `MPCC_MCM_1DLUT_*`). The programming is that of sections 4.2 to 4.4 with the
`MPCC_MCM_` names and the MPCC instance:

- 1D LUT = the blend gamma of section 4.2 (`MPCC_MCM_1DLUT_MODE` = 2, `MPCC_MCM_1DLUT_SELECT`).
- Shaper and 3D LUT as sections 4.3 and 4.4. DCN 3.2 sets `MPCC_MOVABLE_CM_LOCATION_CONTROL.
  MPCC_MOVABLE_CM_LOCATION_CNTL` = 0 (before blending) when it programs the 3D LUT mode; DCN 4.0.1 chooses 0 (before
  blend) or 1 (after blend).
- Memory power: `MPCC_MCM_MEM_PWR_CTRL` {`MPCC_MCM_1DLUT_MEM_PWR_DIS`, `_1DLUT_MEM_PWR_FORCE` (1 = force off),
  `_1DLUT_MEM_PWR_STATE`}; at init with low power enabled, `MPCC_MCM_SHAPER_MEM_LOW_PWR_MODE`,
  `MPCC_MCM_3DLUT_MEM_LOW_PWR_MODE`, `MPCC_MCM_1DLUT_MEM_LOW_PWR_MODE` and `MPCC_MEM_PWR_CTRL.
  MPCC_OGAM_MEM_LOW_PWR_MODE` = 3.
- DCN 4.0.1 separates loading from switching: write the data into a bank (with `MPCC_MCM_3DLUT_READ_WRITE_CONTROL`
  {`WRITE_EN_MASK` = 0xF, `30BIT_EN` = 1 for 10-bit, `RAM_SEL`}), then switch the mode in a separate step
  (`MPCC_MCM_3DLUT_MODE` = 1/2 with `MPCC_MCM_3DLUT_SIZE` 0 = 17³, 1 = 9³; shaper `MPCC_MCM_SHAPER_LUT_MODE` = 1/2; 1D
  LUT mode 2 and select).

### 4.6 DCN 4.0.1 3D LUT fast load

The 3D LUT can be fetched from memory by a HUBP instead of written through registers:

1. `MPCC_MCM_3DLUT_FAST_LOAD_SELECT.MPCC_MCM_3DLUT_FL_SEL` = HUBP instance.
2. In that HUBP: `HUBP_3DLUT_ADDRESS_HIGH` / `HUBP_3DLUT_ADDRESS_LOW` = the LUT's GPU address;
   `HUBP_3DLUT_DLG_PARAM.REFCYC_PER_3DLUT_GROUP` from the bandwidth model.
3. `_3DLUT_FL_CONFIG` {`HUBP0_3DLUT_FL_MODE` 0 disable, 1 native layout 1 (linear, RGB order), 2 native layout 2
   (linear, BGR order), 3 transform (packed 1D linear); `HUBP0_3DLUT_FL_FORMAT` 0 UNORM 12 bits in the MSBs of 16, 1
   UNORM 12 bits in the LSBs, 2 FP1.5.10}; `_3DLUT_FL_BIAS_SCALE` {`HUBP0_3DLUT_FL_BIAS`, `HUBP0_3DLUT_FL_SCALE`}.
4. `HUBP_3DLUT_CONTROL` {`HUBP_3DLUT_WIDTH` = 9, 17, 33, or 4916 for the transformed 17³ layout;
   `HUBP_3DLUT_ADDRESSING_MODE` 0 software linear, 1 simple linear (packed); `HUBP_3DLUT_TMZ`; crossbar
   `HUBP_3DLUT_CROSSBAR_SELECT_Y_G` = 1 (bits 16..31), `_CB_B` and `_CR_R` = 0 or 2 (bits 0..15 or 32..47: blue in the
   low slice for BGRA memory order, red in the low slice for RGBA)}.
5. `HUBP_3DLUT_CONTROL.HUBP_3DLUT_ENABLE` = 1; completion in `HUBP_3DLUT_DONE` and in the MPC
   `MPCC_MCM_3DLUT_FAST_LOAD_STATUS` {`MPCC_MCM_3DLUT_FL_DONE`, `_FL_SOFT_UNDERFLOW`, `_FL_HARD_UNDERFLOW`}.

### 4.7 DWB colour (DCN 3.0)

- Gamut remap: bypass with `DWB_GAMUT_REMAP_MODE` = 0. Otherwise `DWB_GAMUT_REMAP_COEF_FORMAT` = coefficient format;
  write the 12 coefficients into the bank not in use (`DWB_GAMUT_REMAPA_C11_C12` .. `_C33_C34` or the B set, two per
  register); `DWB_GAMUT_REMAP_MODE` = 1 (A) or 2 (B). The bank in use is `DWB_GAMUT_REMAP_MODE_CURRENT`.
- Output gamma: bypass `DWB_OGAM_CONTROL.DWB_OGAM_MODE` = 0. Otherwise `DWB_OGAM_MODE` = 2; next bank = B if
  `DWB_OGAM_MODE_CURRENT` is 0 or (2 with `DWB_OGAM_SELECT_CURRENT` = 0), else A; `DWB_OGAM_LUT_CONTROL`
  {`DWB_OGAM_LUT_WRITE_COLOR_MASK` = 7, `DWB_OGAM_LUT_HOST_SEL` = bank}; `DWB_OGAM_LUT_INDEX` = 0; region registers;
  data as the blend gamma (section 4.2 step 4, with `DWB_OGAM_LUT_DATA`); `DWB_OGAM_CONTROL.DWB_OGAM_SELECT` = 0 for A,
  1 for B.

## 5. PSR, Replay and IPS (DMUB)

The command and structure layouts are in [DisplayCore.DmubInterface.md](DisplayCore.DmubInterface.md); this section
says what the driver puts in them and in which order.

### 5.1 PSR set-up

1. DPCD 0x170 (PSR configuration) = 0, to start from a clean state (re-reading 0x070 PSR support first if the panel
   needs it).
2. If the link has PSR support and the pool has a DMCU or a DMUB PSR object, write 0x170 = {bit 0 enable, bit 2 CRC
   verification, bit 3 frame capture indication (as configured)}; for PSR-SU (PSR2) also bit 5 IRQ_HPD on CRC error,
   bit 6 PSR2 enable, bit 7 early transport, with bit 4 (line capture indication) 0. Bit 1 (transmitter active in PSR)
   stays 0.
3. PSR-SU only: enable ALPM in the panel (DPCD 0x116); keep the SU granularity requirement and Y granularity and the
   line time; if the panel supports a PSR-active vtotal control, write DPCD 0x375 bit 0 = 1 and pass the panel's
   rate-control capabilities.
4. Build the PSR context: AUX channel, transmitter, preferred engine, controller id = OTG instance + 1, PHY type
   UNIPHY, SMU PHY id, vtotal, refresh rate = pixel clock / (v_total × h_total), exit link-training requirement, SDP
   transmit line deadline, frame capture indication, number of controllers, RFB update auto = 1, hysteresis 2 frames
   and v_total / 2 / 100 lines, 10 AUX repeats, frame delay 0.
5. PSR level bits (`psr_level`): bit 0 skip CRC, 1 skip DP video stream disable, 2 skip PHY power down, 3 skip AUX
   ACK check, 4 skip CRTC disable, 5 skip AUX RFB capture check, 6 skip SMU notification, 7 skip auto state advance,
   8 disable PSR entry abort, 9 skip single-OTG disable, 10 disable ALPM, 11 ALPM default power-down mode, 12 force
   P2CPM. The driver sets 8 and 11 always, and 4 on every DCN except Yellow Carp, GC 10.3.6, GC 11.0.1 and GC 11.5.4
   (where it sets 4 only when Z10 is disabled or a debug option asks).
6. Send `DMUB_CMD__PSR` / `PSR_SET_VERSION` {version 1 = PSR1, 2 = PSR-SU 1; command version 1; panel instance}.
7. Send `PSR_COPY_SETTINGS` with: DP PHY instance = transmitter, AUX instance, DIG FE = engine, DIG BE = transmitter,
   MPCC, DPP, OPP and OTG instances of the eDP pipe, `use_phy_fsm` (debug), PSR level, SMU and multi-display
   optimisation flags, frame delay, frame capture indication, initial SDP deadline, debug flags (visual confirm,
   `use_hw_lock_mgr` = 1, `force_full_frame_update` = 0), SU Y granularity (0 when not required), line capture
   indication 0, line time (µs), rate-control caps, FEC enable state and FEC enable delay, DSC enable state and slice
   height, force full-frame update (forced with DSC for sink device id 0x38EC11 with device-id string bytes
   7,1,8,7,3), wake-up by TPS3 (device id 0x38EC11 with string 7,1,8,7,3 or 7,1,8,7,5, when FEC and DSC are both
   usable), power-off before vertical line 16 (PSR1 with sink device id 0x0022B9 and string "Balsa"), relock delay 2
   frames for sink device id 0x001CF8 (else 0), command version 1, panel instance.

### 5.2 PSR operation

- Enable / disable: `PSR_ENABLE` or `PSR_DISABLE` with header only (command version 1 and panel instance in the
  data). To wait, poll the PSR state through GPINT `GET_PSR_STATE` (panel instance in the parameter) every 500 µs, up
  to 1000 times: enable completes when the state is not PSR_STATE0, disable when it is.
- State codes from `GET_PSR_STATE`: 0x00 state 0 (inactive); 0x10, 0x11 states 1/1a; 0x20..0x22 states 2/2a/2b; 0x30
  state 3, 0x31 state 3 init; 0x40..0x44 states 4/4a..4d; 0x4A..0x4D state 4 full frame (and a..c), 0x4E full-frame
  power-up, 0x4F full-frame HW lock; 0x50..0x53 states 5/5a..5c; 0x60 HW lock manager, 0x61 poll VUPDATE, 0x62 release
  HW lock manager (full frame); anything else is invalid (retry the query, up to 1000 times).
- Other commands: `PSR_SET_LEVEL` (only when PSR is active), `SET_SINK_VTOTAL_IN_PSR_ACTIVE` {idle vtotal, SU
  vtotal}, `SET_PSR_POWER_OPT` {power optimisation flags}, `PSR_FORCE_STATIC`, residency query through GPINT with
  parameter = panel instance << 8 | mode.

### 5.3 Replay

Two variants: AMD FreeSync Panel Replay (eDP, DPCD 0x37B) and VESA Panel Replay (DP 2.x, DPCD 0x1B0/0x1B1).

FreeSync Replay set-up:

1. DPCD 0x37B = 0.
2. Fill the context: AUX instance, DIG BE = transmitter, DIG FE = preferred engine, controller id = OTG + 1, line
   time (ns) = h_total × 10^6 / (pixel clock kHz) + 1.
3. `DMUB_CMD__REPLAY` / `REPLAY_COPY_SETTINGS`: AUX, DIG BE/FE, DPP and OTG instances, DP PHY instance, line time (ns),
   panel instance, debug flags, the panel's pixel deviation per line (DPCD 0x379) and maximum deviation lines (0x37A),
   SMU optimisation, timing sync support, fast resync in ultra-sleep support, flags {FEC enabled, DSC enabled, wake-up
   by TPS3 (for the TCON quirk), ALPM mode}; for AUX-less ALPM also the LFPS setup, period and silence times, the T1/T2
   override and offset, and the LTTPR count.
4. If accepted: DPCD 0x37B = {bit 0 FreeSync replay mode, bit 1 timing desync error verification = 0, bit 2 state
   transition error detection = 1, bit 4 frame skipping error detection = 1, bit 5 frame skipping enable = 1}; DPCD
   0x116 (ALPM) = {bit 0 enable if ALPM is supported; AUX-less: bit 2 mode select = 1, bit 3 ACDS period = 0}.

VESA Panel Replay set-up: clear DPCD 0x1B0 and 0x1B1; copy settings through `DMUB_CMD__PR`; then 0x1B0 = enable (on
eDP also CRC enable, IRQ_HPD on missing adaptive-sync SDP, on uncorrectable VSC SDP error, on RFB error and on active
frame CRC error, selective update and early transport); 0x1B1 with the extended Y granularity bit when supported and
region scan-line capture 0; 0x116 as above (AUX-less: ACDS period 1); and 0x37B bit 5 when frame skipping is supported.
On non-embedded links the driver also programs static-screen detection (cursor, overlay and surface updates as
triggers; frames = 2, or (refresh + 10) / 20 for at least 50 ms above 40 Hz) and enables with `DMUB_CMD__PR` /
`PR_ENABLE`.

Replay operation: `REPLAY_ENABLE` {enable 1/0, panel instance}, with the same GPINT polling as PSR
(`GET_REPLAY_STATE`, state 0 = inactive); `SET_REPLAY_POWER_OPT`; `REPLAY_SET_COASTING_VTOTAL` {low 16 bits, high 16
bits, frame skip number}; the combined power-opt-and-coasting command; general sub-commands for timing sync
support, frame-update residency timer, pseudo vtotal and forcing the adaptive-sync SDP off; residency through GPINT.

### 5.4 IPS (DCN 3.5+)

The driver and DMUB share two words in the shared-state region (REGION6, [DisplayCore.md](DisplayCore.md) section
8.1): the driver signals and the firmware signals.

Driver signals: bit 0 allow power gating, 1 allow IPS1, 2 allow IPS2, 3 allow Z10, 4 allow idle, 5 allow IPS0 RCG,
6 allow IPS1 RCG, 7 allow IPS1 Z8 retention, 8 allow dynamic IPS1, 9 allow dynamic IPS1 Z8. Firmware signals: bit 0
IPS1 committed (in IPS1 or IPS0 RCG), 1 IPS2 committed, 2 firmware idle, 3 detection required, 4 IPS1 Z8 committed.

Allow idle:

1. Wait for the DMUB ring to drain.
2. Write the driver signals by policy. Bit 4 (allow idle) is always set; on top of it: fully enabled (or dynamically disabled) sets bits 0, 1, 2, 3 and 7; "IPS1
   disabled" sets only bit 1; "IPS2 disabled" bits 0 and 1; "IPS2 and Z10 disabled" bits 0, 1, 2; "RCG in active,
   IPS2 in off" sets bits 0, 1, 2, 3, 7 when no stream is active and only bit 1 otherwise; "Z8 retention disabled" bits
   0..3. RCG policy adds bits 5 and 6 (both, or only 6, or only 5). In-VPB policy adds 8 (and 9).
3. Send `DMUB_CMD__IDLE_OPT` / `DCN_NOTIFY_IDLE` {driver idle = 1, skip OTG disable when the platform needs it},
   without waiting.

Exit idle (before any register access):

1. Clear the driver signals to 0.
2. Without IPS v2, and if IPS2 was allowed (or the previous signals were all 0): wait 2000 µs (the IPS2 evaluation delay), send the SMU message
   `DispIPS2Exit` (0x19); if the firmware reports IPS2 committed, wait 800 µs (entry delay), send `DispIPS2Exit`
   again, poll until IPS2 committed clears (1 µs steps), wait for the DMUB hardware to be powered up (below) and
   resynchronise the inbox pointers.
3. Send `DCN_NOTIFY_IDLE` with driver idle = 0 and wait for it.
4. If IPS1 was allowed (or the previous signals were all 0), poll until IPS1 committed clears.
5. Wait for the DMUB to be powered: poll every 1 µs for up to 500 ms until `DMCUB_CNTL.DMCUB_ENABLE` = 1 and
   `DMCUB_SCRATCH0` shows (DAL firmware, hardware power init done and mailbox ready) or (non-DAL firmware and mailbox
   ready).

D-state: `DMUB_CMD__IDLE_OPT` / `SET_DC_POWER_STATE` {D0 or D3} on suspend and resume. When the firmware supports
shared-state link detection, the "detection required" firmware bit replaces the HPD query.

## 6. Firmware-assisted memory clock switching

### 6.1 FAMS (DCN 3.2, "FPO")

`DMUB_CMD__FW_ASSISTED_MCLK_SWITCH` / `FAMS_SETUP_FW_CTRL`:

- `fams_enabled` = whether the firmware should manage memory p-state; visual confirm flag.
- When enabled and some stream does not use FPO: `vactive_stretch_margin_us` = 2000.
- For each OTG-master pipe whose stream uses FPO: pixel clock (100 Hz), minimum refresh in Hz (rounded up), maximum
  ramp step 1, the HUBP instances of the stream (the master first, then every MPC or ODM split pipe) and their count.

### 6.2 SubVP (DCN 3.2, 4.0.1)

`DMUB_CMD__FW_ASSISTED_MCLK_SWITCH` / `HANDLE_SUBVP_CMD` (v2 data). For each OTG-master pipe with a plane:

SubVP main pipe (mode SUBVP): pixel clock, h_total, v_total, main vblank start = v_total - v_front, main vblank end =
vblank start - v_active, MALL region lines = the phantom stream's v_active, main pipe (OTG) instance, DRR flag, scale
factor = (stream src/dst height) × (plane src/dst height) reduced to a fraction, prefetch lines = phantom v_total -
v_front, prefetch-to-MALL-start lines = ceil(15 µs × phantom pixel clock / h_total), processing delay lines =
ceil(15 µs × ...), the split pipe index (bottom or next ODM pipe; 0xF if none), the phantom OTG instance and the phantom
split HUBP (0xF if none).

Other pipe (mode VBLANK): pixel clock, vblank start, v_total, h_total, pipe index, VSTARTUP start, vblank end; if the
stream runs DRR (variable refresh with MSA timing ignored), the DRR fields: in use, no ramping, 4 ms window, minimum
vtotal = (DRR frame time + MALL region time + 100 µs) in lines of the DRR timing, maximum vtotal from the larger of
(SubVP active - prefetch - 15 µs - DRR active) / 2 + DRR active and SubVP active - prefetch - MALL region - 15 µs,
minus 40, and a vblank-start margin of 100 µs.

The prefetch time used in the maximum-vtotal formula is computed in 7.4 as (phantom v_total - v_front) × h_total × 10^6
/ (phantom pixel clock in Hz + 15), i.e. the 15 µs is added to the divisor rather than to the time; a new driver that
wants the firmware's numbers to match should do the same. The "minus 40" is applied to the vtotal (lines), although
the constant is named in µs.

With two SubVP pipes, the one with the shorter prefetch gets extra prefetch-to-MALL lines for the difference. Global
fields: p-state allow width 20 µs, vertical interrupt margin 30 µs, watermark A (p-state change, in DCHUB reference
clocks, at most 0xFFFF). Sending the command with no pipes disables SubVP.

### 6.3 FAMS2 (DCN 4.0.1)

- FAMS version 2 (ring): one `FAMS2_CONFIG` command with the global configuration, followed (with `multi_cmd_pending`
  = 1 on all but the last) by one base-parameter and one sub-state command per stream. Global feature bits: enable
  (only if the model enabled it), stall recovery, debug, offload flip, visual confirm, PPT check; per stream the
  "immediate DRR restore" bit.
- FAMS version 3 (indirect buffer): the same data written into the IB memory (`dmub_fams2_config_v2`), flushed, then
  one `FAMS2_IB_CONFIG` command carrying the IB GPU address and size; it also has the alternate-channel workaround bit.
- At run time: `FAMS2_DRR_UPDATE` {OTG, v_total min, max, mid, mid frame number, manual trigger}, and flip
  pass-through commands.
- The global and per-stream values are produced by the DML2.1 bandwidth model: their derivation (allow windows per
  method, delays in lines, schedulability test) and the field-by-field mapping into the DMUB structures are in
  [DisplayCore.Dml.md](DisplayCore.Dml.md) section 9 (DCN 6.0's FAMS version 3 and alternate-channel method in 9.5).

## 7. USB4 DisplayPort tunnelling (DPIA)

### 7.1 Discovery (DPCD of the DPIA)

| DPCD | Meaning |
|---|---|
| 0xE000D | tunnelling capabilities: bit 0 DP tunnelling, bit 6 panel replay tunnel optimisation, bit 7 DPIA bandwidth allocation |
| 0xE000E | DP IN adapter info: [5:0] DPIA number |
| 0xE000F | USB4 driver id ([3:0], the connection manager id) |
| 0xE001B.. | USB4 router topology id |
| 0xE0020 | driver bandwidth capability: bit 7 bandwidth allocation supported |
| 0xE0021 | DP IN adapter tunnel info: [2:0] group id |
| 0xE0022 | bandwidth granularity [1:0]: 0 = 0.25 Gb/s, 1 = 0.5 Gb/s, 2 = 1 Gb/s |
| 0xE0023 | estimated bandwidth (in granularity units) |
| 0xE0024 | allocated bandwidth |
| 0xE0025 | tunnelling status: bit 0 request failed, 1 request succeeded, 2 estimated bandwidth changed, 3 allocation capability changed (write back to clear) |
| 0xE0028 | maximum link rate without reduction |
| 0xE0029 | maximum lane count without reduction |
| 0xE0030 | DPTX bandwidth allocation mode control: bit 6 unmask IRQ, bit 7 enable |
| 0xE0031 | requested bandwidth (granularity units) |

HPD for a DPIA comes from DMUB (`DMUB_CMD__QUERY_HPD_STATE` with channel type DPIA, instance = DPIA index; DPIA
notifications in outbox1). AUX goes through DMUB (`DP_AUX_ACCESS`).

### 7.2 Bandwidth allocation

1. If the DPIA supports allocation (0xE000D bit 7) and the connection manager does too (0xE0020 bit 7): write
   0xE0030 = 0xC0. Read granularity, estimated bandwidth (value × 1 Gb/s / granularity divisor 4, 2 or 1), and the
   non-reduced rate and lane count, which then replace the reported link capability.
2. Request: bandwidth (kb/s) × granularity divisor / 10^6, rounded up, into 0xE0031; if that exceeds the estimate,
   request the estimate instead.
3. On a tunnelling IRQ read 0xE0025: request failed → request the estimate; capability changed → re-read the
   granularity; estimate changed → re-read the estimate; write the status back.
4. Mode validation per USB4 host router (connection manager id): each DPIA's need, rounded up to the granularity (plus
   one MTP slot of link bandwidth for 8b/10b MST), is summed; the total must not exceed the router's estimate (one
   DPIA or nothing allocated) or allocated + the largest remaining estimate.

### 7.3 Link output and training

- The DIG is enabled through DMUB: `DMUB_CMD__DPIA` / `DPIA_DIG1_DPIA_CONTROL` {action enable/disable, DIG engine, DIG
  mode (SST/MST), lane count, symbol clock in 10 kHz = DP link-rate code × 27000 / 10, HPD select 6 (none), DPIA id, FEC ready} on DCN 3.5+
  (older parts call the DIG link encoder's normal enable). The lane-settings hook does nothing: the DPIA owns the
  electrical layer.
- MST slots: `DMUB_CMD__DPIA` / `DPIA_MST_ALLOC_SLOTS` with the total slot count, then the DIG's stream allocation
  table.
- Training (`SET_CONFIG` messages go to DMUB as `DMUB_CMD__DPIA` / `DPIA_SET_CONFIG_ACCESS` or the newer
  `DPIA_SET_CONFIG_REQUEST`, and the reply arrives as an outbox1 `SET_CONFIG_REPLY`: pending, ACK received, receive
  timeout or unknown error; only ACK counts as success). In non-transparent mode the driver also reports each training
  pattern of the hops below the DPIA with `DPIA_SET_TPS_NOTIFICATION`:

  | SET_CONFIG type | Value | Data |
  |---|---|---|
  | SET_LINK | 0x01 | bit 0 = 1 for non-transparent LTTPR mode |
  | SET_PHY_TEST_MODE | 0x05 | |
  | SET_TRAINING | 0x18 | stage: 0x00 DPRX done, 0x01 TPS1, 0x02 TPS2, 0x03 TPS3, 0x07 TPS4, 0xFF DPTX-to-DPIA hop done |
  | SET_VSPE | 0x19 | [1:0] swing, bit 2 max swing reached, [4:3] pre-emphasis, bit 5 max pre-emphasis reached |

  1. Configure: decide settings and LTTPR mode, write channel coding, LTTPR mode, link settings (DPCD 0x100/0x101)
     and, for 8b/10b, FEC ready.
  2. Non-transparent mode trains each hop from the DPIA (hop = repeater count, which counts the DPIA) down to the sink
     (hop 0). For the DPIA hop: send SET_LINK and stop (no CR/EQ). For other hops, CR: on the first try send
     SET_TRAINING with the CR pattern stage and write the pattern to that hop's DPCD; for the hop next to the DPIA send
     SET_VSPE with the current lane 0 settings; write the lane settings; wait 100 µs; read status; adjust; up to the
     usual retry limits. EQ the same with the EQ pattern; the wait is the hop's AUX read interval (sink: the EQ
     pattern time), at least 16 ms on the second sink iteration (clock sync). End of each hop: SET_TRAINING 0xFF for
     the DPIA hop, else clear that hop's pattern; after the sink also SET_TRAINING 0x00.
  3. Transparent or no LTTPR: plain DPCD training (TPS written once, no SET_CONFIG).
  4. Success: wait 5 ms, then check for link loss. Abort: clear the hop's TRAINING_PATTERN_SET, LINK_BW_SET and
     LANE_COUNT_SET, and send SET_LINK 0 (unless DMUB does consolidated training).

## 8. DCE pixel PLL divider search and spread spectrum

The VBIOS still programs the PLL (`SetPixelClock`), but the driver chooses the dividers.

### 8.1 Limits

Two limit sets per PLL, both from the VBIOS firmware info:

| Limit | Normal | HDMI set |
|---|---|---|
| Reference frequency | crystal (firmware info) | same |
| VCO range | min/max output PLL frequency (firmware info) | same |
| PLL input range | min/max input frequency (firmware info) | crystal / 2 .. crystal (initially 13.5..27 MHz, replaced at construction) |
| Post divider | 1 .. `PLL_POST_DIV_PIXCLK` field maximum | same |
| Reference divider | 1 .. `PLL_REF_DIV` field maximum | same |
| Fractional feedback | 6 decimal digits, all kept | same |

### 8.2 Steps

1. Spread spectrum lookup: when SS is requested or the signal is DP, take the first entry of the signal's SS table
   (DVI, HDMI, LVDS or DP/eDP, built from the VBIOS) whose frequency range is at least the pixel clock.
2. Adjust (VBIOS `AdjustDisplayPll`): the requested clock is the pixel clock; for HDMI (not 4:2:2) × 5/4, × 6/4 or × 2
   for 10, 12 or 16 bpc; for DP/eDP the symbol clock. The VBIOS returns the adjusted clock and may fix the reference
   and post dividers. If the call fails use the requested clock (1000000 × 100 Hz for DP).
3. Ranges: post divider = the fixed one, else from max(min, ceil(VCO min / clock)) to min(max, VCO max / clock);
   reference divider = the fixed one, else max(min, crystal / max input) .. min(max, crystal / min input).
4. Tolerance = max(1, clock (100 Hz) × error / 100000), starting with error = 0xFFFFFFFF (any) in the 7.4 code, and
   growing by 10 % (at least 1) each time no divider set is found.
5. For post divider from high to low, reference divider from low to high: feedback (in 10^-6 units) =
   round(clock (100 Hz) × ref × post × 10^6 / (crystal kHz × 10)) (the code computes ten times that and adds 5 before
   dividing by 10); integer part = feedback / 10^6, fraction =
   remainder. Actual clock = (integer × 10^6 + fraction) × crystal × 10 / (ref × post × 10^6). Accept the first set
   whose error is within the tolerance; VCO = actual × post.

### 8.3 Spread spectrum (delta-sigma)

From the chosen dividers and the SS entry (percentage, percentage divider, modulation frequency, centre or down
spread):

1. fb = feedback + fraction / 10^6.
2. amount = fb × percentage / (100 × divider); feedback amount = floor(amount); nfrac = floor((amount - feedback
   amount) × 10); ds_frac_amount = floor(((amount - feedback amount) × 10 - nfrac) × 65536).
3. modulation time = reference (kHz) × 1000 / (reference divider × modulation Hz), divided by 4 for centre spread and
   by 2 for down spread.
4. ds_frac_size = floor(amount / modulation time × 65536 × 10).
5. VBIOS `EnableSpreadSpectrumOnPPLL` with these, the delta-sigma type flag, the percentage, centre/external flags.
   On DCE 11.0 and older, disable SS before programming a non-DP PLL.

## 9. Sources

All from Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/amd/display/`:

- Section 1: `dc/hpo/dcn31/dcn31_hpo_dp_link_encoder.c`, `dcn31_hpo_dp_stream_encoder.c`,
  `dc/link/hwss/link_hwss_hpo_dp.c`, `dc/link/link_dpms.c`, `dc/hwss/dcn20/dcn20_hwseq.c` (128b/132b enable order),
  `dc/dccg/dcn31/dcn31_dccg.c`, `dc/dccg/dcn314/dcn314_dccg.c`, `dc/dc_types.h`.
- Section 2: `dc/link/protocols/link_hdmi_frl.c`, `dc/link/link_dpms.c`, `dc/hpo/dcn30/dcn30_hpo_frl_link_encoder.c`,
  `dcn30_hpo_frl_stream_encoder.c`, `dc/hpo/dcn401/`, `dc/hwss/dcn30/dcn30_hwseq.c`, `dc/link/hwss/link_hwss_hpo_frl.c`,
  `dc/dc_hdmi_types.h`, `dc/resource/*/` (HPO FRL counts).
- Section 3: `dc/dcn20/dcn20_dwb.c`, `dcn20_dwb_scl.c`, `dc/dwb/dcn30/dcn30_dwb.c`, `dcn30_dwb_cm.c`,
  `dc/mmhubbub/dcn20/dcn20_mmhubbub.c`, `dc/dcn30/dcn30_mmhubbub.c`, `dc/hwss/dcn20/dcn20_hwseq.c`,
  `dc/hwss/dcn30/dcn30_hwseq.c`, `dc/mpc/dcn30/dcn30_mpc.c`, `dc/optc/dcn20/dcn20_optc.c`,
  `dc/resource/dcn20/dcn20_resource.c`, `dc/resource/dcn30/dcn30_resource.c`, `dc/dml/dcn20/dcn20_fpu.c`,
  `dc/dml/dcn30/dcn30_fpu.c`, `dc/mmhubbub/dcn401/dcn401_mmhubbub.c`, `dc/dc_hw_types.h`, `dc/inc/hw/dwb.h`.
- Section 4: `dc/dpp/dcn30/dcn30_dpp.c`, `dc/dcn30/dcn30_cm_common.c`, `dc/mpc/dcn32/dcn32_mpc.c`,
  `dc/mpc/dcn401/dcn401_mpc.c`, `dc/hubp/dcn401/dcn401_hubp.c`, `dc/inc/hw/hubp.h`, `dc/inc/hw/hw_shared.h`,
  `amdgpu_dm/amdgpu_dm_color.c`, `include/uapi/drm/drm_mode.h` (3D LUT index order),
  `include/asic_reg/dcn/dcn_3_0_0_sh_mask.h` (field positions).
- Section 5: `dc/dce/dmub_psr.c`, `dc/dce/dmub_replay.c`, `dc/link/protocols/link_edp_panel_control.c`,
  `dc/link/protocols/link_dp_panel_replay.c`, `dc/dc_dmub_srv.c`, `dc/dc_types.h`, `dc/dc_dp_types.h`,
  `dc/clk_mgr/dcn35/dcn35_smu.c`, `dmub/src/dmub_dcn35.c`, `dmub/inc/dmub_cmd.h`, `dc/resource/dcn35/`, `dcn351/`,
  `dcn36/` (IPS delays).
- Section 6: `dc/dc_dmub_srv.c`, `dc/dc_stream.h`, `dc/resource/dcn32/dcn32_resource.c`, `dcn321_resource.c`,
  `dcn401_resource.c`, `dc/dml2_wrapper/dml21_wrapper/dml21_utils.c`,
  `dc/dml2_0/dml21/src/dml2_pmo/dml2_pmo_dcn4_fams2.c`, `dc/dml2_0/dml21/src/dml2_core/dml2_core_dcn4_calcs.c` (FAMS2
  values; formulas in DisplayCore.Dml.md).
- Section 7: `dc/link/protocols/link_dp_dpia.c`, `link_dp_dpia_bw.c`, `link_dp_training_dpia.c`,
  `dc/link/hwss/link_hwss_dpia.c`, `dc/dio/dcn35/dcn35_dio_link_encoder.c`, `dc/dc_dp_types.h`.
- Section 8: `dc/dce/dce_clock_source.c`.
