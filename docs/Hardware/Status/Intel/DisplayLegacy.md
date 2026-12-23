# Intel legacy display engine (Gen2 to Gen8): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy` (manifest `Driver.unit`, name `IntelDisplayLegacy`, namespace
`hardware::intel_display_legacy`, built into the x86-64 kernel only) is written from
[docs/Hardware/Intel/DisplayLegacy.md](../../Intel/DisplayLegacy.md) and its companion tables. It is a wave 1 library: the Intel
family units of wave 2 (Gen3, Gen4Gen5, Gen6SandyBridge, Gen7IvyBridgeHaswell, Gen8Broadwell) include it for their display. It has no
`register` line yet (see "Structural decisions"). **It has never run on hardware**; everything is checked against register models
written from the same document.

State: after implementation pass 10 (wave 1, pass 6 of this run). The ticked items are implemented and pass their host tests
(`driver-unit-check.sh` passes with no warnings: 38 sources, 34 tests). Independent review (2026-12-22): check re-run with
`--clean`, threaded tests run under TSan, register offsets, fields, PLL limit tables, PPS and backlight sequences spot-checked against
the document. The unit is **not complete**: the unticked items below (mode sets H1 to H4, SDVO/DVO/TV I10 to I13, DSI L2 to L8, PSR,
MST, suspend/resume, GT-reset re-init and the upper interface P1 to P4) are implementable from the document and still missing.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` done and tested, `[ ]` remaining,
`[gap]` recorded under "Open gaps" with its cause.

### A. Generated tables (companion files)

- [x] A1 `IntelDisplayLegacyRegisters.hpp` generated from `DisplayLegacy.Registers.md` by `generate_registers.py` (625 registers,
      2237 fields; rows the script cannot reduce are listed at the end of the header)
- [x] A2 `IntelDisplayLegacyTables.hpp` generated from `DisplayLegacy.Tables.md` sections 1 to 3 (DDI buffer translations, WRPLL
      ppm budget, Pineview CxSR latencies)
- [x] A3 `IntelDisplayLegacySidebandRegisters.hpp` generated from `DisplayLegacy.Sideband.md` by `generate_registers.py` (117 sideband
      registers with their channel/lane strides and per-PHY tables, 51 MIPI DSI registers on the display register map)
- [x] A4 `IntelDisplayLegacySdvoTables.hpp` from `DisplayLegacy.Tables.md` section 4 and `DisplayLegacy.Sdvo.md` (230 SDVO constants with
      their references resolved, 21 argument/reply byte layouts as `ByteField`s from `IntelDisplayLegacyByteLayout.hpp`)
- [x] A5 `IntelDisplayLegacyOverlayTables.hpp` from `DisplayLegacy.Overlay.md` (register image layout, both fixed filter tables,
      constants)
- [x] A6 `IntelDisplayLegacyTvTables.hpp` from `DisplayLegacy.Tv.md` (15 TV modes with pointers to their CSC and level tables, 12 CSC and
      11 level tables, the 206-dword filter table and its 60/60/43/43 split, the register constants)
- [x] A7 `IntelDisplayLegacyDvoTables.hpp` from `DisplayLegacy.Dvo.md` (constants per chip, NS2501 modes, initial and mode-independent
      writes, IVCH backup list)
- [x] A9 `IntelDisplayLegacyAudioTables.hpp` from `DisplaySkylakeAndLater.md` 12.16.7 (which section 12.25 names): the 14 HDMI pixel
      clock indices and the 56 HDMI N/CTS values at 24, 30 and 36 bpp
- [x] A10 `IntelDisplayLegacyVbtTables.hpp` from `DisplaySkylakeAndLater.Vbt.md` (which section 8 names): 297 constants, 103 block
      and record layouts with 758 fields (byte, bit, width, count, stride and the BDB version range of each), read through
      `vbt_field()`, which gives 0 past the end of a short block
- [x] A8 `IntelDisplayLegacyGpioTables.hpp` from `DisplayLegacy.Gpio.md` (Valleyview NC pads, the four Cherryview communities with
      their VBT index bases; every pad offset checked against the community formula by the generator)

### B. Identification and bus resources (sections 1, 3.3, 4)

- [x] B1 Platform from the PCI device ID (1.2), every listed ID and the Haswell/Broadwell ID patterns
- [x] B2 Capabilities per platform (1.3): pipes, outputs, overlay, physical cursor/overlay, FBC, hotplug, sprites, gamma table sizes,
      cursor type and maximum, i830 "pipes always on"
- [x] B3 PCH detection from the ISA bridge (1.4), including the virtual PCH of a virtual machine
- [x] B4 Fuses and straps (1.5): display absent, pipe C fused off, CDCLK limit, WRPLL reference select, port presence straps, DDI A
      four lanes
- [x] B5 Register addressing (4.1): DB, PB/TB/CB displacements per platform, PPS and GMBUS bases, i845G/i865G single pipe
- [x] B6 Reference clocks (3.3)

### C. Access patterns (section 6)

- [x] C1 IOSF sideband mailbox (6.2): one access, busy waits, port/opcode table, one lock for all users
- [x] C2 SBI (6.3): iCLK and mPHY, response failure
- [x] C3 Pcode mailbox (6.4): ready waits, error code
- [x] C4 `PIPESTAT` enable/status write rule and `PP_CONTROL` unlock key (6.1)
- [x] C5 Scan-line evasion for atomic plane updates (6.1)

### D. Initialization (section 7, 15.1, 15.2)

- [x] D1 Clock gating and chicken bits per platform (7.2), trickle feed disable
- [x] D2 VGA plane disable (7.3) through a VGA port interface (`IVgaPorts`; without one the plane is still disabled and the caller is
      told the screen-off step was skipped; see "Integration requests")
- [x] D3 PCH reference clock `PCH_DREF_CONTROL` (7.4, Ironlake to Ivy Bridge)
- [x] D4 Lynx Point iCLK: CLKOUT_DP enable/disable, bend, FDI mPHY (7.4)
- [x] D5 CDCLK readout for every platform (7.5): fixed values, `GCFGC`/`HPLLCC`, HPLL VCO tables, G33/G45/i965GM divisor tables,
      GM45, Haswell/Broadwell `LCPLL_CTL`, Valleyview/Cherryview CCK
- [x] D6 CDCLK choice (7.5): per-pipe minimum with guardband, plane ratios, IPS/FBC/audio/DSI minima, Broadwell/VLV/CHV steps and
      voltage levels
- [x] D7 CDCLK change: Broadwell (pcode, FCLK switch), Valleyview (Punit, CCK, Bunit), Cherryview, PFI credits (7.5)
- [x] D8 Raw clock (7.6): PCH, VLV/CHV CCK, G4x/Pineview FSB, Ironlake `CSIPLL0`
- [x] D9 Power well 2 on Haswell/Broadwell (7.7), BIOS request takeover
- [x] D10 Valleyview Punit power wells, display well init/deinit, DPIO common lane (7.7)
- [x] D11 Cherryview pipe A well, DPIO PHY common lanes, `DISPLAY_PHY_CONTROL` shadow (7.7)
- [x] D12 Firmware state readout ("fastboot", 7.8): TRANSCONF (enable, bpc, interlace, double wide), timings and `PIPESRC`, panel
      fitter (GMCH, PCH, Ivy Bridge pipe select), the PLL feeding the pipe (GMCH DPLL, PCH PLL through `PCH_DPLL_SEL`, CPU eDP PLL,
      Valleyview/Cherryview DPIO dividers, `PORT_CLK_SEL` with LCPLL/SPLL/WRPLL), pixel multiplier, M/N, the ports on the pipe (every
      layout's pipe select, `TRANS_DP_CTL`, `TRANS_DDI_FUNC_CTL`, the eDP transcoder input), the primary plane (Gen2/Gen3 plane swap);
      `compare_readout` with the fuzzy clock check. Taking over the firmware's mode in the mode set (keep the pipe running) is H1

### E. Firmware tables (section 8)

- [x] E1 OpRegion location (`ASLS`) and VBT parse (format in DisplaySkylakeAndLater.md section 8): child devices, LVDS/eDP panel,
      backlight, CK505, FDI polarity; VBT header and BDB checks, block walk (block 53 with a 32-bit size), general features and
      definitions, driver features, SDVO mapping, LFP data pointers (validated, or generated before BDB 155), panel PnP match, DTD,
      block 58, eDP; OpRegion header, mailboxes 1, 3 and 4, the raw VBT (RVDA/RVDS) with the mailbox 4 fallback, ACPI `DIDL`/`CADL`
      and driver ready/suspend, ASLE backlight requests through `IAsleBacklight`

### F. Planes, pipes and colour (section 5, 9)

- [x] F1 Pipe timings (5.1): encoding, interlace adjustments, `TRANS_VSYNCSHIFT`, `PIPESRC`, double wide, every mode limit of
      `intel_mode_valid` and `intel_cpu_transcoder_mode_valid`, readback for 7.8
- [x] F2 Primary planes (5.2): formats per platform, stride limits, alignment (9), enable/disable write order
- [x] F3 Sprites: Ironlake/Sandy Bridge, Ivy Bridge to Broadwell, Valleyview/Cherryview, G4x (5.3): formats, strides, alignment, scaling
      limits, colour keys, rotation/mirror, sprite gamma ramps, Cherryview pipe B CSC and the VLV/CHV colour controls, disable
- [x] F4 Video overlay (5.3.1): register image, scaling, filter coefficients (fixed and computed), colour key, gamma, flip commands,
      flip-pending wait and buffer release, panel fitter follow, i830 clock gating, underrun status
- [x] F5 Cursor (5.4): 845 type and the others, sign-magnitude position, arming rules, `CUR_FBC_CTL`
- [x] F6 Panel fitter, GMCH and PCH (5.5)
- [x] F7 Palettes: 8-bit, GMCH 10-bit (value/slope and 10.6), `PIPEGCMAX`, Ironlake precision, Ivy Bridge split (5.6)
- [x] F8 Pipe CSC (5.6): coefficient and offset encoding, Ironlake/Sandy Bridge mode bits
- [x] F9 Cherryview CGM, Valleyview WGC, Cherryview sprite CSC, sprite colour controls (5.6)

### G. PLLs (sections 12.5, 12.9, 12.10)

- [x] G1 Divider formulas, all limit tables, table selection (12.5)
- [x] G2 Searches: i9xx, Pineview, g4x/PCH, Valleyview, Cherryview; fixed DP dividers; SDVO TV fixed dividers (12.13.2)
- [x] G3 Register encoding: `FP0/FP1` (Pineview, `FP_CB_TUNE`), `DPLL` (i8xx and i9xx layouts, Pineview P1), `DPLL_MD`, Valleyview and
      Cherryview `DPLL`, readback (7.8)
- [x] G4 Gen2 to Gen4 PLL enable and disable sequence
- [x] G5 PCH PLLs and `PCH_DPLL_SEL`
- [x] G6 Valleyview DPIO PLL programming
- [x] G7 Cherryview DPIO PLL programming (loop filter table)
- [x] G8 Haswell/Broadwell WRPLL divider search and output formula (12.9)
- [x] G9 WRPLL/SPLL enable and disable, LCPLL disable/restore (12.9)
- [x] G10 iCLKIP divider computation (12.10)
- [x] G11 iCLKIP programming over SBI (12.10)

### H. Mode-set sequences (sections 12.1 to 12.4)

- [ ] H1 Gen2 to Gen4 enable/disable, i830 dummy mode
- [ ] H2 Valleyview/Cherryview
- [ ] H3 Ironlake to Ivy Bridge, underrun masking
- [ ] H4 Haswell/Broadwell

### I. Outputs (sections 12.6 to 12.18)

- [x] I1 DP port register per platform, Sandy/Ivy Bridge port A codes, CPU eDP PLL (12.6)
- [x] I2 Transfer unit and data/link M/N (12.7), FDI lane count (12.10)
- [x] I3 AUX channel transaction, dividers, retries (12.7)
- [x] I4 Link training through the shared `DpLinkTrainer` (12.7)
- [x] I5 DDI ports: buffer translations, `DP_TP_CTL`, `PORT_CLK_SEL`, `TRANS_DDI_FUNC_CTL`, enable/disable (12.8)
- [x] I6 FDI configuration and training: Ironlake, Sandy Bridge, Ivy Bridge, Haswell auto training (12.10)
- [x] I7 PCH transcoder, Lynx Point transcoder (12.10)
- [x] I8 Analog VGA, PCH and GMCH hotplug detection, load detection (12.11; lighting a temporary mode for load detection is the
      mode-set sequence's, H1)
- [x] I9 HDMI port and infoframes (12.12)
- [ ] I10 SDVO command protocol, DTD, pre-enable/enable (12.13)
- [ ] I11 SDVO HDMI infoframes, audio, TV outputs (12.13.1, 12.13.2)
- [ ] I12 DVO chips: SiI164, CH7xxx, TFP410, IVCH, CH7017, NS2501 (12.13.3)
- [ ] I13 TV encoder: modes, pre-enable, load detection (12.13.4)
- [x] I14 LVDS (12.14)
- [x] I15 GMBUS with GPIO bit-bang fallback, EDID through `I2cEdid` (12.15)
- [x] I16 Panel power sequencer (12.16): delays, divider, port select, VDD, panel on/off, backlight enable output
- [x] I16b Valleyview/Cherryview PPS kick (12.16), with a temporary 1.62 GHz PLL when the pipe's PLL is off
- [x] I17 Backlight PWM per platform, combination mode (12.17)
- [x] I18 eDP backlight through DPCD (12.17.1)
- [x] I19 Hotplug detection, storm handling (12.18)

### J. Watermarks (12.19)

- [x] J1 Gen2/Gen3/Pineview FIFO split, watermarks, CxSR (and i965, which the document describes with them)
- [x] J2 i965 and G4x levels
- [x] J3 Valleyview/Cherryview, PM5 and DDR DVFS
- [x] J4 Ironlake to Broadwell latencies, levels, write order, `WM_LINETIME`

### K. Power features

- [x] K1 FBC: Gen2 to Gen4, G4x, Ironlake to Broadwell (12.20)
- [x] K2 IPS (15.4)
- [x] K3 Package C8 / LCPLL off (15.5)
- [x] K4 CxSR control (15.3)

### L. Valleyview/Cherryview PHY and DSI (12.21, 12.22)

- [x] L1 DPIO lane setup and signal levels, lane ready (12.21)
- [ ] L2 DSI PLL divider and LFSR table, enable/disable (12.22)
- [ ] L3 D-PHY parameters and controller programming (12.22)
- [ ] L4 DSI enable/disable sequences, special packets (12.22)
- [ ] L5 VBT MIPI sequence interpreter and fix-up (12.22.1)
- [ ] L6 VBT GPIO element (12.22.2)
- [ ] L7 DSI backlights: PMIC, LPSS PWM, DCS (12.22.3)
- [ ] L8 Generic packet FIFO (12.22.4)

### M. Haswell/Broadwell extras (12.23 to 12.26)

- [ ] M1 PSR (12.23)
- [ ] M2 DP MST (12.24)
- [x] M3 HD audio: G4x, IBX/CPT/VLV, Haswell/Broadwell, ELD buffer (12.25); the IBX/CPT/VLV hardware ELD buffer is an open gap
- [gap] M4 HDCP (12.26): no public source (document section 19)

### N. Interrupts (section 14)

- [x] N1 Gen2 to G4x handler, `PIPESTAT` acknowledge, hotplug clear loop (14.1)
- [x] N2 Valleyview/Cherryview (14.2)
- [x] N3 Ironlake to Haswell DE/SDE, underrun reporting (14.3)
- [x] N4 Broadwell master/groups (14.4)
- [x] N5 Vblank counter and frame counter readout (14.5)

### O. Power, reset, suspend (section 15)

- [ ] O1 Suspend/resume (15.7)
- [ ] O2 GT-reset display re-initialisation on Gen2 to i965GM (14.1, 15.6)

### P. Upper interface and registration

- [ ] P1 Display engine object for the family units (the interface they drive)
- [ ] P2 `IGraphicsProcessingUnit` (via `FramebufferGpu`) and `IMonitorSource`
- [ ] P3 Registration decision and `IntelDisplayLegacyRegistration.cpp` if the unit registers by itself
- [ ] P4 Device model of the display engine for end-to-end tests (`tests/FakeIntelDisplayLegacy*.hpp`)

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion `Registers.md`, `Tables.md` 1-3 | `IntelDisplayLegacyRegisters.hpp`, `IntelDisplayLegacyTables.hpp` (generated by `generate_registers.py`) | IntelDisplayLegacyPlatformTest (spot checks against the prose) | complete for these companions |
| 1.2-1.5 identification, PCH, fuses; 3.3 reference clocks; 4.1 register bases | `IntelDisplayLegacyPlatform.hpp/.cpp`, `IntelDisplayLegacyRegisterMap.hpp` | IntelDisplayLegacyPlatformTest | complete |
| 6.2 IOSF sideband, 6.3 SBI, 6.4 pcode, 6.1 `PIPESTAT`/`PP_CONTROL` rules | `IntelDisplayLegacySideband.hpp/.cpp` | IntelDisplayLegacySidebandTest | complete against the register model |
| 7.5 CDCLK readout and choice, 7.6 raw clock | `IntelDisplayLegacyClocks.hpp/.cpp` | IntelDisplayLegacyClocksTest | complete (the change is in `IntelDisplayLegacyCdclk`) |
| 5.1 timings and mode limits, 12.7 M/N, 12.10 FDI lanes | `IntelDisplayLegacyTiming.hpp/.cpp` | IntelDisplayLegacyTimingTest | complete |
| 12.5 PLL dividers, 12.9 WRPLL search, 12.10 iCLKIP dividers, 12.13.2 SDVO TV dividers | `IntelDisplayLegacyPll.hpp/.cpp` | IntelDisplayLegacyPllTest | complete |
| Companion `Sideband.md` | `IntelDisplayLegacySidebandRegisters.hpp` (generated by `generate_registers.py`) | IntelDisplayLegacyPllProgramTest (spot checks) | complete |
| 6 register access helpers and status codes | `IntelDisplayLegacyIo.hpp` | through every sequence test | complete |
| 12.5 GMCH, PCH, Valleyview and Cherryview PLL programming, `PCH_DPLL_SEL` and sharing; 12.9 SPLL, WRPLL, LCPLL; 12.10 iCLKIP | `IntelDisplayLegacyPllProgram.hpp/.cpp` | IntelDisplayLegacyPllProgramTest | complete against the register and sideband models |
| 7.4 `PCH_DREF_CONTROL`, Lynx Point CLKOUT_DP, bend, FDI mPHY | `IntelDisplayLegacyRefClock.hpp/.cpp` | IntelDisplayLegacyRefClockTest | complete |
| 7.2 clock gating and chicken bits, trickle feed; 7.3 VGA plane disable | `IntelDisplayLegacyInit.hpp/.cpp` | IntelDisplayLegacyInitTest | complete; VGA ports need a provider |
| 7.7 power well 2, Valleyview/Cherryview Punit wells, display well init, DPIO common lanes, Cherryview PHYs | `IntelDisplayLegacyPower.hpp/.cpp` | IntelDisplayLegacyPowerTest | complete; interrupt/hotplug work on a well change is left to the caller's hooks |
| 5.2 primary planes, 5.4 cursors, 9 alignment, 6.1 scan-line evasion | `IntelDisplayLegacyPlane.hpp/.cpp` | IntelDisplayLegacyPlaneTest | complete against the register model; the critical section (interrupts off) is the caller's `IDisplayCriticalSection` |
| 5.5 panel fitter (GMCH, PCH) | `IntelDisplayLegacyPanelFitter.hpp/.cpp` | IntelDisplayLegacyPlaneTest | complete except Gen2/Gen3 aspect fitting (see "Open gaps") |
| 5.6 palettes, gamma modes, pipe CSC, Cherryview CGM, Valleyview WGC, Cherryview sprite CSC, sprite colour controls | `IntelDisplayLegacyColor.hpp/.cpp` | IntelDisplayLegacyColorTest | complete except `PREC_PAL_GC_MAX` (see "Open gaps") |
| 12.15 GMBUS and GPIO bit-banging, EDID through `I2cEdid` | `IntelDisplayLegacyGmbus.hpp/.cpp` | IntelDisplayLegacyGmbusTest (GMBUS register model and pin-level I2C slave in `tests/FakeIntelDisplayLegacyGmbus.hpp`) | complete; GMBUS interrupts are not used (polled) |
| 12.16 panel power sequencer | `IntelDisplayLegacyPps.hpp/.cpp` | IntelDisplayLegacyPanelTest | complete (the Valleyview/Cherryview kick is in `IntelDisplayLegacyDpPort`) |
| 12.17 backlight PWM, combination mode | `IntelDisplayLegacyBacklight.hpp/.cpp` | IntelDisplayLegacyPanelTest | complete; DPCD backlight is I18 |
| Companions `Tables.md` 4, `Sdvo.md`, `Overlay.md`, `Tv.md`, `Dvo.md`, `Gpio.md` | `IntelDisplayLegacySdvoTables.hpp`, `IntelDisplayLegacyOverlayTables.hpp`, `IntelDisplayLegacyTvTables.hpp`, `IntelDisplayLegacyDvoTables.hpp`, `IntelDisplayLegacyGpioTables.hpp`, `IntelDisplayLegacyByteLayout.hpp` (generated by `generate_registers.py`) | IntelDisplayLegacyCompanionTablesTest (spot checks against the prose, layout overlap/overrun checks, the TV filter split, the Cherryview pad formula) | complete |
| 7.5 changing the CDCLK, PFI credits | `IntelDisplayLegacyCdclk.hpp/.cpp` | IntelDisplayLegacyCdclkTest | complete against the register, pcode, Punit, CCK and Bunit models |
| 12.19 watermarks (all but Valleyview/Cherryview), 15.3 CxSR | `IntelDisplayLegacyWatermarks.hpp/.cpp` | IntelDisplayLegacyWatermarksTest | complete |
| 12.19 Valleyview/Cherryview FIFO split, PM2/PM5/DDR DVFS levels, `DSPFW*`/`DSPHOWM`/`DSPARB*`/`VLV_DDL`, Punit transitions | `IntelDisplayLegacyVlvWatermarks.hpp/.cpp` | IntelDisplayLegacyVlvWatermarksTest (Punit `DDR_SETUP2` ACK model) | complete against the register and Punit models |
| 14.1-14.5 interrupts (GMCH, Valleyview/Cherryview, Ironlake to Haswell DE/SDE, Broadwell master/groups), underrun reporting, frame counters, flip done; 12.18 hotplug configuration, decoding and storms | `IntelDisplayLegacyInterrupts.hpp/.cpp` | IntelDisplayLegacyInterruptsTest (threads: the fast-routine shadows against a concurrent enable) | complete; the GT bits are passed to the family unit's `IGtInterrupts` |
| 12.7 AUX channel: registers, dividers, transaction and retries, DPCD access, I2C over AUX (EDID), eDP VDD | `IntelDisplayLegacyAux.hpp/.cpp` | IntelDisplayLegacyAuxTest (DisplayPort sink model in `tests/FakeIntelDisplayLegacyAux.hpp`) | complete; AUX interrupts are not used (polled) |
| 12.17.1 eDP backlight through the DPCD (VESA interface) | `IntelDisplayLegacyDpcdBacklight.hpp/.cpp` | IntelDisplayLegacyDpcdBacklightTest (in-memory DPCD, GPU PWM on the Ivy Bridge rig) | complete for the VESA interface; Intel's proprietary interface is an open gap |
| 5.3 sprites (G4x DVS, Ironlake/Sandy Bridge DVS, Ivy Bridge to Broadwell SPR, Valleyview/Cherryview SP), 9 sprite alignment | `IntelDisplayLegacySprite.hpp/.cpp` | IntelDisplayLegacySpriteTest | complete against the register model |
| 12.21 Valleyview/Cherryview DPIO PHY: port-to-channel map, Valleyview pre-PLL/pre-encoder/disable and DP signal levels, Cherryview CL2 override, lane power gating, clock distribution, used clock channel, data lane soft reset, lane stagger and UPAR, signal levels, lane-ready wait | `IntelDisplayLegacyDpio.hpp/.cpp` | IntelDisplayLegacyDpioTest (IOSF DPIO model) | complete (Valleyview HDMI levels from 12.12, lane 3 `TX_DW4` written after the group value) |
| 12.6 DP port per platform (G4x, IBX, CPT, CPU port A on Ironlake/Sandy Bridge/Ivy Bridge, Valleyview/Cherryview), port A level codes, `TRANS_DP_CTL`, CPU eDP PLL; 12.7 link training through `DpLinkTrainer`, fallback link; 12.16 Valleyview/Cherryview PPS kick and PPS allocation | `IntelDisplayLegacyDpPort.hpp/.cpp` | IntelDisplayLegacyDpPortTest (DP sink with a training model in `tests/FakeIntelDisplayLegacyDpSink.hpp`, which locks only on the pattern and levels the port registers really carry) | complete; trainer limits are listed in "Open gaps" |
| 12.8 DDI: level numbering, buffer translations, `PORT_CLK_SEL`, `DP_TP_CTL`, `TRANS_CLK_SEL`, `TRANS_DDI_FUNC_CTL`, `TRANS_MSA_MISC`; DP/eDP pre-enable, enable, disable; HDMI/DVI port enable/disable | `IntelDisplayLegacyDdi.hpp/.cpp` | IntelDisplayLegacyDdiTest (DDI buffer, `DP_TP_STATUS`, `TRANSCONF` models, the same DP sink) | complete; HDMI infoframes are in `IntelDisplayLegacyHdmi`, FDI on port E in `IntelDisplayLegacyFdi`, MST is M2 |
| 12.10 FDI PLLs, Ironlake/Sandy Bridge/Ivy Bridge manual training, normal and disable, Ivy Bridge bifurcation, Haswell/Broadwell auto training on DDI E; PCH transcoder timing copy, M/N, enable/disable (IBX, CPT); Lynx Point transcoder with iCLKIP | `IntelDisplayLegacyFdi.hpp/.cpp` | IntelDisplayLegacyFdiTest (FDI receiver model that locks only on the trained pattern and a good enough vswing code, DDI E and `DP_TP_STATUS` model, PCH `TRANSCONF` model) | complete |
| 12.11 analog VGA: `ADPA` per platform, clock and mode limits, DPMS, PCH/Valleyview hotplug trigger, GMCH force detect, Gen2/Gen3 load detection | `IntelDisplayLegacyCrt.hpp/.cpp` | IntelDisplayLegacyCrtTest (ADPA trigger model, `PORT_HOTPLUG` model, scan-line counter and VGA sense model) | complete |
| 12.12 HDMI/DVI ports (G4x, IBX, CPT, Valleyview, Cherryview) and the infoframe units (G4x shared, IBX/CPT/VLV per transcoder, Haswell/Broadwell per type), GCP | `IntelDisplayLegacyHdmi.hpp/.cpp` | IntelDisplayLegacyHdmiTest (real AVI packet from `AMD/HdmiInfoframe`, DPIO model) | complete |
| 12.14 LVDS: register, channel choice, depth, pre-enable value, enable/disable around the PPS and backlight | `IntelDisplayLegacyLvds.hpp/.cpp` | IntelDisplayLegacyLvdsTest | complete |
| 5.3.1 video overlay (image page, scaling, fixed and computed filters, colour key, gamma, ring commands) | `IntelDisplayLegacyOverlay.hpp/.cpp` | IntelDisplayLegacyOverlayTest (image page in host memory, register model, fake PCI host bridge) | complete except RGB and packed 4:1:1 sources (see "Open gaps"); the ring commands are submitted by the family unit |
| 14.5 frame-counter waits (one or several vblanks) | `IntelDisplayLegacyVblank.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest | complete (G4x and later; the older parts have no PIPE_FRMCOUNT_G4X) |
| 15.4 IPS: conditions, Haswell ULT IPS_CTL, Broadwell pcode, the vblanks, the Haswell split-gamma rule | `IntelDisplayLegacyIps.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest (pcode model, IPS_CTL following the request) | complete |
| 15.5 package C8: blockers, parked interrupts (`DisplayInterrupts::park_for_package_c8`), Lynx Point step, LCPLL off and back, reference clock, clock gating, hotplug again | `IntelDisplayLegacyPc8.hpp/.cpp`, `IntelDisplayLegacyInterrupts.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest (LCPLL model, SBI model, a pending hotplug, a PLL that never unlocks) | complete; the audio controller and GT low-power states are the family unit's |
| 12.25 HD audio (G4x, IBX/CPT/VLV, Haswell/Broadwell), AUD_CONFIG, hardware ELD buffers | `IntelDisplayLegacyAudio.hpp/.cpp`, `IntelDisplayLegacyAudioTables.hpp` (generated) | IntelDisplayLegacyAudioTest (auto-incrementing ELD data port model) | complete except the IBX/CPT/VLV ELD buffer (see "Open gaps") |
| 8 OpRegion and VBT (format in DisplaySkylakeAndLater.md 8.6 and `.Vbt.md`) | `IntelDisplayLegacyVbt.hpp/.cpp`, `IntelDisplayLegacyVbtTables.hpp` (generated) | IntelDisplayLegacyVbtTest (VBT builder and OpRegion memory in `tests/FakeIntelDisplayLegacyVbt.hpp`; truncation at every length and random bit flips) | complete; the OpRegion mapping comes from the caller (see "Integration requests"); MIPI/DSI blocks are L5 |
| 7.8 firmware state readout, the fastboot comparison | `IntelDisplayLegacyReadout.hpp/.cpp` | IntelDisplayLegacyReadoutTest (pipes programmed with the unit's own encoders read back on GMCH, PCH, Valleyview, Cherryview and Haswell rigs; random register contents on every platform) | complete; the mode-set takeover is H1 |
| 12.20 FBC: family, plane blockers, CFB size and limit, placement, activate/deactivate/nuke for the three register families | `IntelDisplayLegacyFbc.hpp/.cpp` | IntelDisplayLegacyFbcTest | complete; CFB allocation, fence choice and front-buffer tracking are the family unit's |

### Structural decisions

- The unit is a library for the wave 2 Intel family units, which own the PCI function (they register for the device IDs and drive
  the GT). A display-only registration of the same IDs would compete with them in the registry. Whether DisplayLegacy also registers
  by itself (for example as a fallback display driver with a low priority) is decided at P3; until then the manifest has no
  `register` line.
- Registers are addressed through the generated `reg::Reg` descriptors (base kind, instance stride, element stride, per-instance
  tables) and one function `RegisterMap::address(reg, index, element)`, which stops with `bounds_violation` on an index the register
  does not have; no code writes a pipe or platform displacement by hand.
- The Valleyview Punit forbids C6 while a sideband request is in flight (6.2). The unit takes this through a small interface
  `ICStateGuard` (enter/leave) passed to `Sideband`; without one the requests go out unguarded (see "Integration requests").
- Everything below the PCI function that the unit needs (configuration space of 0:2.0, of the host bridge 0:0.0 and 0:0.3, and of the
  ISA bridge) is taken through `hardware::IPciBus`, which `DriverServices::pci` lends.

## Never run on hardware

Nothing here has run on an Intel GPU. The x86-64 kernel does not include the unit yet (it is not in `Units.list`; the integrator adds
it). QEMU has no Intel display engine model; the tests compare the code with register models and with values worked out by hand from
the document.

## Open gaps

| Gap | Cause |
|---|---|
| HDCP on Haswell/Broadwell (12.26) | No public source describes it for these parts (document section 19); the unit offers no HDCP. |
| DSI SPI VBT element, DSI command-mode frame transfer (12.22.1, 12.22.4) | No public source (document section 19). |
| Timing register widths on Gen3, Valleyview/Cherryview and Haswell (5.1) | Not documented; the unit keeps every value inside the mode limits of section 5.1 and writes 16-bit halves as the document says. Needs a hardware readback test. |
| BGRA555 primary format (5.2) | The document says not to use it (section 19); the unit does not offer it. |
| Every sequence | Validated against register models written from the same document, never against silicon. |
| `CHICKEN_PIPESL_1` address (7.2) | The document names the register (bits `HSW_FBCQ_DIS`, `*_UNMASK_VBL_TO_REGS_IN_SRD`) but gives no address. 0x420B0 + 4 * pipe was taken from the reference driver's register header (see the table below); needs confirming in a later revision of the document or on hardware. |
| Punit status timing (7.7) | The document gives only the 100 ms budget; the models let the status follow the request at once. |
| `PREC_PAL_GC_MAX` on Ivy Bridge to Broadwell (5.6) | The document names the register but not its format; the unit leaves it at its reset value, so the split/precision palette's top segment ends at the last table entry. |
| Ironlake to Broadwell 5/6 data partition (12.19) | The document gives the primary 5/6 of the FIFO; the reference driver gives the sprite 5/6. The unit follows the document; a hardware check (underruns with a sprite on one pipe) is needed to settle it. |
| Gen2/Gen3 panel fitter aspect modes (5.5) | Before Gen4 the fitter has no pillarbox/letterbox modes; aspect fitting needs adjusted pipe timings (border) that come with the mode-set sequence (H-series). `FitMode::Aspect` is refused there with `ModeUnsupported`. |
| Gen2 plane C (5.2) | The document lists a third plane on some Gen2 parts but no address or pipe assignment; the unit offers planes A and B. |
| Overlay RGB sources and packed YUV 4:1:1 (5.3.1) | `OCMD` has the codes, but no driver for these parts programs them (Linux rejects RGB as "not implemented" and leaves the packed 4:1:1 pixel size undecided; xf86-video-intel uses RGB only on i810, which is out of scope), so the fetch width, `SWIDTHSW` and CSC-bypass rules for them are unknown. The unit offers packed 4:2:2 and the four planar formats; RGB video goes through the primary plane or a sprite. Needs a hardware test to settle. |
| Intel proprietary DPCD backlight interface (12.17.1, VBT type 2) | The document names it (eDP 1.4b and older, Intel OUI) but gives none of its registers. `try_vesa_backlight` does not pick type 2 panels (unless eDP 1.5 or a quirk), so they use the GPU PWM of 12.17, which these panels also accept. |
| Shared `DpLinkTrainer` versus the Intel sources (12.7) | The trainer is shared with the AMD units (`AMD/DpLinkTrain`, not this unit's to change). It sets `MAX_SWING_REACHED`/`MAX_PRE_EMPHASIS_REACHED` only at level 3, has no source maximum (G4x, CPU port A: 2/2; DDI: swing 2), writes `TRAINING_PATTERN_SET` 1/2/3 without the 0x20 scrambling-disable bit, gives up after 5 unchanged voltage requests (the document: 5 at the same level, 10 or 80 overall) and has no 0x21 pattern form. The ports clamp the requested drive to their limits in `set_drive`, so a sink that asks for more than the source can drive sees the clamped level and training ends with a clock recovery failure after five repeats instead of a "max reached" pass; most sinks do not depend on this. See "Integration requests". |
| IBX before the B stepping (7.4) | The document says that stepping ignores `PCH_DREF_CONTROL` but gives no way to detect it; the unit writes the register anyway, which such a part ignores. |
| ELD hardware buffer on Ibex Peak, Cougar/Panther Point and Valleyview/Cherryview (12.25) | No source describes the write procedure for these parts (document section 19). The unit sets AUD_CFG and clears the port's ELD-valid bit; the ELD goes to the HD-audio driver directly (as Linux does), which sets ELD valid through its codec verbs. |
| 16-bit FBC formats on Ironlake to Broadwell (12.20) | The document says "RGB565 and XRGB1555 also on Gen3/4"; the reference driver allows 16 bpp on every part except Gen2 and G4x (with at least the 2x limit). The unit follows the reference driver and refuses both 16-bit formats on G4x, which offers only the 1x limit. |

## Facts settled from the reference driver

The document leaves these open or ambiguous; each was settled from the Linux i915 sources (read only, no code taken) and is noted in a
comment where it is used.

Pass 10 (VBT, OpRegion, readout):

| Topic | Fact |
|---|---|
| LVDS SSC frequency | Gen2 66667 (alternate 48000) kHz, Gen3/Gen4 100000 (96000), later 100000 (120000); before the VBT is read the defaults take the alternate value on non-PCH-split parts. |
| Integrated CRT on Haswell/Broadwell/Valleyview | `int_crt_support` is trusted only from BDB 155. |
| No LVDS from driver features | Gen5 and later: `lvds_config` other than "integrated LVDS" means no LVDS; before: only from BDB 134 and when it is neither integrated LVDS nor SDVO LVDS. |
| SDVO mapping | Read only on display versions 3 to 7; the target address 0x70 or 0x72 picks the slot, `dvo_port` must be DVO B or C; the first child for a slot wins. |
| LFP data pointers | A 6-byte hole is allowed after each pointer entry pair; panel 0's fp timing must start at offset 0 of block 42; when the VBT has none (before BDB 155) they are generated with an fp-timing size of 38. |
| LVDS register value from the VBT | Used only when the fp-timing resolution equals the DTD's. |
| Backlight minimum (block 43, BDB 234+) | `min_level` is on a 0-65535 scale when the precision is 16 bits (236+) or the value exceeds 255 (234, 235), scaled to /255 and clamped at 255. |
| Raw VBT | An invalid VBT at RVDA falls back to mailbox 4 (0x400 to 0x1C00, or 0x2000 without mailbox 5). |
| Display clock mode | CK505 is the VBT's `display_clock_mode` on Ibex Peak only. |
| Readout clock tolerance | Two clocks match when (difference + sum) * 100 / sum < 105; M/N ratios likewise through cross products. |
| Readout pipe of a DDI eDP transcoder | `TRANS_DDI_FUNC_CTL(EDP)` input A (on or on/off) is pipe A, B on/off pipe B, C on/off pipe C. |

| Fact | Settlement |
|---|---|
| `CLKCFG` FSB codes (7.6) | Mobile parts and Pineview use the plain code table, desktop parts the alternative one (`i9xx_fsb_freq`). |
| IPS parts (15.4) | Only Haswell ULT and Broadwell have IPS (`HAS_IPS`); the document says "Haswell". |
| FBC control fields (12.20) | The fence number goes into `DPFC_CONTROL` 3:0 only before Sandy Bridge; Sandy Bridge to Broadwell put it in `SNB_DPFC_CTL_SA`, which the reference driver programs on Ivy Bridge, Haswell and Broadwell as well; `DPFC_CTL_SR_EN` only on G4x; Gen2 to i965GM write the fence number into `FBC_CONTROL` 3:0 when a fence is used. |
| Double-wide pipes (5.1) | Pipe A only, except i915G where both pipes can be double wide (`intel_crtc_supports_double_wide`). |
| Maximum CDCLK (7.5) | Broadwell 675000, ULT 540000, ULX or fused 450000; Valleyview 400000; Cherryview 320000 (`intel_update_max_cdclk`). |
| Valleyview PLL search tie rule (12.5) | A candidate taken by the "< 100 ppm and larger P" rule stores ppm 0 as the new best (`vlv_PLL_is_optimal`). |
| Pcode timeouts (6.4) | Write 1 ms, read 20 ms, `DATA1` written 0 (from Gen7IvyBridgeHaswell.md, which this document points to). |
| `CHICKEN_PIPESL_1` (7.2) | 0x420B0, stride 4 per pipe (register header of the reference driver). |
| Rotated and mirrored primary plane offsets (5.2) | The document says the hardware finds the last pixel on every platform; the reference driver moves x/y to the last pixel itself everywhere except Haswell/Broadwell (`i9xx_plane.c`: "HSW/BDW do this automagically in hardware"). The unit follows the reference driver. |
| Rotated GMCH cursor base (5.4) | On GMCH platforms the base is moved to the last pixel, (width * height - 1) * 4 bytes on (`i9xx_cursor`); PCH platforms do it in hardware. |
| Valleyview/Cherryview AUX channel address (12.7) | The document gives `0x184110 + 0x100 * (ch - 1)`; the reference driver's `VLV_DP_AUX_CH_CTL` is `VLV_DISPLAY_BASE` (0x180000) + 0x64010 + 0x100 * ch, i.e. 0x1E4110 for B, matching the generated `kVlvDpAuxChCtl`. The unit uses 0x1E4110; the document's value is taken as a typo. |
| AUX precharge (12.7) | 3 (the document's `(32 - 10 - 16) / 2`, with a 16 us precharge and 16 us preamble in the reference's `intel_dp_aux_sync_len`). |
| Cherryview DP signal level order (12.21) | Margin in `PCS_DW9` (cleared, then written per lane through `TX_DW2`), de-emphasis per lane in `TX_DW4`, the unique transition scale only for swing 3 / pre-emphasis 0; `SWING_CALC` is switched off in `PCS_DW10` before and on again after (there is no separate `SWING_CALC_INIT` bit) (`chv_set_phy_signal_level`). |
| Cherryview data lane soft reset (12.21) | `PCS_DW0` lane resets cleared on assert and set on deassert; `PCS_DW1` keeps `SOFT_RESET_EN` and toggles the clock soft reset; `PCS23` only with more than two lanes (`chv_data_lane_soft_reset`). |
| Cherryview pre-PLL (12.21) | Pipe B on channel 0 needs the CL2 override (PHY 0, channel 1) while its PLL runs; it is taken only when free and released by the same port. Clock distribution: channel 0 left/right buffer 1 in `CMN_DW5_CH0`, channel 1 left/right buffer 2 in `CMN_DW1_CH1`, by the pipe (`chv_phy_pre_pll_enable`). |
| Lane-ready wait (12.21) | Valleyview expects 0 in the field, Cherryview the unused-lane mask (powered-down lanes report ready); port D uses `DPIO_PHY_STATUS` (`vlv_wait_port_ready`). |
| "Wait for vblank" in the DP sequences (12.6) | A frame counter (`PIPE_FRMCOUNT_G4X`) change, polled every 100 us up to 100 ms, and only when `TRANSCONF` reports the pipe running (`intel_wait_for_vblank_if_active`). |
| Ibex Peak pipe B workaround (12.6 disable) | The port is enabled on pipe A with pattern 1 and disabled again, then a vblank on pipe A (`intel_disable_dp`/`g4x_dp`). |
| CRT hotplug trigger on PCH platforms (12.11) | The trigger runs once after each reset (`IntelDisplayLegacyCrtDetect::reset`) with the DAC off and the saved value restored; later detects read the monitor field only. Valleyview triggers every time with the DAC kept (`ilk_crt_detect_hotplug`, `valleyview_crt_detect_hotplug`, `intel_crt_reset`). |
| CRT hotplug configuration bits (12.11) | The PCH/Valleyview hotplug bits (`ADPA` 23:16) are kept in every value written (`ADPA_HOTPLUG_BITS`). |
| GMCH CRT force detect (12.11) | G45 (not GM45) triggers twice; the result is `PORT_HOTPLUG_STAT` 9:8 and the CRT status bit is cleared afterwards (`intel_crt_detect_hotplug`). |
| CRT load detection (12.11) | Gen3 always forces the border colour and samples `0x3C2` bit 4 once after the next vblank found from the scan line; Gen2 samples the middle of the larger border over one line and calls it present above 3/4 (`intel_crt_load_detect`). |
| Infoframe port select (12.12) | Written on G4x, Ibex Peak and Valleyview/Cherryview, not on Cougar Point, whose units belong to the transcoder (`g4x/ibx/cpt/vlv_set_infoframes`). |
| GMBUS idle timeout after the stop (12.15) | Reported as a timeout without falling back to bit-banging; only a timeout during a message switches the bus (`do_gmbus_xfer`). |

### Decisions taken in pass 2

| Question the document leaves open | Decision |
|---|---|
| Which Punit well Cherryview's "display well" is (7.7) | The pipe A well in `PUNIT_REG_DSPSSPM`, as the document's Cherryview paragraph uses it. |
| Haswell ULT WRPLL reference value 2 (7.4 "CPU PLLs use PCH SSC") | Counted as the muxed PCH SSC reference on Broadwell and Haswell ULT; on other Haswell parts value 2 is the non-SSC reference. |
| `TRANS_CHICKEN1(A)` DP0UNIT bit on Lynx Point (7.2) | Set on LPT-H and LPT-LP alike. |
| `PCH_DREF_CONTROL` bits the document does not decide (7.4) | Kept as read (superspread and SSC4 fields). |
| Cherryview VCO above the last loop-filter row (12.5) | The last row (> 6480000) applies. |
| `VLV_PLL_DW7` "plus 0x01000000 for DP" (12.5) | An OR like the other bit settings; the bit is already part of 0x01C00000. |
| A Punit well whose state already matches but whose request does not (7.7, after a failed transition) | The request is rewritten, so the rollback of a failed enable really withdraws it. |

### Decisions taken in pass 3

| Question the document leaves open | Decision |
|---|---|
| Primary surface alignment on Valleyview/Cherryview (9) | 4 KiB for linear and X-tiled, as Gen4; 256 KiB only for asynchronous flips (not offered there). |
| `CUR_FBC_CTL` (5.4) | Written on Ivy Bridge, Haswell and Broadwell only (the platforms with non-square cursors), before `CURCNTR`. |
| 845 cursor image stride | The smallest of 256, 512, 1024, 2048 bytes holding a line (`i845_cursor_stride`); the caller lays the image out with it. |
| GMBUS index on a read longer than 256 bytes (12.15) | The index goes with the first command only; later commands continue from the device's pointer. |
| Bit-banging speed (12.15) | 100 kHz (5 us half periods), clock stretching limited to 2.2 ms (VESA DDC). |
| Scan-line evasion on interlaced modes (6.1) | The vblank start line is halved (rounded up), as `PIPEDSL` counts field lines. |
| Panel power-on reset bit (12.16) | `PANEL_POWER_RESET` set by the eDP sequencers (PCH, Valleyview/Cherryview), not by the GMCH LVDS sequence; Ironlake sets it after the panel is on. |
| Backlight polarity without a polarity bit (12.17, Gen2/Gen3 other than Pineview) | Inverted in software (duty = max - level). |
| Combination-mode LBPC write (12.17) | A read-modify-write of the configuration dword at 0xF4 through `IPciBus` (the bus offers dword access only). |

### Decisions taken in pass 4

| Question the document leaves open | Decision |
|---|---|
| Broadwell CDCLK: when to check `LCPLL_CTL` (7.5 step 2) | Before the pcode request (a read only), so a refused change sends nothing to pcode. |
| Broadwell CDCLK: the FCLK switch does not complete (7.5 step 3) | The CDCLK is moved back to the LCPLL, the frequency is not changed, and pcode is sent `HSW_PCODE_DE_WRITE_FREQ_REQ` with the current level so that it is not left waiting; Timeout. |
| Broadwell CDCLK: `FCLK_DONE` does not clear after the switch back (step 5) | Steps 6 and 7 still run (the clock already runs at the new frequency); Timeout is returned. |
| Valleyview/Cherryview CDCLK polling intervals | Punit every 500 us up to 50 ms (as the document says); CCK every 100 us up to 50 ms. |
| Gen2 FIFO split and parameter set of each Gen2 part (12.19) | i830 and i85x use the 9-bit `DSPARB` fields and the i830 parameter rows; i845G and i865G the 7-bit plane A field and the i845 row (reference driver: `i830_get_fifo_size`, `i845_get_fifo_size`). |
| Watermark of a plane that does not fetch (Gen2/Gen3) | Its FIFO less the guard, within the maximum (reference driver). |
| Which Gen3 parts get a self-refresh watermark | i945G, i945GM and i915GM (the parts with a CxSR enable in the document); G33 and i915G write none. |
| i965 self-refresh values with more than one pipe | 1 and cursor 16 (reference driver `i965_update_wm`); a cursor value that is not positive takes the row's default 8. |
| Pineview cursor FIFO size | 64, as the document's table says (the reference driver passes the display FIFO size, 512). |
| G4x: "the only active plane is the primary" | The cursor may stay on (it has SR and HPLL fields); a sprite stops SR and HPLL. FBC watermark bit set only when SR, and HPLL if used, both have a fitting FBC value. |
| FBC watermark input (12.19) | The primary watermark in FIFO entries (`entries * 64` bytes divided by the line length), as the reference driver's `ilk_compute_fbc_wm`. |
| Ironlake+ sprite at level 0 | The smaller of method 1 and method 2, like the higher levels (reference driver). |
| Ironlake+ "divide by the number of pipes" | The number of pipes the platform has, not the number active (reference driver `ilk_plane_wm_max`). |
| Ironlake+ 5/6 partition: which plane gets 5/6 | The primary, as the document says; the reference driver gives 5/6 to the sprite. Recorded as an open gap: needs a hardware check. Taken only on Ivy Bridge+, one pipe, a sprite on, and only when it enables more LP levels. |
| Ironlake+ level 0 that does not fit | Clamped to the maximum and reported (`level0_overflow`), so the caller can refuse the mode. |
| A disabled LP level's register | Written as 0 (the document does not say what a disabled level holds); the sequence clears the enable bit before any change. |

### Decisions taken in pass 5 (sprites, overlay)

Sprite facts the document leaves to "the companion tables" were settled from the reference driver (`intel_sprite.c`, read only):

| Question | Decision |
|---|---|
| Sprite formats per platform | G4x and Ironlake: x8r8g8b8 and packed YUV 4:2:2; Sandy Bridge to Broadwell: plus x8b8g8r8, x2r10g10b10, x2b10g10r10 and both fp16 orders; Valleyview/Cherryview: C8, RGB565, x/a8r8g8b8, x/a8b8g8r8, x2b10g10r10, a2b10g10r10, YUV; Cherryview pipe B adds x/a2r10g10b10. |
| xBGR orders on DVS/SPR | The RGB format code plus `DVS_RGB_ORDER_XBGR` / `SPRITE_RGB_ORDER_RGBX`. |
| Sprite stride limits | G4x to Ivy Bridge: X-tiled min(4096 * cpp, 16 KiB), linear 16 KiB; Haswell/Broadwell min(8192 * cpp, 16 KiB); Valleyview/Cherryview as i965 primaries (X-tiled min(4096 * cpp, 16 KiB), linear 32 KiB). Stride a multiple of 64 bytes, 512 X-tiled (as the primary plane). |
| Sprite scaling | G4x/Ironlake/Sandy Bridge: downscale up to 16x, any upscale; Ivy Bridge: downscale up to 2x; Haswell, Broadwell, Valleyview, Cherryview: none. Scaled sources 3 x 3 (interlaced: 6 lines, even) to 2048 x 2048, fetch and stride at most 4096 bytes; fp16 never scales. The unit takes "src <= factor * dst" (the reference compares a truncated 16.16 ratio, so it lets a slightly larger factor through). |
| Trickle-feed bit on sprites | Sandy Bridge (DVS) and Ivy Bridge (SPR) only. |
| Sprite gamma | YUV sources only on G4x (six points of the uneven ramp 0, 1, 2, 4, 8, 16, 24, 32 / 32), Ironlake/Sandy Bridge (17-point identity ramp, max 1024) and Valleyview/Cherryview (as G4x); RGB bypasses it. Ivy Bridge/Haswell: `SPRITE_PLANE_GAMMA_DISABLE` except for fp16, which loads min(4 * i * 1024 / 16, 1023), 1024, 3072 (the quarter-amplitude erratum the document names for Ivy Bridge primaries). Written after the arming write (single-buffered). |
| Sprite offsets under rotation | As the primary plane: the last pixel on every platform except Haswell/Broadwell. |
| Valleyview/Cherryview sprites | `SPCONSTALPHA` written 0; destination key and the pipe CSC do not exist there (refused); mirror only on Cherryview pipe B and not with the rotation; colour controls (`SPCLRC0/1`) written on every update: limited-range expansion for limited YUV, neutral otherwise. |
| Packed YUV source position | Even x and width (4:2:2 shares chroma between pixel pairs). |
| The sprite destination | Must lie inside the pipe; the caller clips. |

Overlay:

| Question | Decision |
|---|---|
| `SWIDTHSW` on Gen3/i965 | `(round_up(..., 64) - 32) >> 3`: the reference driver subtracts 32 on every generation. |
| "Pixel size" of packed offsets | 4 bytes (one Y0 U Y1 V group), as the reference driver. |
| 4:1:0 and 4:1:1 planar | Horizontal chroma subsampling 4; vertical 2 for 4:1:0 and 1 for 4:1:1; both use `OCMD` code 14 (reference driver). |
| Panel fitter ratio | i965: `PFIT_PGM_RATIOS` bits 28:16; Gen2/Gen3: `PFIT_AUTO_RATIOS` when `PFIT_CONTROL` has `PFIT_VERT_AUTO_SCALE`, else `PFIT_PGM_RATIOS`, bits 31:20; 4096 = 1.0. A ratio of 0 leaves the destination as it is. |
| Computed filter (step 5) | Window `0.5 - 0.5 cos(pi k / N)` and sinc argument `pi * taps * (k - N) / (2N) / cutoff` (xf86-video-intel 2.9.1 `UpdateCoeff`, read only); only the horizontal tables are computed and loaded, the vertical ones stay zero as in Linux. Off by default (`OverlayFilter::Fixed`). Uses `fmath::sin`/`cos` (the kernel has no libm). |
| Ring commands | The unit does not own the render ring: it returns MI_OVERLAY_FLIP/MI_WAIT_FOR_EVENT sequences padded with MI_NOOP; steps that need the ring to finish (switch-off, the wait for a pending flip) are returned with `retry` and `completed()` does their bookkeeping (i830 clock gating off, buffers released). |
| Flip still pending at an update | The image is not rewritten: a wait is returned first (the reference driver blocks on that wait before writing the image). |
| A put on another pipe | The overlay is switched off first (`OCONFIG` may change only while off). |
| Colour key of an fp16 or 8888 primary | The 24-bit rule (key value as given, mask 0). |
| `OCONFIG` colour-correction 8 bit | Set when the pipe gamma is enabled and in 8-bit mode, as the document words it. |

### Decisions taken in pass 6 (interrupts, Valleyview/Cherryview watermarks, AUX)

| Question the document leaves open | Decision |
|---|---|
| Gen2 interrupt register width (14.1) | `IER`/`IIR`/`IMR`/`EIR`/`EMR` accessed 16 bits wide on Gen2 (reference driver). |
| GMCH `EIR` handling (14.1) | Cleared by writing back what was read; bits that stay set after that are masked in `EMR` (reference). `EMR` otherwise stays at its reset value. |
| Clearing `IIR` at reset | Written twice (the register queues one more event; reference `gen3_irq_reset`). |
| Ironlake to Haswell order (14.3) | `SDEIIR` is cleared before `DEIIR` is written back (the document's south-before-north rule). |
| Underrun reporting | Reported once, then masked (or filtered for `PIPESTAT`), until the caller turns reporting on again; on Ivy Bridge/Haswell `DE_ERR_INT` and on Cougar Point `SDE_ERROR_CPT` are unmasked only when every pipe/transcoder reports. |
| "Vblank" on Gen4+ and Valleyview/Cherryview | The start-of-vblank status (bit 2) of `PIPESTAT`. |
| `PORT_HOTPLUG_STAT` clear mask (14.1) | Only the event bits of the platform (live and monitor bits excluded); SDVO status positions from the companion (G4x 2/3, i965 3:2/5:4, i915 6/7); the TV event only where the platform has a TV encoder. |
| CRT hotplug settings (12.11, 12.18) | Activation period 64 on G4x, compare voltage 50 elsewhere (reference). |
| Valleyview/Cherryview `IER` master error | Not unmasked (the document lists no such bit for these parts); MIPI and LPE audio bits decoded but kept masked. |
| PCH hotplug with an empty long/short status | Counted as long; CRT, TV and SDVO events are long. |
| `DSPFW7`/`DSPFW9_CHV` field positions (12.19) | From the companion register table (sprite D 23:16, sprite C 7:0; plane C 23:16, cursor C 5:0); the prose (31:24/15:8, 21:16) disagrees and was taken as wrong. |
| PM5 and DDR DVFS | Only with exactly one active pipe and only when every plane's value fits that level's FIFO share; the search stops at the first level that does not fit. |
| CxSR on Valleyview/Cherryview | One active pipe, not pipe C, one non-cursor plane, and the self-refresh values within the SR FIFO (platform pipes * 512 - 1). No active pipe: PM2, no CxSR, every value at its FIFO size. |
| Valleyview/Cherryview write order | `DSPARB`/`DSPARB2`/`DSPARB3` before `VLV_DDL`; `DSPHOWM` cleared first and written last; drain latency 0x82 for every plane of every pipe. |
| Sprite 0 FIFO with only sprite 1 on | One entry given to sprite 0 before the proportional split (sprite 1 starts after sprite 0). |
| A PM2 value above its FIFO | Clamped to 0 free entries and reported (`overflow`), no CxSR. |
| DDR DVFS request | The ACK bit is polled every 100 us up to 3 ms; Timeout leaves the request in place. A CxSR exit needs a vblank waiter (WrongState without one) and waits one vblank before the new values. |
| AUX message layer (12.7) | DEFER and transport failures retried 32 times 500 us apart (the DRM helper's rule), NACK fails at once; a short reply continues from where it stopped; a partial I2C write is followed by `WRITE_STATUS_UPDATE` requests; the closing bare address without MOT is sent also after a failure. |
| DPCD backlight bit count above `pn_max` (12.17.1 step 2) | Lowered to `pn_max` and written (the document only raises a count below `pn_min`). |
| DPCD backlight pre-divider write fails (12.17.1 enable step 2) | Not an error: the mode is written without the frequency bit (the document's "if the pre-divider write succeeded"). |
| DPCD backlight without AUX brightness and without luminance | The level range and the level are the GPU PWM's (`set_level` goes to `IntelDisplayLegacyBacklight`). |
| AUX on eDP | With a sequencer given, VDD is forced before the first transaction and left on; the caller drops it. |

### Decisions taken in pass 7 (DP ports, DDI, DPIO PHY)

| Question the document leaves open | Decision |
|---|---|
| A failed training (12.7 step 6) | The port (and the eDP panel) is turned off and `LinkFailed` returned; `dp_fallback_link` gives the next link (lower rate with the same lanes, else half the lanes at the highest rate) for a new mode set by the caller, as a retry needs a new PLL and M/N. |
| Pattern 3 | Pre-DDI ports report it as unsupported (the trainer is given `tps3 = false`); DDI ports use it only at 5.4 Gbit/s. |
| `TRANS_DP_CTL` on Cougar Point | Value, enable and disable helpers; writing it in the mode set is the PCH transcoder's step (H3/I7). |
| DDI disable order | Every step runs after a failure (transcoder that does not stop, buffer that does not go idle); the first failure is returned. |
| DDI HDMI level | The VBT `hdmi_level_shift` if it names an entry, else the table default (Haswell 6, Broadwell 7); slot 9, `DDI_BUF_TRANS_SELECT` 0. |
| DDI port E | At most two lanes, refused with `DDI_A_4_LANES`; port A takes four lanes only with that strap and runs on the eDP transcoder only. |
| Valleyview PPS kick without a running PLL | A temporary 1.62 GHz DP PLL on the PPS pipe (Cherryview: with the CL2 override for pipe B), then the three port writes, then the PLL off again. |

### Decisions taken in pass 8 (FDI, PCH transcoder, CRT, HDMI, LVDS)

| Question the document leaves open | Decision |
|---|---|
| Sandy Bridge pattern 2 start code | Pattern 2 starts again at code 0x00 on every Sandy Bridge part. |
| FDI training failure | `LinkFailed` with the link left as it is, for `fdi_disable` by the caller (the reference only logs). |
| Ivy Bridge FDI disable | The TX pattern field 9:8 is cleared as well. |
| Haswell FDI disable | `DP_TP_CTL` of port E is not touched (the document's list). |
| Scan-line and sample bounds of load detection | Scan-line waits are bounded at 100 ms polled every 10 us; the Gen2 border sampling at 65536 samples. |
| Valleyview HDMI lane 3 | `TX3_DW4` is written after the group `TX_DW4`, so the group write does not overwrite it. |
| HDMI pipe B disable on Ibex Peak | The same workaround as DP: pipe A, enable twice, disable, a vblank of pipe A, with CPU and PCH underrun reporting of pipe A off around it and restored only if it was on. |
| Cougar Point 12 bpc HDMI | Enabled at 8 bpc with `HDMIUNIT_GC_DISABLE`, then 12 bpc written and the chicken bit cleared. |
| Infoframe validation | A packet is 4 to 32 bytes (36 for the Haswell gamut buffer), an infoframe (type bit 7) must sum to zero; GCP needs a unit that has a GCP register (not G4x). G4x's shared unit refuses a second port while it is on (`WrongState`). |
| LVDS pre-enable | The PPS keeps the firmware's delays (`adopt_lvds_firmware_values`), written back at power on; dithering is set on Gen4 at 18 bpp and cleared at 24; a panel that never reports on gets `LVDS_PORT_EN` cleared again. |

## Integration requests

### R1: build the unit into the x86-64 kernel
- File: src/Hardware/Driver/Units.list
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy` (after the AMD display units whose `Dpcd.cpp`, `DpLinkTrain.cpp`,
  `I2cEdid.cpp` and `HdmiInfoframe.cpp` it uses, and before the wave 2 Intel family units that include it), through
  `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy --apply`.
- Why: the kernel does not compile or link the unit yet.
- Without it: the unit is checked only by `driver-unit-check.sh` (kernel flags, all 34 host tests).

### R2: a C6 hold for Valleyview/Cherryview Punit sideband requests
- File: the CPU idle / power-management layer (a new provider class implementing `hardware::intel_display_legacy::ICStateGuard` from
  `IntelDisplayLegacySideband.hpp`: `enter()` keeps every CPU out of C6 until `leave()`), handed to the family unit, which passes it to
  `Sideband`.
- Why: section 6.2: the Punit must not see C6 while a sideband request is in flight.
- Without it: `Sideband` sends the requests unguarded (IntelDisplayLegacySidebandTest covers the guarded and unguarded paths); the caller
  must keep the CPU out of C6 itself.

### R3: legacy VGA I/O ports for the VGA plane disable
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`) and the PCI/VGA arbitration layer
- Change: add `hardware::intel_display_legacy::IVgaPorts*`-compatible service (a shared `IVgaPorts` interface with `decoding_enabled()`,
  `acquire()`/`release()` of the legacy VGA routing to the device on the bus, `in8`/`out8` on 0x3C2, 0x3C4, 0x3C5, 0x3CC) as
  `DriverServices::vga_ports`.
- Why: section 7.3 steps 2 to 4 (sequencer screen off, memory decode off) need the VGA I/O ports routed to the display device.
- Without it: `disable_vga_plane` still disables the plane (step 5) and reports `screen_off_skipped`; the VGA screen may show garbage
  until the first mode set (IntelDisplayLegacyInitTest covers both paths).

### R4: OpRegion mapping as cached memory
- File: src/Hardware/Driver/DriverRegistry.hpp (`IRegisterMapper` or a new memory-mapping service)
- Change: a way to map ACPI NVS memory (the 8 KiB at `ASLS`, and the raw VBT that RVDA/RVDS name) write-back as an `IRegisterSpace`.
  `driver_register_space()` already maps it through `DriverServices::registers`, but as uncached MMIO.
- Why: section 8: `OpRegion` and `OpRegion::copy_vbt` read the region through an `IRegisterSpace`; an uncached mapping works but is slow
  and maps RAM with a memory type that differs from the firmware's.
- Without it: the family unit maps it with `driver_register_space()`; without any mapping `vbt_defaults()` stands in for the VBT
  (IntelDisplayLegacyVbtTest).

### R5: source limits in the shared DP link trainer
- File: src/Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp/.cpp (`DpLinkTrainer`, `DpLinkConfig`)
- Change: a source maximum voltage swing and pre-emphasis in `DpLinkConfig` (set `MAX_SWING_REACHED`/`MAX_PRE_EMPHASIS_REACHED` in
  `TRAINING_LANEx_SET` at that limit), the scrambling-disable bit 0x20 in `TRAINING_PATTERN_SET` for patterns 1 to 3, and the retry
  counts of DisplayLegacy.md 12.7 (5 tries at one voltage, 10 or 80 in total).
- Why: 12.7 for G4x and CPU port A (swing 2, pre-emphasis 2) and DDI (swing 2).
- Without it: the ports clamp the drive in `set_drive`; a sink asking for more than the source drives fails clock recovery after five
  repeats instead of passing at "max reached" (IntelDisplayLegacyDpPortTest, IntelDisplayLegacyDdiTest; see "Open gaps").

### R6: `src/Math/FloatMath.cpp` in the x86-64 kernel image
- File: CMakeLists.txt (already listed at line 495 for other drivers; keep it in every image that links the unit)
- Why: the computed overlay filters use `fmath::sin`/`cos` (the kernel has no libm).
- Without it: the host tests name it on every `@unit` test line; nothing else is needed while it stays in the image.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy --test IntelDisplayLegacyPllTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/generate_registers.py    # after a change to the companion tables
```

Tests (all host tests with ASan and UBSan, single-threaded unless noted): IntelDisplayLegacyPlatformTest, IntelDisplayLegacyCompanionTablesTest,
IntelDisplayLegacyCdclkTest, IntelDisplayLegacyWatermarksTest,
IntelDisplayLegacySidebandTest (threads), IntelDisplayLegacyClocksTest, IntelDisplayLegacyTimingTest, IntelDisplayLegacyPllTest,
IntelDisplayLegacyPllProgramTest, IntelDisplayLegacyRefClockTest, IntelDisplayLegacyInitTest, IntelDisplayLegacyPowerTest,
IntelDisplayLegacyPlaneTest (planes, cursors, evasion, panel fitter), IntelDisplayLegacyColorTest, IntelDisplayLegacyGmbusTest,
IntelDisplayLegacyPanelTest (PPS and backlight), IntelDisplayLegacySpriteTest, IntelDisplayLegacyOverlayTest,
IntelDisplayLegacyInterruptsTest (threads), IntelDisplayLegacyVlvWatermarksTest, IntelDisplayLegacyAuxTest,
IntelDisplayLegacyDpcdBacklightTest, IntelDisplayLegacyDpioTest, IntelDisplayLegacyDpPortTest, IntelDisplayLegacyDdiTest,
IntelDisplayLegacyFdiTest, IntelDisplayLegacyCrtTest, IntelDisplayLegacyHdmiTest (also names `AMD/HdmiInfoframe.cpp` for a real AVI
packet), IntelDisplayLegacyLvdsTest, IntelDisplayLegacyPowerFeaturesTest (vblank waits, IPS, package C8), IntelDisplayLegacyAudioTest,
IntelDisplayLegacyFbcTest, IntelDisplayLegacyVbtTest, IntelDisplayLegacyReadoutTest. The two threaded tests
(IntelDisplayLegacySidebandTest, IntelDisplayLegacyInterruptsTest) were also built with `-fsanitize=thread` (the source and flag lines of
`scripts/driver_units.py test-command <test> --unit <folder>`, output in `build/hosttmp/`) and pass with no report (review of
2026-12-22). Every
test line names `AMD/Dpcd.cpp` and `AMD/DpLinkTrain.cpp` (already in the kernel) because the DP port sources use them. The
sequence tests share the rig of `tests/FakeIntelDisplayLegacyRig.hpp` (register model, mailboxes, Punit model).

On real hardware: the unit has no registration and prints no boot-log line of its own (P1 to P3); a family unit that uses it should
log the platform and PCH from `IntelDisplayLegacyPlatform`, the CDCLK readout, the VBT status (`vbt_status_name`) and the
`compare_readout` result of the firmware's pipe first, as those are the parts every later step depends on.
