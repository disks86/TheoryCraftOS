# Qualcomm MDSS / MDP / DPU display: state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/`, namespace `hardware::qcom_display`, prefix `QcomDisplay`,
manifest `Driver.unit` (name `QcomDisplay`, `arch: aarch64`). Written from [DisplayMdpDpu.md](../../Qualcomm/DisplayMdpDpu.md) and its
companions. **Every checklist item is done or an open gap with its cause (wave 1 pass 1 added the HDMI PHYs and PLLs, the DPU bring-up sequence, MDP5 and MDP4; after implementation pass 6: DPU core, MDSS power, the DSI host, the D-PHY timing generators and every DSI PHY/PLL (7 nm family, 10 nm, 14 nm, 20 nm, 28 nm, 28 nm-8960), the DP controller bring-up / HPD / interrupts, the DP AUX channel with DPCD and EDID, DP link setup and training with the fallback and LTTPRs, the DP main link, TU parameters, MVID/NVID and stream on/off, DP audio, the source side of DP MST, the MST stream order up to the topology layer and the HDMI output of the DPU SoCs (wave 1 pass 3), the MDP5 and MDP4 bindings with their display paths and HDMI (wave 1 pass 4), the QMP USB/DP combo PHY DP path, the eDP/DP PHY, DSC over DP, the HDMI hot plug / DDC / EDID, the HDMI timing, infoframes, power and DVI sequence, HDMI audio, HDCP 1.x and the threaded host test done; wave 1 pass 2 added the upper interface: the registration (`register:` line), one DisplayPort or eDP output as an `IGraphicsProcessingUnit` with `IMonitorSource`, the full-screen DPU display path, instance suspend/resume and the board harness; the MST sink side is gap N12).** The unit
registers `hardware::qcom_display::register_qcom_display`, matches the MDSS node of every catalog SoC and drives one output: the eDP
controller, else the first DisplayPort controller, else the HDMI transmitter (MSM8996, MSM8998). A second description matches the
MDP5 wrapper (`qcom,mdss`: MSM8974, APQ8084, MSM8x94, MSM8x16 ...) and the MDP4 node (`qcom,mdp4`: MSM8x60, MSM8960, APQ8064) and drives
their HDMI output. DSI panels, MST and a second output are not driven by the instance: see the checklist (N6 .. N12) and "Open gaps". Everything that exists is complete
against register models built from the document; **nothing has ever run on hardware** (no Qualcomm board, no QEMU machine with an
MDSS).

## Implementation checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented to the document's full
behaviour and covered by host tests; `[ ]` = remaining; `[gap]` = cannot be done here, with the cause in "Open gaps".

### A. Tables and identification (sections 1, 4.1, 5, Catalog, DpuRegisters)

- [x] A1 Generator script `generate_tables.py` (unit folder) producing the DPU register constants from the DpuRegisters companion
  (`QcomDisplayDpuRegisters.hpp`).
- [x] A2 Generated DPU catalog (`QcomDisplayCatalogData.hpp`) for all 34 DPU versions 1.7 .. 13.0: caps, TOP clock controls, CTL,
  SSPP (type, features, scaler kind/version and sub-block bases, xin, clock control), LM (stage bases, pair, PINGPONG, DSPP), DSPP
  (PCC/GC), PINGPONG (dither, MERGE_3D, IRQs), MERGE_3D, DSC (1.1 / 1.2 sub-blocks), WB, CWB, CDM, INTF (type, controller, fetch
  lines, IRQs), VBIF (OT limits, dynamic OT, QoS levels, memtypes), perf (bandwidth, LUTs, QoS tables, CDP, factors).
- [x] A3 Catalog lookup by MDSS_HW_VERSION major.minor and by SoC name; block lookups by id; feature tests; version gates of 5.1.
- [x] A4 MDSS_HW_VERSION decode (major [31:28], minor [27:16], step [15:0]) and generation identification (MDP4 / MDP5 / DPU) of 1.1
  (`identify_generation`: DPU when the catalog has the version, MDP5 for any other major 1; `decode_mdp4_version` for MDP4's own
  VERSION register).
- [x] A5a Generator: Formats tables (`QcomDisplayFormatIds.hpp`, `QcomDisplayFormatsData.hpp`; 47 names, 58 linear and UBWC rows).
- [x] A5b Generator: the rules-ng register companions DsiRegisters (host and every DSI PHY), HdmiEdpRegisters, Mdp4Mdp5Registers
  (`QcomDisplayDsiRegisters.hpp`, `QcomDisplayHdmiEdpRegisters.hpp`, `QcomDisplayMdp4Mdp5Registers.hpp`: offsets, fields as shift/mask or
  bit, arrays as count/stride or instance lists, bitsets, enumerations) and the name/value DpRegisters (`QcomDisplayDpRegisters.hpp`).
- [x] A5c-1 Generator: DP PHY tables (`QcomDisplayDpPhyData.hpp` from the DpPhy companion: the 18 combo configurations, 8 QMP
  register layouts, 38 init tables, 28 swing / pre-emphasis tables, the 6 sub-block offset sets, the DP_PHY registers per version
  with the V8 additions, the DP_COM block, the 7 eDP configurations with their AUX/VCO arrays and swing sets, the eDP DP_PHY/TX
  registers and the eDP COM register sets V4, V6 and DP V8 under one name per role).
- [x] A5c-2 Generator: MDP5 catalog (`QcomDisplayMdp5CatalogData.hpp`: the 12 configurations and the revision table, every field
  checked against its count and the struct limits) and HDMI PLL tables (`QcomDisplayHdmiPllData.hpp` from
  HdmiPll sections 1 and 2: the nine 8960 rate lists, 154 writes, and the eight 28 nm HPM VCO lists of 39 steps; 531 values).

### B. MDSS wrapper (sections 4, 7.1, 9.3, 14.1)

- [x] B1 UBWC configuration per SoC (encoder version, highest bank bit, swizzle mask, flags) from the Adreno documents' SoC tables.
- [x] B2 UBWC_STATIC value per MDSS version (< 4.0 nothing, 4.x, 5.x, >= 6.0), UBWC_CTRL_2 version tag, UBWC_PREDICTION_MODE (9.3).
- [x] B3 Chained interrupt dispatch of MDSS_HW_INTR_STATUS (MDP 0, DSI0 4, DSI1 5, HDMI 8, EDP 12) to child handlers (14.1).
- [x] B4 Wrapper power-up: GDSC, `iface`/`bus`/`core` clocks, interconnect votes (`mdp0-mem`/`mdp1-mem` 400 MB/s, `cpu-cfg`), UBWC
  write after every resume; undo on failure.

### C. DPU core (sections 5.3, 7.2, 14.2, 15.9)

- [x] C1 DPU interrupt core: register sets legacy / 7xxx / 13xx, irq index `1 + 32 * r + b`, init (clear all, EN = 0), enable
  (CLEAR then EN RMW), disable (EN RMW then CLEAR), dispatch (`STATUS & EN`, CLEAR with full STATUS, store barrier), registers present
  per catalog (TOP, TOP2, HIST, each INTF, the tear registers of INTF1/2), a powered-off block (all ones) is not dispatched.
- [x] C2a Splash stop before IOMMU attach (TIMING_ENGINE_EN = 0 on every INTF that reads enabled, store barrier, 16 ms wait only
  when one was running) (`Top::stop_splash`).
- [x] C2b DPU bring-up order of 7.1 + 7.2 as one sequence (`DpuCore::bring_up`: wrapper power and UBWC, MDSS_HW_VERSION, DPU clocks,
  `core` operating point and maximum rate, TOP revision, catalog by SoC, splash stop before the IOMMU attach callback, VBIF memory
  types of both VBIFs, SC8180X DP PHY routing, interrupt reset, performance limits), undone in reverse on any failure; `shut_down`,
  `suspend`, `resume` (UBWC, VBIF memory types and interrupt block written again after the GDSC was off).
- [x] C3 TOP: clock-force bits (catalog clk_ctrls, DPU >= 9 per-pipe SSPP/WB clk ctrl), split display (12.2), MDP_VSYNC_SEL,
  HDMI_DP_CORE_SELECT, MDP_DP_PHY_INTF_SEL (SC8180X), danger/safe status.
- [x] C4 Watchdog vsync timers (15.3), DPU < 8 TOP timers and DPU >= 8 INTF timer 0.

### D. CTL (sections 5.4, 12.1, 10)

- [x] D1 Blend-stage encoding DPU < 12 (LAYER/EXT/EXT2/EXT3/EXT4 table of 5.4.2, overflow bit, border-colour bit 24).
- [x] D2 CTL_TOP for DPU < 5 (interface, 3D mux, writeback, command mode, stream) and CTL v1 (group id, command mode).
- [x] D3 Active registers (INTF, WB, CWB, DSC, MERGE_3D, CDM, INTF_MASTER, FETCH_PIPE_ACTIVE, PIPE/LAYER_ACTIVE >= 12) by RMW, and their
  removal on disable.
- [x] D4 Flush: CTL_FLUSH bits of 5.4.1 per DPU generation, sub-block flush registers first, store barrier, then CTL_FLUSH; START;
  PREPARE; flush-done check (CTL_FLUSH reads 0).
- [x] D5 CTL_SW_RESET with the 2 ms poll (15.9).

### E. SSPP (sections 5.6, 5.7, 5.8, 9.2, 15.2, Formats)

- [x] E1 Format table (Formats companion): SRC_FORMAT / UNPACK_PATTERN per format, linear and UBWC.
- [x] E2 Surface layout and checks (9.2): linear pitch rules, tiled/UBWC plane sizes and placement, 0x3fff limit.
- [x] E3 SRC_SIZE/XY/OUT, addresses and strides, multirect rectangle 1 registers.
- [x] E4 SRC_OP_MODE (flips, BWC, PE_OVERRIDE, RMW), rotation chroma swap, FETCH_CONFIG, UBWC_STATIC_CTRL per UBWC version,
  UBWC_ERROR_STATUS clear.
- [x] E5a Software pixel extension, zero extension (QSEED3/3LITE/4 and pipes without a scaler) (5.6.3).
- [x] E5b The QSEED2 non-zero pixel-extension algorithm (5.6.3; MDP5 / DPU 1.x).
- [x] E6 QSEED3/3LITE/4 default scaler (HW_VERSION read, phase steps, preload, OP_MODE), QSEED2 scaler (MDP5/DPU 1.x).
- [x] E7 CSC: 8-bit (QSEED2 class) and 10-bit VIG CSC with the DPU tables of 5.8.
- [x] E8a QoS: CREQ LUT by the Linux fill-level rule, DANGER/SAFE LUT by usage, QOS_CTRL (real-time non-cursor), CDP_CNTL, CREQ_LUT
  32-bit (DPU < 4) or 64-bit (15.2).
- [x] E8b The downstream fill-level rule as an alternative (15.2), selected by the resource manager (H3).
- [x] E9 Multirect rules (5.6.1) and MULTIRECT_OPMODE.
- [x] E10 DPU 13 split SSPP layout (5.6.2).
- [x] E11 Scaler coefficient LUT loading (QSEED3 / QSEED3LITE layout, swap bit) and detail-enhancer packing.

### F. LM and DSPP (sections 5.5, 5.15, 12.3)

- [x] F1 LM OUT_SIZE, border colour (DPU < 12 and >= 12), OP_MODE split bit.
- [x] F2 Blending table of 12.3 (none / premultiplied / coverage), CONST_ALPHA (DPU < 4 FG/BG_ALPHA, >= 4, >= 12 10-bit), LM source
  select DPU >= 12.
- [x] F3 DSPP PCC (Linux packing) and GC LUT; DSPP flush rules.
- [x] F4 LM MISR (CRC) and INTF MISR (section 18 item 16).

### G. INTF, PINGPONG, MERGE_3D, DSC, WB, CDM, CWB (sections 5.9 .. 5.13)

- [x] G1 INTF video timing formulas (DSI, DP adjustments, widebus, DSC), CONFIG2, PANEL_FORMAT, polarity, enable/disable.
- [x] G2 Programmable fetch.
- [x] G3 Tear check (PP for DPU < 5, INTF for >= 5), scan-line read, autorefresh disable sequence (10.2).
- [x] G4 PINGPONG dither, DSC mux, DCE swap.
- [x] G5 MERGE_3D mode, CWB mux.
- [x] G6 DSC 1.1 encoder registers and initial-lines computation; DSC 1.2 encoder/control; DSC_CTL source.
- [x] G7 WB (format, addresses, QoS, XY ROI, CDP, UBWC, MUX) and CDM (CSC, CDWN2, HDMI pack, MUX).

### H. VBIF, resource manager, performance (sections 5.14, 12.8, 15.1)

- [x] H1 VBIF memtypes, OT limit update with halt handshake (unconditional clear), dynamic OT, QoS remap, error status clear.
- [x] H2 Resource manager: mixer pairs, PINGPONG/DSPP, DSC pairs parity, MERGE_3D, CWB parity, CDM, wide-plane pipe split.
- [x] H3 Core clock and bandwidth computation (15.1), mode rejection against `max_bw_high`.

