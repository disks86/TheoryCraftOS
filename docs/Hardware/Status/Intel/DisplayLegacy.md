# Intel legacy display engine (Gen2 to Gen8): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy` (manifest `Driver.unit`, name `IntelDisplayLegacy`, namespace
`hardware::intel_display_legacy`, built into the x86-64 kernel only) is written from
[docs/Hardware/Intel/DisplayLegacy.md](../../Intel/DisplayLegacy.md) and its companion tables. It is a wave 1 library: the Intel
family units of wave 2 (Gen3, Gen4Gen5, Gen6SandyBridge, Gen7IvyBridgeHaswell, Gen8Broadwell) include it for their display. It has no
`register` line yet (see "Structural decisions"). **It has never run on hardware**; everything is checked against register models
written from the same document.

State: after implementation pass 22 (more than one display at a time, DP MST streams as connectors and the DSI connector of P2; see
"Decisions taken in pass 22"). The ticked items are implemented and pass their host tests (`driver-unit-check.sh` passes with no
warnings: 58 sources, 55 tests). Independent reviews (2026-12-22, before pass 15; 2026-12-23, after pass 16): check re-run with
`--clean` (no warnings), the two threaded tests built with `-fsanitize=thread` and clean, register offsets and fields (PPS, backlight,
pipe, PLL, DDI, FDI, GMBUS, FBC, IPS, interrupt and VGA registers, about 100 values), PLL limit tables, PPS, backlight and the 7.1/15.7
engine sequences spot-checked against the document. The 2026-12-23 review fixed one defect: on Haswell/Broadwell the backlight period
is computed with the `SOUTH_CHICKEN2` `LPT_PWM_GRANULARITY` bit read at setup, but enable never wrote the bit, so after a register loss
(S3) the PWM ran 8 times slower than set; `enable()` now writes the bit back (IntelDisplayLegacyPanelTest). A third review after
pass 21 (2026-12-23) re-ran the check with `--clean` (58 sources, 0 warnings, 52 tests), re-ran both threaded tests under TSan (clean),
spot-checked the PPS, backlight, interrupt (GMCH, SDE IBX/CPT, Broadwell groups), DDI/LCPLL/SPLL/WRPLL, register-base and PLL limit
values against the document (all matched), and removed a `-Wmaybe-uninitialized` warning that the TSan build raised in
`choose_primary`. Every checklist item is now done or an open gap with its cause: P2 drives VGA, HDMI/DVI, DisplayPort SST and MST
(the streams of a hub's ports as connectors on Haswell/Broadwell), eDP (CPU port A, DDI A with PSR on Haswell/Broadwell, DP port B/C
of Valleyview/Cherryview), LVDS, the SDVO TMDS (with its hotplug interrupt), RGB and LVDS outputs, DVO, the integrated TV encoder and
the MIPI DSI panel of Valleyview/Cherryview, with the panel brightness, and shows a layout of several monitors at once (one pipe
each); the SDVO TV timings are an open gap. It still has never run on hardware.

A fourth review after pass 22 (2026-12-23) regenerated every companion header from the documents (no drift), spot-checked the
register bases, the SRD block, the MST DPCD addresses and bits, the DSI port registers, the CDCLK minimum of DSI and the
REMOTE_I2C_READ layout, and fixed two defects: (1) the const readers of `IntelDisplayLegacyDisplayDevice` (`connector_info`,
`device_modes`, `mode_available`, `can_set_refresh`, `mode_info`) ran without the device's lock while `refresh_connectors()` and
`service()` rewrite the connectors (and MST detection appends stream connectors), so a reader could see a half-written mode list; they
now take the lock, a stream connector is counted only once it is whole, and `IntelDisplayLegacyDisplayDeviceLayoutTest` runs a writer
thread (layouts, probes) against a reader thread (also built with `-fsanitize=thread`); (2) a LINK_ADDRESS that failed while MST
streams ran marked the lit stream connectors disconnected; they now stay connected (IntelDisplayLegacyDisplayDeviceMstTest).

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

- [x] H1 Gen2 to Gen4 enable/disable, i830 dummy mode (also the fastboot takeover of a firmware pipe and the temporary pipe for CRT
      load detection)
- [x] H2 Valleyview/Cherryview (also the Cherryview pipe B blending, the CL2 override, the watermarks and the takeover)
- [x] H3 Ironlake to Ivy Bridge, underrun masking (also the PCH PLL sharing, the Ivy Bridge FDI bifurcation and the takeover)
- [x] H4 Haswell/Broadwell (also WRPLL sharing, VGA through FDI, the workaround-pipe wait and the takeover)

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
- [x] I10 SDVO command protocol, DTD, pre-enable/enable (12.13)
- [x] I11 SDVO HDMI infoframes, audio, TV outputs (12.13.1, 12.13.2)
- [x] I12 DVO chips: SiI164, CH7xxx, TFP410, IVCH, CH7017, NS2501 (12.13.3)
- [x] I13 TV encoder: modes, pre-enable, load detection (12.13.4)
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
- [x] L2 DSI PLL divider and LFSR table, enable/disable (12.22)
- [x] L3 D-PHY parameters and controller programming (12.22)
- [x] L4 DSI enable/disable sequences, special packets (12.22), the DSI output in the Valleyview/Cherryview mode set and takeover
- [x] L5 VBT MIPI sequence interpreter and fix-up (12.22.1), block 52 configuration
- [x] L6 VBT GPIO element (12.22.2)
- [x] L7 DSI backlights: PMIC, LPSS PWM, DCS (12.22.3)
- [x] L8 Generic packet FIFO (12.22.4)

### M. Haswell/Broadwell extras (12.23 to 12.26)

- [x] M1 PSR (12.23)
- [x] M2 DP MST (12.24): `IntelDisplayLegacyDdiMst` (source side of 12.24 and the sink side of DisplaySkylakeAndLater.md
      12.5.5), up to three streams on DDI B to D, the `IntelDisplayLegacyDdiMstEncoder` for the Haswell/Broadwell mode set
- [x] M3 HD audio: G4x, IBX/CPT/VLV, Haswell/Broadwell, ELD buffer (12.25); the IBX/CPT/VLV hardware ELD buffer is an open gap
- [gap] M4 HDCP (12.26): no public source (document section 19)

### N. Interrupts (section 14)

- [x] N1 Gen2 to G4x handler, `PIPESTAT` acknowledge, hotplug clear loop (14.1)
- [x] N2 Valleyview/Cherryview (14.2)
- [x] N3 Ironlake to Haswell DE/SDE, underrun reporting (14.3)
- [x] N4 Broadwell master/groups (14.4)
- [x] N5 Vblank counter and frame counter readout (14.5)

### O. Power, reset, suspend (section 15)

- [x] O1 Suspend/resume (15.7): `IntelDisplayLegacyEngine::suspend`/`resume`, `IPipeLifecycle` in all four mode-set classes
- [x] O2 GT-reset display re-initialisation on Gen2 to i965GM (14.1) and the function-level reset of 15.6:
      `IntelDisplayLegacyEngine::recover_after_reset`, `IPipeLifecycle::forget_pipes`

### P. Upper interface and registration

- [x] P1 Display engine object for the family units (the interface they drive): `IntelDisplayLegacyEngine` with section 7.1
      steps 3 to 8, the clocks and fuses, the panel register save, the power lifecycle over `IPipeLifecycle`; output enumeration
      from the capabilities, fuses, port straps and VBT child devices (`IntelDisplayLegacyOutputs`, pass 17); the platform's mode-set
      object chosen and owned by `IntelDisplayLegacyPipes` (GMCH, PCH, Valleyview/Cherryview, Haswell/Broadwell) with one
      `PipeTarget` for all four, the plan check without touching hardware, and `switch_off_firmware_pipe` (step 9 for a pipe that is
      not kept) on every mode set; steps 9 to 11 (encoders built from the output list, firmware pipes taken over or switched off,
      interrupts and hotplug, the first watermarks and mode) driven by `IntelDisplayLegacyDisplayDevice::initialize` (pass 18)
