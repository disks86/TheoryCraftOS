# AMD display engine (DCE 6 to DCN 6.0): state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/`, manifest `Driver.unit`, name `AmdDisplay`, namespace
`hardware::amd_display`, `arch: all`. It is a **library**: it registers no driver of its own, because the GPU family units (wave 2)
bind the PCI device and drive the display through it; it is in every kernel image once the integrator lists it. Written from
[docs/Hardware/AMD/DisplayCore.md](../../AMD/DisplayCore.md) and its companions (Registers*, DmubInterface, Tables). Upward it offers,
so far: display version identification, the per-version register tables and a register map (segment bases, instances, fields), the
DMCUB firmware file parser and buffer layout, and the DMCUB itself (reset, load and start, GPINT, inbox1 ring, outbox1, hardware lock,
bounding-box copy), and the clock layer (DENTIST divider IDs and DCN 2.x DISPCLK/DPPCLK with the DID-127 FIFO correction, DPP DTO,
DCCG timer dividers with the S0i3 marker, the APU and dGPU SMU display mailboxes, power gating); since pass 2 also the OTG/OPTC
(timing, enable/disable, blank, DRR, manual trigger, ODM, synchronisation, interrupts, position), the OPP (DPG patterns and blanking, FMT),
the MPC blend tree, hot plug, the register-level AUX channel (`IDpcdAux` and `II2cBus`), the DMUB boot options, firmware-version rules,
command builders and outbox1 notification parser, and the section 18.2 register probe; since pass 3 the HUBP (surface, tiling, DCC, VM,
flips, blanking, MALL, cursor), the DPP (clock, format conversion, scaler with generated coefficient tables, line buffer), the DCHUBBUB
(reference clock check, watermarks, arbiter, DET and compressed buffer, self-refresh force) and the register part of the DCN bring-up
of section 7.2. Since pass 5 also the DMCU of DCE 11 to DCN 2.0 (8.3) and the pixel clock sources and DCCG routing (12.7, 15.2). Since pass 6 the DIO link encoder (12.8: DIG back end, DP PHY training and compliance patterns, MST slot table, FEC, PSR set-up, `IDpSource` for the existing 8b/10b trainer) and the DIO stream encoder (12.9: MSA, M/N, MST rate, DP blank/unblank per generation with the DIG resync FIFO, HDMI/DVI set-up with scrambling and SCDC, AFMT and VPG generic packets, HDMI and DP packet slots, the DSC PPS) for DCN 1.0 to 3.2. Complete against register models built from the document only. **It has never run on hardware or under QEMU**
(QEMU has no AMD display engine).

State after pass 6: bring-up items 1 to 3 of section 18 are done on the unit's side, item 4 (the register steps of the DCN init;
the VBIOS, DMUB, encoder, audio, panel and SMU steps belong to the blocks that are still open), item 5 (HPD and AUX/DDC through AUX), and
the pipe of item 6 (OTG, OPP, MPC, HUBP, DPP, DCHUBBUB), the DMCU and the pixel clock sources; since pass 6 the DIO encoders of DCN 1.0 to 3.2 and
8b/10b link training through them; since round 3 pass 3 the eDP panel (12.10, register and DMUB paths) and the display side of audio (12.11). The audio DTO values and ELD layout (gaps), HPO (128b/132b, FRL), LTTPR, the DCN 3.5+ encoders, lighting a stream (7.3) are open; since round 4 pass 4
colour management of DCN 3.0 to 6.0 (11.2) is done, its DCN 1.0/2.x part is open; since round 4 pass 5 the HPO DP engines of DCN 3.1 to 6.0
(12.13: link and stream encoders, stream mapper, VPG, DCCG stream clocks, OTG output mux, SST payload with ACT) and 128b/132b link training
with the fallback table, the 8b/10b fallback rules and the retry loop of 12.12 step 6 are done; since round 4 pass 6 LTTPRs (capabilities,
mode, AUX timeout, link limit, 8b/10b training hop by hop with the document's CR/EQ rules and the post-training adjust,
`AmdDisplayLttpr`), DCN 3.5+ IPS (`AmdDisplayIps`: shared-state signals, allow and exit idle with the SMU IPS2 exit, D-state) and the
DMUB side of 15.6 (reset detection, inbox hang check). HPO FRL is open; MST sideband messages are a gap (not in the document).

## Gap list against the existing code

The tree already holds AMD display code outside the unit (pre-existing driver files the unit must not edit). What it covers, and what
this unit still has to supply or reuse:

| Existing file | What it does | Relation to this unit |
|---|---|---|
| `AMD/AmdDcn1.cpp`, `AmdDcn1Registers.inc` | DCN 1.0 flip-only plane on the firmware-lit mode (hand-typed register subset) | Unit replaces the register subset with generated tables for every DCN; full DCN 1.0 init and modeset still to do here (checklist 4, 6) |
| `AMD/AmdDce11.cpp`, `AmdDce12.cpp` (+ `.inc`) | DCE 11/12 scan-out on the firmware mode | DCE 6 to 12 modeset not in the unit yet (checklist 13); the DCE register spellings (CRTC/GRPH/DCP names) are not in the curated selection of `generate_registers.py` yet |
| `AMD/AmdAux.cpp` | AUX through the AtomBIOS command table | Register-level AUX of section 12.14 to add (checklist 9); keep the `IDpcdAux` interface (`Dpcd.hpp`) so `DpLinkTrain` works on both |
| `AMD/AmdDdc.cpp`, `I2cEdid.cpp` | bit-banged DDC, EDID read through `II2cBus` | Reuse `II2cBus`; the hardware I2C engine (DC_I2C) is not in the unit yet |
| `AMD/DpLinkTrain.cpp`, `Dpcd.cpp`, `AmdDpSource.cpp` | 8b/10b link training against `IDpSource`/`IDpcdAux` | Reused: `AmdDisplayDpSource` (pass 6) is the `IDpSource` of the DCN DIG/DP blocks, tested with `DpLinkTrainer` against a fake sink; 128b/132b and LTTPR are new |
| `AMD/HdmiInfoframe.cpp`, `EdidAudio.cpp` | infoframe and audio descriptor building | Reuse the builders; the unit loads the packets they build into the AFMT (DCN 1.x/2.x) or VPG (DCN 3.0+) slots (pass 6, `AmdDisplayStreamEncoder`) |
| `AMD/AmdPanelPower.cpp` | eDP power sequencing via AtomBIOS | Register-level PWRSEQ/backlight of 12.10 to add (checklist 14) |
| `AMD/AmdMonitor.cpp`, `AmdModeSet.cpp`, `AmdScanout.cpp`, `AmdSecondaryGpu.cpp` | monitor list, mode choice and scan-out glue for the existing paths | Upper layer; the family units decide whether they call these or the unit |
| (none) | DMCUB, DCN register tables for DCN 2.0 to 6.0, DCCG, OTG timing, HUBP/DPP/MPC/OPP programming, DSC, HPO, interrupts, power gating | This unit |

## Checklist (bring-up order)

Items are small enough for one sitting. `[x]` done and tested here; `[ ]` open; `[gap]` recorded under Open gaps with its cause.

**Identification and resources (sections 1, 4, 5)**
- [x] 1.1 version from family + internal revision (every row of the table) and from IP discovery DCE_HWIP (every listed version); names
- [x] 1.2 block counts from the generated resource-pool table (Tables section 1), display IP 2.0.3 quirk (2 CRTC/HPD/DIG)
- [x] 8.1 / 8.3 DMCUB or DMCU, and the firmware file name per version (Renoir/Green Sardine, Sienna Cichlid/Navy Flounder split)
- [x] 4 segment bases per version (DCE 12 SEG3/4 = 0, Navi 10 SEG4 = 0, DCN 6.0 SEG3 unknown until IP discovery), byte address formula
- [x] 5 register tables generated from the seven register companions (`generate_registers.py`, 607 registers, 2770 fields, 40570 instances, 27 tables since round 4 pass 5 (the HPO DP registers, with the laid-out MSA, GSP, VC rate, SAT and custom-pattern groups checked at 327 listed places); 453 registers, 2325 fields, 34385 instances since round 3 pass 3 (panel, ABM and audio added, with per-register `FIELD_RENAMES` for spellings that differ by version); 428 in pass 6, 347 in pass 4),
      checked against the companions' stated counts; pass 3 adds instance synthesis from a reference register's stride (`~`, the HUBP cursor)
      and letter-suffixed sets (`{L}`, the watermark sets A..D); pass 4 adds borrowed fields (an instanced register listed without
      fields takes those of its instance-0 spelling: DCE `DP_AUX{n}_*` from `AUX_*`) and one-based instances whose field names carry
      the number (`^1`: DCE 6/8 `DC_HPD{n}_*`)
- [x] register map: offset by register/instance, field read/update/compose/poll, refusal of absent registers, fields of another register
- [x] 18.2 plausibility check of a known register after mapping (`amd_display_probe_registers`: DMCUB_CNTL, else OTG0_OTG_CONTROL, else DCE CRTC0_CRTC_STATUS; all-ones refused)
- [x] 5.3 DCE register spellings in the curated selection: CRTC (control, status, position, frame count, blank, double buffer, master update, interrupt control, V_UPDATE status, vertical interrupt 0) and DCP GRPH (enable, control, address, pitch, update, flip, interrupt control/status) in pass 2 and 4; AUX of DCE 6 to 12 through borrowed fields, DC_HPD of DCE 6/8 (offset 0x1808 + 3n, one-based) and DCE 10 to 12 in pass 4; DIG shares the DCN spelling. DCE 6/8 HPD control and toggle filter are a gap (not in the companion)
- [gap] IP discovery segment bases accepted from the family unit: the unit's side (`AmdDisplayRegisterMap::set_segment`, refusal of
      unknown bases) is done and tested; reading IP discovery and calling it is the AmdgpuCore family unit's (wave 2), see Open gaps

**DMCUB (sections 8.1, 8.2, 10)**
- [x] firmware file: common header + DMCUB v1.0 extension, PSP header/footer (256/512/1932), metadata in bss or at the end of
      inst_const (0..15), defaults; truncation and bit-flip tests