### I. Frame commit (section 10)

- [x] I1 Video-mode commit and completion (vsync interrupt, 84 ms, CTL_FLUSH reads 0).
- [x] I2 Command-mode commit (START, CTL start / PP done / INTF done, 84 ms).
- [x] I3 Writeback commit (WB done).

### J. DSI (sections 7.5 .. 7.7, 7.9, 12.4, 13.1, 13.2, 15.4 .. 15.6, Algorithms 1 and 2)

- [x] J1 Host version detection (v2 / 6G, register shift) and configuration table (7.9).
- [x] J2 Link clock computation (D-PHY/C-PHY, DSC, bonded).
- [x] J3 Host software reset, timing registers (video/command), host enable (VID_CFG0/1, CMD_CFG, DMA_CTRL, TRIG_CTRL, CLKOUT,
  EOT, error mask, CTRL, lane swap), power-off.
- [x] J4 Command DMA packets (header layout, padding, flags), transfers, reads with long-read chunking.
- [x] J5 DSI interrupts and error recovery (ACK/TIMEOUT/CLK/FIFO/STATUS0/DLN0, FIFO underflow reset).
- [x] J6 D-PHY timing generators v1..v4 and C-PHY (Algorithms 1).
- [x] J7 7 nm family PHY enable/disable (15.4) and PLL (Algorithms 2.1).
- [x] J8 10 nm PHY (15.5) and PLL (2.2).
- [x] J9a 28 nm (HPM, HPM family B, LP, 8226, 8937) and 28 nm-8960 PHYs (15.6) and PLLs (2.4, 2.4.1).
- [x] J9b 14 nm and 20 nm PHYs (15.6) and PLLs (2.3, 2.5).
- [x] J10 DSC compression control on the DSI host.

### K. DisplayPort (sections 12.7, 13.4, 14.4, 15.8, DpRegisters, DpPhy, Algorithms 4 and 5)

- [x] K1 Controller bring-up, region split, interrupts (triplet layout, INTR_STATUS4), HPD.
- [x] K2 AUX transfers (native and I2C), reply decode, error handling and recalibration; EDID over AUX.
- [x] K3 Sink capabilities (receiver field, DP 1.3 extended field, eDP 1.4 rate table, LTTPR block), link choice (12.7.2), link
  training CR/EQ with the wait-time table, TPS4/3/2, the 4-read swing counter, MAX flags, fallback over rates and lanes (4 attempts,
  20 ms re-initialisation), LTTPR order (nearest first, PHY levels only for the segment at the source) and the transparent fall back,
  link maintenance (`QcomDisplayDpTraining`, `QcomDisplayDpLink`). `AMD/Dpcd` is reused for `IDpcdAux` and its register names;
  `AMD/DpLinkTrain` is not (see "DP training" below).
- [x] K4 Main link and clocks (`ctrl_link` at the rate with the OPP vote, `ctrl_link_iface`), controller PHY reset, MAINLINK_CTRL
  sequence and flush mode per controller version, lane mapping, CONFIGURATION_CTRL.
- [x] K5 TU parameters (Algorithms 4, 32.32 fixed point, `QcomDisplayDpTu`), MVID/NVID (Algorithms 5), stream on (12.7.5 steps 1 to 6:
  `stream_pixel`, SDP flush below 1.2, CONFIGURATION_CTRL stream part, MISC, timing with wide bus, INTF_CONFIG, SEND_VIDEO and the
  READY_FOR_VIDEO wait) and stream off (PUSH_IDLE with its 30 ms wait, MAINLINK_CTRL = 0, clocks, PHY). Step 7 (DPU INTF enable and
  CTL PERIPH flush) is the display path's (N1), through the existing `Intf` and `Ctl::flush_periph`.
- [x] K6 QMP USB/DP combo PHY DP path (15.8: common init of DpPhy 6.3 with the PHY's supplies, resets and clocks, AUX init V3/V4/V8,
  serdes and TX tables per rate, TX tuning, lane/orientation mode, VCO divider and the V3 / V4-V6 / V8 PHY start, swing and
  pre-emphasis with MUX_EN, the V3 AUX_CFG1 recalibration, power off; DP on the USB TX blocks of the V5 layouts, the V8 clocks and
  LALB TX registers) in `QcomDisplayDpPhy`, and the eDP/DP PHY (steps 1 to 11 for V3, V4, V6 and V8: eDP/DP mode, LDOs, SSC, PLL, TX,
  lane setup, levels from the eDP or DP tables) in `QcomDisplayEdpPhy`. Both implement `IDpPhy`; the combo PHY implements
  `IDpAuxPhyCalibration` (offered through `aux_calibration()` on V3 only). They expose the PHY's link and pixel-source clock rates.
- [x] K7 DP audio (SDP configuration, the five SDP headers with the header parity, ACR, MAINLINK_LEVELS, AUDIO_CFG) (`QcomDisplayDpAudio`).
- [x] K8a MST source side (12.7.6 steps 1 to 4): MST mode, time slots of four streams, rate governor in fixed point, ACT, stream removal
  (`QcomDisplayDpMst`).
- [x] K8b DSC over DP (12.7.7, Algorithms 4.3): FEC on the source (MAINLINK_CTRL bits 12, 22..25) and sink (FEC_CONFIGURATION),
  DSC_ENABLE, the per-line numbers (bytes per chunk, slices per interface and packet, end-of-line padding, BE in lane for SST and MST,
  DTO count and ratio with the pixel clock factor, the extra pixel clocks of step 6, the overhead factor), the 88-byte PPS packed into
  22 words with a parity byte per word, the PPS SDP registers, COMPRESSION_MODE_CTRL, DSC_DTO / DSC_DTO_COUNT, MMSS_DP_FLUSH (PPS,
  HDR metadata, continuous PPS), the DTO acknowledge, for streams 0 and 1 (`QcomDisplayDpDsc`); the TU calculation's DSC adjustment
  with the hblank margin 8 between ratios 0.49 and 0.56 (`compute_dp_tu`, `DpTuInput::dsc`).
- [x] K8c MST streams across source, first branch and topology (12.7.6 step 5 as far as the source and the first branch device are
  concerned, `QcomDisplayDpMstStreams`): MSTM_CAP checked, MSTM_CTRL = MST_EN | UP_REQ_EN | UPSTREAM_IS_SRC, the payload table cleared
  (VC 0, start 0, count 0x3f) before the source enters MST mode; per stream the PBN (with the 0.6 % margin, then the DSC and FEC
  factors), the slot count from the PBN per slot of the link, the lowest free VC id, the packed start slot; the order payload table
  (0x2c0 cleared, 0x1c0..0x1c2 in one AUX write, 0x2c0 bit 0 polled 5 ms x 30) -> source slots and rate governor -> ACT (DP_MST_ACT,
  then 0x2c0 bit 1 polled) -> ALLOCATE_PAYLOAD through `IDpMstTopology`; every failure undone on all three; removal in the reverse
  order with the later payloads moved down on the sink and in the source registers; `end()` last payload first. Tested against a
  packed payload-table sink and a topology double (`tests/FakeQcomDisplayDpMstSink.hpp`, `QcomDisplayDpMstStreamsTest`).
- [gap] K8d MST sideband messages (LINK_ADDRESS, ENUM_PATH_RESOURCES, ALLOCATE_PAYLOAD, CLEAR_PAYLOAD_ID_TABLE, the DOWN_REQ / DOWN_REP
  / UP_REQ mailboxes and ESI handling): vendor-neutral DisplayPort protocol that the document leaves to "the generic DisplayPort MST
  topology manager" and does not describe; it is the shared layer of integration request R2, behind `IDpMstTopology`. Until it exists
  `DpMstStreams::add_stream` answers NoTopology and the instance does not offer MST (see "Open gaps").

### L. HDMI (sections 7.8, 12.5, 13.3, 13.5, 15.7, HdmiPll, Algorithms 3)

- [x] L1 HPD block and hot plug (7.8 steps 1 and 2: HPD supplies and the family's HPD clocks, USEC_REFTIMER, the PHY software reset
  with its polarity bits, HPD_INT_CTRL, HPD_CTRL; the interrupt acknowledge and re-arm for the opposite transition), the DDC engine
  (13.3: set-up, pending-interrupt clear, up to four transactions with the FIFO index bookkeeping, SW_DONE polled or delivered,
  NACKn, read-back) and the EDID read over E-DDC with the segment pointer (`QcomDisplayHdmiDdc`).
- [x] L2 Timing (TOTAL, ACTIVE_H/V, the second field of interlaced modes, FRAME_CTRL, field limits), the AVI infoframe (AVI_INFO0..3
  with the version in AVI_INFO3 [31:24], line 1; frames from `AMD/HdmiInfoframe`), the audio infoframe (built per CTA-861, AUDIO_INFO0/1,
  SEND | CONT | SOURCE | UPDATE), the `extp` TMDS clock, HDMI_CTRL power on for HDMI and DVI sinks (ENABLE | HDMI, then ENABLE) and
  power off (HDMI bit, 20 ms) (`QcomDisplayHdmi`: `HdmiTx`).
- [x] L3 HDMI audio: N/CTS of the 32 / 44.1 / 48 kHz row from `AMD/HdmiInfoframe` (`Hdmi::acr`), the N multiplier 2 / 4 for 88.2 .. 192
  kHz, ACR_PKT_CTRL, ACR rows, AUDIO_PKT_CTRL1/2 (layout for channels other than 2), the GC packet every frame, AUDIO_CFG watermark 4 and
  engine, AUD_INT, and disable (`HdmiAudio`).
- [x] L4 PHYs and PLLs (`QcomDisplayHdmiPhy`): 8x60 PHY (15.7), 8960 PHY and PLL (rate lists, lock detector with retries), 8x74
  28 nm HPM PHY and PLL (fixed VCO lists and the SDM calculator, post-divider), 8996 and 8998 QMP PHYs (Algorithms 3, 15.7 divider
  search, loop values, lane tables, C_READY / PHY ready polls, retiming buffer restart); resources through the node's references.
- [x] L5 HDCP 1.x (12.5.1): steps 1 to 13 for receivers and repeaters (KSV FIFO, Bstatus limits, KSV list, V', the SHA engine in
  64-byte blocks, V match), the (TZ) writes through `IHdcpSecureWriter` or plain, the interrupt acknowledge (routine or polled), the
  failure path between attempts with up to 30 re-authentications, re-authentication after AUTH_FAIL on a running link (`service()`),
  HDCP off; `HdcpDdcPort` over `HdmiDdc` (`QcomDisplayHdmiHdcp`).

### M. MDP5 and MDP4 (sections 5.16, 5.17, 7.3, 7.4, 10.4, 12.6, 14.3, Mdp5Catalog)

- [x] M1 MDP5 (`QcomDisplayMdp5`): the bring-up of 7.3 (`Mdp5Core`, with shut-down, suspend, resume), SMP allocator (blocks per
  plane, SMP_ALLOC_W/R fields, watermarks, reserved blocks, exhaustion, release), CTL_OP, staging (LAYER / LAYER_EXT, cursors,
  STAGE6 bit 3, border colour, source split), flush masks (per-SoC mask, cursor-to-mixer, blend trigger), completion, CTL_START rule,
  DISP_INTF_SEL, LM out size and blending, video timing formulas and enable/disable, PINGPONG tear check, interrupts, QSEED2 step.
- [x] M2 MDP4 (`QcomDisplayMdp4`): the bring-up of 7.4 per revision and core clock (`Mdp4Core`, with shut-down, suspend, resume),
  LAYERMIXER_IN_CFG staging and OVERLAY_FLUSH, overlay mixer output and stages (OP, alphas, CO3, transparency), DMA_P/S/E CONFIG,
  size from the overlay, DMA_E quantisation and DISP_INTF_SEL, the LCDC/DTV/DSI timing engines, the LVDS PLL (72 MHz, lock poll)
  and PHY of 12.6 (18/24 bpp, one or two channels), interrupts.

### N. Upper interface, registration, power management