- [x] P2 `IGraphicsProcessingUnit` (via `FramebufferGpu`) and `IMonitorSource`. Done (pass 18): `IntelDisplayLegacyDisplayDevice`
      with the family unit's scan-out memory (`IIntelDisplayLegacyHost`), VGA (hotplug force detect where the platform has it, else
      DDC), HDMI/DVI (EDID over GMBUS, the AVI infoframe for an HDMI sink), DisplayPort SST (DPCD and EDID over AUX, the source rate
      limit, the fallback links of 12.7 step 6, IRQ_HPD retrain), eDP on the CPU port A and DDI A (PPS from the VBT and the
      registers, backlight), LVDS (the firmware PPS values, pipe B on GMCH, dual channel); modes from the EDID detailed timings (base
      and CTA blocks), the VBT panel mode and DMT 640x480/800x600/1024x768 for a monitor without EDID, each checked against the
      platform plan; the fastboot takeover; set_mode, set_display_mode, set_refresh, refresh_connectors, hotplug service, suspend,
      resume, reset recovery. Done (pass 19): the panel brightness as an `IBacklight` (`backlight()`): the PWM of 12.17 with the VBT
      minimum as the floor of 0 %, the DPCD backlight of 12.17.1 for an eDP panel whose VBT names the VESA interface or an eDP 1.5
      sink (luminance mode with the EDID's HDR static metadata range, `IntelDisplayLegacyBrightness`), the PWM fallback when the DPCD
      backlight is unusable or fails to enable, the level kept across mode sets, moves to another output, suspend, resume and reset;
      LVDS end to end on GM45 (pipe B, the firmware's PPS delays, the Gen4 PWM); the SDVO TMDS (DVI/HDMI with HDMI encode and the
      AVI infoframe) and RGB outputs on the GMCH and PCH SDVO ports (the chip on the bit-banged control pin at the VBT's or the port's
      address, GET_ATTACHED_DISPLAYS, the EDID through the chip's DDC switch on the VBT's or the guessed bus, modes inside the chip's
      input clock range with the pixel multiplier). Done (pass 20): the DVO connectors on i830 to i865 (the chip of the probe
      table on DPB or SSC, a TMDS chip polled with the monitor's EDID on `GMBUS_PIN_DPC`, an LVDS chip at the firmware's mode or the
      DMT modes, the chip's mode check); the TV connector on i915GM to GM45 (load detection on a free pipe, composite/S-video/component,
      the source sizes that fit the standard with the preferred one inside the default margins, the standard chosen by configuration
      or `set_tv_standard`); the i965GM TV pipe's vblank timestamps from the pixel counter and the software vblank count
      (`DisplayInterrupts::set_scanline_counter`, `scanout_line`); the SDVO LVDS output (the VBT's blocks 22 and 23 mode, else the
      EDID behind the chip; the pipe at the chip's preferred input timing); PSR on the Haswell/Broadwell eDP panel of DDI A (enabled
      after the panel lights, off around every mode set, suspend and reset with the link-training workaround, a forced exit at
      `present()` after drawing). Done (pass 21): the SDVO hotplug interrupt (GET_HOT_PLUG_SUPPORT, SET_ACTIVE_HOT_PLUG for the TMDS
      outputs, the port's SDVO pin of 12.18 enabled, re-detection from `service()`, set again after resume and reset; polled where
      the chip or the platform has none); eDP on Valleyview/Cherryview (12.16: the sequencer of the firmware's pipe, the one it
      bound or pipe A's, delays and port select programmed and kicked before the detection's AUX, the panel always on that
      sequencer's pipe, kicked again after resume and reset while dark, the Valleyview/Cherryview PWM of that pipe). Done (pass 22):
      more than one display at a time (`supports_multiple_displays` with two or more pipes, `apply_layout`: one framebuffer of the
      desktop's size, each pipe's plane offset at its rectangle, fixed-pipe outputs first, the old heads lit again when a layout
      fails, the layout's size in the mode list); DisplayPort MST streams as connectors on DDI B to D of Haswell/Broadwell (the probe
      at detection, one connector per branch output port, EDID over REMOTE_I2C_READ, LINK_ADDRESS again while streams run, each lit
      stream on its own pipe and payload, a short pulse with the link lost relights the port's streams); the DSI connector on
      Valleyview/Cherryview (blocks 52 and 53 of `DisplayDeviceConfig::vbt_image`, the VBT panel mode, the port's pipe, the firmware's
      DSI pipe taken over through the output's disable steps, CDCLK 320000 on Valleyview through `IntelDisplayLegacyEngine::change_cdclk`,
      the backlight of 12.22.3 through the providers of the configuration). [gap] the SDVO TV output (timings: open gap)
- [x] P3 Registration decision: the unit does not register. The wave 2 family units own the PCI function (GT and display); a
      second registration for the same device IDs would compete with them in the registry, and a low-priority fallback adds nothing
      the generic UEFI framebuffer does not already give before a family unit loads. A family unit creates an
      `IntelDisplayLegacyDisplayDevice` with its `IIntelDisplayLegacyHost` and lends it as its `IGraphicsProcessingUnit`. No
      `IntelDisplayLegacyRegistration.cpp`
- [x] P4 Device model of the display engine for end-to-end tests: `tests/FakeIntelDisplayLegacyMachine.hpp` (straps, clocks, power
      well 2, the LPT-H mPHY handshake, TRANSCONF/PCH TRANSCONF state, scan line and frame counter, the FDI receiver lock, DDI buffer
      idle and FDI auto-train, CRT detect, PPS, GMBUS with one monitor per pin, DP sinks on the AUX channels, the scan-out host),
      used by IntelDisplayLegacyDisplayDeviceTest on G45, GM45, Ivy Bridge and Haswell; since pass 19 also the GM45 HPLL VCO byte
      register, I2C device models on a pin's GPIO pair (`attach_i2c`: the pin-level slave of `FakeIntelDisplayLegacyGmbus.hpp` in front
      of `I2cLineBridge`, which turns the bytes of one start-to-stop into one `II2cBus` transfer; reads are answered 128 bytes ahead,
      an assumption stated in the file) carrying the SDVO chip of `FakeIntelDisplayLegacySdvo.hpp`. LVDS runs end to end on GM45. The
      other platforms are covered by the per-sequence rigs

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
| 12.24 DP MST on Haswell/Broadwell: `DP_TP_CTL` MST mode and force ACT, `DP_TP_STATUS` ACT sent and the status fields, `TRANS_DDI_FUNC_CTL` MST mode and `DP_VC_PAYLOAD_ALLOC`, `TRANS_CLK_SEL` per stream, M/N with the slot count as TU; the sink side (`MSTM_CAP`/`MSTM_CTRL`, payload table 0x1C0-0x1C2, 0x2C0 updated and ACT handled), the DP 1.2 sideband (header CRC4, body CRC8, RAD, chunked replies over `DOWN_REP` and ESI0), `LINK_ADDRESS`, `ALLOCATE_PAYLOAD`, PBN and slots | `IntelDisplayLegacyMst.hpp/.cpp`; `DdiDpSettings::mst` and `disable_port` in `IntelDisplayLegacyDdi`; `IModeSetEncoder::dp_mst_slots` | IntelDisplayLegacyMstTest (`tests/FakeIntelDisplayLegacyMstBranch.hpp`: a branch device with its own sideband codec, payload table, ACT and REMOTE_I2C_READ with a monitor EDID per port; `DP_TP_STATUS` ACT model; two streams through the Haswell mode set; truncation and every single-bit flip of the replies, the REMOTE_I2C_READ request fields and reply; LINK_ADDRESS again; the `II2cBus` adapter), IntelDisplayLegacyDisplayDeviceMstTest (the hub behind AUX B of the Haswell machine model: stream connectors, EDIDs over the hub, one stream, two streams in a layout, an unplugged port seen by polling, a short pulse that relights both streams, a refused ALLOCATE_PAYLOAD rolled back, an SST sink on the same port) | complete against the models; never against an MST hub |
| 1.3, 1.5, 8 output enumeration: port straps (`DP_DETECTED`, `SDVO_DETECTED`, HDMI detected, `LVDS_DETECTED`) and the list from capabilities, fuses and VBT children | `IntelDisplayLegacyOutputs.hpp/.cpp` | IntelDisplayLegacyOutputsTest (i830, i965G, GM45, Sandy Bridge, Valleyview, Haswell) | complete; building encoders from it is the rest of P1 |
| 12.8 DDI: level numbering, buffer translations, `PORT_CLK_SEL`, `DP_TP_CTL`, `TRANS_CLK_SEL`, `TRANS_DDI_FUNC_CTL`, `TRANS_MSA_MISC`; DP/eDP pre-enable, enable, disable; HDMI/DVI port enable/disable | `IntelDisplayLegacyDdi.hpp/.cpp` | IntelDisplayLegacyDdiTest (DDI buffer, `DP_TP_STATUS`, `TRANSCONF` models, the same DP sink) | complete; HDMI infoframes are in `IntelDisplayLegacyHdmi`, FDI on port E in `IntelDisplayLegacyFdi`, MST in `IntelDisplayLegacyMst` |
| 12.10 FDI PLLs, Ironlake/Sandy Bridge/Ivy Bridge manual training, normal and disable, Ivy Bridge bifurcation, Haswell/Broadwell auto training on DDI E; PCH transcoder timing copy, M/N, enable/disable (IBX, CPT); Lynx Point transcoder with iCLKIP | `IntelDisplayLegacyFdi.hpp/.cpp` | IntelDisplayLegacyFdiTest (FDI receiver model that locks only on the trained pattern and a good enough vswing code, DDI E and `DP_TP_STATUS` model, PCH `TRANSCONF` model) | complete |
| 12.11 analog VGA: `ADPA` per platform, clock and mode limits, DPMS, PCH/Valleyview hotplug trigger, GMCH force detect, Gen2/Gen3 load detection | `IntelDisplayLegacyCrt.hpp/.cpp` | IntelDisplayLegacyCrtTest (ADPA trigger model, `PORT_HOTPLUG` model, scan-line counter and VGA sense model) | complete |
| 12.12 HDMI/DVI ports (G4x, IBX, CPT, Valleyview, Cherryview) and the infoframe units (G4x shared, IBX/CPT/VLV per transcoder, Haswell/Broadwell per type), GCP | `IntelDisplayLegacyHdmi.hpp/.cpp` | IntelDisplayLegacyHdmiTest (real AVI packet from `AMD/HdmiInfoframe`, DPIO model) | complete |
| 12.14 LVDS: register, channel choice, depth, pre-enable value, enable/disable around the PPS and backlight | `IntelDisplayLegacyLvds.hpp/.cpp` | IntelDisplayLegacyLvdsTest | complete |
| 5.3.1 video overlay (image page, scaling, fixed and computed filters, colour key, gamma, ring commands) | `IntelDisplayLegacyOverlay.hpp/.cpp` | IntelDisplayLegacyOverlayTest (image page in host memory, register model, fake PCI host bridge) | complete except RGB and packed 4:1:1 sources (see "Open gaps"); the ring commands are submitted by the family unit |
| 14.5 frame-counter waits (one or several vblanks); `wait_vblanks` for any GMCH part (frame counter where present, else the `PIPEDSL` scan line leaving and re-entering vblank) | `IntelDisplayLegacyVblank.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest, IntelDisplayLegacySdvoTest (scan-line model) | complete |
| 12.13 SDVO: the command protocol (arguments, opcode, status polling, replies, NAK), DTDs, capabilities, input/output maps and timings, preferred input timing, clock rate multiplier, trained inputs, the DDC proxy bus, HBUF (ELD, AVI), encode, colorimetry, pixel replication, audio state, TV formats and SDTV resolutions; the port register (GMCH, IBX, CPT layouts, the GMCH interference write and the IBX double write and pipe-B workaround); the encoder for TMDS/HDMI, RGB, TV and LVDS outputs | `IntelDisplayLegacySdvo.hpp/.cpp` (tables in `IntelDisplayLegacySdvoTables.hpp`, generated) | IntelDisplayLegacySdvoTest (`tests/FakeIntelDisplayLegacySdvo.hpp`: an SDVO chip on an I2C bus; GMCH mode set on G45, i915G and an i945GM TV output) | complete |
| 12.13.3 DVO: the probe table (bit-banged, `DPLL_DVO_2X_MODE` meanwhile), SiI164, CH7xxx, TFP410, IVCH (16-bit VR registers, register save and reset, panel fitting, panel power polling), CH7017/18/19, NS2501 (three fixed modes); the port register and `DVO_SRCDIM`; the firmware mode readback for the LVDS chips; the encoder | `IntelDisplayLegacyDvo.hpp/.cpp` (tables in `IntelDisplayLegacyDvoTables.hpp`, generated); the IVCH read form and forced bit-banging in `IntelDisplayLegacyGmbus` | IntelDisplayLegacyDvoTest (`tests/FakeIntelDisplayLegacyDvo.hpp`: byte and VR register chips; GMCH mode set on i830), IntelDisplayLegacyGmbusTest (the IVCH read over the GPIO line model) | complete; hotplug polling of the TMDS chips and the monitor DDC on `GMBUS_PIN_DPC` belong to the upper interface (P1 to P4) |
| 15.4 IPS: conditions, Haswell ULT IPS_CTL, Broadwell pcode, the vblanks, the Haswell split-gamma rule | `IntelDisplayLegacyIps.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest (pcode model, IPS_CTL following the request) | complete |
| 15.5 package C8: blockers, parked interrupts (`DisplayInterrupts::park_for_package_c8`), Lynx Point step, LCPLL off and back, reference clock, clock gating, hotplug again | `IntelDisplayLegacyPc8.hpp/.cpp`, `IntelDisplayLegacyInterrupts.hpp/.cpp` | IntelDisplayLegacyPowerFeaturesTest (LCPLL model, SBI model, a pending hotplug, a PLL that never unlocks) | complete; the audio controller and GT low-power states are the family unit's |
| 12.25 HD audio (G4x, IBX/CPT/VLV, Haswell/Broadwell), AUD_CONFIG, hardware ELD buffers | `IntelDisplayLegacyAudio.hpp/.cpp`, `IntelDisplayLegacyAudioTables.hpp` (generated) | IntelDisplayLegacyAudioTest (auto-incrementing ELD data port model) | complete except the IBX/CPT/VLV ELD buffer (see "Open gaps") |
| 8 OpRegion and VBT (format in DisplaySkylakeAndLater.md 8.6 and `.Vbt.md`) | `IntelDisplayLegacyVbt.hpp/.cpp`, `IntelDisplayLegacyVbtTables.hpp` (generated) | IntelDisplayLegacyVbtTest (VBT builder and OpRegion memory in `tests/FakeIntelDisplayLegacyVbt.hpp`; truncation at every length and random bit flips) | complete; the OpRegion mapping comes from the caller (see "Integration requests"); blocks 52 and 53 are read by the DSI files (L5) |
| 7.8 firmware state readout, the fastboot comparison | `IntelDisplayLegacyReadout.hpp/.cpp` | IntelDisplayLegacyReadoutTest (pipes programmed with the unit's own encoders read back on GMCH, PCH, Valleyview, Cherryview and Haswell rigs; random register contents on every platform) | complete; the mode-set takeover is in `IntelDisplayLegacyGmchModeSet::take_over` (H1) |
| 12.3 Ironlake to Ivy Bridge mode set: the plan (TRANSCONF fields, FDI lanes and M/N, PCH PLL, PCH DP M/N, Cougar Point TRANS_DP_CTL, CPU eDP, fitter, plane), enable and disable with the FDI and PCH ordering, Cougar Point PLL sharing, Ivy Bridge FDI B/C lanes, CPU and PCH underrun masking, ILK watermarks, the takeover | `IntelDisplayLegacyPchModeSet.hpp/.cpp`; `PchPllPool::adopt` in `IntelDisplayLegacyPllProgram` | IntelDisplayLegacyPchModeSetTest (FDI receiver lock model, TRANSCONF and PCH_TRANSCONF state models; Ironlake/Ibex Peak, Sandy Bridge and Ivy Bridge/Cougar Point rigs) | complete |
| 12.1 Gen2 to Gen4 mode set: the pipe plan (TRANSCONF, double wide, PLL, G4x DP M/N, fitter, plane, watermarks), enable and disable in the document's order, the i830 dummy pipes, the fastboot takeover, the temporary pipe for CRT load detection, CxSR around watermark changes, underrun masking | `IntelDisplayLegacyModeSet.hpp/.cpp`; the encoder adapters for CRT, LVDS, HDMI and DP in `IntelDisplayLegacyEncoders.hpp/.cpp` | IntelDisplayLegacyModeSetTest (TRANSCONF state, scan line and frame counter models; G45, GM45, i945G, i915G, i85x, i830 rigs; a recording encoder that fails on request) | complete for the CRT, LVDS, HDMI, DP, SDVO, DVO and TV outputs (the TV encoder in `IntelDisplayLegacyTv`) |
| 12.2 Valleyview/Cherryview mode set: the plan (TRANSCONF, DPIO dividers, DPLL/DPLL_MD, DP M/N, fitter, plane, watermark pipe), enable and disable with the PHY steps before and after the PLL, Cherryview pipe B blending and the CL2 override, VLV watermarks with the overflow refusal, the takeover | `IntelDisplayLegacyVlvModeSet.hpp/.cpp`; the PHY steps of the HDMI and DP adapters in `IntelDisplayLegacyEncoders.hpp/.cpp`; the PHY reset on DP post-disable in `IntelDisplayLegacyDpPort` | IntelDisplayLegacyVlvModeSetTest (TRANSCONF state, frame counter, DPLL lock and Punit DDR ACK models; Valleyview and Cherryview rigs; a recording encoder) | complete for HDMI, DP, VGA and DSI (the DSI encoder in `IntelDisplayLegacyDsi`) |
| 12.4 Haswell/Broadwell mode set: the plan (TRANSCONF interlace/YUV/dither, Broadwell PIPE_MISC, TRANS_MULT, CHICKEN_TRANS frame start delay, LCPLL/WRPLL/SPLL, DP and FDI M/N, fitter, WM_LINETIME, plane), enable and disable in the order of 12.4, the two WRPLLs shared by clock, the SPLL for VGA, the Haswell workaround-pipe wait, ILK watermarks, the takeover | `IntelDisplayLegacyHswModeSet.hpp/.cpp`; the DDI DP, DDI HDMI and Lynx Point VGA adapters in `IntelDisplayLegacyEncoders.hpp/.cpp` | IntelDisplayLegacyHswModeSetTest (TRANSCONF/PCH_TRANSCONF state, DDI buffer idle, FDI auto-train and frame counter models; Haswell and Broadwell rigs; a DP sink) | complete; MST through `IntelDisplayLegacyDdiMstEncoder` |
| 12.13.4 TV encoder: the 15 TV standards (the Gen3 refusal of 1080p@50/60), the 1 Hz refresh rule, the native pipe timing, margins and the vertical filter bypass (margin split, the interlaced half-clock pipe), the scaling to the source, the PLL at the TV clock; every pre-enable value (TV_CTL with the saved bits, timing, subcarrier, colour, knobs, levels, filter control, window, the 206 filter dwords); presence (fuses, VBT, the DAC bit); enable after a vblank, disable; load detection with the TV hotplug pin out of the way; the encoder in the GMCH mode set and a temporary detection pipe | `IntelDisplayLegacyTv.hpp/.cpp` (tables in `IntelDisplayLegacyTvTables.hpp`, generated); `GmchPipeRequest::port_clock_khz` and `IntelDisplayLegacyGmchModeSet::encoder()` in `IntelDisplayLegacyModeSet` | IntelDisplayLegacyTvTest (values worked out by hand for NTSC-M on i915GM, 720p component and PAL-N on GM45; a TV DAC sense model; GMCH mode set on i945GM and GM45 with the readout) | complete |
| 12.23 PSR (Haswell/Broadwell): the sink read (version, setup time, sync latency), the availability rules, SRD_CTL (idle frames, maximum sleep, link entry time, link standby, TP times with workaround 0479, TPS3, CRC), SRD_DEBUG, DP_PSR_EN_CFG, the exit AUX message and control fields, EDP_PSR_IMR, the VSC DIP, the chicken bits, forced exit, deactivate/activate with the idle wait, disable, the link-training maximum-sleep workaround, the PSR interrupt, state and residency; the VBT PSR block | `IntelDisplayLegacyPsr.hpp/.cpp`; `VbtPsr` in `IntelDisplayLegacyVbt` | IntelDisplayLegacyPsrTest (a DP sink behind AUX A, Haswell and Broadwell register models, the VBT builder with truncations) | complete; FBC host/render tracking before the enable is the family unit's (12.20) |
| 12.22 MIPI DSI (Valleyview/Cherryview): the link clock (dual link halves, front/back overlap, burst ratio), the DSI PLL search, LFSR codes (generated), control and divider values, enable/disable over CCK and the readback; the D-PHY counts and every controller register of the prepare step; the plan (port to pipe, the pipe mode at the PLL's clock, 6 or 8 bpc); the enable and disable steps (power cycle wait, PLL, DPO gate, FLISDSI compensation, ULPS and the PHY latch, TURN_ON/SHUTDOWN, port enable with dual-link and dithering bits, AFE latch wait, panel power off); block 52 read into a configuration | `IntelDisplayLegacyDsi.hpp/.cpp`, `IntelDisplayLegacyDsiPll.hpp/.cpp`, `IntelDisplayLegacyDsiTables.hpp` (generated by `generate_registers.py`); `PllOutput::Dsi` in `IntelDisplayLegacyVlvModeSet` | IntelDisplayLegacyDsiTest (`tests/FakeIntelDisplayLegacyDsi.hpp`: a DSI controller with the generic FIFO, special packets, the CCK PLL lock and a panel that answers DCS reads; values worked out by hand; the mode set and takeover with the real encoder), IntelDisplayLegacyVlvModeSetTest | complete; the SPI element and command-mode frame transfer are open gaps |
| 12.22.1 to 12.22.4 VBT MIPI sequences (versions 1 to 3, panel entries, fix-up, every element), the GPIO element (Valleyview north core, the four Cherryview communities, locked and Hi-Z pads), the PMIC and I2C elements, the board GPIOs around power and backlight, the generic packet FIFO (long/short packets, reads, empty waits, special packets), the backlights (Crystal Cove PMIC PWM, LPSS PWM, DCS with CABC and 8/16-bit precision) | `IntelDisplayLegacyDsiSequence.hpp/.cpp`, `IntelDisplayLegacyDsiFifo.hpp/.cpp`, `IntelDisplayLegacyDsiBacklight.hpp/.cpp` | IntelDisplayLegacyDsiSequenceTest (VBT builder for blocks 52 and 43, hand-built block 53 in all versions, truncation at every length and random bit flips run through the runner, GPIO community memory, PMIC and I2C fakes), IntelDisplayLegacyDsiBacklightTest (PMIC and LPSS PWM fakes, the DSI controller for DCS) | complete; the I2C controller, PMIC, GPIO community mappings and the LPSS PWM register come from providers of the family unit (see "Integration requests") |
| 7.1 steps 9 to 11, the platform mode set chosen and owned, the firmware pipes switched off | `IntelDisplayLegacyPipes.hpp/.cpp`; `switch_off_firmware_pipe` in the four mode sets | IntelDisplayLegacyDisplayDeviceTest | complete |
| P2 upper interface: `IGraphicsProcessingUnit` and `IMonitorSource` for VGA, HDMI/DVI, DP SST, eDP (with PSR; Valleyview/Cherryview with the 12.16 sequencer binding), LVDS, SDVO TMDS (hotplug interrupt)/RGB/LVDS, DVO, TV; the panel brightness (`IBacklight`) | `IntelDisplayLegacyDisplayDevice.hpp/.cpp`; the SDVO hotplug commands in `IntelDisplayLegacySdvo`; `IntelDisplayLegacyEngine::change_cdclk` | IntelDisplayLegacyDisplayDeviceLayoutTest (G45 HDMI and VGA side by side: plane offsets, the shared stride, pipe B's ADPA select, the layout's mode, suspend/resume, every refusal without a register write, a stacked layout, back to one; Haswell DP-1 and DP-2 with DSPOFFSET; a second sink that never trains rolled back to the first alone), IntelDisplayLegacyDisplayDeviceMstTest (above), IntelDisplayLegacyDisplayDeviceDsiTest (Valleyview DSI panel on port A from blocks 52 and 53: the DCS of the sequences, the DSI PLL and no DPLL, CDCLK raised to 320000, the Crystal Cove PMIC backlight, suspend/resume, beside HDMI B in a layout, moved to HDMI and back with a level set while dark; the firmware's lit panel taken over; no block 52, block 53 that does not parse, a DSI PLL that never locks), IntelDisplayLegacyEngineTest (`change_cdclk` on Valleyview and where it cannot change), IntelDisplayLegacyDisplayDeviceVlvTest (Valleyview eDP on port C: sequencer A programmed and kicked before the AUX, the panel lit with the PWM of pipe A, resume lit and dark with the kick again, a move to HDMI B and back; the firmware's binding of sequencer B and a port the firmware left on pipe B, both on pipe B; a kick whose PLL never locks), IntelDisplayLegacySdvoTest (the four hotplug commands, the event source reply with every truncation and bit flip), IntelDisplayLegacyDisplayDeviceTest (G45 SDVO hotplug: the TMDS output set active, the pin enabled, unplug and replug through the interrupt and `service()`, set again after resume; a chip without the commands and i945G polled), IntelDisplayLegacyDisplayDeviceOutputsTest (i830 SiI164 TMDS with EDIDs on pins 4 and 2, polling and a failing chip; i85x CH7017 LVDS with the firmware's mode taken over; no DVO chip; TV on GM45, i965GM and i945GM: composite, S-video on pipe B while VGA uses A, component 720p, PAL, refused standards, the i965GM scan-line mark, a fused-off encoder; PSR on a Haswell eDP panel with forced exits, a move to DP and back, suspend and resume, a sink without PSR; i945GM SDVO LVDS at the VBT's mode, a chip that changes the size, a panel without a mode), IntelDisplayLegacyDisplayDeviceTest (`tests/FakeIntelDisplayLegacyMachine.hpp`: G45 VGA and HDMI with the mode list, moving the picture, unplugging, suspend/resume, fastboot takeover and a firmware pipe switched off; Ivy Bridge eDP on CPU port A and HDMI B through FDI with the PWM brightness (VBT minimum, clamping, suspend/resume, a level set while dark); an eDP panel with the VESA DPCD backlight (bit count for the VBT frequency, 16-bit levels, an AUX NACK refused, off and on with the panel) and one without a usable VESA interface (PWM fallback); GM45 LVDS end to end with the Gen4 PWM; G45 SDVO with an HDMI monitor (HDMI encode, AVI infoframe), an analog monitor on the RGB output (2x clock, polled away and back) and a dead chip; Haswell DP on DDI B; no configuration, no PCH, a dead raw clock, no monitor, no scan-out, a too small or misaligned buffer, a DP sink that never trains) | complete against the models (the SDVO TV output: open gap) |
| 12.17, 12.17.1 brightness mapping: the PWM range with the VBT minimum, percent to level and back, the CTA-861 luminance codes, the HDR static metadata block of the EDID | `IntelDisplayLegacyBrightness.hpp/.cpp` | IntelDisplayLegacyBrightnessTest (values worked out by hand; every truncation and every single-bit flip of the CTA extension) | complete |
| 7.1 bring-up steps 3 to 8, 14.1 GT reset, 15.6 function-level reset, 15.7 suspend/resume | `IntelDisplayLegacyEngine.hpp/.cpp`; `IPipeLifecycle` and `KeptPipes` in `IntelDisplayLegacyModeSet.hpp`, implemented by the GMCH, PCH, Valleyview/Cherryview and Haswell/Broadwell mode sets | IntelDisplayLegacyEngineTest (bring-up on Ivy Bridge, G45, i945G, Haswell ULT, Valleyview with every failure: frozen power well, dead raw clock, no bus, no sideband, a stuck Punit well, Cherryview without the PHY copy; a real i965G GMCH mode set with two pipes through suspend, a register reset and resume; a GT reset on i965G and G45; the state rules and a failing bring-up on resume and after a reset with a recording mode set; a dead device), the lifecycle cases in IntelDisplayLegacyModeSetTest (i830 dummy pipes), IntelDisplayLegacyPchModeSetTest (shared PCH PLL), IntelDisplayLegacyVlvModeSetTest (real HDMI encoder, PHY lanes), IntelDisplayLegacyHswModeSetTest (shared WRPLL, SPLL) | complete; power wells are not switched off before S3 (see pass 16) |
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
| DSI SPI VBT element, DSI command-mode frame transfer (12.22.1, 12.22.4) | No public source (document section 19). The runner skips SPI elements by their size; a command-mode panel gets its sequences, tear-on and display-on, but no frame is pushed through `MIPI_DATA_ADDRESS`/`MIPI_COMMAND_ADDRESS`. |
| Timing register widths on Gen3, Valleyview/Cherryview and Haswell (5.1) | Not documented; the unit keeps every value inside the mode limits of section 5.1 and writes 16-bit halves as the document says. Needs a hardware readback test. |
| BGRA555 primary format (5.2) | The document says not to use it (section 19); the unit does not offer it. |
| Every sequence | Validated against register models written from the same document, never against silicon. |
| `CHICKEN_PIPESL_1` address (7.2) | The document names the register (bits `HSW_FBCQ_DIS`, `*_UNMASK_VBL_TO_REGS_IN_SRD`) but gives no address. 0x420B0 + 4 * pipe was taken from the reference driver's register header (see the table below); needs confirming in a later revision of the document or on hardware. |
| Punit status timing (7.7) | The document gives only the 100 ms budget; the models let the status follow the request at once. |
| `PREC_PAL_GC_MAX` on Ivy Bridge to Broadwell (5.6) | The document names the register but not its format; the unit leaves it at its reset value, so the split/precision palette's top segment ends at the last table entry. |
| `HSW_FRAME_START_DELAY` field (12.4) | The document names the `CHICKEN_TRANS` field but not its bits; the reference driver's register header has it in bits 28:27 (value = delay - 1), the same place as the `TRANSCONF` frame start delay. Needs confirming in a later revision of the document or on hardware. |
| Ironlake to Broadwell 5/6 data partition (12.19) | The document gives the primary 5/6 of the FIFO; the reference driver gives the sprite 5/6. The unit follows the document; a hardware check (underruns with a sprite on one pipe) is needed to settle it. |
| Gen2/Gen3 panel fitter aspect modes (5.5) | Before Gen4 the fitter has no pillarbox/letterbox modes; aspect fitting needs adjusted pipe timings (border) that come with the mode-set sequence (H-series). `FitMode::Aspect` is refused there with `ModeUnsupported`. |
| Gen2 plane C (5.2) | The document lists a third plane on some Gen2 parts but no address or pipe assignment; the unit offers planes A and B. |
| Overlay RGB sources and packed YUV 4:1:1 (5.3.1) | `OCMD` has the codes, but no driver for these parts programs them (Linux rejects RGB as "not implemented" and leaves the packed 4:1:1 pixel size undecided; xf86-video-intel uses RGB only on i810, which is out of scope), so the fetch width, `SWIDTHSW` and CSC-bypass rules for them are unknown. The unit offers packed 4:2:2 and the four planar formats; RGB video goes through the primary plane or a sprite. Needs a hardware test to settle. |
| Intel proprietary DPCD backlight interface (12.17.1, VBT type 2) | The document names it (eDP 1.4b and older, Intel OUI) but gives none of its registers. `try_vesa_backlight` does not pick type 2 panels (unless eDP 1.5 or a quirk), so they use the GPU PWM of 12.17, which these panels also accept. |
| Shared `DpLinkTrainer` versus the Intel sources (12.7) | The trainer is shared with the AMD units (`AMD/DpLinkTrain`, not this unit's to change). It sets `MAX_SWING_REACHED`/`MAX_PRE_EMPHASIS_REACHED` only at level 3, has no source maximum (G4x, CPU port A: 2/2; DDI: swing 2), writes `TRAINING_PATTERN_SET` 1/2/3 without the 0x20 scrambling-disable bit, gives up after 5 unchanged voltage requests (the document: 5 at the same level, 10 or 80 overall) and has no 0x21 pattern form. The ports clamp the requested drive to their limits in `set_drive`, so a sink that asks for more than the source can drive sees the clamped level and training ends with a clock recovery failure after five repeats instead of a "max reached" pass; most sinks do not depend on this. See "Integration requests". |
| IBX before the B stepping (7.4) | The document says that stepping ignores `PCH_DREF_CONTROL` but gives no way to detect it; the unit writes the register anyway, which such a part ignores. |
| ELD hardware buffer on Ibex Peak, Cougar/Panther Point and Valleyview/Cherryview (12.25) | No source describes the write procedure for these parts (document section 19). The unit sets AUD_CFG and clears the port's ELD-valid bit; the ELD goes to the HD-audio driver directly (as Linux does), which sets ELD valid through its codec verbs. |
| `TV_VBURST_END_Fn` field width (12.13.4) | The companion table gives an 8-bit mask, but the PAL, PAL-N and 576-line values (285, 286) need 9 bits; the unit writes them whole as the register formula of step 2 does. Needs a readback on an i915GM to GM45 part. |
| PSR VSC SDP contents (12.23) | The document says the eDP transcoder's VSC DIP is written for PSR but not with what; the unit sends the DisplayPort standard's PSR1 VSC header with zero data bytes. Needs a PSR panel on Haswell/Broadwell. |
| Valleyview SoC PWM pin mux for the LPSS backlight (12.22.3) | The reference switches the `pwm0` pad group of the south-core community to its PWM function before an LPSS PWM backlight is used; the document does not describe it. The unit drives the LPSS PWM register through the provider and expects the pin mux to be set (by the firmware, or by the provider that maps the PWM). Needs a Valleyview tablet with an LPSS backlight. |
| DSI on hardware (12.22) | The DSI controller, FLISDSI and CCK models are written from the same document; no DSI panel has been driven. The D-PHY counts follow the document's formulas, including the term that mixes `ths_trail` in nanoseconds into a UI sum, as the document writes it. |
| DP 1.2 sideband message format (12.24) | The document (and DisplaySkylakeAndLater.md 12.5.5) names `ALLOCATE_PAYLOAD` and the DPCD registers but not the sideband header, CRCs or message bodies. They were written from the DisplayPort 1.2 standard's message layout (header LCT/LCR/RAD/broadcast/path/length, SOMT/EOMT/sequence, CRC4 polynomial 0x13 over the header nibbles, CRC8 polynomial 0x1D5 (x^8 + x^7 + x^6 + x^4 + x^2 + 1) over each chunk's body, `LINK_ADDRESS` 0x01, `ALLOCATE_PAYLOAD` 0x11 and, since pass 22, `REMOTE_I2C_READ` 0x22 bodies and replies: port and write count
in the second byte, per write the 7-bit address, length, bytes and a no-stop/delay byte, then the read address and length; the reply's
port, count and bytes). The branch model in the test has its own codec written separately, but both come from the same reading; needs an MST hub. Only the first branch (LCT 1) is addressed: a stream behind a second branch device is not offered. |
| MST timeouts (12.24) | The document gives no times. The unit waits 1 ms for ACT sent (then forces ACT once), 3 s for the sink's table-updated and ACT-handled bits, 4 s for a sideband reply, polling every 1 ms. Needs an MST hub. |
| SDVO TV outputs (12.13.2) | The document gives the TV format and SDTV resolution commands but not the output timings (DTDs) to send for each format and resolution, nor how to choose the pipe mode from them; the unit reports an SDVO chip's TV output as not connected. Needs an SDVO TV chip or a document revision with the timings. |
| 16-bit FBC formats on Ironlake to Broadwell (12.20) | The document says "RGB565 and XRGB1555 also on Gen3/4"; the reference driver allows 16 bpp on every part except Gen2 and G4x (with at least the 2x limit). The unit follows the reference driver and refuses both 16-bit formats on G4x, which offers only the 1x limit. |

## Facts settled from the reference driver

The document leaves these open or ambiguous; each was settled from the Linux i915 sources (read only, no code taken) and is noted in a
comment where it is used.

Pass 21 (SDVO hotplug):

| Topic | Fact |
|---|---|
| SDVO hotplug commands | GET_HOT_PLUG_SUPPORT and GET_ACTIVE_HOT_PLUG reply, SET_ACTIVE_HOT_PLUG takes, two bytes of SDVO_OUTPUT_* flags (the document gives only the opcodes). |
| Which SDVO outputs signal hotplug | Only TMDS outputs are set active; RGB, LVDS and TV outputs are polled. |
| i945G/GM | The SDVO hotplug pin is not used (an erratum: noise from the VGA output raises false events); the chips are not asked. |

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

Pass 19 (display device):

| Fact | Settlement |
|---|---|
| SDVO control bus (12.13) | The reference driver bit-bangs the SDVO control pin (`intel_sdvo_select_i2c_bus` forces bit-banging: its GMBUS transfers to SDVO chips failed); the unit does the same. It also keeps the protocol's separate `[register, value]` writes from being merged into a GMBUS index cycle (12.15 step 2). The control pin is the VBT's `i2c_pin` when it names a pin the platform has, else pin 5. |
| SDVO DDC bus (12.13) | With a VBT SDVO mapping: `1 << (ddc_pin >> 4)` (DDC1 to DDC3); without one: one bit per output the chip has, `1 << min(outputs, 3)` (`intel_sdvo_select_ddc_bus`, `intel_sdvo_guess_ddc_bus`). |
| SDVO detection (12.13) | `GET_ATTACHED_DISPLAYS` masked with the chip's output flags; a TMDS output counts as connected only with an EDID (`intel_sdvo_detect`). |
| eDP luminance range (12.17.1 step 2) | The EDID's luminance data are the HDR static metadata block (CTA-861 extended tag 6): maximum `50 * 2^(CV/32)` nits, minimum `max * (CV/255)^2 / 100` (`drm_calculate_luminance_range`, CTA-861-G 7.5.13). A maximum code of 0 is taken as no range (the unit's choice). |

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

### Decisions taken in pass 11 (GMCH mode set)

| Question the document leaves open | Decision |
|---|---|
| i830 panel fitter | The i830 pipes never stop, so its fitter is written with the pipe running (the only fitter write that does not wait for a stopped pipe). |
| Outputs the firmware left on (takeover with a mismatch) | Each output the firmware lit is switched off by its enable bit before the pipe goes off: the DAC through the CRT DPMS off value, LVDS through the panel power sequencer then `LVDS_PORT_EN`, SDVO/HDMI by clearing the port enable (written twice, the SDVO erratum), DP by `DP_PORT_EN`, DVO and the TV encoder by their enable bits. The plane goes off first, the PLL last (on i830 the pipe returns to the dummy mode). |
| CxSR and watermark writes | CxSR is turned off before any FIFO or watermark write; if it was on, one vblank of a running pipe passes before the write. It is turned on again only when the new plan allows it (one active pipe and values that fit). |
| Underruns during a GMCH mode set | Underrun reporting of the pipe is off from the first write until the encoder's enable returned, then on again (section 16 masking applied to GMCH as well). |
| Bit 30 of TRANSCONF | Bit 30 is `DOUBLE_WIDE` on Gen2 and Gen3, so the transcoder stop clears it there; on Gen4 it is the read-only state bit and is written back unchanged. |
| DisplayPort on GMCH | G4x ports B to D only: 1, 2 or 4 lanes at 162000 or 270000 kHz, the fixed DP dividers, the M/N in `PIPE_DATA_M_G4X` and friends before the timings. |
| A pipe without a palette given | The mode set loads a linear ramp, so a stale palette never shows. |
| A transcoder that does not stop | `Timeout` after 100 ms (state bit on Gen4, 5 ms scan-line samples on Gen2/Gen3); the fitter, the encoder's post-disable and the PLL are still switched off, and the pipe is free. |

### Decisions taken in pass 11 (PCH mode set)

| Question the document leaves open | Decision |
|---|---|
| Which PCH transcoder a pipe feeds | The transcoder of the same index (Ibex Peak and Cougar Point have no transcoder routing; Ibex Peak has no transcoder C, so pipe C cannot drive a PCH output there). |
| A PCH PLL for the pipe | Checked against a copy of the pool before the first write, so a refusal (`WrongState`) leaves the hardware untouched; reserved for real in step 6. A PLL shared with another transcoder is programmed only by its first user and stopped only with its last (Cougar Point). |
| FDI link clock on Ironlake | Taken from `FDI_PLL_BIOS_0` by `IntelDisplayLegacyPchModeSet::fdi_link_khz()`; a plan for Ironlake without it is refused (`FdiLanes`), since the lane count depends on it. |
| Ivy Bridge FDI B/C bifurcation | Updated before pipe B or C is touched, with the lanes the other pipe uses now; `ivb_update_fdi_bifurcation` refuses a change while either receiver runs (`WrongState`). |
| Underrun masking on PCH platforms | CPU and PCH underrun reporting of the pipe/transcoder are off from the first write; switched on again after the encoder's enable, the Cougar Point scan-line wait and, with a PCH output, two vblanks. After a failure or a disable they stay off. |
| A firmware pipe that does not match (takeover) | The plane, then the ports the readout found by their enable bits (DAC through DPMS off, LVDS through the sequencer, HDMI/SDVO, DP), the CPU transcoder, the fitter, FDI, the PCH transcoder, `TRANS_DP_CTL`, the PLL selection, the FDI PLLs, then the PCH PLL unless another transcoder's `PCH_DPLL_SEL` still names it, and the eDP PLL. |
| Palette when none is given | A linear ramp of the mode's size (1024 entries for the precision and split palettes). |

### Decisions taken in pass 12 (Valleyview/Cherryview and Haswell/Broadwell mode sets, readout clocks)

| Question the document leaves open | Decision |
|---|---|
| M/N registers on Valleyview/Cherryview (12.2 says `PIPE_DATA_M_G4X`) | The transcoder's `PIPE_DATA_M1`/`N1`/`LINK_M1`/`N1` (0x60030 + 0x1000 * pipe), which the readout of 7.8 and the reference driver use on these parts; `PIPE_DATA_M_G4X` is the G4x location. |
| DP port enable on Valleyview/Cherryview (12.2 step 4 before the transcoder, 12.6 after it) | DP follows 12.6: the PHY lane programming in pre-enable, the port enable and link training after `TRANSCONF_ENABLE` (training needs the pipe running). HDMI follows 12.2: the port is enabled in pre-enable. |
| Valleyview DP post-disable | `IntelDisplayLegacyDpPort::post_disable` also resets the PHY lanes (`vlv_phy_post_disable`, 12.21 "On disable"). |
| Valleyview panel power sequencer binding | The caller binds the PPS to the pipe (`vlv_pps_kick`) before the mode set; the mode set does not move it. |
| Valleyview/Cherryview watermarks that do not fit | Checked before the first register write: `InvalidArgument` with the hardware untouched. |
| The eDP transcoder's input on Haswell/Broadwell (on versus on/off for pipe A) | The caller's `DdiDpSettings::edp_pipe_a_onoff`; the document gives no rule. |
| Broadwell `PIPE_MISC` at 12 bpc | The 8 bpc code (the field has no 12 bpc value); dithering only below 30 bpp. |
| HDMI deep colour on a DDI port | The WRPLL runs at 1.5 times the pixel clock at 12 bpc; the readout divides by 1.5 again. |
| WRPLL choice | A WRPLL already running the same dividers is shared; otherwise the first free one; none free: `WrongState` before any write. It goes off with its last user. One VGA output (the SPLL) at a time. |
| FDI on Haswell/Broadwell | 2.7 Gbit/s from the SPLL, at most two lanes (the Lynx Point receiver), CPU transcoder A only. |
| A pipe adopted from the firmware (Haswell/Broadwell) | Its encoder object never ran its steps, so `disable_pipe` switches it off from its registers like a mismatching firmware pipe (plane, transcoder, DDI function, fitter, buffer, port and transcoder clocks, the VGA path, the PLL with its last user). An eDP panel's power and backlight stay with the caller's PPS and backlight objects. |
| DDI LCPLL tap in the readout | The taps are the DDI bit clock at half the link bit rate: 810 MHz is a 1.62 Gbit/s link (162000 kHz), 1350 MHz 2.7 Gbit/s, 2700 MHz 5.4 Gbit/s, matching `ddi_dp_port_clock`. Pass 10 had them halved (fixed, with the SPLL FDI clock). |
| Pixel clock of a PCH DisplayPort port in the readout (Ironlake to Ivy Bridge) | From the PCH transcoder's link M/N (`PCH_TRANS_LINK_M1`/`N1`) against the PCH PLL's link rate; the CPU M/N there are the FDI link's. Haswell/Broadwell VGA from the FDI M/N against the SPLL's FDI clock. The HDMI pixel multiplier of a DDI transcoder from `TRANS_MULT`. |

### Decisions taken in pass 13 (SDVO, DVO)

| Question the document leaves open | Decision |
|---|---|
| Status read after `SET_CONTROL_BUS_SWITCH` | Not read: the command is sent without its status poll and the DDC transfer follows at once, because any other transfer on the bus ends the switch (the test shows a status read losing the monitor). |
| `GET_TRAINED_INPUTS` result | Only an explicit "input 0 not trained" reply fails the enable (`LinkFailed`, port off again); a chip that does not support the query is trusted. |
| Colorimetry when the capability query is unsupported | RGB 0-255 (full range), and limited range only when the chip lists RGB 16-235. |
| `SET_ENCODE` refused on a DVI output | Tolerated (`NotSupported` from a chip without HDMI is the DVI default). |
| TV and LVDS SDVO pipe timing | From `CREATE_PREFERRED_INPUT_TIMING` / `GET_PREFERRED_INPUT_TIMING` in `compute()`, before the plan, so the PLL runs the chip's input timing. |
| HBUF size reply | Bytes = info + 1, and 0 for info 0. |
| Port bits on PCH platforms | Ibex Peak and Cougar Point have no stall or border bit; the GMCH preserve masks apply only to the GMCH layout. |
| DVO probe rows and ports | Every row is probed on all four platforms (i830, i845G, i85x, i865G), whatever port the capability table lists, as the document's table has no per-platform column; `dvo_port_present` is true for ports A to C there. |
| IVCH mode larger than the panel | Allowed (the 2.14 ratio scales down) until the ratio no longer fits 16 bits (more than four times the panel): `InvalidArgument`. |
| NS2501 mode match | Size exact and the clock within 0.5 % (a mode read back from the PLL is rounded); other modes are refused by `mode_valid` and by `mode_set` (`InvalidArgument`) instead of being ignored; power on before a mode set is `WrongState`. |
| CH7xxx detect when the chip stops answering halfway | `LinkFailed`; the PM restore write is still attempted. |
| DVO enable when the chip's power-on fails | The port's enable bit is cleared again (posting read) and the chip's status returned; disable clears the bit even when the chip's power-off fails. |
| IVCH read on the wire | `IntelDisplayLegacyGmbus::read_after_register`: start, address with the read bit, the register byte from the host, the data bytes, stop, with no start in between (the document's "zero-length read message then no-start messages"), always bit-banged. |

Fact settled from the reference driver in pass 13: the SDVO colorimetry codes (`SET_COLORIMETRY` argument and the capability bits)
are RGB 0-255 = bit 0 (value 1) and RGB 16-235 = bit 1 (value 2) (`intel_sdvo_regs.h`); the document names the colorimetry command but
not the values.

### Decisions taken in pass 14 (TV encoder, PSR)

| Question the document leaves open | Decision |
|---|---|
| The PLL of a TV pipe | `GmchPipeRequest::port_clock_khz`: the PLL searches the TV mode's clock (108 or 148.5 MHz, step 5) while the pipe timing keeps its own (scaled) clock; the readout compares the PLL's clock as for every other output. |
| Scaling formula (12.13.4 step 4) | The syncs are measured from the active end plus the right (bottom) margin, stretched by `new_total / total`, then placed after the new active size; every product in 64 bits, integer division (rounding down) as the document's formulas. A result above the 16-bit timing fields is refused (`BadSize`). |
| A component-only TV mode on a composite or S-video connector | Refused (`ConnectorMismatch`): those modes have no composite levels or colour table. |
| Margins that leave no picture, or do not fit `TV_WIN_POS` | Refused (`BadMargins`, or an empty `tv_registers`). |
| Subcarrier DDA enables | Each DDA is enabled when its increment is non-zero, as the document says (step 3); the component modes, whose increments are all 0, run with every DDA off. |
| `TV_VBURST_END_Fn` width | The 625-line modes need 285 and 286, which do not fit the 8-bit mask of `DisplayLegacy.Tv.md` table 4; the step 2 formula writes the value whole (bit 8 set), so the field is taken to run up to bit 15. Listed under "Open gaps". |
| "No integrated TV child device" | `vbt_tv_present`: `int_tv_support`, and when the VBT lists children, one of type `DEVICE_TYPE_INT_TV`, `DEVICE_TYPE_TV` or `DEVICE_TYPE_TV_SVIDEO_COMPOSITE`; with no child list the encoder is probed. |
| TV hotplug during load detection | The TV hotplug pin is taken out of `DisplayInterrupts::set_hotplug_pins` for the detection and put back (the GMCH TV hotplug is reported through `PORT_HOTPLUG_STAT`). |
| i965GM vblank timestamps with the TV | `tv_needs_scanline_counter()` tells the upper interface to use `DisplayInterrupts::scanline` there; the unit's own vblank waits already use the scan line on parts without `PIPE_FRMCOUNT_G4X`. |
| PSR setup time in lines | Rounded up: `setup_us * clock_khz / (1000 * htotal)`; it must not exceed `vtotal - vdisplay - 1`. |
| PSR with audio on the eDP transcoder | Refused (`Audio`), following the Broadwell PRM fact the document lists, although the reference driver does not check it. |
| PSR error interrupt | `take_interrupts` acknowledges `EDP_PSR_IIR` and, on an error, clears the `SRD_CTL` enable without waiting (it may run from interrupt work); `activate` turns it on again. |
| Single frame update | Not used (as the reference driver on these parts); its masks are therefore never needed. |

Facts taken from the DisplayPort standard in pass 14 (the document does not list them): the PSR setup time codes of DPCD 0x071 bits
3:1 (330 us down to 0 us in 55 us steps, code 7 reserved), and the VSC SDP header the eDP transcoder sends for PSR1 (HB0 0, HB1 7,
HB2 2, HB3 8, data bytes zero), packed little-endian into `HSW_TVIDEO_DIP_VSC_DATA` as the other Haswell DIP buffers.

### Decisions taken in pass 15 (MIPI DSI)

| Topic | Decision |
|---|---|
| Structure | `IntelDisplayLegacyDsi` is an `IModeSetEncoder` with `pll_output() == PllOutput::Dsi`. The Valleyview/Cherryview mode set plans no DPLL for it (pixel multiplier 1, port clock = the mode clock), skips `pll_enable`/`pll_disable`, and loads the palette without the DPLL check (`load_gamma(..., dsi = true)`). All DSI steps 1 to 8 of the enable run in the encoder's `pre_enable` (before the transcoder, as the document's order requires); `enable()` does nothing. The disable is split: backlight, BacklightOff sequence and SHUTDOWN in `disable()` (before the transcoder stops), the rest in `post_disable()`. The request's mode is `plan_dsi`'s `pipe_mode` (the panel mode at the PLL's pipe clock). |
| Takeover | The readout of 7.8 sees neither the DSI ports nor the DSI PLL, so a DSI pipe is never adopted: when a port of the encoder is device-ready the encoder's `disable`/`post_disable` run around the readout-driven switch-off, then the pipe is enabled from the plan (`take_over` reports `kMismatchOutputs`). The panel is power-cycled once at load. |
| Failure handling | Only a PLL that does not lock and a failed FLISDSI/device-ready step are fatal (the PLL, DPO gate and panel power are undone). A failing VBT sequence, special packet or backlight call does not stop the enable (the reference logs and goes on); `DsiSequenceRunner::run` returns the first failure of a sequence and still runs the rest of it. |
| LFSR table | The 39 codes of step 5 are generated from the document's table (`generate_dsi()` in `generate_registers.py`, `IntelDisplayLegacyDsiTables.hpp`); the generator checks that every M from 62 to 100 has exactly one distinct 9-bit code, so the readback (`decode_dsi_pll`) is exact. |
| `MIPI_INIT_COUNT` | Written twice as step 7 says: first `txclkesc(100)` at the escape divider 1 of step 1 (2000), then the VBT master init timer, which wins. |
| Port to pipe | Single link: port A on pipe A, port C on pipe B; dual link on either pipe (`plan_dsi` refuses other pairs with `BadPipe`). |
| Pipe depth | 8 bpc for RGB888, 6 bpc for the RGB565/666 formats (dithering on in `MIPI_PORT_CTRL`). |
| Sequences | Read packet types in a send element are not executed (counted as skipped). Version 3 SPI and unknown elements are skipped by their size; a known v3 element whose size differs from its opcode's stops the sequence (`InvalidArgument`). A v1/v2 unknown opcode makes the block malformed at parse time. The block is walked once at parse time, so the runner never reads outside a sequence. |
| PMIC element | Refused (`InvalidArgument`) when the I2C address is not the PMIC's own (Crystal Cove 0x6E, AXP288 0x34, Dollar Cove TI 0x5E; Whiskey Cove takes the address as the high register byte) or the mask has bits above 7. The AXP288 access holds the P-unit semaphore through `IDsiPmic::acquire_punit_bus`. |
| Board GPIOs | `pwm_blc` 0 (PMIC): the panel enable is Crystal Cove register 0x52 bit 0; other PMICs have none. `pwm_blc` 1 on Valleyview: north-core pin 11 (panel) and pin 10 (backlight); Cherryview SoC boards: none. |
| DSI backlight choice | By the VBT backlight control type (BDB 191+): 0 PMIC PWM, 1 LPSS PWM, 3 DCS, anything else (and older VBTs) the display PWM of 12.17. Levels of the PMIC/LPSS PWM are percent from the VBT minimum to 100, inverted for an active-low panel. |
| LPSS disable | Clears the enable bit 31 only; a pending software update refuses the next apply (`WrongState`). |
| DCS backlight | `WRITE_CONTROL_DISPLAY` is built from the panel's `GET_CONTROL_DISPLAY` answer (its other bits kept); a panel that does not answer skips that write and still gets the level. Levels above 8 bits go as a long write, most significant byte first, as the document's 2-byte form. |

Facts taken from the reference driver in pass 15 (the document does not give them): the `MIPI_PORT_CTRL` lane configuration field is
bits 3:0 (dual link A 1, dual link B 2; the document gives only the values); the Cherryview `PADCTRL1` bits cleared before a GPIO
output are 7:0 (interrupt/wake configuration 3:0 and RX/TX inversion 7:4); the `PADCTRL0` GPIO configuration codes (0 GPIO, 1 GPO,
2 GPI, 3 Hi-Z); the single-link port-to-pipe pairing; 6 bpc for the non-RGB888 formats. Each is noted in a comment where it is used.

### Decisions taken in pass 16 (display engine object, suspend/resume, reset recovery)

- The engine (`IntelDisplayLegacyEngine`) does section 7.1 steps 3 to 8 itself; steps 9 to 11 at load (takeover or first modes,
  interrupts, hotplug) stay with the family unit, which owns the mode-set object and the encoders. After a loss the engine does steps
  9 to 11 for what ran before: `DisplayInterrupts::install`, the hotplug pins, the kept pipes, the pipe events that were enabled.
- Order of the bring-up: Valleyview/Cherryview read the raw clock from the CCK first (the display well initialisation needs it);
  the clock gating of 7.2 is skipped there because `vlv_display_well_init` does it (`apply_clock_gating` refuses those platforms),
  and so is the separate VGA disable. The fuses are read after the power-up and before the CDCLK (the Haswell CDCLK limit is a fuse).
  The Haswell/Broadwell BIOS request is taken over on every bring-up, since firmware may set it again on resume from S3.
- Section 15.7 "save the PPS delays and backlight PWM configuration": the engine saves PP_ON_DELAYS, PP_OFF_DELAYS and PP_DIVISOR of
  every sequencer (two on Valleyview/Cherryview) and the platform's PWM registers (`backlight_save_list`, in the order of the 12.17
  enable sequence) at `save_panel_registers()` and at the start of `suspend()` (before the outputs' disable steps zero the duty
  cycle). On restore PP_CONTROL is written first with its current low bits and the `PANEL_UNLOCK_REGS` key (7.1 step 7), never with
  power bits; the PWM enable bits are cleared, since the backlight comes on in the output's enable step. A reset restores the last
  save; without one nothing is restored (the LVDS encoder writes its firmware values back itself). The LBPC byte of combination mode
  lives in PCI configuration space and is rewritten by `IntelDisplayLegacyBacklight::set_level` on enable.
- Suspend disables every pipe through its full disable sequence (highest pipe first), so panels go through their power-down timing;
  the power wells are left as they are (the document only says the registers are lost; nothing requires switching wells off before
  S3). Resume enables the kept pipes in pipe order with their stored plans and encoders; the caller passes palettes per pipe.
- A reset (`forget_pipes`) does not run the mode-set object's own steps (transcoder, PLL, plane, fitter, FDI) because the reset
  cleared them, and releases PLL users (PCH PLL pool, WRPLL/SPLL counts) without writes; the encoders' disable steps do run so that
  their own state follows (PPS off time, Cherryview lane and clock owners, the DP sink's power state). On Haswell/Broadwell the
  encoder's disable owns TRANSCONF and the DDI function (12.4), so those are written there. A pipe adopted from the firmware has no
  encoder steps to undo. The i830 dummy pipes are marked gone and lit again after resume (`keep_pipes_running`). Valleyview/Cherryview
  read their CxSR/PM5/DDR DVFS state again before re-enabling (the watermark transitions start from it).
- A GT reset on G4x and later returns Ok with `reinitialized = false` and touches nothing (14.1: those parts keep the display). A
  function-level reset (15.6) re-initialises on every platform. When the bring-up fails after a reset the engine is left in the
  suspended state, so `resume()` can retry; the same holds for a failed `resume()`.
- On a failed `initialize()` the engine withdraws its power-well requests (Haswell well 2, the Valleyview DPIO and display wells, the
  Cherryview PHYs) as the contract asks of a failed `start()`.

### Decisions taken in pass 17 (DP MST, output enumeration)

- MST belongs to one DDI port (B to D; A has no MST and E is FDI): `IntelDisplayLegacyDdiMst` owns the `IntelDisplayLegacyDdi` of the
  port and trains the link once, in MST mode (`DP_TP_CTL` mode MST and enhanced framing, set before training), when the first stream
  comes up; the link's `TRANS_CLK_SEL` and MSA are written per stream, not by the port. The last stream down puts the sink in D3 and
  turns the port off (`disable_port`).
- Probe: `MSTM_CAP` bit 0 (else `NotAvailable`), sink to D0, `MSTM_CTRL` = MST_EN | UPSTREAM_IS_SRC (no UP_REQ_EN: the unit does not
  handle up requests, so the branch must not send them), the whole payload table cleared (0x1C0-0x1C2 = 0, 0, 63) and its updated bit
  waited for, then `LINK_ADDRESS` to the first branch for its output ports. A failed probe writes `MSTM_CTRL` 0 again.
- Part 1 (before the transcoder runs): the sink's payload table entry `{VCPI, start slot, slots}`, with VCPI = transcoder + 1 and the
  start slot after the slots already used (slot 0 is the MTP header, so 63 slots in all). Part 2 (after ACT): `ALLOCATE_PAYLOAD` to the
  branch port with that VCPI and the PBN; a reply with another VCPI, another port or less PBN than asked is a failure. A stream that
  fails after part 1 is taken down again through the full disable path (`ALLOCATE_PAYLOAD` 0 only when part 2 succeeded).
- ACT: `DP_TP_STATUS` ACT sent is cleared (write 1) before `DP_VC_PAYLOAD_ALLOC` changes; if it is not set within 1 ms the unit sets
  `DP_TP_CTL` force ACT once and waits again; then it waits for the sink's ACT-handled bit (0x2C0 bit 1) and clears it.
- Disable: transcoder off, `ALLOCATE_PAYLOAD` 0, `DP_VC_PAYLOAD_ALLOC` off and the ACT dance, table entry with 0 slots (the sink and
  the model compact the later entries; the unit moves its own start slots down to match), `TRANS_DDI_FUNC_CTL` off, fitter off,
  `TRANS_CLK_SEL` none.
- The mode set takes the slot count as the M/N TU field (`IModeSetEncoder::dp_mst_slots`); the eDP transcoder cannot carry an MST
  stream (refused as `BadLink`). PBN is ceil(clock * bpp * 64 * 1006 / (8 * 54 * 1000000)), PBN per slot is link rate * lanes / 54000,
  slots = ceil(PBN / PBN per slot).
- Outputs: the rules are in the comment at the top of `IntelDisplayLegacyOutputs.hpp`. On DDI ports without a VBT child both DP and HDMI
  are listed (a dual-mode connector), with a child only the kinds its type has. An integrated TV child does not count as an LFP. The
  list holds at most 16 outputs.

### Decisions taken in pass 18 (pipes, display device, device model)

- `IntelDisplayLegacyPipes` picks the mode-set family from the chip: Valleyview/Cherryview, then DDI (Haswell/Broadwell), then
  Ironlake to Ivy Bridge with an Ibex Peak or Cougar Point PCH, else GMCH (Gen2 to G4x). A PCH platform without a detected PCH has
  no sequence (`valid()` false; the device reports `BadConfig`). On the PCH platforms the FDI lanes already in use on pipes B and C
  are filled into each plan from the mode set, so the Ivy Bridge bifurcation rule sees the other pipe.
- `switch_off_firmware_pipe` reads the pipe back (7.8) and switches off what is lit with the same steps as the takeover's mismatch
  path; a pipe this driver uses is refused (`WrongState`), the i830 dummy pipe is left running.
- The display device drives one display at a time. The primary is the connected connector the firmware lit (a panel first), else the
  panel, else the first connected monitor. When the firmware's mode on that connector passes the plan check, the pipe is taken over
  with that mode and its bpc; every other lit pipe is switched off before the mode set.
- The PCH reference clock inputs of 7.4 need the outputs, so the device reads the fuses and straps and enumerates the outputs before
  the engine is built, and enumerates again after the bring-up (the power well is on then).
- The scan-out is linear XRGB8888, the stride rounded up to 64 bytes (9), the surface at the plane's alignment for the platform
  and the VT-d setting; the family unit's memory must hold height times stride, else `NoScanout` and nothing is lit.
- DP: the sink's maximum rate is clamped to the source limit (2.7 Gbit/s before DDI, 5.4 Gbit/s on DDI) before
  `DpLinkConfig::choose`; on `LinkFailed` the device tries up to four smaller links from `dp_fallback_link`. eDP rate tables
  (`DP_LINK_RATE_SET`) are not used: these sources have no such register.
- Detection: VGA by the force detect where the platform has one (an EDID also counts), else by DDC; HDMI by its EDID; DP by a valid
  DPCD (revision and lanes non-zero); LVDS and eDP always (the strap and VBT said they are there). The panel and the output on the
  screen are not probed again by `refresh_connectors` (a probe disturbs a lit DAC or panel).
- Modes: the EDID detailed timings of the base block (the first is preferred) and the CTA extensions, the VBT fixed mode for a panel,
  and the DMT modes 640x480, 800x600 and 1024x768 at 60 Hz (VESA DMT) when the EDID names them in its established timings or there is
  no EDID. Each mode is kept only if the platform plan accepts it on the connector's pipe (a probe encoder answers the plan's
  questions and refuses every step).
- The device model (`tests/FakeIntelDisplayLegacyMachine.hpp`) lists its assumptions at the top: every waited-for status follows its
  request at once, no PLL lock model is needed by the G45, Ivy Bridge and Haswell paths it runs, reads past an EDID return 0xFF.

### Decisions taken in pass 19 (brightness, LVDS, SDVO)

- Brightness is offered as a separate `hardware::IBacklight` object owned by the device (`backlight()`; IBacklight is an IHardware of
  its own). 0 % is the VBT's minimum brightness (block 43, of 255), so the slider never turns the panel dark; the backlight goes off
  with the panel only. A level set while the panel is dark (the picture on another output) is kept and used at the next mode set.
- The panel starts at the maximum level (the PWM) or at the DPCD's current level when the panel reports one in DPCD mode.
- The DPCD backlight is set up once, at the eDP panel's first detection, when `try_vesa_backlight` says so; it is dropped for the PWM
  when `init` refuses, when the panel needs the GPU PWM and the board set none up, or when it has no range. With it the eDP encoder
  gets no PWM (`DpPanel::backlight` null) and the device enables the DPCD backlight after the mode set and disables it before the
  panel goes dark; a failed enable switches to the PWM at the same percentage.
- SDVO: TMDS outputs before RGB outputs when a chip reports both attached; TV outputs of SDVO chips are not offered yet (the
  connector reports disconnected for them; LVDS since pass 20). Interlaced modes are not offered through SDVO. SDVO connectors have no hotplug pin here:
  `refresh_connectors` polls them like every other connector not on the screen (since pass 21 the TMDS outputs also have their pin).

### Decisions taken in pass 22 (several displays, MST connectors, DSI connector)

- Several displays: `supports_multiple_displays` is true with two or more pipes. `apply_layout` checks every placement before touching
  the hardware (connected and driven, no connector twice, at most one per pipe, the rectangle inside the desktop, a mode of that size,
  two outputs bound to the same pipe refused, the scan-out holding the desktop), then darkens every pipe and lights the outputs bound
  to a pipe (GMCH LVDS, the Valleyview/Cherryview eDP sequencer, the DSI port) before the others, each on the lowest free pipe whose
  plan accepts it. One framebuffer of the desktop's size with one stride; each plane scans from its rectangle's corner (Haswell and
  Broadwell DSPOFFSET; Gen4 and later DSPLINOFF/DSPTILEOFF; Gen2/Gen3 the surface address plus the linear offset). When a head fails
  the heads lit so far go dark and the heads shown before are lit again with their old picture size; the call returns false with the
  failing head's error. The first placement is the primary connector (its pipe for the brightness and PSR rules). The layout's own
  size is added to the mode list; `set_mode` of another size or `set_display_mode` goes back to one display.
- MST connectors: a DisplayPort connector of DDI B to D whose sink is DPCD 1.2 or later is probed at detection (`MSTM_CAP`; an SST sink
  answers `NotAvailable` and is driven as before). The port's link is fixed at the sink's lane count and its highest rate up to 5.4
  Gbit/s for every stream (12.24: one training for all streams). Each output port of the first branch becomes a connector named
  after the port's connector and the branch port ("DP-1-8"), kept once made so the indices stay; the port's own connector reports
  disconnected while the sink is in MST mode. A port is a monitor when its peer is an SST sink or a legacy converter and it is plugged;
  its EDID is read with REMOTE_I2C_READ (the EDID reader through `IntelDisplayLegacyMstRemoteI2c`, up to three writes and one read
  per transfer); a monitor without an EDID gets the DMT modes. A mode is offered when its PBN fits the link's 63 slots and the pipe
  plan accepts it. Polling with streams running sends LINK_ADDRESS again without touching the link. A short pulse on the port with
  the link's channel equalisation lost darkens every stream of the port and lights them again (the first one retrains). Stream
  connectors are never taken over by fastboot.
- DSI connector: the configuration gets the raw VBT image (`vbt_image`) and the optional DSI providers. Block 52 must parse for the DSI
  output to be driven; block 53 may be absent (no sequences run) but sequences that do not parse leave the output undriven. A dual link
  is one connector on the output of its first port. The connector is always connected (a panel), its mode is the VBT panel mode, and
  the pipe runs `plan_dsi`'s pipe mode at its depth (8 bpc for RGB888, else 6). Port A runs on pipe A, port C on pipe B, a dual link
  on either. A port the firmware left device-ready marks the panel as the firmware's (the readout cannot see DSI): it is preferred as
  the primary over every other output so that its pipe always goes through the take-over, whose DSI path runs the output's own disable
  steps before the enable; the board GPIOs are taken over in that state. On Valleyview the CDCLK is raised to at least 320000 before
  a DSI head lights (`change_cdclk` with the demands of the heads already lit; it is never lowered while pipes run). The backlight
  follows the VBT control type: the PMIC PWM with `dsi_pmic`, the LPSS PWM with `lpss_pwm` and `time`, DCS through the generic FIFO,
  or the display PWM of the panel's pipe (only when the board has no LVDS or eDP panel); without its provider the panel lights with
  no brightness control. The DSI output turns the backlight on after the panel and off before it; the kept level is set first.

### Decisions taken in pass 21 (SDVO hotplug, Valleyview/Cherryview eDP)

- SDVO hotplug: after the chip's capabilities are first read, GET_HOT_PLUG_SUPPORT is asked and the TMDS outputs among the answer are
  set with SET_ACTIVE_HOT_PLUG; the connector's pin is then `kHotplugSdvoB`/`C` (PORT_HOTPLUG_EN bits 26/25, or the SDEIIR SDVO B bit
  on Ibex Peak/Cougar Point) and joins the enabled pins (also when the chip first answers after the bring-up). A long pulse re-detects
  the connector through GET_ATTACHED_DISPLAYS as a poll does. The chip loses the setting with its power: it is sent again after
  `resume()` and `recover_after_reset()`; a chip that refuses then is polled. GET_INTERRUPT_EVENT_SOURCE is implemented and tested
  but not read on an event (the reference driver does not either; reading it is not needed to re-arm the pin in the document). The
  connectors stay in `refresh_connectors()` polling as well, so a missed event is caught at the next poll.
- Valleyview/Cherryview eDP: the sequencer is chosen at bring-up step 7 in this order: the pipe of the port when the firmware left it
  enabled (no kick then: it is latched), the sequencer whose port select already names the port, else pipe A's (one eDP port per
  board, so no other port holds a sequencer). The eDP connector always runs on that pipe (`pipe_for`), so the binding never has to
  move at a mode set, and the fastboot takeover keeps a firmware pipe only when it is that pipe. A kick that fails (its temporary PLL
  does not lock) leaves the eDP connector undriven (`panel_status()`), the other outputs go on. After a resume or reset the engine
  writes the delays and port select back; a dark eDP port is kicked again (a failure is the resume's status), a lit one latched the
  sequencer when the mode set turned it on.

### Decisions taken in pass 20 (DVO, TV, SDVO LVDS, PSR)

- DVO: one chip per board, the first answer of the probe table on DPB and then SSC (12.13.3); its control pin stays bit-banged. DVO
  connectors are named by port letter (`DVO-A` to `DVO-C`). A TMDS chip reports the receiver; the modes come from the monitor's EDID on
  `GMBUS_PIN_DPC` (connected only with an EDID). An LVDS chip runs the firmware's mode (`dvo_firmware_mode`) when it reads one, else
  the DMT modes; it is a panel (no PWM of its own here).
- TV: detection needs a pipe that is neither used by this driver nor running (a firmware pipe is never borrowed); with both pipes busy
  the TV keeps its last state. The offered modes are the source sizes 640x480, 800x600, 1024x768, 1280x720 and 1920x1080 that the
  standard's plan accepts; the preferred one is the largest that fits inside the default margins. The standard comes from
  `DisplayDeviceConfig::tv_standard` (NTSC-M) or `set_tv_standard`, which re-lights a TV on the screen. A TV pipe is not taken over by
  fastboot (the readout cannot give back the source mode).
- i965GM TV: the pipe is marked while the TV drives it; its vblank timestamps use the pixel counter divided by the horizontal total and
  the frame counter is the software vblank count.
- SDVO LVDS: the panel's mode from VBT blocks 22 and 23 (block 22's panel type picks one of the four DTDs), else the EDID behind the
  chip. The pipe runs the chip's preferred input timing (12.13.2 steps 1 and 2); a chip that proposes another active size is refused
  (`InvalidArgument`), since the plane shows the panel's size. Not taken over by fastboot.
- PSR: only on the eDP panel of DDI A on Haswell/Broadwell, when the sink reports PSR and `plan_psr` accepts the mode with the VBT's
  settings; the error interrupt stays masked (a PSR error only costs power). Disabled before every mode set, suspend and reset
  recovery (best effort: a stuck idle wait does not stop the mode set) with the maximum-sleep workaround armed, re-enabled after the
  panel lights. Front-buffer flushing: `present()` (the `IGraphicsProcessingUnit` hook) forces an exit through `CURSURFLIVE` when the
  framebuffer was drawn into since the last call; a client that draws without calling `present()` sees the panel's stale picture
  until the next exit event.
- Fixed in pass 20: `mode_drivable` passed connector 0 to `target_of` for every connector (the plan check used the wrong output
  kind for all but the first connector).

## Integration requests

### R1: build the unit into the x86-64 kernel
- File: src/Hardware/Driver/Units.list
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy` (after the AMD display units whose `Dpcd.cpp`, `DpLinkTrain.cpp`,
  `I2cEdid.cpp` and `HdmiInfoframe.cpp`, and the `FramebufferGpu.cpp`, `Font8x16.cpp` and `Monitor/Edid.cpp` it uses (all already in the kernel), and before the wave 2 Intel family units that include it), through
  `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy --apply`.
- Why: the kernel does not compile or link the unit yet.
- Without it: the unit is checked only by `driver-unit-check.sh` (kernel flags, all 55 host tests).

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

### R7: providers for the DSI board devices
- File: the Valleyview/Cherryview family unit (wave 2) and the platform layers it uses (I2C, PMIC, GPIO, LPSS PWM)
- Change: implement `IDsiI2c` (the SoC DesignWare I2C controller matched through the graphics device's ACPI `_CRS` I2cSerialBus
  resource), `IDsiPmic` (Crystal Cove, AXP288 with the P-unit I2C semaphore, Whiskey Cove, Dollar Cove TI), map the GPIO communities
  (`DsiGpioCommunities`: Valleyview INT33FC `_UID` 2; Cherryview INT33FF `_UID` 2, 3, 1, 4) and the LPSS PWM register as
  `IRegisterSpace`, and pass them in `DisplayDeviceConfig` (`dsi_i2c`, `dsi_pmic`, `dsi_gpio`, `lpss_pwm`) together with the raw VBT
  image (`vbt_image`) the `VbtInfo` was parsed from.
- Why: section 12.22.1 to 12.22.3: the VBT sequences and the panel backlight reach devices outside the display engine.
- Without it: the elements that need a missing provider return `NotAvailable` (the sequence still runs its other elements), the panel
  GPIO of a PMIC board is not driven, and a PMIC/LPSS backlight reports `NotAvailable` (IntelDisplayLegacyDsiSequenceTest and
  IntelDisplayLegacyDsiBacklightTest cover these paths).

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
IntelDisplayLegacyFbcTest, IntelDisplayLegacyVbtTest, IntelDisplayLegacyReadoutTest, IntelDisplayLegacyModeSetTest, IntelDisplayLegacyPchModeSetTest,
IntelDisplayLegacyVlvModeSetTest, IntelDisplayLegacyHswModeSetTest, IntelDisplayLegacySdvoTest, IntelDisplayLegacyDvoTest,
IntelDisplayLegacyTvTest, IntelDisplayLegacyPsrTest, IntelDisplayLegacyDsiTest, IntelDisplayLegacyDsiSequenceTest (truncation and
bit flips), IntelDisplayLegacyDsiBacklightTest, IntelDisplayLegacyEngineTest, IntelDisplayLegacyMstTest (truncation and bit flips of the
sideband replies), IntelDisplayLegacyOutputsTest, IntelDisplayLegacyDisplayDeviceTest (the device model of
`tests/FakeIntelDisplayLegacyMachine.hpp`), IntelDisplayLegacyDisplayDeviceOutputsTest, IntelDisplayLegacyDisplayDeviceVlvTest
(Valleyview eDP on the same machine with its own Punit, CCK, pipe, PLL lock and second-sequencer models),
IntelDisplayLegacyDisplayDeviceLayoutTest (several displays on G45 and Haswell), IntelDisplayLegacyDisplayDeviceMstTest (an MST hub
behind the Haswell machine's AUX B), IntelDisplayLegacyDisplayDeviceDsiTest (a Valleyview DSI panel from a built VBT image, the
FakeIntelDisplayLegacyDsi controller and a Crystal Cove PMIC fake). The two threaded tests
(IntelDisplayLegacySidebandTest, IntelDisplayLegacyInterruptsTest) were also built with `-fsanitize=thread` (the source and flag lines of
`scripts/driver_units.py test-command <test> --unit <folder>`, output in `build/hosttmp/`) and pass with no report (reviews of
2026-12-22 and 2026-12-23). Every
test line names `AMD/Dpcd.cpp` and `AMD/DpLinkTrain.cpp` (already in the kernel) because the DP port sources use them, and
`FramebufferGpu.cpp`, `Font8x16.cpp`, `Monitor/Edid.cpp`, `AMD/HdmiInfoframe.cpp` and `AMD/I2cEdid.cpp` because the display device is
part of `@unit`. The
sequence tests share the rig of `tests/FakeIntelDisplayLegacyRig.hpp` (register model, mailboxes, Punit model).

On real hardware: the unit has no registration and prints no boot-log line of its own (P3); a family unit that uses it should
log the platform and PCH from `IntelDisplayLegacyPlatform`, the CDCLK readout, the VBT status (`vbt_status_name`) and the
`compare_readout` result of the firmware's pipe first, as those are the parts every later step depends on.