- [x] buffer layout: twelve windows, 256-byte alignment, 64-byte sizes, 4 KiB total, overflow refused
- [x] step 1 support check (CC_DC_PIPE_DIS.DC_DMCUB_ENABLE)
- [x] step 2 reset with STOP_FW (best effort), soft reset, DMUIF reset, pointer zeroing; DMCUB_CNTL.SOFT_RESET before DCN 3.1
- [x] step 3 backdoor load (SEC_CNTL, CW0/CW1 with FB translation)
- [x] step 4 CW3..CW6, REGION5, REGION6 (DCN 3.5+)
- [x] steps 5 to 8 mailboxes, boot options, PSP version, release, boot status wait (hw_power_init_done on DCN 3.5+)
- [x] 10.3 GPINT with acknowledgement and SCRATCH7 response
- [x] 8.1 bounding-box GPINTs (100..97, BB_COPY 96; 30 ms / 200 ms)
- [x] 10.1 inbox1 ring: copy, wrap, read-back flush, doorbell, completion, reply slot, full, hang detection; threads
- [x] 10.2 outbox1 read and rptr update
- [x] 10.4 hardware lock: ring command layout and inbox0 lock word with SCRATCH17 ack (inbox0_lock_split)
- [x] 18.3 proof sequence: GPINT GET_FW_VERSION then a NULL ring command (`AmdDisplayDmub::prove`)
- [x] GPINT DATAOUT read and clear (DMCUB_INTERRUPT_ENABLE / ACK pulse) of 10.3 step 3
- [x] 10.1 boot options per version (`dmub_boot_options`: DCN31B phy mux, lower HBR3 PHY SSC and IPS sequential ONO on 3.5/3.5.1/3.6/4.2/4.2.1, the platform's DPIA/IPS/power choices)
- [gap] 8.2 reg inbox0 (DCN 3.5+ register-based single command path): registers generated, handshake not in the document
- [x] 8.1 firmware-version quirks (p-state verification on 3.1.2/3.1.3 with 4.0.0..4.0.58, 3.1.4 with 4.0.0..8.0.15; PSR-SU needs 4.0.59; DCN 2.1 DMCU choice)
- [x] 10.5 typical commands: OUTBOX1_ENABLE, QUERY_FEATURE_CAPS (and its reply), DP_AUX_ACCESS, outbox1 AUX reply and HPD notify parsing (bit-flip tested)
- [x] 8.3 DMCU (DCE 11 to DCN 2.0, `AmdDisplayDmcu`): state, MCP_INIT_DMCU with the version block and fractional PWM, the command protocol (ready wait, data registers, bytes 1/2, acknowledgement), IRAM write with MCP_INIT_IRAM and auto-increment read with the power-state wait (DMU_MEM_PWR_CNTL / DCI_MEM_PWR_STATUS), PSR set (field-checked data words), enable/exit with the DCN (500 us x 1000) and DCE (10 us x 100) waits, PSR wait loop, ABM level/pipe/off-at-once, backlight ramp, PHY sync lock, CRC window; ABM register init and BL1_PWM_USER_LEVEL belong to 12.10

**Initialization (section 7)**
- [x] 7.2 DCN init, register steps: 2 (VGA release), 4 (DCHUB reference clock check), 7 (power gating allowed, IP_REQUEST_EN around it on
      DCN 2.x), 8.1 to 8.7 (running OTGs blanked through the OTG on DCN 1.0 or the DPG on DCN 2+ and locked, DET to 0 on DCN 3.1+, MPCC reset,
      HUBP blank per generation, unlock, MPCC idle, HUBP/DPP/OPP clocks off, pipe and DSC power gating, OTG double-buffer modes, self-refresh),
      13 (clock gating), DCN 3.0+ arbiter; seamless boot skips step 8 (`AmdDisplayInit`)
- [ ] 7.2 DCN init, steps of other blocks: 1 (clock read, DCN 3.1+ DCCG init), 3 (VBIOS golden init), 5 and 6 (DIG init, DP blank), 9 to 12
      (audio, panels, DMCU, DIO memories), 14 (SMU watermark ranges), 15 (interrupt enables); DCN 3.2+ MALL/SubVP and FAMS set-up
- [ ] 7.1 DCE init (DCE 6 to 12)
- [ ] 7.3 light one stream: plane, OTG, OPP, stream and link encoders in order

**Clocks and power (sections 12.7, 15)**
- [x] 15.1 DENTIST DID arithmetic (quarters, clock, DID choice) and DCN 2.x DISPCLK/DPPCLK writes with CHG_DONE waits
- [x] 15.1 DID-127 FIFO correction (DID 126 step, add/drop pixels with DCCG_FIFO_ERRDET_OVR_EN)
- [x] 15.1 SMU display mailbox, APU (C2PMSG_67/83/91 at MP SEG0 0x16000) and dGPU (0x1628A/0x16273/0x16274), result codes, APU 0xFF rewrite
- [x] 15.1 clock requests per version (`AmdDisplayClockRequests`): the message ids of Tables section 4 and Dcn60.md 5.1 (`generate_smu_messages.py`, 13 sets), APU in MHz rounded up, dGPU SetHardMinByFreq with PPCLK ids of DCN 3.0/3.2/4.0.1, DCN 6.0 DALSMC (four arguments, Get*Freq confirmation polls, DISPCLK resend rounded up, hard-min status), DCN 3.2 SMU-owned DENTIST (SetHardMinByFreq for DID 126 around the FIFO correction); gaps: CHG_MODE ramping, DCE SetDCEClock (AtomBios unit), DCN 2.0 and 4.2 routes, Z-state arguments (Open gaps)
- [x] 15.2 DPP DTO (phase ceil(255 x requested / reference), modulo 0xFF, enable; pipe off clears only the enable)
- [x] 15.2 timer dividers (0x00120264/0x001186A0/0x0E01003C, REFCLK_CNTL = 0; DCN 2.1 0x00120230/0x0010BB80, skipped on the S0i3 marker 0x00120464)
- [x] 15.2 DP DTO (DCE 11.2 to DCN 3.6, video rates of Tables 5 generated by `generate_clock_tables.py`, DCN 2.0 modulo reset), DTBCLK DTO in both rule sets (3.1.2/3.1.5/3.1.6 and 3.1.4/3.2/3.5/3.6 with DTBCLK_P routing), DCN 4.0.1/4.2/6.0 integer DTO with its gating, OTG pixel-rate DIVK1/K2 and the DCN 6.0 TMDS divider, symbol clocks (PHY symclk, SYMCLK32 SE/LE, DPSTREAMCLK, HDMISTREAMCLK, HDMICHARCLK, DTBCLK_P, the DCN 3.1 SYMCLK32 init), clock gating and DC_MEM_GLOBAL_PWR_REQ_DIS (`AmdDisplayPixelClock`); the audio DTO moves to 12.11
- [x] 12.7 pixel clock sources: the PLL target (deep colour, 4:2:0, DP symbol clock), the Sequences 8 divider search and delta-sigma spread spectrum (128-bit products, no runtime division helpers), deep-colour resync on DCE (PIXCLK<n>) and DCN (PHYPLL A..G with 4:2:0 double rate), and the per-signal, per-version source table (`select_source`), which returns what the VBIOS SetPixelClock still has to do (the call itself is the AtomBios unit's)
- [x] 15.3 power gating per domain (DOMAIN<n>_PG_CONFIG/STATUS, DC_IP_REQUEST_CNTL, DCN 3.5 force-on skip, 1 ms / 10 ms waits) and the domain map of DCN 1.0, 2.0 to 3.0.x, 3.5/3.6
- [x] 15.4 self-refresh and p-state force bits (`DCHUBBUB_ARB_DRAM_STATE_CNTL`)
- [x] 15.5 IPS of DCN 3.5+ (`AmdDisplayIps`, round 4 pass 6): the driver signals of every policy with the RCG and in-VPB additions and
      the per-version default, the shared-state feature blocks found by id, allow idle (ring drained, signals, DCN_NOTIFY_IDLE without
      waiting), exit idle (signals cleared, the SMU DispIPS2Exit with the 2000/800 us delays and the IPS2-committed poll, the DMUB
      power-up wait and the inbox resync, DCN_NOTIFY_IDLE(0) waited for, the IPS1 poll, the "previous signals all 0" rule, IPS v2),
      SET_DC_POWER_STATE D0/D3, the firmware's detection-required bit; new DMUB helpers `post`, `wait_idle`, `resync_inbox`, `wait_powered`
- [ ] 15.5 PSR set-up and operation (Sequences 5.1/5.2) and Replay (5.3) through DMUB; Z-states are a gap (no argument encoding)
- [x] 15.6 the DMUB side: firmware lost after a GPU reset (`check_reset`: SCRATCH0 = 0, ring state dropped until `start()`), the inbox
      hang check (`check_inbox_progress`: rptr behind wptr and not moving over a window), the OTG hang check (pass 2), DMUB stop
      (`reset()`) or D3 (`AmdDisplayIps::set_power_state`)
- [ ] 15.6 suspend/resume of the streams (blank, OTG off, PHY off, panel off, pipes power-gated; resume = section 7 again): composed with 7.3
- [x] 15.7 thermal: the document says the display engine has no thermal sensor of its own (nothing to drive; the GPU family units own it)

**Display pipeline (sections 9, 11, 12)**
- [x] 12.2.1 OTG timing programming (DCN and DCN 6.0 VTG forms, field-width checks before any write); 12.2.2 enable/disable with DISABLE_POINT_CNTL per generation, immediate disable, BUSY waits, clocks; blank and black colour; 12.2.3 DRR, manual trigger (DCN 1 and DCN 2+), static screen; 12.2.4 ODM memory masks of every rule set; 12.2.5 synchronisation; section 6 update lock
- [x] 14 OTG interrupts (VSTARTUP, VUPDATE_NO_LOCK, vertical line 0: enable and acknowledge), position/frame-count hang check of 15.6
- [x] 12.4 HUBP surface programming (format codes and crossbar, tiling per generation of 9.3, DCC per 5.2, pitch, rotation and mirror,
      viewports, VMID), the DCN 1.0 per-HUBP VM copy of 9.1, flip in the documented order with stereo, flip pending, earliest in use, flip
      interrupt, blank per 7.2 step 8.4, unblank, underflow
- [x] 11.1 DPP clock (DPPCLK_RATE_CONTROL on DCN 1.x) and format conversion; 11.3 scaler (modes, 3.19 ratios, initial phases and the
      interlaced bottom field, taps, 2-tap hard-coded coefficients, coefficient RAM loads from the generated 64-phase tables of Tables
      section 2 and the bank switch, line buffer MEMORY_CONFIG algorithm, LB data format, memory power, RECOUT and MPC size)
- [x] 11.2 colour management, DCN 3.0 to 6.0 register shape (`AmdDisplayColor`, `AmdDisplayColorCurve`, round 4 pass 4): the three PWL
      layouts and the sRGB, BT.709, gamma 2.2/2.4, PQ and HLG curves in both directions (`generate_color_curves.py`, 24.40 fixed point,
      integer only), curves from caller 16-bit LUTs, the custom float and U0.14 forms, RAM curves with bank choice and the per-channel
      mask passes of Sequences 4.2 (DPP GAMCOR and blend gamma, MPCC output gamma, MCM 1D LUT), shapers (DPP, MCM, RMCM), 3D LUTs by
      host (four RAMs, 12-bit pairs and 30-bit words, 17^3/9^3) and by HUBP fast load (MCM from DCN 4.0.1, RMCM incl. 33^3, status,
      disable), RMCM attach/detach, the MCM location (DCN 3.2 rule), the nine 3x4 matrices with set A/B and S2.13 format, LUT memory
      power (Sequences 4.1 and the DCN 6.0 GAMCOR rule) and the MCM low-power init, CM bypass
- [ ] 11.2 colour management on DCN 1.0 and 2.x: DGAM ROM/RAM, RGAM, the older blend gamma and MPC output gamma register shape (other
      bank layout, no LUT colour mask), DCN 1.0 output CSC (COMA/COMB)
- [ ] 11.2 DWB colour (13.1)
- [x] 12.3 MPC tree (init, insert above/at the bottom, remove, read back from the hardware with loop refusal), blend settings, background, idle wait, output depth; 7.3 step 7 rate control (DCN 2.0.1, DCN 3.0+)
- [x] 12.5 DPG test patterns, solid colour and per-colour-space black, video, update wait, blanked state
- [gap] OPP CRC as the bring-up check of 18.6 (no OPP_PIPE_CRC registers in the companions)
- [x] 11.5 OPP/FMT output formatting (truncation/dither per depth incl. DCE 6, encoding and subsampling, clamp, dynamic expansion, 4:2:0 memory power), OPP pipe clock and the 4:2:x left-edge pixel of 7.3 step 8
- [x] 9.4 DET and compressed buffer sizes (shrink before grow, *_SIZE_CURRENT waits), DCN 3.2+ reserved space and DET_DEPTH; MALL per pipe
      (USE_MALL_SEL, cursor caching by the 16 KiB rule, SubVP's FORCE_ONE_ROW_FOR_FRAME and CURSOR_REQ_MODE)
- [x] 11.6 HUBBUB watermark programming (ns to reference cycles with field clamping, sets A..D, the DCN 1.x edge request and the later
      double-buffered change), SAT_LEVEL, MIN_REQ_OUTSTAND per version
- [ ] 11.6 the DML model (DisplayCore.Dml.md) and the per-pipe DLG/TTU registers it computes
- [x] 12.6 DSC (`AmdDisplayDsc`): validation and derived values (slice size, BITS_PER_PIXEL x16/x32, ICH reset, alternate ICH, format flags), defaults of Dcn60.md 13, DSCC_CONFIG0/1, the 23 PPS registers (thresholds >> 6, signed range offsets), DSCCIF, DSC clock, DSCRM forward and the disable wait; the VESA rate-control tables and formulas are the caller's (gap)
- [x] cursor (18.8): HUBP attributes, position, hot spot, enable, CURSOR_SETTINGS and the DPP mirror, on every DCN including the
      synthesised pipe instances

**Outputs (sections 12.8 to 12.15)**
- [x] 12.15 HPD (enable with the connector's debounce, debounced and raw sense, interrupt arm/ack/re-arm, HPD RX)
- [x] 12.14 AUX channel (init per generation, timeout encoding, arbitration with AUX reset, transaction, retry policy, native DPCD and I2C over AUX through `IDpcdAux` and `II2cBus`)
- [x] 12.8 DIO link encoder, DCN 1.0 to 3.2 (`AmdDisplayLinkEncoder`): DIG_BE_CNTL mode/HPD/front-end mask and its read-back, enable, TPS1..4 with
      the training-complete/bypass/PRBS clears, D10.2 and PRBS7/23 compliance patterns (ATEST_SEL, the bypass order), DP_CONFIG lanes and
      DPHY_INTERNAL_CTRL per panel mode, the MST slot allocation table with its update/keep-out wait, the TMDS clock pattern, PSR fast
      training and GSP0, FEC (DPCD 0x120, READY_SHADOW, the 7 us before FEC_EN, status, disable)
- [x] `IDpSource` for DCN (`AmdDisplayDpSource`): `DpLinkTrainer` trains through the DIG/DP blocks against a fake sink (pass 6 test)
- [x] 12.9 DIO stream encoder, DCN 1.0 to 3.2 (`AmdDisplayStreamEncoder`): DP pixel format and ODM combine, MISC0/MISC1, MSA timing (borders,
      polarity, interlace), M/N with N_MUL, MST rate X/Y, unblank per generation (DCN 1.0; DCN 2.0+ with the DIG_START pulse where it exists,
      the steer FIFO reset, pixels per cycle on 3.1.4/3.2 and the DIG resync FIFO), blank at the next vertical blank; HDMI (TMDS set-up,
      pixel encoding, HDMI_CONTROL with deep colour and scrambling, GC/null packets, audio info frame line, AV mute), DVI; SCDC over DDC;
      generic packets through AFMT (DCN 1.x/2.x) and VPG (DCN 3.0+) with their conflict waits; the HDMI slot map of both generations and the
      DP slots (VSC, SPD, HDR unless the firmware owns it, adaptive sync); the DSC PPS in slots 11..14 (DCN 3.0+)
- [gap] 12.8/12.9 on DCN 3.5+, 4.x and 6.0: the DIG back end moved to DIG_BE_CLK_CNTL/DIG_FE_CLK_CNTL/DIG_FE_EN_CNTL and DCN 4.0.1 changed DP_PIXEL_FORMAT; the document gives no programming for them (Open gaps)
- [x] 12.12 DP link training at all rates: 8b/10b through `AmdDisplayDpSource` (pass 6); 128b/132b (`AmdDisplayUhbrTrainer`, round 4 pass 5: link configuration with 0x108 = 128b/132b, TPS1, the 0x2216 interval, TX FFE presets (the highest of the lanes on every lane, through `IAmdDisplayUhbrPhy` = the VBIOS transmitter call), TPS2 with the presets in one write, the 20-loop channel-EQ loop with LT_FAILED, EQ alignment every 2.5 ms within 400 ms, CDS every 2.5 ms within (repeaters + 1) x 20 ms, training off and the encoder active); the fallback table and the 8b/10b CR/EQ fallback rules; the retry loop of step 6 (`amd_display_dp_train_with_retries`)
- [x] 12.12 LTTPR (`AmdDisplayLttpr`, round 4 pass 6): the capability field 0xF0000..0xF0007 (count encoding, presence, truncation and
      bit-flip tested), the mode (0x55, or 0x55 then 0xAA) and its choice (non-transparent for 128b/132b), the 3.2 ms AUX timeout of
      12.14/section 16, the link limit through the repeaters; `AmdDisplayDp8b10bTrainer`: the 12.12 8b/10b steps for every hop, each
      repeater from the source side outwards then the sink (0x100/0x101/0x107/0x108, the CR interval chosen once by the revision /
      0x0E / LTTPR rule, the 5-byte first burst, the CR stops: maximum swing, five equal swing requests, 100 tries, with the lane-group
      results; TPS4 for repeaters and TPS4/TPS3/TPS2 for the sink with scrambling on TPS4 only; 6 EQ tries with the sink's or the
      repeater's interval table; "EQ fail CR partial"/"EQ fail CR"; each repeater's pattern cleared; 0x102 = 0 and source complete; the
      post-training adjust with up to 6 adjustments and 200 ms), the source drive following only the hop next to it; 128b/132b through
      repeaters uses `AmdDisplayUhbrTrainer` with the repeater count after `amd_display_lttpr_set_mode`
- [x] HDMI scrambling above 340 MHz (HDMI_CONTROL scramble/clock-rate bits and the SCDC writes, pass 6)
- [x] 12.13 HPO DP (DCN 3.1 to 6.0, `AmdDisplayHpoDp`, round 4 pass 5): bandwidth (UHBR x lanes x 0.9671), time slots, VC rate X.Y (Y = ceil(fraction x 2^25), carried), hblank symbol width, PBN; the link encoder (clock, DPHY reset when not running, enable with precoder and lane code, TPS1/TPS2/active modes, per-lane test patterns, the 264-bit custom pattern, square wave, the SAT table with the at-ACT or immediate update and its 100 us x 200 wait, the VC rate with its 1 us x 10 wait, DP-alt mode); the stream encoder (clock, reset handshake, enable, stream mapper, unblank with both FIFO resets and the CRC, blank with the 10 us x 5000 stream wait, pixel format with double buffering, the nine MSA words, hblank, SDPs through the encoder's own VPG in GSP slots 0/2/3/5 with the adaptive-sync line, PPS in slots 11..14 with VB-ID line 3, audio with the APG clock where it exists); the DCCG stream clocks (DTBCLK_P, DTBCLK DTO, DPSTREAMCLK per generation, SYMCLK32 with the Yellow Carp B0 PHY mux); `OTG_OUT_MUX`; the SST payload allocation (DPCD 0x1C0 table, 0x2C0 updated, the source SAT at ACT, ACT handled with the lane-lock check, VC rate)
- [ ] 12.13 HPO FRL (HDMI 2.1 FRL encoders and FRL training): not started
- [x] 12.11 audio, display side (`AmdDisplayAudio`, pass 3 of wave 1 round 3): N/CTS for 32/44.1/48 kHz from the three tables of Tables section 6 (`generate_audio_tables.py`, 24/36/48 bpp; 30 bpp and unlisted clocks by the document's rule N 4096/6272/6144, CTS = pixel clock in kHz; 20-bit refusals), the DIO `HDMI_ACR_32/44/48` registers with `HDMI_ACR_PACKET_CONTROL`, endpoint routing (`AFMT_AUDIO_SRC_SELECT`, `DIG{n}_AFMT` to DCN 2.1, `AFMT{n}` with its SEG3 instance from DCN 3.0) and the audio DTO source (`DCCG_AUDIO_DTO0_SOURCE_SEL`, `DCCG_AUDIO_DTO_SEL` 0/1, 3/4 from DCN 3.1)
- [gap] 12.11 audio DTO phase/module values and the ELD layout in `AZALIA_F0_CODEC_PIN_CONTROL_*` (the document names the registers but gives neither; Open gaps); HPO audio belongs to 12.13
- [x] 12.10 eDP panel (`AmdDisplayPanel`, `AmdDisplayPanelCommands`, pass 3 of round 3): sequencer state (TARGET_STATE_R or DIGON with override; BLON with override else TARGET_STATE), HPD after power on/off (10 ms polls, 300/500 ms), T12 (500 ms from the last off), OLED delays; PWM init with restore / save of the VBIOS's four values / defaults (0x8000FA00, 0xC000FA00 on DCN 3.0.1, period 0x000C0FA0), taking control (BIOS_SCRATCH_2 bit 29, BL_PWM_EN, unlock), the 16.16 level as round(level x period >> bits) under the group-1 lock with the 1 us x 10000 pending wait (and unlock on failure), read-back, reference divider; ABM register init of 12.10.3 and the DMCU backlight (0x67, BIOS_SCRATCH_2 bits 15:8); the DMUB ABM (init config, set pipe, backlight, level, ambient, PWM fraction, pause, query caps + reply, set event), PANEL_CNTL (HW init, query + reply) and VBIOS LVTMA_CONTROL commands. Register spellings LVTMA_/PANEL_PWRSEQ{n}/PWRSEQ{n}_ folded by `FIELD_RENAMES` in the generator
- [x] MST, the display engine's side: slot table and stream rate in 12.8/12.9 (pass 6), the 128b/132b payload/ACT and the multi-VC SAT table (round 4 pass 5)
- [gap] MST sideband messages (ALLOCATE_PAYLOAD and the rest of the topology protocol): not in the document (only "MST sideband IRQs" at 0x2002..0x2005 in 12.15); they are DisplayPort protocol above the display engine, see Open gaps

**Other engines, interrupts (sections 13, 14)**
- [x] 14 interrupt sources (`AmdDisplayInterrupts`, tables by `generate_interrupt_tables.py`: 398 DCN and 57 DCE rows of Tables 3.1/3.2): IH client and source/context decoding with routes, enable/acknowledge of OTG, HUBP flip, HPD/HPD RX, AUX done and DMCUB outbox1 (DCN 3.1+) on DCN; DCE flip (GRPH_PFLIP), V_UPDATE, vertical interrupt 0 and HPD; DCE 6 VBlank NotSupported (no register in the companion)
- [ ] 13.1 writeback (DWB)
- [x] 13.2 VGA: the document's only requirement is the disable at init, done by `AmdDisplayInit::release_vga` (7.2 step 2, pass 4)

**Quirks (section 16)**
- [x] display IP 2.0.3: 2 CRTCs / 2 HPD / 2 DIG, DMCU never used
- [x] DCN 3.1 Yellow Carp B0 boot option (when the identity says B0), DCN 3.0+ MPC rate control off, DCN 3.5+ IPS boot options, DCN 2.1 DMCU choice
- [ ] the rest of section 16 with the blocks they touch

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 1.2, 4, 8.1 (file names), 16 (IP 2.0.3) | `AmdDisplayVersion.cpp/.hpp` | `AmdDisplayVersionTest` | complete against the document's tables |
| 5 (registers), Tables 1 (pools) | `generate_registers.py`, `amd_display_tables.py` → `AmdDisplayRegisters.hpp`, `AmdDisplayRegisterTables.cpp` (generated) | `AmdDisplayVersionTest` (document examples: OTG0_OTG_H_TOTAL 0x13FA8, DMCUB_CNTL 0xDAD8, DCN 4.0.1 GPINT_DATAIN1 0xDAE0) | complete for the 428 selected registers, DCE AUX and HPD included |
| 4, 6 (access) | `AmdDisplayRegisterMap.cpp/.hpp` | `AmdDisplayVersionTest` | complete |
| 8.1 (container, metadata, regions) | `AmdDisplayDmubImage.cpp/.hpp` | `AmdDisplayDmubTest` (built files, all truncations, 4000 bit-flip rounds) | complete |
| 8.1 (load/start), 8.2, 10.1 to 10.4 | `AmdDisplayDmub.cpp/.hpp` | `AmdDisplayDmubTest` with `FakeAmdDisplayDmub.hpp` (DCN 2.1, 3.1.4, 3.5, 4.0.1; 4 threads on the ring) | complete against the register model; reg inbox0, DATAOUT clear and command payloads open |
| 15.1 to 15.3 (clocks, DCCG, power gating), 16 (S0i3 marker) | `AmdDisplayClocks.cpp/.hpp` | `AmdDisplayClocksTest` | complete for the items ticked above |
| 15.1 (requests per version), Tables 4, Dcn60.md 5.1 | `AmdDisplayClockRequests.cpp/.hpp`, `generate_smu_messages.py` → `AmdDisplaySmuMessages.cpp/.hpp` (generated) | `AmdDisplayClockRequestsTest` with `FakeAmdDisplaySmu.hpp` (DCN 1.0, 3.0, 3.1, 3.1.6, 3.2, 4.0.1, 6.0; unsupported versions) | complete except the gaps listed |
| 14, Tables 3.1/3.2 | `AmdDisplayInterrupts.cpp/.hpp`, `generate_interrupt_tables.py` → `AmdDisplayInterruptTables.cpp` (generated) | `AmdDisplayInterruptsTest` (DCN 2.1, 3.1.2, DCE 6, 11.2, 12) | complete |
| 12.6, Dcn60.md 13 | `AmdDisplayDsc.cpp/.hpp` | `AmdDisplayDscTest` (DCN 2.0, 3.0, 6.0; every refusal) | complete for the register side; rate-control model is the caller's |
| 6, 12.2, 14 (OTG), 15.6 (hang check), Dcn60.md 12 | `AmdDisplayOtg.cpp/.hpp`, `AmdDisplayCommon.hpp` | `AmdDisplayOtgTest` (DCN 1.0, 2.0, 3.1.4, 3.2, 4.0.1 tables; DCE refusals) | complete for the ticked items |
| 5.2, 7.3 step 8, 11.5, 12.5 | `AmdDisplayOpp.cpp/.hpp` | `AmdDisplayOppMpcTest` | complete; OPP CRC is a gap |
| 7.2 step 8.3, 7.3 step 7, 11.4, 12.3, 16 | `AmdDisplayMpc.cpp/.hpp` | `AmdDisplayOppMpcTest` | complete; stereo mixing open; output CSC and gamma in `AmdDisplayColor` (DCN 3.0+) |
| 12.14 | `AmdDisplayAux.cpp/.hpp` | `AmdDisplayAuxHpdTest` with `FakeAmdDisplayAux.hpp` (a sink with DPCD and an EDID EEPROM) | complete for DCN and DCE 6 to 12 (borrowed fields) |
| 12.15, 14 (HPD) | `AmdDisplayHpd.cpp/.hpp` | `AmdDisplayAuxHpdTest` | complete for DCN and DCE (DCE 6/8 without control register) |
| 8.1 (boot options, quirks), 10.5, 16, 18.2 | `AmdDisplayDmubCommands.cpp/.hpp`, `AmdDisplayProbe.cpp/.hpp` | `AmdDisplayDmubCommandsTest` | complete for the listed commands |
| 5.2, 9.1 to 9.4, 12.4, 14 (flip) | `AmdDisplayHubp.cpp/.hpp` | `AmdDisplayHubpTest` (DCN 1.0, 2.0, 3.0, 3.2, 4.0.1, 6.0) | complete for the ticked items |
| 11.1, 11.3, Tables 2 | `AmdDisplayDpp.cpp/.hpp`, `generate_scaler_tables.py` → `AmdDisplayScalerTables.cpp` (generated, 34 tables, 4692 coefficients) | `AmdDisplayDppTest` (every table row sums to 1.0; DCN 1.0, 2.0, 3.0, 3.2) | complete; colour management in `AmdDisplayColor` (DCN 3.0+; DCN 1.0/2.x open) |
| 7.2 step 4, 9.4, 11.6, 15.4 | `AmdDisplayHubbub.cpp/.hpp` | `AmdDisplayHubbubInitTest` | complete for the register side; the DML model open |
| 7.2 | `AmdDisplayInit.cpp/.hpp` | `AmdDisplayHubbubInitTest` (DCN 1.0, 2.0, 3.0, 3.1.4) | complete for the register steps |
| 8.3 | `AmdDisplayDmcu.cpp/.hpp` | `AmdDisplayDmcuTest` with `FakeAmdDisplayDmcu.hpp` (DCE 11.0, 11.2, 12.0, DCN 1.0, Navi 12; parts without a DMCU) | complete |
| 12.7, 15.2, Sequences 8, Tables 5, Dcn60.md 6 | `AmdDisplayPixelClock.cpp/.hpp`, `generate_clock_tables.py` → `AmdDisplayClockTables.cpp` (generated, 28 rates) | `AmdDisplayPixelClockTest` (DCE 10, 11.2, DCN 1.0, 2.0, 3.0, 3.1.2, 3.1.4, 3.2, 3.5, 4.0.1, 6.0) | complete for the register side; SetPixelClock is the AtomBios unit's |
| 12.8, IDpSource | `AmdDisplayLinkEncoder.cpp/.hpp` | `AmdDisplayEncoderTest` (DCN 1.0, 2.0, 3.0, 3.5 refusals; `DpLinkTrainer` with a fake sink and transmitter, links `AMD/DpLinkTrain.cpp` and `Dpcd.cpp`) | complete for DCN 1.0 to 3.2 |
| 12.9, SCDC | `AmdDisplayStreamEncoder.cpp/.hpp` | `AmdDisplayEncoderTest` (DCN 1.0, 2.0, 3.0, 3.1.4, 3.2; 3.5, 4.0.1 and DCE refusals; every wait's timeout) | complete for DCN 1.0 to 3.2 |
| 12.10 | `AmdDisplayPanel.cpp/.hpp`, `AmdDisplayPanelCommands.cpp/.hpp` | `AmdDisplayPanelTest` with `FakeAmdDisplayPanel.hpp` and `FakeAmdDisplayDmcu.hpp` (DCE 11.2, DCN 1.0, 3.0, 3.0.1, 3.1.2, 4.2; parsers with truncation and bit flips) | complete for the document's register and DMUB steps (gaps below) |
| 12.11, Tables 6 | `AmdDisplayAudio.cpp/.hpp`, `generate_audio_tables.py` → `AmdDisplayAudioTables.cpp` (generated, 44 rows) | `AmdDisplayAudioTest` (DCE 11.2, DCN 1.0, 3.1.4, 4.2) | complete for the documented part; DTO values and ELD are gaps |
| 11.2 (DCN 3.0+), Sequences 4 | `AmdDisplayColor.cpp/.hpp`, `AmdDisplayColorCurve.cpp/.hpp`, `generate_color_curves.py` → `AmdDisplayColorCurveTables.cpp` (generated, 12 curves on 3 layouts); colour block descriptors from `generate_registers.py` | `AmdDisplayColorTest` (custom float and U0.14 by hand, layouts, every curve monotonic with its value at 1.0, LUT interpolation and refusals, PWL and shaper programs, DCN 3.0, 3.2, 4.0.1, 6.0 register models, DCN 1.0/2.0 refusals) | complete for DCN 3.0 to 6.0; DCN 1.0/2.x curves and DWB colour open |
| 12.13 (HPO DP), Sequences 1 | `AmdDisplayHpoDp.cpp/.hpp`; `amd_display_vpg_write_packet` shared with the DIO stream encoder | `AmdDisplayHpoDpTest` with `FakeAmdDisplayDpSink.hpp` (DCN 3.0 refusals, 3.0.1, 3.1.2, 3.1.4, 3.2, 3.5, 4.0.1, 6.0: placement, arithmetic, every write order, every wait's timeout, payload with a failing, slow or unlocking sink) | complete for HPO DP; FRL open |
| 12.12 (128b/132b, fallback, retries) | `AmdDisplayDpTraining.cpp/.hpp` | `AmdDisplayDpTrainingTest` (fake UHBR sink with presets, EQ loop, alignment, CDS, LT_FAILED, AUX/PHY failure; fallback chains; retry delays and limits) | complete; LTTPR in `AmdDisplayLttpr` |
| 12.12 (LTTPR, 8b/10b per hop), 12.14 / 16 (AUX timeout) | `AmdDisplayLttpr.cpp/.hpp` | `AmdDisplayLttprTest` with `FakeAmdDisplayDpSink.hpp` (a modelled chain of repeaters and a sink answering through their own DPCD blocks; caps truncation and every single bit flip; CR interval rules; hop order and source drive; every CR/EQ stop; post-training adjust; AUX, source and argument failures) | complete for the document's 8b/10b steps |
| 15.5 (IPS), 15.6 (DMUB), Sequences 5.4 | `AmdDisplayIps.cpp/.hpp`; `AmdDisplayDmub` `post`/`wait_idle`/`resync_inbox`/`wait_powered`/`check_reset`/`check_inbox_progress` | `AmdDisplayIpsTest` with `FakeAmdDisplayDmub.hpp` and `FakeAmdDisplaySmu.hpp` (DCN 3.5: every policy, both exit paths, IPS v2, every timeout and failure, D-state, GPU-reset and inbox-stall detection) | complete for IPS; PSR/Replay open |
| 7.1, 7.3, 11.2 (DCN 1.0/2.x), 12.13 (FRL), 13.1, 15.5 (PSR/Replay) | — | — | not started (checklist) |
| Registration | none: library unit | — | by design |

Structural decisions: one register selection for every version (a register a version lacks has an empty span, a field it lacks has
`bits == 0`), so the same code runs every DCN and refuses instead of writing a wrong address. Names the companions write with the
instance inside (`DMCUB_SCRATCH7`, `DMCUB_REGION{n}_CW5_OFFSET` instance 3) are folded into one register with instances by the generator.
The DMCUB buffer is the caller's (VRAM through the family unit's memory manager): the unit gets its CPU view and GPU address.

## Never run on hardware

Nothing in the unit has run on an AMD GPU; QEMU has no AMD display engine, so the register models in `tests/FakeAmdDisplayDmub.hpp` and
`tests/RegisterModel.hpp` are the only check, and they validate the driver against the document, not against hardware. The unit is
compiled with the kernel flags of x86_64, aarch64, riscv64 and loongarch64 (`arch: all`; AMD GPUs sit behind PCIe on every one);
a kernel reaches it only through a family unit, none of which exists yet.

## Open gaps

| Gap | Cause |
|---|---|
| Everything in the checklist marked `[ ]` | Not reached in the passes so far (bring-up order); the next passes continue from the top of the open items |
| Encoders on DCN 3.5, 3.6, 4.x and 6.0 | The companions move the DIG back end into DIG_BE_CLK_CNTL / DIG_FE_CLK_CNTL / DIG_FE_EN_CNTL (no DIG_BE_CNTL.DIG_MODE) and DCN 4.0.1 gives DP_PIXEL_FORMAT another layout without DP_VID_N_MUL; 12.8/12.9 give no programming for them. `AmdDisplayLinkEncoder::set_back_end` and every `AmdDisplayStreamEncoder` call return NotSupported there, writing nothing |
| DP_CONFIG and DP_DPHY_INTERNAL_CTRL on DCN 1.0 and 2.0 | The DCN 1.0 and 2.0 companions do not list them (DCN 2.1 has DP_DPHY_INTERNAL_CTRL only): `configure_dp` returns MissingRegister before any write there; the hardware surely has them, so the companions need the registers added |
| Encoder facts resolved from the reference driver | 12.9 gives the steps; these values came from the reference: the VPG load (wait CONFLICT_OCCURED = 0, 10 us x 50; CONFLICT_CLR; DATA_INDEX = slot x 9; header dword then eight payload dwords through the auto-advancing data register; the slot's IMMEDIATE or FRAME update bit), the AFMT conflict wait (10 us x 50), the MST SAT update and rate-pending waits (10 us x 50), the DIG FIFO enable of DCN 3.1.4/3.2 (READ_START_LEVEL 7, a RESET pulse whose RESET_DONE is waited 10 us x 5000 while DIG_SYMCLK_FE_ON, else a fixed 10 us, then FIFO_ENABLE; OUTPUT_PIXEL_MODE 1 for two pixels per container), compliance patterns (bypass off first, ATEST_SEL 1 for D10.2 and 0 for PRBS, bypass on last), the MSA formulas (HSTART = sync + back porch, VSTART = v_total - border_top - v_active - border_bottom - front porch, HWIDTH/VHEIGHT with the borders, polarity 1 = negative), MISC0 (depth code << 5; bit 3 for limited RGB and for YCbCr, bit 4 for BT.709, bit 1 for 4:2:2, bit 2 for 4:4:4) and MISC1 (bit 6 = colorimetry in the VSC, the other bytes of DP_MSA_MISC preserved) |
| Encoder interpretations | Deep colour is enabled for more than 8 bpc except 4:2:2 (which carries 10/12 bits in the 24-bit container); the MST rate Y is ceil(fraction x 2^26) with a fraction that rounds to a whole slot carried into X; `set_dp_packets` never clears DP_SEC_STREAM_ENABLE (audio shares it); HDMI_ACP_SEND is cleared only where the field exists; the PPS header is 0, 0x10, 127, 0 and uses line 2 with VB-ID bit 6 on line 3 |
| HDMI slot controls | The companions spread SEND/CONT/LINE of the generic slots over HDMI_GENERIC_PACKET_CONTROL0..10 differently per generation (DCN 1.0: two slots per register with the line; DCN 2.0+: SEND/CONT in CONTROL0/6, the lines in CONTROL1..4/7..10); the unit looks the field up among both places and uses the one the version has |
| PixelClock signal enum renamed | `AmdDisplaySignal` of `AmdDisplayPixelClock.hpp` clashed with the OTG's enum of the same name (one namespace, an ODR violation once both headers met in one program); it is `AmdDisplayClockSignal` since pass 6 |
| 12.10 correction | Earlier passes said the PWRSEQ/backlight registers were missing; LVTMA_PWRSEQ_CNTL/STATE/REF_DIV, BL_PWM_CNTL/PERIOD_CNTL and BL_PWM_GRP1_REG_LOCK are in the DCN 1.0 and 3.0 companions (dcio_dcio), so 12.10 is implementable in a later pass |
| DMCU parameters the document leaves open | Resolved from the reference driver: MCP_PSR_SET_WAITLOOP takes the count in MASTER_COMM_DATA_REG1 [15:0]; MCP_BL_SET_PWM_FRAC takes the enable flag as the whole MASTER_COMM_DATA_REG1 (1/0); CRC_WIN_NOTIFY takes start x << 16 \| y, end x << 16 \| y and otg << 16 \| phy in data registers 1..3, CRC_STOP_UPDATE the mux word in register 1; IRAM reads set IRAM_RD_ADDR_AUTO_INC with host access (the document says the reads auto-increment). The ready wait of every command uses init's 100 us x 800; commands before `init()` reached state 2 are refused (Failed), as the reference does nothing then. The DMCU object keeps no lock: its caller serialises (8.3's PSR exit may come from interrupt context, where no mutex can be taken) |
| DMCU of DCE 6/8/10 | Their companions list MASTER_COMM and IRAM registers, but 8.3 covers DCE 11 to DCN 2.0 only and `amd_display_microcontroller` gives them none: refused (NotSupported) |
| Pixel-rate divider and DTBCLK_P encodings | Resolved from the reference driver: OTG_PIXEL_RATE_DIV K1 0 = /1, 1 = /2; K2 0 = /1, 1 = /2, 3 = /4; DTBCLK_P<n> on DTBCLK0 is SRC_SEL 0 with EN 1, the reference clock is EN 0 |
| DCN 3.0 PIPE_DTO_SRC_SEL | 12.7's table says SRC_SEL 1 on DCN 3.0, but the DCN 3.0 companion's OTG<n>_PIXEL_RATE_CNTL has no such field: the DP DTO is enabled without it there |
| DCN 4.0.1 DTO reference and source | 12.7 says "select the DTBCLK_P source" without the value: the unit puts DTBCLK_P<n> on DTBCLK0 (SRC_SEL 0, EN 1), and takes DPREFCLK as the reference of 8b/10b DP and eDP and DTBCLK for 128b/132b and FRL (the table names DTBCLK_P/DTBCLK for those two only); DCN 4.2/4.2.1 follow 4.0.1 (same registers, the document has no row); OTG 4 and 5 of DCN 4.0.1 have no DTBCLK_P / DPDTO_INT field and are refused for non-TMDS signals |
| DCN 3.1+ 128b/132b source | The table says "DP DTO enabled, SRC_SEL 2 (plus the DTBCLK DTO)"; the unit programs the DP DTO (which writes SRC_SEL 1), then SRC_SEL 2 (1 on DCN 3.1.2's one-bit field), then the DTBCLK DTO sequence, whose last step writes the same select again |
| Deep-colour resync | DCE 11.2's companion lists PIXCLK0_RESYNC_CNTL only (DCE 10/11.0: 0..2), and DCN 1.0 and 3.1.4's PHYPLL registers have no PIXCLK_DOUBLE_RATE_ENABLE: 4:2:0 there is MissingRegister; DCE gets no 4:2:0 resync (NotSupported: the double-rate bit is a PHYPLL field). Only DCCG_DEEP_COLOR_CNTL (and the double rate) is written, the RESYNC_ENABLE bits are left as the VBIOS set them (12.7 step 4 names no other field) |
| Symbol clock source codes | 15.2 names the registers but not the source values (except HDMISTREAMCLK 0 refclk / 1 DTBCLK): the setters take the code from the caller, checked against the field width; the DCN 3.1 SYMCLK32 init writes SRC_SEL 0 with EN 0 (the reference clock, as the reference driver does) |
| PLL divider search bounds | The tolerance grows by 10 % until it reaches the clock itself, then the search fails (the document does not say when to stop); field maxima above 0xFFFF are refused to keep the products in 64 bits |
| HUBP cursor registers of pipes 1..5 on DCN 2.0 to 4.2 | The companions list `CURSOR{n}_0_CURSOR_*` with instance 0 only (DCN 1.0 lists every pipe at the HUBP stride, DCN 6.0 spells `CURSOR0_0_`..`CURSOR0_3_` at the HUBP stride); the generator places pipe k at pipe 0's offset plus the HUBP stride (`DCHUBP_CNTL` k - 0) and prints every synthesised instance; needs a hardware check |
| Cursor position translation | 5.2 gives the registers only; the unit writes position, hot spot and `CURSOR_DST_X_OFFSET` as the caller gives them (the translation of a stream position for the pipe's viewport, rotation, mirror and negative coordinates is the caller's) |
| Flip register order | 12.4 step 5 lists the flip type after the addresses; the unit writes `SURFACE_FLIP_TYPE` first so the luma-low write, which latches the flip, sees it; the addresses follow the documented order exactly |
| Viewport and DCN 2.0+ VM aperture | `DCSURF_PRI_VIEWPORT_DIMENSION` is written as given (the document says pitch - 1 but nothing for the viewport); the DCN 2.0+ system aperture and VM context registers in DCHUBBUB (`DCN_VM_*`) are generated but not programmed: 9.1 names them without the value formats (the family unit's MMHUB knowledge is needed) |
| DCN 1.0 VM values | 9.1 says the values are copied from the MMHUB's own registers: `set_vm_dcn1` takes 4 KiB page numbers and splits them into MSB/LSB |
| Line buffer on DCN 3.1+ | 11.3 gives the `MEMORY_CONFIG` sizes for DCN 1.x, 2.x and 3.0 only: `amd_display_lb_memory_config` returns NotSupported later and the caller passes its choice; `INTERLEAVE_EN` has no documented value (written 0); `PIXEL_EXPAN_MODE` and `DYNAMIC_PIXEL_DEPTH` are not written |
| Scaler odd tap count | Tables section 2 says the odd tap is 0 when the tap count is odd; the unit sets its enable bit as for every pair; alpha coefficient types 4/5 and the DCN 4.0.1 blur filters are not loaded; the 16-phase tables (DCE) are generated but unused until DCE scaling is done |
| `OUTPUT_FP` | Exists on DCN 1.x only; DCN 2.0 and later have no such field in `FORMAT_CONTROL`, so FP16 surfaces set nothing there |
| DET / compressed buffer and OTG blank waits | 9.4 and 7.2 step 8.1 (DCN 1.0 `OTG_CURRENT_BLANK_STATE`) give no limit: the unit waits 1 us x 100000 |
| Step 8 details | The MPCC disconnect of 8.4 is covered by the MPCC reset of 8.3; "clear the ODM routing" of 8.5 is not done (the document does not say which fields); 8.1 takes the active size as `BLANK_START - BLANK_END` (active plus borders) and the black of the caller's colour space (default RGB full range); all OPP pipe clocks are turned off since no plane uses an OPP at that point |
| Watermark variants | DCN 4.0.1 and 6.0 have sets A and B only and extra `..._WATERMARK1/2_A/B` registers whose meaning the document does not give (not programmed); the DCN 3.x `VM_ROW` watermarks are not programmed (not in 11.6); MIN_REQ_OUTSTAND has no value for DCN 1.x and 2.1 (left alone); `init()` writes SAT_LEVEL on DCN 3.0+ only (the "later generations" slot of 7.2), `init_arbiter()` itself works on every DCN |
| MALL policy | 9.4's decision (cache ways, PSR, stereo, TMZ) needs state of the whole configuration: the caller decides and `set_mall` programs the result |
| DLG/TTU registers | 11.6 lists them as DML outputs; the DML is not reproduced in the document, so they are not programmed yet |
| Reg inbox0 (8.2, DCN 3.5+) | The document names `DMCUB_REG_INBOX0_RDY`, `_MSG0..14` and `_RSP` but gives no handshake (which register is the doorbell, what RSP returns, how long to wait); the registers are generated, nothing drives them until a source describes the protocol |
| OPP CRC (18 step 6) | The companions list no `OPP_PIPE_CRC_*` registers (only `OTG_CRC_*`, for which the document gives no procedure); the DPG pattern plus the `blanked()` state are the check available |
| ODM on DCN 3.1.x, 4.2/4.2.1 | 12.2.4 gives rules for DCN 2.x, 3.0, 3.2/3.5 and 4.0.1 (6.0 uses 4.0.1's per Dcn60.md 12); the unit applies 3.0's rule to 3.1.x and 4.0.1's to 4.2/4.2.1 (the code families they belong to); needs a hardware check |
| DRR off (`clear_drr`) | The document describes enabling DRR only; turning it off writes MIN_SEL = MAX_SEL = 0 and V_TOTAL_MIN = MAX = the fixed total (the state 12.2.1 leaves) |
| OTG disable on DCN 3.1+ | The underflow clear and `OTG_AUTO_FORCE_VSYNC_MODE` = 0 are applied to the whole 3.1.x group; BUSY waits 150 ms on DCN 3.2, 100 ms elsewhere |
| 12 bpc DPG ramps | 12.5 gives the offset and second increment for 12 bpc but not VRES/HRES; the unit uses 10 bpc's (5, 8) |
| MPCC gains | 12.3 names `MPCC_TOP_GAIN`/`BOT_GAIN_INSIDE/OUTSIDE` but not their fixed-point format or unity value: written only when the caller supplies values (`program_gains`) |
| MPC output rate control | 7.3 step 7 writes it on DCN 2.0.1 only; DCN 1.x and the other 2.x write nothing (section 16) |
| AUX PHY defaults on DCN 1.x, 2.1, 4.2, 6.0 | 12.14 Init step 1 lists DCN 2.0, 3.0, 3.2 and 4.0.1 and excludes 3.1.x/3.5.x; the unit leaves the PHY values of the unlisted versions alone (TMDS_CTL0 = 1 is still set on every DCN 2.0+) |
| AUX timings the document leaves open | SW_DONE poll interval 10 us (timeout 6 x the RX timeout, as documented); the arbitration grant waits one transaction's timeout and then withdraws the request; AUX DEFER retries wait 400 us (the invalid-reply wait) so the 50 ms budget is real time; partial I2C writes poll the write status at most 7 times; an ACK with no data counts as an invalid reply |
| I2C over AUX stop | The stop is a zero-length transaction without MOT to the last address (the DisplayPort convention); 12.14 lists the request codes but not the stop itself |
| DCE AUX and HPD | The DCE companions list `DP_AUX{n}_*` without fields: the generator borrows the fields of the instance-0 spelling `AUX_*` (prints them), which assumes every engine has the same layout (needs a hardware check). DCE 6/8 `DC_HPD{n}_*` have no `DC_HPD_CONTROL` (connection/disconnection timers, enable) and no toggle filter in the companion: `AmdDisplayHpd::enable` returns MissingRegister there and the VBIOS setting is kept; sense and interrupt work |
| DSC rate control | The document gives the PPS register layout, the validation rules and the defaults (Dcn60.md 13), but not the VESA DSC 1.2 rate-control tables (QP ranges, buffer thresholds per bpc/bpp) nor the derivation of the delays, scale intervals, BPG offsets and chunk size: `AmdDscRateControl` takes them from the caller (the DisplayPort/HDMI layer that also builds the PPS packet); thresholds with low bits set and offsets outside -32..31 are refused |
| DSC pixel format code and native bpp | `DSCCIF_CONFIG0.INPUT_PIXEL_FORMAT` codes (RGB 0, YCbCr 4:4:4 1, simple 4:2:2 2, native 4:2:2 3, native 4:2:0 4) and BITS_PER_PIXEL x32 for native formats were resolved from the reference driver's DCN 2.0 DSC code (the document gives the x32 rule, not the codes); DCN 6.0's companion has no DSCCIF block, so nothing is written there; the `ICH_RESET_AT_END_OF_LINE` field is one bit on DCN 6.0 and is set to 1 where the rule says 0xF; the DSC is powered and the OTG DSC fields and the PPS packet are programmed by the caller |
| DCN 4.2 SMU mailbox | The reference driver uses C2PMSG_71/72/73 (dwords 0x287/0x288/0x289) with a busy sentinel 0xFC on DCN 4.2; the document does not describe it, so `amd_display_smu_route` returns none (NotSupported) for DCN 4.2/4.2.1 |
| DCN 2.0 clock requests | Navi 1x clocks go through the SMU driver's display interface (the family unit), not a display mailbox; no route |
| APU SetDtbClk argument | Resolved from the reference driver: 1 enables, 0 disables (the document names the message without its argument) |
| CHG_MODE ramping, Z-state messages | 15.1 names the DENTIST CHG_MODE field without the rule for when to ramp, and 15.5 names the Z-state allow messages without their argument encoding: not sent |
| DCE SetDCEClock | Needs the AtomBIOS command-table interpreter (AtomBios unit) |
| DCN 3.2 DID-127 correction | The DCN 3.2 companion has no `DIG_FIFO_STATUS`: `set_dispclk_with_fifo_correction` refuses (MissingRegister, before any request) a change across DID 127 while streams are active, and works with no active stream |
| Yellow Carp B0 detection | 8.1 says the DCN31B variant is chosen by `external_rev_id` = Yellow Carp B0 but gives no revision number; `AmdDisplayIdentity::yellow_carp_b0` must be set by the family unit, identification leaves it false |
| PSR-SU firmware floor | Applied to every DCN 3.1.x (the document says "DCN 3.1"); `dmub_psr_su_firmware_ok` says nothing about whether a part supports PSR-SU at all |
| Companion inconsistency: DisplayCore.RegistersDcn30.md 3.0.1 diff removes `HDMI_TB_ENC_GENERIC_PACKET{n}_11_LINE`, `_13_LINE` and `{n}_LINE`, which the DCN 3.0 table does not list; the 4.2.1 diff removes `DP_SYM{n}_ENC0_DP_SYM32_ENC_HBLANK_CONTROL` and `_VID_CRC_CONTROL`, absent from DCN 4.2 | Document inconsistency (the generator reports them and ignores the removals); the resulting tables have 3 and 2 registers fewer than the companions' stated counts, which the generator accepts explicitly |
| DCN 6.0 SEG3 base | No source (DisplayCore.Dcn60.md 19): default unknown; registers in SEG3 (MPC, OPP ABM, HPO) are refused until the family unit sets the base from IP discovery |
| DCN 4.2.1 has no `CC_DC_PIPE_DIS` in its companion diff | The DMCUB support check is skipped there (the DMCUB is required on 4.2.1 per 8.1); needs a hardware test |
| DCN 6.0 has no `DENTIST_DISPCLK_CNTL` in the companion | DCN 6.0 clocks go through DALSMC (`AmdDisplayClockRequests`); the first DALSMC wait is not checked, as Dcn60.md 5 says |
| "Shared state: the size of the header's shared-state structure" (8.1) | The document does not give the number; the unit takes 5 × 256 bytes (`dmub_shared_state_feature_block` per feature id below `DMUB_SHARED_STATE_FEATURE__LAST`), and uses the metadata's `shared_state_size` when larger |
| Inbox1 completion timeout | The document says "wait until rptr = wptr" without a limit; the unit uses 100 ms by default (a parameter) |
| STOP_FW waits time out | The document gives no action; the unit proceeds with the soft reset (which stops the controller either way) and does not report success of the stop itself |
| CW2 (bss_data) has a firmware base but no programming step | Resolved from the reference driver (it ignores CW2 on DCN 3.1): the unit does not program CW2, as the document's steps say |
| OFFSET / BASE_ADDRESS of the windows written whole | The companions give `OFFSET` as [31:8] and `BASE_ADDRESS` as [28:0], which 0x6xxxxxxx bases overflow; the unit writes the whole value as step 3 describes ("= DMCUB base"); needs a hardware test |
| Direct DENTIST writes only on DCN 2.0, 2.0.1 and 2.1 | The document describes them for "DCN 2.x"; later versions ask the SMU (DCN 3.2 says so explicitly). `set_dispclk_did` returns NotSupported elsewhere |
| Power-gating domains of DCN 3.1.x, 3.2, 4.x and 6.0 | Section 15.3's table lists DCN 1.0, 2.0 to 3.0.x and 3.5/3.6 only; `amd_display_pg_domain` returns -1 for the others until the document gives their map |
| FIFO correction with a level below 16 (leaving DID 127) or above 48 (entering) | The document's N - 4 and 12 - N would be negative: the unit then adds or drops no pixel |
| SMU mailbox "give up if it stays 0" | The document gives no limit for the first wait; the unit uses the same 10 us x 200000 as for the answer and returns Busy |
| Polaris 12 and Vega M resource pools | Tables section 1 has no row of their own: Polaris 12 uses Polaris 11's pool, Vega M Polaris 10's |
| HPD count | Taken from the pool's DDC count (DCE) or AUX count (DCN); the pools have no HPD column |
| Firmware CRC | The common header's crc32 is not checked (FirmwarePspSmu.md 8.2: the driver does not check it) |
| Audio DTO phase and module (12.11) | The document names `DCCG_AUDIO_DTO0_MODULE`/`_PHASE` (and Dcn60.md 14.4 the HDMI/DP choice) but gives no value or formula: `AmdDisplayAudio` selects the DTO source only; the values need the document to be extended |
| ELD in the Azalia pin registers (12.11) | "write the sink's ELD into the endpoint's AZALIA_F0_CODEC_PIN_CONTROL_* registers": the companions list the indirect registers (CHANNEL_SPEAKER, AUDIO_DESCRIPTOR0..13, SINK_INFO0..8, ...) but the document gives no mapping from ELD bytes to their fields, nor the STREAM_FORMATS/SUPPORTED_SIZE_RATES values; the existing `AMD/EdidAudio.cpp` builds descriptors but the register mapping is not in any document |
| ACR packet control on the DIO (12.11) | 12.11 names only the N/CTS registers; the packet control {AUTO_SEND 1, SOURCE 0, AUDIO_PRIORITY 0} is taken from the HPO sequence of Sequences.md (same field names), with SOURCE = 1 on request |
| ACR rule for unlisted clocks and 30 bpp (12.11) | Applied literally: N 4096/6272/6144 and CTS = pixel clock in kHz whatever the depth (the hardware measures CTS with HDMI_ACR_SOURCE = 0); the document has no 30 bpp table |
| Panel power sequencer state from DCN 3.1 (12.10.1) | The DCN 3.1 to 6.0 companions list no `PWRSEQ{n}_PANEL_PWRSEQ_CNTL/STATE`: `powered`/`backlight_on` return MissingRegister there and the DMUB PANEL_CNTL query (`dmub_parse_panel_cntl`) answers |
| PWM defaults from DCN 3.1 (12.10.2) | 12.10.2 gives the defaults for the DCE-style and the DCN 3.0.1 panel control only; from DCN 3.1 `init_backlight` restores or saves but returns NotSupported instead of guessing a default (the DMUB PANEL_CNTL HW_INIT is the path there) |
| Backlight PWM on DCN 2.0.1, 4.2, 4.2.1, 6.0 | Their companions list no BL_PWM registers: the register calls return MissingRegister; the backlight goes through DMUB ABM SET_BACKLIGHT |
| LVTMA_CONTROL `uc_pwr_action` codes | The DMUB layout gives the field only; the unit uses the AtomBios transmitter actions (POWER_ON 12, POWER_OFF 13, LCD_BLON 3, LCD_BLOFF 2, AtomBios.Constants.md) that the VBIOS LVTMA control takes; needs a hardware test |
| ABM `ramping_boundary` of the DMUB SET_PIPE | A byte in the layout with no value in the document (the DMCU form uses 0xFFFF): the caller passes it |
| BIOS_SCRATCH_2 place | Found by the AtomBios unit (AtomBios.md 5.1); `AmdPanelConfig` takes it as a byte offset, and without it the VBIOS is not told about the driver's control or level |
| loongarch64 toolchain warnings | `driver-unit-check.sh` counts the "triple-implied ABI conflicts with provided target-abi 'lp64s'" lines as warnings (73 for 39 sources): the compiler's message about the script's flags, not a warning in the unit's code (x86_64, aarch64, riscv64: 0) |
| Colour facts resolved from the reference driver (11.2) | The document gives the formats by name; these came from the reference: the custom float (bias 2^(e-1) - 1, implicit leading one, truncated mantissa, zero below the smallest normal); the DCN 3 splits (start x, start slope, end y and the points 6-bit exponent + 12-bit mantissa; end x and end slope 6 + 10); START_SEGMENT 0, the START_BASE and OFFSET registers left alone, the unused region pairs written 0, end slope 0 (PQ: (1 - y) / (125 - x)), start slope y0 / x0; COEF_FORMAT 0 = S2.13; DCN 4.0.1 first writes WRITE_EN_MASK 0xF before the per-RAM loop. The MPCC output gamma takes RAM A from bypass like the blend gamma (the document gives the rule for BLNDGAM and 1D LUT only). Needs a hardware test |
| Colour register positions | The companions list only some registers of each LUT bank (often red only, bank A only): green/blue, bank B and the region pairs are written at the layout distances that `generate_registers.py` checks against every listed register of every version (2687 checked) |
| DCN 6.0 3D LUT fast-load configuration | The DCN 6.0 sources list `HUBP0_3DLUT_FL_CONFIG`/`FL_BIAS_SCALE` only: fast load through HUBP 1 to 3 returns MissingRegister before any write |
| 11.2 curves and matrices the caller supplies | The document gives no standard gamut or YCbCr matrices and no HLG system gamma: the unit takes 3x4 S2.13 matrices (`amd_display_matrix_from_s15_16` converts the DRM CTM form); HLG is the inverse OETF only. 3D LUT entry order is the DRM order written unchanged (section 19) |
| HPO DP register positions (12.13) | The DCN 3.1 to 4.x companions list DP_SYM32_ENC registers for encoder 0 only and the MSA, GSP_CONTROL1..14, VC_RATE_CNTL1..3, SAT_VC1..3 and TP_CUSTOM1..10 registers on few versions: encoders 1..3 are placed at the DP_STREAM_ENC stride (`~`), the groups at their DCN 6.0 dword distances (MSA k = VID_PIXEL_FORMAT + 1 + k, the others anchor + k); `generate_registers.py` checks both against every listed register (327 places, and DCN 6.0's listed encoders 1..3 against the stride). The VPG of an HPO stream encoder is the VPG instance whose offset lies inside that encoder's DP_STREAM_ENC block (DCN 3.1: VPG 6..9, DCN 6.0: VPG 5..8). Needs a hardware check |
| HPO DP and 128b/132b facts resolved from the reference driver | The document gives the steps and names; these values came from the reference: NUM_LANES codes 0/1/3; the DPHY reset only when DP_DPHY_SYM32_STATUS.STATUS is 0; SAT_UPDATE 1 = at ACT, 2 = now, its pending wait 100 us x 200; RATE_UPDATE_PENDING 1 us x 10; the SYM32 and FIFO RESET_DONE waits 1 us x 10; VID_STREAM_STATUS 10 us x 5000; MODE 0 TPS1, 1 TPS2, 2 active, 3 test pattern; per-lane pattern codes (0 TPS1, 1 TPS2, 2 PRBS, 3 custom, 4 square) and PRBS codes 0..5 (PRBS7..PRBS31); the custom pattern as 3 bytes per TP_CUSTOM register, least significant first; GSP slot 0 VSC, 2 SPD, 3 HDR, 5 adaptive sync (SOF reference 1 with its line), PPS GSP_CONTROL11 with payload size 3, line 2; pixel-encoding codes (0 RGB/4:4:4, 1 4:2:2, 2 4:2:0, 3 Y-only, MISC1 bit 7 for Y-only) and depth codes 0..3 for 6..12 bpc; OTG_OUT_MUX 2 for HPO DP; the PHYD32CLK mux of Yellow Carp B0 (PHY C -> F, D -> G). DPCD: 0x100 codes UHBR10 1, UHBR20 2, UHBR13.5 4; 0x108 = 2; 0x102 TPS1 1, TPS2 2, TPS2_CDS 3; 0x204 bit 2 EQ_INTERLANE_ALIGN_DONE, bit 3 CDS_INTERLANE_ALIGN_DONE, bit 4 LT_FAILED; lane nibble bit 1 EQ done, bit 2 symbol lock; presets in bits 3:0 of 0x103..0x106 and nibbles of 0x206/0x207; 0x1C0 VC id / start slot / count; 0x2C0 bit 0 table updated, bit 1 ACT handled; the ACT polls 5 ms x 30 with the 8b/10b lock bits as the link-loss check. Retry loop: the loop counter grows only on a restart at the requested setting, so the delay grows only then; a PHY endpoint stops at the last attempt or an abort without the delay |
| HPO DP and 128b/132b interpretations | Presets: the highest requested preset of the active lanes goes to every lane (the reference's "no per-lane settings"); training ends with 0x102 = 0 and the encoder in active mode; unblank enables CRC in continuous mode when asked; `stop_info_packets` keeps the SDP stream on while an audio packet type is enabled; when the fallback finds nothing lower the retry loop restarts at the requested setting as a new attempt; interlaced timings are refused on the 128b/132b path (the MSA has no interlace field there); the 128b/132b MSA carries the pixel clock in Hz over six bytes |
| LTTPR DPCD layout (12.12) | The document names only "DPCD 0xF0000.. per repeater": the field layout (0xF0000 revision, 0xF0001 max rate, 0xF0002 count as one bit 0x80 = 1 .. 0x01 = 8, 0xF0003 mode 0x55/0xAA, 0xF0004 lanes, 0xF0005 wake, 0xF0006/0xF0007 128b/132b support and rates), the per-repeater blocks at 0xF0010 + (n - 1) x 0x50 (pattern, lane sets, interval at +0x10, status at +0x20 without a sink-status byte), entering non-transparent through 0x55, and presence = valid count, non-zero revision, 1/2/4 lanes are from the DisplayPort 1.4a/2.0 specification; so are the sink bits 0x002 bit 6 TPS3, bit 5 POST_LT_ADJ_REQ, 0x003 bit 7 TPS4, 0x101 bit 5 the grant and 0x204 bit 1 the request in progress. Needs a check against a real repeater |
| LTTPR interpretations | The hop's own lane-set registers carry the drive of the transmitter in front of it and only the hop next to the source drives the source's PHY (the document says "train each repeater"; the DPIA sequence of Sequences 7.3 writes the hop's lane settings the same way); the drive is the highest swing and pre-emphasis of the lanes on every lane, capped at level 3 with the "maximum reached" bits (no swing + pre-emphasis limit, which 12.12 does not state); the sink's EQ interval is 400 us for a zero field, field x 4 ms otherwise; a failure clears the failed hop's pattern and 0x102 (best effort); the post-training adjust polls every 1 ms, gives each new request a fresh 200 ms, keeps the link as trained when the sink holds the request with no new drive for 200 ms or asks a seventh time, and fails when CR/EQ/alignment drop; the mode choice (non-transparent for 128b/132b, else the caller's preference) is the DP 2.0 rule, not the document's; the repeaters' 8b/10b rate also caps a 128b/132b sink when no common UHBR rate is listed |
| IPS interpretations (Sequences 5.4) | The feature blocks are found by their header id in 256-byte steps (the document gives the block layout, not their order); the IPS2 and IPS1 committed polls are limited to 500 ms (the document gives the 1 us step, not a limit); the power-up wait and the inbox resync run only when IPS2 was committed (step 2), and step 5 runs once more at the end; "resynchronise the inbox pointers" writes the driver's ring position to both DMCUB_INBOX1_RPTR and _WPTR; the ring-drain wait of allow idle is 100 ms; `exit_idle` with the Disabled policy does nothing (the firmware was booted with IPS disabled). Needs a hardware test on a DCN 3.5 APU |
| MST sideband messages | ALLOCATE_PAYLOAD, LINK_ADDRESS, ENUM_PATH_RESOURCES and the down/up request framing at DPCD 0x1000/0x1200/0x1400 are DisplayPort MST protocol, not display-engine programming, and the document does not describe them; they belong in a shared DisplayPort MST topology layer above this unit (which then calls `AmdDisplayLinkEncoder` / `AmdDisplayHpoDp` for the slot tables) |
| IP discovery wiring | The segment bases come from the IP discovery table that the AmdgpuCore family unit (wave 2) parses; this unit takes them through `set_segment` and refuses registers of an unknown segment (DCN 6.0 SEG3); nothing more can be done inside the unit |
| Section 19 of the document (field access types, firmware internals, HDMI FRL N above 12 Gb/s, DCN 3.2 vs 3.2.1 on Navi 32, OTG_DISABLE_POINT_CNTL = 2, AUX_SW_DONE_MASK polarity, 3D LUT order) | Inherited from the document: need a hardware test or have no public source |

## Integration requests

None open. The unit needs nothing outside its files to build and pass. When a family unit uses it, the integrator lists this folder
in `src/Hardware/Driver/Units.list` before that family unit (`scripts/driver-unit-integrate.sh`).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore --test AmdDisplayDmubTest
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_registers.py   # regenerate the tables (prints the counts, synthesised instances and companion inconsistencies)
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_scaler_tables.py   # regenerate the scaler coefficient tables
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_interrupt_tables.py   # regenerate the IH source tables
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_smu_messages.py   # regenerate the SMU message ids
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_clock_tables.py   # regenerate the DP DTO video rates
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_audio_tables.py   # regenerate the HDMI ACR N/CTS tables
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_color_curves.py   # regenerate the PWL layouts and transfer curves
```

Tests: `AmdDisplayVersionTest` (identification, pools, firmware names, segments, register map); `AmdDisplayDmubTest` (file parser,
layout, start sequence on DCN 2.1/3.1.4/3.5/4.0.1, GPINT and DATAOUT, proof sequence, bounding box, ring, outbox, lock, and four
threads on the ring; links `tests/HostThreads.cpp`); `AmdDisplayClocksTest` (DENTIST arithmetic, DISPCLK/DPPCLK and the DID-127
correction, DPP DTO, timer dividers and the S0i3 marker, power gating on DCN 2.0 and 3.5, both SMU mailboxes and every result code);
`AmdDisplayHubpTest` (format codes, programming on DCN 2/3/4.x, DCN 1.0 VM, flip order and refusals, blanking per generation, cursor
and its synthesised instances, MALL); `AmdDisplayDppTest` (coefficient tables, ratio classes, initial phases, line-buffer configs,
scaler programming with bank switch, 2-tap, 4:2:0 and interlaced cases, memory power timeout, format and clock); `AmdDisplayHubbubInitTest`
(watermarks on DCN 1.0/2.0/3.2/4.0.1, reference clock, arbiter, DET/compressed buffer order, reserved space, force bits, VGA release,
power-gating allowance, clock gating, the pipe reset on DCN 1.0/2.0/3.1.4 and its timeouts, the init order); `AmdDisplayOtgTest` (timing arithmetic for DCN and DCN 6.0, program_timing, lock, enable/disable orders and BUSY timeouts, clocks, ODM
masks, DRR, triggers, synchronisation, interrupts, position); `AmdDisplayOppMpcTest` (DPG values and registers, FMT, MPC tree with loop
refusal, blend, idle wait, depth, rate control); `AmdDisplayAuxHpdTest` (AUX init, timeout fields, arbitration, native and I2C
transfers, every retry rule; HPD; DCE 6/8/11.2 AUX and DCE 6/8 HPD); `AmdDisplayInterruptsTest` (tables, decoding, routes, enable/ack on DCN and DCE);
`AmdDisplayClockRequestsTest` (message sets, routes, APU/dGPU/DALSMC requests and their failures, the DCN 3.2 DID-127 path);
`AmdDisplayDscTest` (validation, derived values, every PPS field, order, disable wait and timeout, refusals that write nothing, DCN 6.0); `AmdDisplayDmcuTest` (register offsets on DCE and DCN, init from states 1 and 2, state 0, an unknown state, a firmware that never reaches 2, the 80 ms ready timeout, every command's bytes and data words, IRAM bounds and power-state timeouts, PSR waits per generation, a dead device); `AmdDisplayPixelClockTest` (PLL target, divider search and spread spectrum worked by hand, video rates, DP DTO, both DTBCLK DTO rule sets with the status timeout, the DCN 4.0.1 integer DTO, the per-signal source table, dividers, deep-colour resync, gating and symbol clocks); `AmdDisplayDmubCommandsTest` (boot options, firmware rules, command layouts, notification parser
with truncation and bit flips, register probe); `AmdDisplayEncoderTest` (link encoder back end, training and compliance patterns with exact write
orders, DP configuration, MST slot table and its timeout, FEC with a refusing sink, `DpLinkTrainer` through `AmdDisplayDpSource`; MISC and M
values, MSA timing with borders and interlace, unblank on DCN 1.0/2.0/3.1.4/3.2 with the DIG FIFO and every status timeout, blank, MST
rate, HDMI and DVI set-up per generation, SCDC with failing transfers, AFMT and VPG packet loads and conflicts, HDMI and DP slot maps, PPS,
the unsupported versions and a dead device); `AmdDisplayHpoDpTest` (synthesised encoder placement, bandwidth/slot/VC-rate/hblank arithmetic with the carry and refusals, link encoder enable with and without the DPHY reset, modes, test and custom patterns, the SAT table and VC rate with their timeouts, stream encoder reset handshake, mapper, unblank/blank orders and timeouts, pixel format, MSA words, SDP and PPS loads through the encoder's VPG, audio with and without the APG clock, DCCG stream clocks on DCN 3.1.2 and 3.1.4, the OTG mux per version, SST payload with ACT against a fake sink and its failures); `AmdDisplayDpTrainingTest` (settings, bandwidth and rate codes, the fallback table and 8b/10b rules, 128b/132b training against a fake UHBR sink with preset changes, the EQ loop limit, LT_FAILED, the 400 ms alignment limit, CDS limits with repeaters, AUX/PHY failures; retry delays, restarts and the failure limit). Not run under `-fsanitize=thread` yet.

Last check (round 4 review): compile x86_64, aarch64, riscv64 ok with 0 warnings (39 sources); loongarch64 ok, its only warnings are the toolchain's own "triple-implied ABI conflicts with provided target-abi 'lp64s'" line (73 of them, none from the unit's code); all twenty-three tests passed (`driver-unit-check: AmdDisplay passed`). The threaded tests `AmdDisplayDmubTest` and `AmdDisplayIpsTest` were also built with `-fsanitize=thread` and passed. The review cross-checked the generated register tables against the companions with an independent reader (about 370 register offsets and segments over DCN 1.0 to 6.0 and DCE 12, and every field of the selected registers of DCN 1.0, 2.0, 3.0, 3.1.2, 3.2, 3.5, 4.0.1, 6.0 and DCE 12.0: no difference) and fixed one failure path: a DMCUB that never reports boot is now put back in soft reset and disabled (tested). The colour, HPO and training code uses 64-bit divisions only (no 128-bit division helper).

`AmdDisplayPanelTest` (register places per spelling, duty arithmetic and rounding, sequencer state, HPD waits with T12 and OLED delays, PWM init defaults/save/restore per version, the locked level change with a model that counts unlocked duty writes, its timeout and unlock, ABM init values, the DMCU backlight with the BIOS scratch copy and a hanging DMCU, the DMUB ABM/PANEL_CNTL/LVTMA commands byte by byte with their refusals, the caps and panel replies with every truncation and bit flips); `AmdDisplayColorTest` (custom float, U0.14, layouts, curves, LUT interpolation, PWL/shaper programs; RAM curve banks and mask passes, shapers, host 3D LUT RAM order and pairs, fast load order and status, RMCM attach, MCM location, matrices A/B and format, memory power and its timeouts on DCN 3.0, 3.2, 4.0.1, 6.0; refusals that write nothing); `AmdDisplayAudioTest` (every generated N/CTS row, the unlisted-clock and 30 bpp rule, 20-bit refusals, ACR registers and packet control, routing on DIG_AFMT and AFMT with the SEG3 instance, DTO source per generation); `AmdDisplayLttprTest` (LTTPR caps with truncation and every bit flip, mode writes, AUX timeout, link limit, interval table, the hop-by-hop 8b/10b trainer against a modelled repeater chain: link configuration, bursts, CR interval rules, EQ pattern choice, hop order and source drive, every CR/EQ stop, post-training adjust, AUX/source/argument failures); `AmdDisplayIpsTest` (IPS signals and commands, shared-state binding, allow/exit idle with and without IPS2 commit, IPS v2, every timeout and failure, D-state, the DMUB ring helpers, GPU-reset and inbox-stall detection; links `tests/HostThreads.cpp`).

On real hardware look first at: the boot status the family unit logs after `AmdDisplayDmub::start` (`boot_status()`: bits 0 and 1
set), a `Timeout` from start (firmware not booting: check the PSP load and the window addresses), and `Hung` from the ring.