- [x] N1 `IGraphicsProcessingUnit` (FramebufferGpu) display for one DP or eDP output, `IMonitorSource` for EDID
  (`QcomDisplayDevice`, `QcomDisplayDpOutput`, `QcomDisplayScanout`, `QcomDisplayModes`): modes from the EDID detailed timings (base
  block and CTA-861 extensions) that the link carries, plus the DisplayPort fail-safe 640x480; the sink woken with SET_POWER D0 before
  `DpLink::bring_up` (1 ms) and put in D3 after `link_off`; the QMP / eDP PHY initialised before AUX use, `QmpDpPhy::aux_calibration()`
  passed to `DpAux` and the PHY to `DpLink`; link up and `stream_on` first, then the DPU path (SSPP, LM, PINGPONG dither below 8 bpc,
  MERGE_3D for a mixer pair, INTF timing and programmable fetch, CTL path, FETCH_PIPE_ACTIVE / LM source select by version, INTF and
  CTL PERIPH flush), the timing engine started right after the flush and the first vsync waited for; bandwidth checked and voted on
  `mdp0-mem` / `mdp1-mem`; framebuffer below 4 GiB, pitch a cache-line multiple, XRGB8888, dirty rows cleaned on `present()`; HPD
  plug / unplug / replug and IRQ_HPD (SINK_COUNT, link status, retrain, a full mode set when the retrain fails) serviced from
  `present()` every 100 ms; a refused mode keeps the previous one on screen (and the refused mode's output / scanout error stays
  reported). The device drives any `IDisplayOutput` (`QcomDisplayOutput.hpp`): `DpOutput` and, since pass 3, `HdmiOutput` (N6).
- [x] N2 `QcomDisplayRegistration.cpp`: matches `qcom,<soc>-mdss` for the 34 catalog SoCs (list generated into
  `QcomDisplayCompatibleData.hpp` by `generate_tables.py`); one instance over the MDSS and its children: the `qcom,<soc>-dpu` node at
  MDSS + 0x1000, the DP / eDP controller whose AHB start is a 7.9 controller of the SoC (eDP preferred), its PHY through the `phys`
  reference (QMP combo or eDP/DP PHY). The MDSS line attached with the chained dispatch (MDP child to `DpuInterrupts`, child 12 to the
  DP controller); polled when it cannot be attached.
- [x] N3 Resource control usage (clocks, GDSC, interconnect) with `Unsupported` handling; suspend/resume (UBWC rewrite, IRQ re-init).
  The core part (`DpuCore`, `Mdp5Core`, `Mdp4Core`) as before; the instance suspends the output (path off, link off, sink D3, PHY and
  controller clocks off) and then the core, and resumes the core, then the output and the mode it had (or none when the monitor went
  away). With `services.resources` null every resource answers `Unsupported` (an internal shim). Both instances close a `RoutineGate`
  before the core is suspended or released: `close()` returns only once no interrupt routine is inside, so no routine reads an
  unclocked MDSS / DPU / MDP / DP / HDMI register (such a read does not answer on the bus); `resume()` opens it after the core is back.
- [x] N4 Device model and board harness: `tests/FakeQcomDisplayBoard.hpp` (DPU interrupts, a CTL flush latched at the next vsync of
  every running INTF, VBIF halt handshake), `FakeQcomDisplayDpSink` joined to `FakeQcomDisplayDpLinkSink` through its new `native`
  forward; end-to-end tests `QcomDisplayScanoutTest`, `QcomDisplayDeviceTest`, `QcomDisplayRegistrationTest` (whole SC7280 board on a
  `FakePlatformBus`, through `DriverHost`, polled and interrupt-delivered), and `QcomDisplayModesTest` (EDID truncation and bit flips).
- [x] N5 Threaded host test `QcomDisplayThreadsTest` (std::thread and a real clock; the unit uses no kernel threads, so
  `tests/HostThreads.cpp` is not needed): 150 video commits with `DpuInterrupts::dispatch` on an interrupt thread against `CommitPath`
  waiting, 150 DSI command DMA transfers with `DsiHost::handle_interrupt` on an interrupt thread against `transfer`; no lost or doubled
  interrupt; and the instances' `RoutineGate` (`QcomDisplayInstanceSupport.hpp`) under four routine threads against 200 suspend /
  resume cycles: no admitted routine runs while the blocks are off. Passes under ASan/UBSan (unit check) and under
  `-fsanitize=thread` (command in "How to check").
- [x] N6 HDMI output on the DPU SoCs that have one (MSM8996 DPU 1.7, MSM8998 DPU 3.0: the INTF of type HDMI, found by type since its
  catalog row has no controller index) (`QcomDisplayHdmiOutput`, `QcomDisplayOutput`, registration): `IDisplayOutput` extracted from
  `DpOutput` so the device drives either; 7.8 steps 1 to 3 at start (HPD supplies and clocks, USEC_REFTIMER, PHY reset, hot-plug
  interrupt, DDC set-up); detect = CABLE_DETECTED, the EDID over E-DDC (blocks kept up to a failure after block 0), HDMI or DVI from the
  CTA HDMI vendor block (`Monitor/Edid`); modes from 25 MHz to 340 MHz whose 12.5 registers fit; enable in the order of 7.8 step 4
  (`extp` at the TMDS rate, the 8996 / 8998 PHY and PLL, timing, the AVI infoframe for HDMI or none for DVI, HDMI_CTRL with the DVI
  sequence) with every failure undone; disable after the INTF stops (HDMI bit, 20 ms, `extp` off, PHY off); hot plug from the MDSS child
  bit 8 (HPD and DDC acknowledged in the routine) or polled; a replug seen by the interrupt is reported though the EDID is the same.
  The instance takes the HDMI transmitter (`qcom,hdmi-tx-*`, `core_physical` within the MDSS) when the MDSS has no DP / eDP
  controller, with its PHY through `phys` (`qcom,hdmi-phy-8996` / `-8998`, six regions by name or order). Tests:
  `QcomDisplayHdmiOutputTest` (output against the HDMI block model and DDC bus, then the device on the MSM8998 DPU model),
  `QcomDisplayRegistrationTest` (a whole MSM8998 HDMI board through `DriverHost`, polled and interrupt-delivered; an unknown PHY).
- [x] N7 An instance for the MDP5 and MDP4 bindings (`QcomDisplayMdpInstance`, `QcomDisplayMdp5Scanout`, `QcomDisplayMdp4Scanout`,
  `QcomDisplayHdmiConnector`, `QcomDisplayScanoutPath`): the device drives any `IScanout` (DPU, MDP5 or MDP4 path), and asks it whether a
  mode fits besides the output. MDP5 path (5.16, 9.4, 10.4, 14.3): one RGB / DMA / VIG pipe with SMP blocks and watermarks (SRC_FORMAT in
  the MDP5 layout from the Formats companion; scaler, decimation, VIG CSC and software pixel extension set to pass-through by capability),
  the first display mixer, CTL 0 in video mode with the pipe on the base stage, DISP_INTF_SEL, the INTF timing of 5.16, the underrun
  interrupt, one flush and its completion (CTL_FLUSH reads 0, 84 ms); disable in reverse order with the SMP blocks given back; flip. MDP4
  path (5.17, 10.4): HDMI on DTV / DMA_E / OVLP1 / RGB2 (DSI 0 on DSI / DMA_P / OVLP0 / RGB1), the timing engine, DMA config and dither
  below 8 bpc, overlay output, pipe, LAYERMIXER_IN_CFG, OVERLAY_FLUSH, completion at the next EXTERNAL_VSYNC (interrupt delivered or
  polled); flip waits for the next vsync. Instance: MDP5 = the wrapper node, the MDP5 node and the HDMI transmitter within its 1 MiB, MDSS
  power (no UBWC before MDSS 4.0), `Mdp5Core` bring-up, the MDSS line with MDP (bit 0) and HDMI (bit 8) children; MDP4 = the MDP4 node,
  `Mdp4Core` with the board's core clock limit (4.3, by the SoC named in any node's compatible), its own line, the HDMI transmitter's own
  line; HDMI PHYs 8x60, 8960 (its rate list, 154 MHz at most), 8x74 (28 nm, VCO 600 .. 1800 MHz), 8996, 8998 chosen by compatible, and
  modes the PHY cannot make are not offered. Suspend / resume / stop / start again. Tests: `QcomDisplayMdp5ScanoutTest`,
  `QcomDisplayMdp4ScanoutTest` (against `tests/FakeQcomDisplayMdp.hpp`), `QcomDisplayMdpBoardTest` (whole MSM8974 and APQ8064 boards
  through `DriverHost`, interrupts and polling, refusals), `QcomDisplayHdmiPhyTest` (rate checks). DSI panels stay N10.
- [gap] N8 A second DisplayPort controller (SC8280XP, X1E80100 have several): `IDriverInstance::display()` offers one
  `IGraphicsProcessingUnit` (one framebuffer surface) per instance; a second independent output needs the multi-display upper interface
  of integration request R4. The instance drives the eDP controller or the first DP controller.
- [gap] N9 DSC over DP in the instance (modes the link cannot carry uncompressed): `DpDsc` is complete (K8b), but the picture parameter
  set must come from the VESA DSC rate-control arithmetic, which the document does not hold (integration request R1). Those modes are
  not offered.
- [gap] N10 DSI panels: the DSI host, PHYs and DSC exist (J), but a panel needs its panel driver (power sequence, init commands, mode,
  lanes, backlight), which the document leaves to "device tree panel drivers" (section 17, "DSI panels are described by device tree panel drivers") and which no unit of the tree provides.
- [gap] N11 Framebuffer behind a translating SMMU: the display stream goes through the SoC's shared `arm,mmu-500` (SMMUv2), which
  other devices use too; the tree has an SMMUv3 driver only and `DriverServices` has no IOMMU mapping service for platform devices
  (contract section 3), so `DpuPlatform::attach_iommu` stays null and the framebuffer is given by its bus address (see "Open gaps").
- [gap] N12 MST in the instance: needs the sideband layer of R2 (K8d).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 1.2, 5.1, Catalog companion | `QcomDisplayCatalog.hpp/.cpp`, `QcomDisplayCatalogData.hpp` (generated) | `QcomDisplayCatalogTest` | complete against the companion tables |
| 5 (all DPU blocks), DpuRegisters companion | `QcomDisplayDpuRegisters.hpp` (generated) | `QcomDisplayCatalogTest` (spot checks) | complete (the DSI/DP/HDMI/MDP4/MDP5 tables are the rows below) |
| 1.1, 4.1, 5.2, 7.1 steps 2-3, 9.3, 14.1 | `QcomDisplayMdss.hpp/.cpp` | `QcomDisplayMdssTest` | complete against the register model (power-up B4: `QcomDisplayMdssPower`) |
| 14.2 | `QcomDisplayInterrupts.hpp/.cpp` | `QcomDisplayInterruptsTest` | complete against the register model |
| 5.4, 12.1, 15.9 (CTL) | `QcomDisplayCtl.hpp/.cpp` | `QcomDisplayCtlTest` | complete against the register model; offsets and bits `static_assert`ed against the generated DpuRegisters constants |
| 5.4.1, 14.2 (store barrier), block errors | `QcomDisplayIo.hpp` | (used by the above) | `dsb st` on AArch64; `BlockError` result of the block classes |
| 5.3, 7.2 (splash), 12.2, 15.3 (TOP) | `QcomDisplayTop.hpp/.cpp` | `QcomDisplayTopTest` | complete against the register model (C2a, C3, C4 for DPU < 8) |
| 5.5, 12.3 (LM), 18 item 16 | `QcomDisplayLm.hpp/.cpp`, `QcomDisplayMisr.hpp` | `QcomDisplayLmTest` | complete (F1, F2, F4) |
| 5.9, 10.2 (INTF, tear check), 15.3 (DPU >= 8 timer) | `QcomDisplayIntf.hpp/.cpp`, `QcomDisplayTearCheck.hpp/.cpp` | `QcomDisplayIntfTest` | complete (G1, G2, G3) |
| 5.10, 5.11, 5.13 (PINGPONG, MERGE_3D, CWB) | `QcomDisplayPingpong.hpp/.cpp` | `QcomDisplayPingpongTest` | complete (G3 for DPU < 5, G4, G5) |
| 5.14, 15.1 (VBIF) | `QcomDisplayVbif.hpp/.cpp` | `QcomDisplayVbifTest` | complete (H1) |
| 5.6, 9.2, Formats companion | `QcomDisplayFormats.hpp/.cpp`, `QcomDisplayFormatIds.hpp`, `QcomDisplayFormatsData.hpp` (generated) | `QcomDisplaySsppTest` | complete (E1, E2, UBWC_STATIC_CTRL of E4) |
| 5.6, 5.6.1, 5.6.3, 15.2 (SSPP, DPU < 13) | `QcomDisplaySspp.hpp/.cpp` | `QcomDisplaySsppTest` | complete (E3, E4, E5a, E8a, E9, pixel-extension registers of E5b, E10 DPU 13 layout) |
| 5.6 (scalers), 5.6.3, 5.7 | `QcomDisplayScaler.hpp/.cpp` | `QcomDisplayScalerTest` | complete (E5b, E6, E11) |
| 5.8 (CSC) | `QcomDisplayCsc.hpp/.cpp` | `QcomDisplayScalerTest` | complete (E7; the CDM uses the RGB-to-YUV table) |
| 5.15 (DSPP PCC, GC) | `QcomDisplayDspp.hpp/.cpp` | `QcomDisplayDsppTest` | complete (F3; the flush bits are `Ctl::flush_dspp`) |
| 5.13 (WB, CDM) | `QcomDisplayWb.hpp/.cpp` | `QcomDisplayWbTest` | complete (G7) |
| 4.3, 4.4, 4.5, 7.1 steps 1-3 (MDSS power) | `QcomDisplayMdssPower.hpp/.cpp` | `QcomDisplayMdssPowerTest` | complete against `FakeResourceControl` and a register model that loses UBWC with the GDSC |
| 5.12 (DSC encoders 1.1 / 1.2, DSC_CTL, initial lines) | `QcomDisplayDsc.hpp/.cpp` | `QcomDisplayDscTest` | complete against the register model; the PPS comes from the panel or sink (integration request R1) |
| 12.8, 12.1 (resource manager, plane split) | `QcomDisplayResources.hpp/.cpp` | `QcomDisplayResourcesTest` | complete |
| 15.1 (core clock, bandwidth, mode rejection) | `QcomDisplayPerf.hpp/.cpp` | `QcomDisplayResourcesTest` | complete (integer arithmetic) |
| 10.1 .. 10.3 (frame commit) | `QcomDisplayCommit.hpp/.cpp` | `QcomDisplayCommitTest` | complete against the register model (polled and delivered interrupts) |
| DsiRegisters, DpRegisters, HdmiEdpRegisters, Mdp4Mdp5Registers companions | `QcomDisplayDsiRegisters.hpp`, `QcomDisplayDpRegisters.hpp`, `QcomDisplayHdmiEdpRegisters.hpp`, `QcomDisplayMdp4Mdp5Registers.hpp` (generated) | `QcomDisplayDsiConfigTest` (spot checks, MDSS cross-check) | complete |
| 7.5, 7.6 step 3, 7.9, 12.4 clocks (DSI version, configuration table, features, link clocks) | `QcomDisplayDsiConfig.hpp/.cpp` | `QcomDisplayDsiConfigTest` | complete |
| 13.1 (DSI packets, read window, long-read chunking) | `QcomDisplayDsiPacket.hpp/.cpp` | `QcomDisplayDsiPacketTest` | complete; every count and every bit flip of a window tested |
| 7.6 steps 4, 6, 12.4, 13.1, 13.2 (DSI host) | `QcomDisplayDsiHost.hpp/.cpp` | `QcomDisplayDsiHostTest` | complete against the register model and the panel model `tests/FakeQcomDisplayDsiPanel.hpp` (written from 13.1/13.2, assumptions listed at its top) |
| Algorithms 1 (D-PHY timing v1..v4, C-PHY) | `QcomDisplayDsiPhyTiming.hpp/.cpp` | `QcomDisplayDsiPhyTimingTest` | complete; expected values from an independent model of Algorithms 1, sweeps of every version |
| 7.9, 15.4, Algorithms 2.1 (7 nm family PHY and PLL, 13 configurations) | `QcomDisplayDsiPhy7nm.hpp/.cpp` | `QcomDisplayDsiPhy7nmTest` | complete against the register model (enable write order, variants, C-PHY, SSC, bias count, bonded, lock time-out, save/restore) |
| 15.5, Algorithms 2.2 (10 nm PHY and PLL, SDM845 / MSM8998) | `QcomDisplayDsiPhy10nm.hpp/.cpp` | `QcomDisplayDsiPhy10nmTest` | complete against the register model |
| 15.6 "28 nm", Algorithms 2.4 (28 nm PHY and PLL, five variants) | `QcomDisplayDsiPhy28nm.hpp/.cpp` | `QcomDisplayDsiPhy28nmTest` | complete against the register model (DCDC/LDO regulator, the three lock sequences with retries, divider tree, fractional/integer feedback) |
| 15.6 "28 nm-8960", Algorithms 2.4.1 (APQ8064 / MSM8960) | `QcomDisplayDsiPhy28nm8960.hpp/.cpp` | `QcomDisplayDsiPhy28nm8960Test` | complete against the register model (calibration and its time-out, lock, save/restore) |
| 15.6 "14 nm", 7.9, Algorithms 1.2, 2.3 (14 nm PHY and PLL, five configurations) | `QcomDisplayDsiPhy14nm.hpp/.cpp` | `QcomDisplayDsiPhy14nmTest` | complete against the register model (per-lane timings, use cases, commit and software reset, spread spectrum, two-stage lock poll, bonded post-divider copy, save/restore) |
| 15.6 "20 nm", Algorithms 1.1, 2.5 (MSM8994 PHY and PLL) | `QcomDisplayDsiPhy20nm.hpp/.cpp` | `QcomDisplayDsiPhy20nmTest` | complete against the register model (both regulator modes, divider tree, rate values, first lock with calibration, re-lock with the saved codes, second PLL of a bonded pair, power-down) |
| 4.1 (DP regions), 7.9 (DP controllers), 12.7.1, 14.4 (DP bring-up, HPD, interrupts) | `QcomDisplayDpController.hpp/.cpp` | `QcomDisplayDpAuxTest` | complete against the controller-and-sink model `tests/FakeQcomDisplayDpSink.hpp` (written from 12.7.1 / 13.4, assumptions at its top) |
| 13.4 (DP AUX, DPCD, EDID over AUX) | `QcomDisplayDpAux.hpp/.cpp` | `QcomDisplayDpAuxTest` | complete against the same model; implements `IDpcdAux` (AMD/Dpcd.hpp) for the shared DPCD and link-training code |
| Algorithms 5 (DP MVID / NVID) | `QcomDisplayDpMvid.hpp/.cpp` | `QcomDisplayDpMvidTest` | complete; expected values from an independent evaluation of section 5 |
| Algorithms 4 (DP TU parameters) | `QcomDisplayDpTu.hpp/.cpp`, `QcomDisplayFixed.hpp` | `QcomDisplayDpTuTest` | complete; 327 mode/rate/lane/bpp configurations (196 with boundary moderation) equal to an independent long double evaluation that truncates to 2^-32 as the document's 32.32 arithmetic does |
| 12.7.2, 12.7.3 (sink caps, link choice, training) | `QcomDisplayDpTraining.hpp/.cpp` | `QcomDisplayDpLinkTest` | complete against the training sink model `tests/FakeQcomDisplayDpLinkSink.hpp` (written from 12.7.3 and the DPCD layout, assumptions at its top); the DPCD parser is swept with every truncation of each block and every single-bit flip of all four blocks (`test_caps_fuzz`) |
| 12.7.3 fallback, 12.7.4, 12.7.5 (main link, stream) | `QcomDisplayDpLink.hpp/.cpp` | `QcomDisplayDpLinkTest` | complete against the same model, `FakeQcomDisplayDpSink` (HPD, interrupts), `FakeResourceControl` and a stand-in `IDpPhy` |
| 12.7.8 (DP audio) | `QcomDisplayDpAudio.hpp/.cpp` | `QcomDisplayDpAudioTest` | complete; the parity function reproduces the document's PPS header parity 0x00a22300 |
| 12.7.6 steps 1 to 4 (MST source side) | `QcomDisplayDpMst.hpp/.cpp` | `QcomDisplayDpMstTest` | complete against register models |
| 12.7.6 step 5 (MST streams: first branch payload table, ACT, topology order) | `QcomDisplayDpMstStreams.hpp/.cpp` | `QcomDisplayDpMstStreamsTest` | complete against the payload-table sink model; the sideband layer below `IDpMstTopology` is R2 |
| 15.8, DpPhy companion (QMP USB/DP combo PHY, DP part) | `QcomDisplayDpPhy.hpp/.cpp`, `QcomDisplayDpPhyTables.hpp`, `QcomDisplayDpPhyData.hpp` (generated) | `QcomDisplayDpPhyTest` | complete against a register model of the whole PHY region (every configuration resolved; V3, V4, V5 layout, V6 and V8 sequences; orientation and lane modes; levels and refusals; recalibration; each poll's time-out; resource failures) |
| 15.8 "eDP/DP PHY", DpPhy 5 and 6.4 | `QcomDisplayEdpPhy.hpp/.cpp` | `QcomDisplayEdpPhyTest` | complete against register models of its four regions (exact PLL, TX and DP_PHY write sequences for V4; V3, V6 and V8 values; eDP and DP modes; levels; time-outs; resources) |
| 7.8 steps 1-3, 13.3 (HDMI HPD, DDC, EDID) | `QcomDisplayHdmiDdc.hpp/.cpp` | `QcomDisplayHdmiDdcTest` | complete against a register model with a DDC bus model written from 13.3 (FIFO layout, dummy read, NACK, SW_DONE) |
| 12.7.7, Algorithms 4.3 (DSC over DP) | `QcomDisplayDpDsc.hpp/.cpp`, `QcomDisplayDpTu.cpp` | `QcomDisplayDpDscTest` | complete against register models and a fake `IDpcdAux`; per-line numbers worked by hand; word parity against an independent bit-serial evaluation of the nibble code |
| 7.8 step 4, 12.5, 13.5 (HDMI timing, infoframes, power, audio) | `QcomDisplayHdmi.hpp/.cpp` | `QcomDisplayHdmiTest` | complete against a register model and `FakeResourceControl`; N/CTS against the public HDMI table for 25.2, 74.25, 148.5 MHz |
| 12.5.1 (HDCP 1.x) | `QcomDisplayHdmiHdcp.hpp/.cpp` | `QcomDisplayHdmiHdcpTest` | complete against `tests/FakeQcomDisplayHdcp.hpp` (receiver, repeater and the transmitter's HDCP registers, written from 12.5.1; no HDCP cryptography modelled, the transmitter computes it) |
| 7.8 step 4, 15.7, HdmiPll companion, Algorithms 3 (HDMI PHYs and PLLs) | `QcomDisplayHdmiPhy.hpp/.cpp`, `QcomDisplayHdmiPllData.hpp` (generated) | `QcomDisplayHdmiPhyTest` | complete against register models (exact write orders, every lock / ready time-out, resources); the 8996 / 8998 divider searches against an independent model of Algorithms 3 and 15.7 |
| 7.1, 7.2 (bring-up sequence), N3 suspend/resume of the core | `QcomDisplayDpu.hpp/.cpp` | `QcomDisplayDpuTest` | complete against register models of the wrapper, MDP and VBIF that reset with the GDSC, and `FakeResourceControl` |
| 5.16, 7.3, 9.4, 10.4, 14.3, Mdp5Catalog companion (MDP5) | `QcomDisplayMdp5.hpp/.cpp`, `QcomDisplayMdp5Catalog.hpp`, `QcomDisplayMdp5CatalogData.hpp` (generated) | `QcomDisplayMdp5Test` | complete against a register model of the MDP5 region and `FakeResourceControl` |
| 5.17, 7.4, 10.4, 12.6, 14.3 (MDP4) | `QcomDisplayMdp4.hpp/.cpp` | `QcomDisplayMdp4Test` | complete against a register model of the MDP4 region and `FakeResourceControl` |
| 14 (interrupt routine against waiting threads) | - | `QcomDisplayThreadsTest` | real threads, ASan/UBSan and TSan clean |
| EDID detailed timings, DP fail-safe mode (N1) | `QcomDisplayModes.hpp/.cpp` | `QcomDisplayModesTest` | complete; every truncation and single-bit flip of a two-block EDID |
| 10.1, 12.8, 15.1 (one full-screen video-mode path) | `QcomDisplayScanout.hpp/.cpp` | `QcomDisplayScanoutTest` | complete against `tests/FakeQcomDisplayBoard.hpp` (SC7280, SM8650; one mixer, MERGE_3D pair, refusals, first-frame time-out) |
| 12.7 connector glue (N1): PHY, AUX, SET_POWER, HPD and IRQ_HPD service | `QcomDisplayDpOutput.hpp/.cpp` | `QcomDisplayDeviceTest` | complete against the controller, AUX and training sink models |
| N1 upper interface | `QcomDisplayDevice.hpp/.cpp`, `QcomDisplayOutput.hpp` | `QcomDisplayDeviceTest` | complete end to end (modes, mode and refresh changes, hot plug, failures, suspend/resume, panic) |
| 7.8, 12.5, 13.3 HDMI connector glue (N6) | `QcomDisplayHdmiOutput.hpp/.cpp` | `QcomDisplayHdmiOutputTest`, `QcomDisplayRegistrationTest` | complete against the HDMI block, DDC bus and DPU models; 8998 PHY through `QcomDisplayHdmiPhyTest` |
| N7 MDP5 display path (5.16, 9.4, 10.4, 14.3) | `QcomDisplayMdp5Scanout.hpp/.cpp`, `QcomDisplayScanoutPath.hpp` | `QcomDisplayMdp5ScanoutTest` | complete against `tests/FakeQcomDisplayMdp.hpp` (MSM8974 with SMP, MSM8996 on its MDP5 binding; every refusal and the flush time-out) |
| N7 MDP4 display path (5.17, 10.4) | `QcomDisplayMdp4Scanout.hpp/.cpp` | `QcomDisplayMdp4ScanoutTest` | complete against `tests/FakeQcomDisplayMdp.hpp` (HDMI and DSI 0 paths, vsync delivered and polled, the vsync time-out) |
| N7 MDP5 / MDP4 instance, HDMI connector | `QcomDisplayMdpInstance.hpp/.cpp`, `QcomDisplayHdmiConnector.hpp/.cpp`, `QcomDisplayInstanceSupport.hpp` | `QcomDisplayMdpBoardTest`, `QcomDisplayRegistrationTest` | complete against whole MSM8974 (MDP5 1.2, 28 nm HDMI PHY) and APQ8064 (MDP4 rev 2, 8960 HDMI PHY) boards on `FakePlatformBus` |
| N2, N3 (registration, instance) | `QcomDisplayRegistration.hpp/.cpp`, `QcomDisplayCompatibleData.hpp` (generated) | `QcomDisplayRegistrationTest` | complete against a whole SC7280 board on `FakePlatformBus` through `DriverHost` |

## Never run on hardware

Nothing in this unit has run on a Qualcomm SoC. The register sequences are checked against `tests/RegisterModel.hpp` models set up
from the document. No QEMU machine emulates an MDSS. The unit is built only into the AArch64 image (`arch: aarch64`) once it is listed.

## Open gaps

| Gap | Cause |
|---|---|
| Outputs the instance does not drive yet | One output per instance: the eDP controller when present, else the first DP controller of the MDSS, else the HDMI transmitter. On MDP5 / MDP4 SoCs the instance drives the HDMI transmitter. DSI panels (N10: no panel drivers) and the MDP4 LVDS panel (it needs a panel description, as N10), a second DP controller (N8: R4), MST (N12: R2) and DSC over DP (N9: R1) are not driven. Those monitors and modes are simply not offered. |
| SMMU and the framebuffer address | `DpuPlatform::attach_iommu` is left null by the instance: the framebuffer is allocated below 4 GiB and its bus address is written to the SSPP as is, which is right when the SMMU is bypassed (or the firmware identity-maps the display context), as on the boards' default UEFI handoff. A platform with the display stream behind a translating SMMU needs the IOMMU layer to map the buffer first. Never tried on hardware. |
| Combo PHY lane count | The QMP USB/DP combo PHY is run with USB 3 active on the other lanes (two DP lanes): there is no Type-C port manager to say whether the port is in 4-lane DP alternate mode or which orientation it has (`reversed` false). |
| Without a platform resource driver | The QMP PHY init fails when its clocks answer `Unsupported` (the PHY needs `aux`/`ref`/`com_aux` on), so the instance does not start and says "DisplayPort controller: PHY init failed"; the DPU itself starts on firmware clocks. Nothing is faked. |
| Display path choices (N1) | A mode wider than one fetch (max_linewidth) on a DPU without source split takes a mixer pair with MERGE_3D, one pipe each (SC7280 2560-wide modes); the bandwidth is voted on the MDSS node's `mdp0-mem` / `mdp1-mem` paths (average per path, peak at least the wrapper's 400 MB/s, back to (0, 400 MB/s) on disable); disable waits one frame time by the clock after the timing engine is switched off instead of a vsync; the path's undo flushes without a wait; interlaced EDID timings are not offered; a digital composite or analog sync timing is taken with both syncs negative; the core clock stays at the maximum `DpuCore` set. |
| Hot plug latency | HPD and IRQ_HPD are serviced from `present()` (every 100 ms) or `QcomDisplayDevice::service()`; there is no connector thread, so a system that stops presenting sees a plug only on its next present. |
| Catalog constants `DEFAULT_DPU_LINE_WIDTH`, `DEFAULT_DPU_OUTPUT_LINE_WIDTH`, `DEFAULT_PIXEL_RAM_SIZE`, `MAX_HORZ_DECIMATION`, `MAX_VERT_DECIMATION` are used by the Catalog companion but defined in neither the document nor a companion | The document leaves them open (it says only "typically 2560" for the line width). Resolved from the reference (Linux `dpu_hw_catalog.c`): 2048, 2560, 50 * 1024, 4, 4. Kept in `generate_tables.py` as named constants; the document should add them. |
| UBWC SoC table | The display document defers to the Adreno documents; the A6xx table (AdrenoA6xx.Tables.md section 4), the A7xx list (AdrenoA7xx.md 9.4) and the A8xx statements (AdrenoA8xx.md: SM8750, Kaanapali) are used (`ubwc_config_for_soc`). Glymur (UBWC 5 with level 2/3 swizzling off, but no highest bank bit given) and Milos are in none of them: `ubwc_config_for_soc` answers false and the caller must take the values from the device tree; no value is guessed. MSM8996/8998/SDM660/630 and MSM8937/8917/8953 are missing too, but their MDSS is below 4.0, so UBWC_STATIC is not written there (9.3). |
| Glymur PINGPONG_CWB_0/1 name `MERGE_3D_4` | The Catalog companion lists MERGE_3D_0..3 only for Glymur. The generated data keeps the reference as written; `find_merge_3d(4)` answers null, and `QcomDisplayCatalogTest` asserts that this is the only dangling reference in all 34 catalogs. The document should list MERGE_3D_4 or correct the rows. |
| LM v12 FG_SRC_SEL / BG_SRC_SEL second byte | The document calls the two bytes "rect 0 and rect 1". Resolved from the reference (Linux `dpu_hw_lm.c`): the second byte is the right pipe of a source-split stage. The empty value 0xc0 is inferred from the reset value 0xc0c0 (Linux writes 0 to the unused byte); `Lm::set_stage_sources` writes 0xc0. Needs a check on an SM8750. |
| CWB MODE codes, MERGE_3D MUX value | Not in the document. Resolved from the reference: CWB tap LM_OUT = 0, DSPP_OUT = 1; MERGE_3D MUX written 0 before MODE. The document should give them. |
| INTF ACTIVE_DATA_HCTL, DP widebus vertical porches | The document lists the register and the horizontal halving only. Resolved from the reference (Linux `dpu_encoder_phys_vid.c`, `dpu_hw_intf.c`): ACTIVE_DATA_HCTL is written 0, and with DP widebus the vertical front porch moves into the back porch as the horizontal one does and `xres` is halved too. |
| Dither matrix packing | The document (5.10) gives the matrix entries but not the packing; confirmed from the reference: four 4-bit entries per word, 4 bits apart, at +8 .. +20. |
| Format tile heights | The Formats companion names the UBWC tile classes but not their heights; 1 (linear), 4 (RGB / P010 UBWC) and 8 (NV12 UBWC) are taken from the layout table of 9.2 and used by the multirect rule 3. |
| Choices where the document gives no value | Watchdog stop clears bit 0 of the timer CTL (the document has no disable sequence); VBIF XIN_CLR_ERR is written all ones; the VBIF halt is polled every 500 us up to the catalog's `xin_halt_timeout_us`; the VBIF clock force uses the TOP clock control of the client (as Linux); opaque alpha is exactly 0xffff; the DPU >= 12 border colour takes the same 12-bit input shifted to 10 bits; UBWC_STATIC_CTRL for encoders above 6.0 uses the downstream rule for majors >= 5 (BIT(30) for RGB, lossless; Linux leaves the register unwritten). All need a check on hardware. |
| Lossy UBWC formats (downstream UBWC_STATIC_CTRL [17:16]) | The Formats companion has no lossy UBWC formats, so the field is always 0 (lossless). |
| QSEED3 filter and write-order facts | The document names the QSEED3 registers but not the filter codes or the order. Resolved from the reference (Linux `dpu_hw_util.c`): 2D 4x4 = 0, circular = 1, separable = 2, bilinear = 3; alpha pixel-repeat 0, bilinear 1; write order DE, LUT, phase init, the four phase steps (Y H, Y V, UV H, UV V), preload, source sizes Y then UV, destination, OP_MODE last. The document should give them. |
| Scaler choices where the document gives no value | Decimation is never used (no field layout in the document); the QSEED3 step is limited to its 24-bit field (downscale below 8:1), QSEED2 to 2^26; a 90-degree rotation swaps the chroma subsampling for the scaler; QSEED2 component 3 uses component 0's filter; the downstream policy filters RGB components 1/2 with nearest; the C3 TB pixel-extension register is written with C3's own top/bottom values (drivers write the LR value there); the LUT swap bit is written as 1. All need a check on hardware. |
| DSPP PCC and GC packing | The document gives the PCC term registers (+4 per output) but not the coefficient format. Taken: 18-bit two's complement S2.15, saturated below 4.0, constant term masked to 16 bits on every version, RR/GG/BB only from PCC version 0x40000. Linux's CTM placement looks transposed against the document's downstream layout; the unit follows the document (term = input, +4 per output). GC packing resolved from the reference: C0 green, C1 blue, C2 red, two 10-bit entries per word (even low), indices reset, 512 x (C0, C1, C2) data writes, swap bit 0, then enable (+ 8-bit round). A colour-matrix test on hardware must decide the PCC orientation. |
| WB and CDM facts | Resolved from the reference (Linux `dpu_hw_wb.c`, `dpu_hw_cdm.c`): DST_FORMAT bit 8 = C3 enable, bit 14 = alpha from ALPHA_X_VALUE (written 0xff); WB_MUX codes PINGPONG & 7, 0xd (CWB 0/1), 0xb (CWB 2/3), 0xf none; CDM down-sampler coefficients (co-site H 0x16/0x1cc/0x100009e, off-site H 0xb0005/0x1db01eb/0xe40046, V 0x80004 / 0x60002), method codes (drop 0, average 1, co-site 2, off-site 3), CDWN2 method fields at bits 3 and 5, CLAMP_OUT 0x3ff0000, HDMI pack `1 | chroma << 1`; CDM_MUX 0xd for CWB. The WB registers neither driver writes (dither, matrix rows, downscaler, N16 phase, WB CSC) stay at reset: their layout is in no public source. |
| MDSS interconnect units | 4.4 gives the votes in kB/s (400 MB/s, `cpu-cfg` 14000 .. 153600); `IResourceControl::set_bandwidth` takes kbit/s, so `MdssPower` multiplies by 8 (saturating). A GDSC, clock or path the platform answers `Unsupported` for is left as the firmware set it and reported by `MdssPower::unsupported()`. |
| DSC rate-control parameters | The DSC encoders (5.12) and the DSI DSC control (12.4) are programmed from a complete VESA picture parameter set; deriving the rate-control values from bpp/bpc is VESA DSC arithmetic the document does not hold. Integration request R1. Until then the panel or sink supplies the PPS. |
| Frame commit poll interval | 10.1 .. 10.3 give the 84 ms limit but no interval: the waits poll every 1 ms (a frame is at least 4 ms). |
| Pipe preference of the resource manager | 12.8 does not order the pipe types for a plane: YUV takes a VIG pipe, a scaled RGB plane an RGB pipe before a VIG pipe, any other plane DMA, then RGB, then VIG (keeping scaler pipes free). Cursor pipes are not handed out. |
| DSI v2 escape clock source | 7.6 says only "search dividers 1..16 for a rate between 20 MHz and 5 MHz". Resolved from the reference (Linux `dsi_host.c`): the divider follows the byte clock, the byte clock is taken in whole MHz, and the first rate from 20 MHz down whose divider is at most 16 wins. |
| DSI DSC timing | 12.4 gives the DSC `hdisplay` for the timing registers but not what happens to `htotal`. The unit keeps the porches and the sync pulse (htotal - hdisplay + dsc_hdisplay), as the clock formula of 12.4 does; confirmed by the reference (Linux `dsi_timing_setup`). |
| DSI error registers | 13.2 says "read and clear". The unit writes back what it read for TIMEOUT_STATUS, only the PLL_UNLOCKED bit of CLK_STATUS, only the overflow/underflow bits of FIFO_STATUS (the EMPTY/FULL bits are states), only INTERLEAVE_OP_CONTENTION of STATUS0 and the five error bits of DLN0_PHY_ERR; ACK_ERR_STATUS gets its value then 0 as the document says. Write-one-to-clear is assumed for all of them; needs a check on hardware. |
| DSI RDBK_DATA_CTRL | 13.1 says "clear RDBK_DATA_CTRL" (hosts >= 1.1) without the sequence: the unit writes CLR then 0 before each read request. The main text puts the received count at [31:16], the DsiRegisters companion at COUNT [23:16]: the companion is used. |
| DSI transfer details the document leaves open | The unit restores CTRL after a transfer (command mode only for the transfer), checks the video-mode line limit per packet (13.1 step 2 "packets"), polls every 100 us, sends "set maximum return packet size" and the read request as two DMAs, and on bonded DSI leaves the order DSI0 then DSI1 to the display path (N1); CMD_DMA_CTRL BROADCAST_EN is never set (the document does not ask for it). |
| MIPI DSI data types | Which data types are long packets and which are reads comes from the MIPI DSI specification, not the document (13.1 names only the flags). |
| DSI long read with an appended report | Downstream's appended acknowledge-and-error report (4 bytes after the answer) pushes the oldest bytes of a 14-byte pass out of the 16-byte window; the unit then repeats the pass in 10-byte steps (its own derivation from the window model of 13.1). Never seen on hardware. |
| DSI panel model | `tests/FakeQcomDisplayDsiPanel.hpp` validates the host against the document, not against hardware; ECC and CRC are 0 in its answers and its read-back window holds 0xee before short answers. |
| DSI PHY 7 nm divider mux | Algorithms 2.1 does not say how DSICLK_SEL is chosen; Linux leaves the mux as the firmware set it. The unit chooses pll_bit or pll_bit/2, whichever gives the pixel rate closer (pll_bit on a tie), the smallest bit divider 1..15 and then the smallest out divider whose VCO lies in range. Needs a check on hardware. |
| DSI PHY bias and lock failure | The PHY enable counts as the first bias user (Linux `pll_enable_cnt = 1`) and disable resets the count. 7 nm bias off follows the document's order (clear SHUTDOWNB, then MUXES = 0); 10 nm follows Linux's (MUXES = 0, then clear bit 5). A PLL that does not lock is fully undone (PLL_CNTRL and the biases; Linux leaves the bias on). The 7 nm unprepare also writes PLL_CNTRL = 0 on the slave ("the same on the slave"). |
| Negative hs_rqst | Below about 160 Mb/s the v2/v3/v4 generators give a negative hs_rqst; Linux writes it masked. The PHYs reject such a mode (BadArgument) rather than program a wrapped value. |
| 7 nm clk_pre / clk_post above 63 | The v4 generator can give clk_pre/clk_post above the host's 6-bit CLKOUT fields (68 at 2.5 GHz) and `DsiHost::enable_host` rejects values above 63; Linux masks them to 6 bits. The display path (N1) must decide: pass `& 0x3f` the way Linux writes them, or keep the rejection. The 10 nm, 28 nm and 28 nm-8960 PHYs reject such a mode themselves. |
| 10 nm PLL details | 2.2 computes a prop gain (8/10/12) but the write list writes PLL_PROP_GAIN_RATE_1 = 0x08 (as Linux): the unit writes 0x08 and keeps the computed value unused. "Prepare as for 7 nm" cannot be literal (the 10 nm companion has no SPARE4 / CTRL_3): the sequence is taken from Linux (`dsi_phy_10nm.c`). BITCLK_SEL [3:2] is written by read-modify-write (Linux writes all of CLK_CFG1). The CTRL_0 bit 5/6 and CLK_CFG1 bit 5 names follow the 7 nm layout. |
| Companion bug: 14 nm CLK_CFG0 | The DsiRegisters companion gives `DIV_CTRL_3_0` at shift 4 / mask 0xf0 in DSI_14nm_PHY_CMN_CLK_CFG0, while Algorithms 2.3 (and the reference, Linux `dsi_phy_14nm.c`, which reads N1 as `data & 0xf`) say bits [3:0]. The unit uses [3:0] for N1 and [7:4] for N2 (`static_assert`ed against the companion's DIV_CTRL_7_4); the companion should be corrected. |
| 14 nm PLL facts the document leaves open | Resolved from the reference (Linux `dsi_phy_14nm.c`): the lock poll reads RESET_SM_READY_STATUS up to 15 times 1 ms apart for bit 5 and then again for bit 0; VREF_CFG1 = 0x10 is written before CMN_PLL_CNTRL = 1; the 10-bit VCO_DIV_REF and KVCO_DIV_REF split 8/2, VCO_COUNT 8/8, KVCO_COUNT 8/2, SSC_ADJ_PER 8/2, SSC_PER and SSC_STEP_SIZE 8/8. Choices of the unit: a PLL that does not lock is stopped again (CMN_PLL_CNTRL = 0; Linux leaves it), a set-rate without spread spectrum writes SSC_EN_CENTER = 0 (Linux never writes it then), the dividers are the smallest N1 that puts the VCO in range and N2 = ceil(VCO / N1 / 2 / pixel) (2.3 says "the rules of 2.1"), and the PHY rejects timings whose counts do not fit 8 bits or are negative. |
| 20 nm PLL facts the document leaves open | Resolved from the reference (downstream `dsi_pll_20nm.c`, `dsi_20nm_pll_util.c`): POST_DIVIDER_CONTROL [3:0] holds N itself (1..15); the downstream ORs N and the mux bit into the register, the unit replaces the fields (read-modify-write); the rate registers are written FRAC1..3, DEC1, DEC2, CMP1..3, CMP_EN; the poll reads RESET_SM up to 16 times 1 ms apart (15 ms) per bit; the second PLL of a bonded pair is powered down after every lock attempt and on disable. Choices: the direct mux path when 8 x byte reaches 300 MHz, else the smallest N; the pixel divider ceil(VCO / (2 x pixel)); a failed lock (first or re-lock) is undone (step 7 and power-down) and forgets the calibrated rate, so the next prepare calibrates again; the downstream re-lock comment says "except VCO tune" but writes both codes, as the document says, and so does the unit. |
| DP PHY_AUX_INTERRUPT_CLEAR region | 13.4 places it "in the PHY AUX block"; the DpRegisters companion lists it with the controller registers and the reference (Linux `dp_aux.c`) writes it, after reading PHY_AUX_INTERRUPT_STATUS, through the controller's AUX region. The unit does that. |
| DP AUX details the document leaves open | Resolved from the reference (Linux `dp_aux.c`): every I2C request sets NO_SEND_ADDR, every I2C write also NO_SEND_STOP (13.4 names them only for writes without a stop); the reply byte is stored only when its FIFO index matches (Linux stores it then stops); a "failure" for the recalibration count and the AUX reset is a request that got no interrupt within 250 ms; a hardware-reported AUX TIMEOUT is an answer and resets the count (as Linux); interrupt bits that decide nothing (WRONG_DATA_CNT alone, I2C bits on a native request) keep the wait going. Choices: the DPCD access retries DEFER and time-outs 32 times 500 us apart per 16-byte piece and continues a short reply where it stopped; the EDID read sends the segment pointer (blocks 2 and up) and the offset before each 16-byte step (what the reference's helper achieves for non-compliant sinks), and a failure after block 0 returns the blocks read so far. |
| DP recalibration | 13.4 step 5 asks for a PHY recalibration; the PHY step itself (15.8 step 9, QMP V3: cycle AUX_CFG1) is `QmpDpPhy::calibrate_aux`. The display path (N1) passes `QmpDpPhy::aux_calibration()` to `DpAux` (null for the PHYs without calibration: V4 and later combo PHYs and the eDP PHY), and the PHY object to `DpLink` as its `IDpPhy`. |
| DP PHY: the USB side of the shared common init | DpPhy 6.3 ends the common init with "set SW_PWRDN in the USB PCS POWER_DOWN_CONTROL register" and clears "the USB and DP AON toggle enables". Neither the USB PCS block offset nor its POWER_DOWN_CONTROL offset, nor the USB AON toggle offset, is in the document or a companion (6.1 lists only the DP-relevant blocks). `QmpDpPhy::init` does every other step and clears the DP AON toggle; it does not write the USB PCS or the USB AON toggle. This tree has no USB QMP driver to share the init with; the document should add those offsets (Linux `qmp_combo_offsets_*`: `usb3_pcs`, `usb3_pcs_aon`). |
| DP PHY: the PCS AON block of Glymur | The Glymur layout (`qmp_v8_n3_usb43dpphy_regs_layout`) has QPHY_DP_AON_TOGGLE_ENABLE at 0x010 of the PCS AON block, but 6.1's `usb43dp v8` set gives no PCS AON offset. `QmpDpPhyBlocks::pcs_aon` must be supplied by the board glue for that PHY; without it `init` fails with BadArgument rather than skip the step. The document should give the block offset. |
| DP PHY facts the document leaves open | Resolved from the reference (Linux `phy-qcom-qmp-combo.c`): the V8 PHY configure runs the shared V4/V5/V6 prefix (CFG_1, mode, AUX_CFG1/2, lane controls at the V4 offsets, clocks through the V8 helper, the start and status polls) before its own tail, and writes driver0, bias0, driver1, bias1 in that order. Choices: the CMN_STATUS and DP_PHY STATUS polls without a stated interval use 500 us steps and 10 ms like C_READY_STATUS; the V8 pixel-source divider is the same as V3's (the document gives only the V8 VCO_DIV values); the combo PHY has no SSC step in 15.8 (down-spread is announced to the sink only). `exit()` asserts the PHY's resets and turns its clocks and supplies off (the reverse of the common init; the document gives no exit sequence). `INVERT_CC_POLARITY` is a board option (`QmpDpPhyOptions`): the document's section 1 table has no column for it. A refused level keeps the previous levels. The eDP step 9 wait is 100 us (the low end of "100..1000 us"). |
| DP on `qcom,hawi-qmp-usb3-dp-phy` | The document's own open gap (section 19, DpPhy section 1): no source has that PHY's DP tables. `find_qmp_combo_config` answers null for it, so no DP PHY object can be made for it. |
| HDMI DDC facts and choices | 13.3 says START on the first transaction and STOP on the last; the reference (Linux `hdmi_i2c.c`) sets START on every transaction. The unit follows the document; an EDID read (offset write, then read) needs a repeated start, so this must be checked on an MSM8974/8996 HDMI port, and the document corrected if Linux is right. Resolved from the reference: the address byte is `addr << 1 | read` in the FIFO, the read data of transaction i starts one FIFO entry after its address byte (write data is counted, read data reserved), the pending-interrupt clear writes SW_DONE_ACK with SW_DONE_MASK (which also enables the done interrupt) up to 0xffff times, SW_DONE counts only with SW_DONE_MASK set. Choices: the "SOFT_RESET pulse" is SOFT_RESET then 0; the set-up runs at the start of every transfer (as Linux); a NACK of any transaction ends the transfer (the document: "per transaction"; Linux checks reads only); a transfer whose address bytes and data exceed the 8-bit FIFO index (256 entries) is refused; the SW_DONE wait polls every 1 ms; EDID extensions beyond the caller's buffer are not read and no checksum is checked (the EDID consumer does). |
| HDMI HPD facts and choices | 7.8 step 1 names "per-SoC HPD supplies": the unit turns on every supply the HDMI node lists (a fixed one answering `Unsupported` is skipped) and the HPD clocks of 4.3 for the family that the node lists (8960: `core`, `master_iface`, `slave_iface`; 8x74: `iface`, `core`, `mdp_core`, `alt_iface`; never `extp`). The document gives no HPD clock rates, so none are set. The HPD/DDC pins (pinctrl) have no interface in the driver layer: the platform must leave them in their HDMI function. The PHY reset asserts both resets, waits 100 ms and releases both by read-modify-write (Linux writes each step from the first value read). The interrupt re-arm (resolved from Linux `hdmi_hpd.c`): INT_EN, plus INT_CONNECT when nothing is connected. `disable` writes HPD_CTRL = 0 and HPD_INT_CTRL = 0 (the document gives no disable sequence). |
| DP PHY clock outputs | The PHYs compute their link clock (rate / 10) and pixel-source clock (rate / 2, 2, 4, 6) and report them (`link_clock_hz`, `pixel_source_hz`); they are not registered as clock providers, because `IResourceControl` has no provider side. The DP controller's `ctrl_link` / `stream_pixel` rates are set by `DpLink` through the platform. |
| DP HPD state 3..7 | HPD_INT_STATUS [31:29] values other than 0, 1 (pending) and 2 (connected) are not described; `DpController::hpd_state` answers `Other`, which counts as connected for the AUX reset rule. |
| 28 nm lock sequences | 2.4 gives the HPM, 8226 and LP lock sequences in outline; the delays, the LKDET_CFG2 toggles, the retry counts (HPM three power-ups of two attempts with five reads 100 us apart, 8226 seven attempts, LP one attempt of ten reads 50 us apart after 512 us) and the LDO toggle of the HPM retry were confirmed from the reference (Linux `dsi_phy_28nm.c`). The LP 500 ns waits become 1 us (the time source has microsecond granularity). A PLL that does not lock is powered down (GLB_CFG = 0). The 28 nm and 28 nm-8960 PHYs reject a mode whose clk_zero does not fit (9 bits / 8 bits: TIMING_CTRL_3 is written 0 on 8960). |
| 28 nm divider choice | 2.4 gives the tree but not how the post-dividers are picked: the unit uses VCO = 4 * byte when that lies in 350 .. 750 MHz, else the smallest post-divider 1 that brings 8 * byte * N into range, and the pixel divider ceil(VCO / pixel). |
| 28 nm-8960 field writes | 2.4.1 says Linux ORs into PLL_CTRL_2, CTRL_3, CTRL_8 and CTRL_9 without clearing the field; the unit replaces the field (read-modify-write) so a second rate does not merge with the first. The pixel divider (CTRL_10) is ceil(VCO / pixel); a calibration that stays busy 5000 polls turns the PHY off and fails the enable (Linux only logs). |
| DP training | `AMD/DpLinkTrain` (`DpLinkTrainer`) is not reused: it trains with 5 same-voltage tries, TPS2/3 only, no LTTPRs, no fallback and drives the encoder through ATOM-style `IDpSource` calls; 12.7.3 asks for 4 reads per swing (restarting on a swing change), TPS4, the repeater order and the source pattern handshake on MAINLINK_READY. `AMD/Dpcd` supplies `IDpcdAux` and register names; its parsing functions (`Dpcd.cpp`) are not called because `Dpcd.cpp` is not in the AArch64 kernel sources (`cmake/aarch64.cmake`), so linking it would break the AArch64 image once the unit is listed. |
| DPCD facts outside the document | 12.7.3 names the DPCD registers by name; their addresses and bits (TPS3/TPS4 caps, extended field 0x2200 with EXTENDED_RECEIVER_CAP_FIELD_PRESENT, LTTPR block 0xf0000 with the one-bit PHY_REPEATER_CNT, repeater registers at 0xf0010/0xf0011/0xf0020/0xf0030 + 0x50 (n - 1), TPS4 code 7, SCRAMBLING_DISABLE 0x20, the lane status nibbles) are the DisplayPort DPCD layout, confirmed against the reference's `drm_dp.h`. The extended field replaces the base one unless its revision is older (as the DRM helper). eDP table entries that are not one of the four PHY rates are skipped. |
| DP training choices | Resolved from the reference (i915 `intel_dp_link_training.c`, which the document cites for the order): the PHY levels are programmed only while training the repeater next to the source (or the sink without repeaters); the others get only their TRAINING_LANEx_SET. Resolved from Linux `dp_ctrl.c` / `dp_link.c`: MAX_PRE-EMPHASIS_REACHED is set at pre-emphasis 3 only. Choices: the 4-try rule counts status reads at one swing level; DOWNSPREAD_CTRL is written 0 when the sink has no down-spread (it and MAIN_LINK_CHANNEL_CODING_SET go as one 2-byte write); only LINK_RATE_SET is written for an eDP table rate; the pattern of the failing target is set to 0 after every failed attempt (12.7.3 says it for EQ); after the re-initialisation the main link enable, lane mapping and CONFIGURATION_CTRL are written again (the controller PHY reset only at the first bring-up); a repeater that fails in non-transparent mode switches to transparent mode and counts as one of the four attempts; a failed AUX access, a source pattern time-out or refused PHY levels end training at once (not link-quality failures). SET_POWER (0x600) is not written by `DpLink`: 12.7.3 does not list it; the connector glue (`DpOutput`, N1) writes D0 and waits 1 ms before `bring_up`, and D3 after `link_off`. The fallback does not re-check that the lower configuration carries the mode: `stream_on` then rejects it (BadArgument). |
| DP link and stream choices | 12.7.4 says the `ctrl_link` voltage comes "through the OPP table": the table is the device tree's, so `DpLinkSettings::link_microvolts` carries it per rate and an `Unsupported` operating point is accepted; every other clock failure fails the bring-up (a link clock left at a firmware rate cannot be used). MVID/NVID use the mode's pixel clock (halved for 4:2:0 inside Algorithms 5), `stream_pixel` is halved for wide bus or 4:2:0 (12.7.5 step 1). SDP_CFG3 UPDATE_SDP is written 1 then 0 (resolved from the downstream `dp_catalog.c`), in the link region (Linux `dp_panel.c`). The READY_FOR_VIDEO, IDLE_PATTERN_SENT and MAINLINK_READY waits poll every 1 ms (the document gives no interval). 4:2:2 is rejected by `stream_on` (CONFIGURATION_CTRL has no code for it). Stream 0 only; streams 1..3 come with MST (K8). |
| TU arithmetic | Algorithms 4 is computed in 32.32 fixed point as the document says; the pixel and link clocks are taken as exact fractions in MHz (kHz / 1000). A negative excess in the first pass or in a candidate's extra bytes counts as 0 bytes; a candidate whose TUs per lane give no denominator is skipped; the "repeat with extra_pixclk 4..1" loop resets the lower-error flag for every value. The DSC adjustment of 4.3 is applied after the 4:2:0 halving and before the FEC factor, and `bpp` stays the source bpp afterwards (the order and the bpp were resolved from the downstream `dp_panel.c` `_dp_panel_calc_tu`); the compression ratio is an input in hundredths. Asynchronous mode's extra delay is implemented but the unit runs synchronous. |
| DP audio | ISRC HB3 is kept from ISRC_1 [23:16] and its parity recomputed; MAINLINK_LEVELS keeps [11:5] and clears the bits above (as Linux `dp_audio.c`). |
| MST rate governor inputs | 12.7.6 step 3 takes the stream's PBN and the DSC / FEC overhead factors as given; the document defines neither the PBN formula nor the FEC factor, so they are inputs (`DpRateGovernorInput`) the MST stream code (K8c, `DpMstStreams`) supplies: the PBN as below, the factors from the caller. The "256 * lanes when target is an integer" rule is implemented as written (it gives ts_int + 1 slots). MSTLINK_DP_RG (companion) is used for the rate governor of streams 2 and 3, which the document's text does not name. |
| DSC over DP facts | Resolved from downstream `dp_panel.c` / `dp_catalog.c`: the PPS word parity runs the header parity function over 8 nibbles of a word above 0xff and over 2 nibbles otherwise (the function's own rule); `pclk_per_line` is rounded up from the unrounded byte count times the slices per interface; a packet asking for more slices than a line has becomes one slice; bytes per packet = ceil(slice_width * compressed bpp / 8) * slices per packet. Choices: the compression ratio of step 4 is the exact source/compressed bpp quotient the document writes (downstream rounds it to 2:1 or 3:1, which differs only for 8 bpp of 30); DSC_DTO's enable, bit 3 and ratio fields are cleared before they are ORed in (the document's "|=" would merge a previous ratio) and cleared on stream disable (downstream leaves them); the DTO acknowledge sets bit 1 and clears it again; a stream needs whole packets per line. Step 4's BE in lane for MST follows the document (`bytes_per_pkt * pkt_per_line mod 12`), not the older downstream source that uses the total line bytes. The PPS register offsets (0x184..0x1fc, stream 1 + 0x3e0) and MMSS_DP_FLUSH are the document's (not in the DpRegisters companion). |
| HDMI timing and infoframes | ACTIVE_H END is 12 bits in the companion ([27:16]): timings whose `htotal - hsync_start + hdisplay` exceeds 4095 (4K) are refused (BadArgument), not truncated as Linux's field macro would. Not interlaced: VSYNC_TOTAL_F2 and VSYNC_ACTIVE_F2 are written 0 (Linux `hdmi_bridge.c`). The audio infoframe line in INFOFRAME_CTRL1 is left 0 as Linux leaves it (the document says "line in CTRL1" without a value). The `extp` rate is the TMDS rate; a fixed `extp` (Unsupported) is used as it is. Power off waits the 20 ms after HDMI_CTRL and before `extp` goes off; the PHY power-down (L4) follows. |
| HDMI audio | The registers hold the base-row N and CTS with N_MULTIPLIER 2 or 4 (equivalent to N multiplied, as 13.5 says; resolved from Linux `hdmi_audio.c`); AUD_INT gets FIFO_URUN_INT and SAM_DROP_INT on enable and 0 on disable (Linux). N/CTS come from `AMD/HdmiInfoframe` (`Hdmi::acr`: the predefined table, else its calculation); CTS above 20 bits is refused. |
| HDCP 1.x | `qfprom_physical` and the secure-world HDCP service are platform inputs (a null QFPROM space gives Unavailable; `IHdcpSecureWriter` is the platform's secure-monitor call, which the integrator must supply where the SoC requires it; without it the writes are plain). The KSV list is read from the KSV FIFO in 64-byte pieces (one DDC transfer holds at most 253 read bytes; the FIFO continues where a read ended, per the HDCP 1.x specification) and the whole read is retried up to 100 times at 25 ms. KEY_STATE codes 4..6 are polled like the others until the 2 s time-out (the document says to poll until VALID). SHA_DATA writes are plain (the document marks only SHA_CTRL as TZ). The authentication interrupt wait polls every 20 ms when no routine is attached. The DDC idle wait of the failure path continues after its time-out (HDCP is switched off next either way). Never run against a real receiver: the R0/V computations are the transmitter's and are not modelled. |
| HDMI PHY and PLL choices | Resolved from Linux (the document names no resources): 8996/8998 PHYs take the supplies and clocks of their node (Linux: `vddio`, `vcca`, `iface`, `ref`; 8960: `core-vdda`, `slave_iface`); 8998 rounds the divider search half-down like 8996 (`hdmi_phy_8998.c`); the 8998 TMDS clamp is 25..600 MHz (the document says only "HDMI 2.0 range"). Unit choices: the 28 nm HPM post-divider is the smallest of 1/2/4/6 that puts the VCO in 600..1800 MHz (downstream picks it through a clock mux), written into POSTDIV1_CFG[1:0] after the list; 8x74 runs the PHY power-up (Linux values) before the PLL lists; 8960 enables the PLL before the PHY power-up; "retries" of the 8960 lock are 10 rounds after the first; the 8960 disable sets PD_PLL and clears PLL_PWRDN_B (the document's evident intent); the 8996/8998 PHYs are unprepared after a lock time-out; the repeated rows 23/24 of the 8960 148.5 MHz list are folded. The 810.9 and 1342.5 MHz HPM fixed lists differ from the calculator (seeds 0x1d66 / 0xf601 against 0x1e00 / 0xf600): hand-tuned, kept as listed. On 8960 the `extp` clock is the PLL itself (the upper interface, N1, sets the rate through the PHY). |
| DPU bring-up choices | The OPP table is the device tree's: its highest `core` rate and voltage are inputs (`DpuPlatform`); with none the running rate is the maximum. An `Unsupported` DPU clock, operating point or `core` rate is left as the firmware set it (recorded in `unsupported_clocks()`). MDSS_HW_VERSION that names another version than the compatible's catalog entry is reported (`version_matches()`), not refused: the compatible selects the entry. The IOMMU attach is a callback of the platform glue (no SMMU driver interface in the tree). |
| MDP5 choices | Resolved from Linux `mdp5_smp.c` (the document says "n blocks"): the watermark unit counts the blocks newly assigned to the pipe over all its planes, the reserved blocks of a client are the firmware's (among `reserved_state`) and are subtracted from its need without being written. SMP_ALLOC_W/R continue at stride 4 past the companion's 8 entries (44-MMB pools need 15 registers, as Linux writes them). The companion's msm8x53 row says `lm.count` 3 with two mixers listed: the two listed are used (generator whitelist). Unit choices: the pipe's old blocks are released before a new assignment and a pool that is too small leaves it without blocks; a stage id's bit 3 (STAGE6) goes into LAYER_EXT (the document's "stages >= 6"); a stage is valid when `stage - base < nb_stages`; two pipes may share a stage only with MDP_CAP_SRC_SPLIT; STAGEn_FG_ALPHA of BLEND_COLOR_OUT is set for stages blended with the pixel alpha (12.3); CTL_FLUSH completion polls every 1 ms for 84 ms (10.1's figure); the interface disable waits one frame time by the clock, not by the vsync interrupt; ACTIVE_*, BORDER_COLOR and HSYNC_SKEW are written 0 (as DPU INTF); `core` is set to the configuration's `max_clk` at bring-up (an Unsupported rate is kept); MDP-top registers are taken at `mdp.base` (0 in every row). |
| MDP4 facts and choices | Resolved from Linux (`mdp4.xml`, `mdp4_kms.c`, `mdp4_crtc.c`, `mdp4_*_encoder.c`), which the document leaves open: the PIPE[] order VG1, VG2, RGB1, RGB2, RGB3, VG3 and DMA_P/S/E = 0/1/2; DMA CONFIG PACK = 0x21 with the bpc codes; the overlay output to the DMA engine is OVLP SIZE, BASE 0, STRIDE 0, CFG 1 and DMA SRC_BASE/STRIDE/DST_SIZE 0; DMA_P drives DISP_INTF_SEL PRIM, DMA_S SEC, DMA_E EXT; the LCDC/DTV/DSI timing values use the MDP5 formulas with the mode's sync polarities and UNDERFLOW_CLR = ENABLE_RECOVERY | 0xff; the LVDS lane enables (one data lane per mux row on each channel), MODE_SEL for one channel and RGB_OUT for 18 bpp. Choices: 7.4 step 1 cannot know the revision before step 2, so `lut_clk` is turned on after the version read (revision 2 without it fails); `core_clk` gets the board's limit before it is enabled (the platform passes it, 1.1 lists them); "DMA_P/S/E op mode" writes DMA_P_OP_MODE and DMA_S_OP_MODE (DMA_E has none in the companion); "OVLP CSC config" is written for OVLP0 and OVLP1 (Linux writes indices 1 and 2); the LVDS reset is "released" by writing 0 (Linux leaves 0x33); the PLL lock is polled every 1 µs for 1 ms (Linux waits without a limit); only the 72 MHz PLL entry exists, other rates are Unsupported; RGB3 and VG3 have no OVERLAY_FLUSH bit. |
| MST sideband protocol (K8d) | The document (12.7.6 step 5) defers the sink side to the generic DisplayPort MST topology manager and gives none of its messages; the contract forbids transcribing it from the references, and the protocol is vendor-neutral (the AMD, Intel and NVIDIA display units need the same thing). Requested as a shared layer (R2). The unit implements everything up to `IDpMstTopology`; without the layer `add_stream` answers NoTopology, because a payload only the first branch knows about would reach no monitor. |
| MST facts outside the document | DPCD MSTM_CAP 0x21 bit 0, MSTM_CTRL 0x111 (MST_EN 1, UP_REQ_EN 2, UPSTREAM_IS_SRC 4), the payload table at 0x1c0..0x1c2 written in one AUX transaction, PAYLOAD_TABLE_UPDATE_STATUS 0x2c0 (bit 0 updated, write 1 to clear; bit 1 ACT handled), the clear-all request (VC 0, start 0, count 0x3f) and the packed table (a removal moves later payloads down) are the DisplayPort DPCD layout (DP 1.2 2.9.3, 2.6.4). The PBN formula, PBN per slot (`link kHz * lanes / 54000`) and the 5 ms x 30 polls are docs/Hardware/AMD/DisplayCore.Sequences.md 1.6; the 0.6 % PBN margin (factor 1006 / 1000) is the one docs/Hardware/Status/Intel/DisplaySkylakeAndLater.md records. VC ids are the lowest free of 1..63. The rate governor takes whole bits per pixel (12.7.6 step 3), so a fractional DSC rate is not accepted by `add_stream`. |
| HDMI above 340 MHz | HDMI 2.0 rates above 340 MHz need SCDC scrambling and the 1/40 TMDS clock ratio, which the document does not describe (15.7 only clamps the 8998 PLL to the HDMI 2.0 range). `HdmiOutput` offers modes up to 340 MHz; 4K modes are also refused by the 12-bit ACTIVE_H end field (12.5, "HDMI timing and infoframes"). |
| HDMI output choices | A monitor whose EDID cannot be read is driven as DVI (no infoframes) with the fail-safe 640x480 (CTA-861 format 1, which every HDMI sink takes); the HPD interrupt is level-sensed by HdmiHpd's rearm for the opposite transition, so polled (no MDSS line) a bounce shorter than the 100 ms service interval is not seen; the HDMI child bit is shared by HPD and DDC and both are acknowledged in the routine. The HDMI PHY region names (`hdmi_pll`, `hdmi_tx_l0`..`l3`, `hdmi_phy`) are the devicetree binding's (the document says "PHY and PLL regions"); without names the regions are taken in that order. The HDMI transmitter is taken only when the MDSS has no DP / eDP controller. |
| MDP5 / MDP4 device-tree bindings | The document names the blocks but not their device-tree nodes. Taken from the reference (Linux `Documentation/devicetree/bindings/display/msm/`, read only): the MDP5 wrapper is `qcom,mdss` with region `mdss_phys`, its MDP5 child `qcom,mdp5` or `qcom,<soc>-mdp5` with region `mdp_phys`; the MDP4 node is `qcom,mdp4`; the HDMI PHYs are `qcom,hdmi-phy-8660`, `-8960`, `-8x74` (`-8974`, `-8084`), `-8996`, `-8998` with regions `hdmi_phy` and `hdmi_pll` (8960 / 8x74). An MDP5 child or HDMI transmitter counts as part of the wrapper when its region lies within 1 MiB of `mdss_phys` (4.1 gives MSM8974's MDP5 at MDSS + 0x100). Unchecked on hardware. |
| MDP4 board clock | 4.3 gives the board limits by SoC (APQ8064 266.667 MHz; MSM8960, MSM8930, MSM8x60 200 MHz) but no device-tree property for them: the instance finds the SoC by its name inside any node's compatible (`qcom,apq8064-pinctrl` ...). A board whose SoC is named nowhere keeps the clock's running rate. |
| MDP5 wide modes | A mode wider than the mixer's `lm.max_width` (2048 on MSM8974) needs the right-mixer pairing of 5.16, whose pairing table (which mixer pairs with which) the Mdp5Catalog companion does not hold. Such modes are not offered (the monitor gets its next mode that fits). |
| MDP5 / MDP4 path choices | One pipe only (the first of RGB, DMA, VIG present, with an SMP client on SMP SoCs), CTL 0 and the first display mixer, the base stage with a black border; the frame buffer at most 4 GiB (the pipes' 32-bit addresses). MDP4: the vsync waits poll every 1 ms within the 84 ms limit of 10.4. The 8960 HDMI PHY offers a mode when its rate list has an entry within 0.5 % of the TMDS rate (the tolerance is a unit choice; the document lists the rates only). |

## Integration requests

### R1: a vendor-neutral VESA DSC parameter calculator
- File: a new shared header and source, e.g. `src/Hardware/Display/DscParameters.hpp/.cpp` (namespace `hardware::display`), built into every image.
- Change: a function that fills a VESA DSC 1.1/1.2 picture parameter set (initial/final offsets, scale intervals, nfl/slice/nsl bpg offsets, rc model size, the 14 buffer thresholds and 15 ranges of the pre-SCR tables for 8/10/12 bpc) from picture size, slice size, bits per component and integer bits per pixel. `AMD/DisplayCore/AmdDisplayDsc.hpp` (another wave 1 unit) has such arithmetic; the integrator may lift it into the shared place.
- Why: the DPU DSC encoders (`QcomDisplayDsc`) and the DSI DSC control need the PPS; the document (5.12, 12.4) gives only the register packing.
- Without it: DSC works when the panel description supplies the whole PPS (`DscParameters`); `QcomDisplayDscTest` covers the packing.

### R2: a vendor-neutral DisplayPort MST topology layer (the same request as docs/Hardware/Status/Nvidia/DisplayEvo.md R2)
- File: a new shared header and source, e.g. `src/Hardware/Display/DpMstTopology.hpp/.cpp` (namespace `hardware::display`), built into every image.
- Change: the DP 1.2 sideband message transport over `IDpcdAux` (DOWN_REQ 0x1000, DOWN_REP 0x1400, UP_REQ 0x1600, header CRC4 and body
  CRC8, segmentation), LINK_ADDRESS discovery of the topology, ENUM_PATH_RESOURCES, ALLOCATE_PAYLOAD, CLEAR_PAYLOAD_ID_TABLE, REMOTE_DPCD /
  REMOTE_I2C (EDID of a downstream monitor), CONNECTION_STATUS_NOTIFY from the ESI bits (0x2003), with ports as handles. An adapter
  implementing `hardware::qcom_display::IDpMstTopology` (`available_pbn(port, &pbn)`, `allocate_payload(port, vcpi, pbn)`) on top of it,
  and the instance (`QcomDisplayRegistration.cpp`) building `DpMstStreams` over its `DpMst`, `DpAux` and the layer when the sink's MSTM_CAP
  says MST.
- Why: DisplayMdpDpu.md 12.7.6 step 5 leaves the sideband protocol to "the generic DisplayPort MST topology manager"; without it no stream
  reaches a monitor behind a branch device.
- Without it: SST works on every DP / eDP connector; `DpMstStreams` (first-branch payload table, source slots, rate governor, ACT, the
  order and every undo) is covered by `QcomDisplayDpMstStreamsTest` with a topology double, and answers NoTopology on a real board.

### R3: the shared display helpers in the AArch64 image
- File: `cmake/aarch64.cmake` (the AArch64 kernel source list).
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.cpp` and `src/Hardware/Monitor/Edid.cpp` (both vendor-neutral,
  already in the x86-64 image through `CMakeLists.txt`).
- Why: `HdmiTx::write_avi_for_mode` and `hdmi_acr_values` use `hardware::Hdmi` (AVI infoframe, N/CTS), and `HdmiOutput::detect` uses
  `parse_edid` for the HDMI / DVI decision; the unit is built only for AArch64, whose image has neither source, so the kernel does not
  link once the unit is listed.
- Without it: the unit compiles and its tests (which name both sources) pass; the AArch64 link fails on `hardware::Hdmi::*` and
  `hardware::parse_edid`.

### R4: more than one display per driver instance
- File: `src/Hardware/Driver/DriverRegistry.hpp` (`IDriverInstance`), and the consumer that hands `display()` to the desktop.
- Change: `virtual uint32_t display_count() const { return display() ? 1 : 0; }` and `virtual IGraphicsProcessingUnit* display_at(uint32_t i)`
  (defaulting to `display()` for 0), so an instance can offer one framebuffer device per output.
- Why: an MDSS with several DP controllers (SC8280XP, SA8775P, X1E80100) or DP beside eDP has independent outputs with their own DPU
  paths; one `IGraphicsProcessingUnit` is one surface (N8).
- Without it: the instance drives one output (eDP first); the others stay dark. The DPU resource manager already hands out a path per
  owner, so a second `QcomDisplayDevice` needs only the instance wiring.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu --test QcomDisplayCtlTest
```

Tests: `QcomDisplayCatalogTest`, `QcomDisplayMdssTest`, `QcomDisplayMdssPowerTest`, `QcomDisplayInterruptsTest`, `QcomDisplayCtlTest`,
`QcomDisplayTopTest`, `QcomDisplayLmTest`, `QcomDisplayIntfTest`, `QcomDisplayPingpongTest`, `QcomDisplayVbifTest`, `QcomDisplaySsppTest`,
`QcomDisplayScalerTest`, `QcomDisplayDsppTest`, `QcomDisplayWbTest`, `QcomDisplayDscTest`, `QcomDisplayResourcesTest`, `QcomDisplayCommitTest`,
`QcomDisplayDsiConfigTest`, `QcomDisplayDsiPacketTest`, `QcomDisplayDsiHostTest`, `QcomDisplayDsiPhyTimingTest`, `QcomDisplayDsiPhy7nmTest`,
`QcomDisplayDsiPhy10nmTest`, `QcomDisplayDsiPhy28nmTest`, `QcomDisplayDsiPhy28nm8960Test`, `QcomDisplayDsiPhy14nmTest`,
`QcomDisplayDsiPhy20nmTest`, `QcomDisplayDpAuxTest`, `QcomDisplayDpMvidTest`, `QcomDisplayDpTuTest`, `QcomDisplayDpLinkTest`,
`QcomDisplayDpAudioTest`, `QcomDisplayDpMstTest`, `QcomDisplayDpMstStreamsTest`, `QcomDisplayDpPhyTest`, `QcomDisplayEdpPhyTest`, `QcomDisplayHdmiDdcTest`, `QcomDisplayDpDscTest`,
`QcomDisplayHdmiTest`, `QcomDisplayHdmiOutputTest`, `QcomDisplayHdmiHdcpTest`, `QcomDisplayHdmiPhyTest`, `QcomDisplayDpuTest`, `QcomDisplayMdp5Test`, `QcomDisplayMdp4Test`, `QcomDisplayThreadsTest` (on real threads), `QcomDisplayScanoutTest`, `QcomDisplayMdp5ScanoutTest`, `QcomDisplayMdp4ScanoutTest`, `QcomDisplayModesTest`, `QcomDisplayDeviceTest`, `QcomDisplayRegistrationTest`, `QcomDisplayMdpBoardTest`. ThreadSanitizer run of the threaded test
(the unit check builds with ASan only):

```
D=src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu; mkdir -p build/hosttmp/QcomDisplay/tsan
g++ -std=c++20 -O1 -g -fsanitize=thread -pthread -I src -I tests -o build/hosttmp/QcomDisplay/tsan/QcomDisplayThreadsTest tests/QcomDisplayThreadsTest.cpp \
  tests/KernelStubs.cpp $D/QcomDisplayCatalog.cpp $D/QcomDisplayInterrupts.cpp $D/QcomDisplayCtl.cpp $D/QcomDisplayCommit.cpp $D/QcomDisplayDsiConfig.cpp \
  $D/QcomDisplayDsiPacket.cpp $D/QcomDisplayDsiHost.cpp && build/hosttmp/QcomDisplay/tsan/QcomDisplayThreadsTest
```

Last result: see the end of this file. Regenerate the tables with `python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/generate_tables.py`.

Last result (2026-12-23, wave 1 review after pass 4): `scripts/driver-unit-check.sh ... --clean`: `compile aarch64: ok (60 sources,
0 warnings)`, all 53 tests passed, `driver-unit-check: QcomDisplay passed`. `QcomDisplayThreadsTest` under `-fsanitize=thread` (the
command above, with the `RoutineGate` test): all passed, no report.
