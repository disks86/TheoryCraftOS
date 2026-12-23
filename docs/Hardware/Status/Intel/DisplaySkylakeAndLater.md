# Intel display engine, Skylake and later: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater` (manifest `Driver.unit`, name `IntelDisplaySkl`, namespace
`hardware::intel_display_skl`) is the display engine of Intel GPUs from display version 9 (Skylake) to 35 (Nova Lake), written from
[docs/Hardware/Intel/DisplaySkylakeAndLater.md](../../Intel/DisplaySkylakeAndLater.md) and its companions. It is a wave 1 unit: a
library the Intel family units of wave 2 (Gen9Skylake, Gen11IceLake, Gen12XeLP, XeHPG, Xe2Xe3) build on; it has no `register` line
yet (the family units bind the PCI function and hand the display its register space). It is built into the x86-64 image only once
listed in `Units.list`. **Nothing in it has run on hardware**: QEMU emulates no Intel display engine, and everything is tested on the
host against register models written from the document.

State: implementation pass 10 done (pass 6 of the second series of 6). The checklist below is the plan; ticked items are implemented and tested. Pass 1 finished
section A (registers, identification), the pcode mailbox (B1, B2) and the DMC and VBT parts of section C (C1-C7). Pass 2 finished
section B (message bus, Dekel window, DMC wakelock) and section C (finding the VBT, the OpRegion with SWSCI, per-panel VBT data).
Pass 3 added the power wells (D1), DC states (D2), the CD clock with the raw clock (D4), DBUF/MBUS (D5) and PM demand (D6).
Pass 4 added display core init/uninit (D3) with the combo PHY init/uninit part of F8, clock gating, workarounds and quirks (D7), and
section E: the interrupt tree with its fast and thread halves (E1, E2, and the underrun reporting part of G2), hot-plug (E3) and the
vblank counter and scan-out position (E4).
Pass 5 added the DDC paths (F1 AUX channels with the DisplayPort AUX protocol and I2C over AUX, F2 GMBUS with the bit-banged
fallback), the panel power sequencer and the backlight PWM (F10; the DPCD and DSI DCS backlight interfaces were split off as F10b),
and colour management (F15).
Pass 6 added pipes and transcoders (F3: the timing registers per version, PIPE_MISC, DP M/N, the joiner plan and DSS_CTL1 bits, the
transcoder enable/disable with the PIPEDSL waits, and the mode-set order of 12.1.3 over the steps the other layers own), universal
planes and the cursor (F4) and the pipe scalers with the panel fitter (F5).
Pass 7 added the display PLLs (F6): every PLL computation of 12.4 (Skylake, Broxton, combo, TBT, MG/Dekel, DG2 MPLLB with the HDMI
algorithm, the C10/C20/LT tables with the C20 and LT HDMI computations and the port-clock read-outs), the generated PLL tables, and
the PLL manager for versions 9-13 and DG2 (PLL lists, port rules, sharing, HTI, enable/disable sequences, routing, TRANS_CLK_SEL,
read-out). The message-bus programming of the C10/C20/LT PLLs is part of their PHY sequences (12.6.5, 12.6.6) and stays with F8.
Pass 8 added watermarks (F11): the memory information (MAD_DIMM on 9-11, the Broxton DUNITs, the pcode and MTL global information,
DG1 MCHBAR), the QGV and PSF points, the latency table with every adjustment, the SAGV block time, the bandwidth tables of 12.9.4 per
version (11, 12-13, DG2, Battlemage, 14+ and the version 30 synthetic point), the QGV/PSF choice and restriction protocol, the SAGV
control of 9/10, the watermark levels, transition and SAGV watermarks, the plane DBUF allocation inside a pipe's range with the vblank
(prefill) check, the register writes per version, WM_LINETIME, the package C-state latency, IPC and the DBUF update order.
Pass 9 added VRR with CMRR, DC balance and the CMTG (F14; with the DMC event switch for the DC balance trigger and the CMTG vblank
masks of the interrupt tree), and F19: frame buffer compression, data island packets (HDMI infoframes, DP SDPs, GCP, the transmission
lines of 14.01/20+/35), the display side of audio, pipe CRC and the legacy VGA plane.
Pass 10 added F18 (the DSB instruction buffer and engine, flip queues in the pipe DMC memory, the display page table), D8 (the
combined firmware take-over, with the PLL routing read-out, adopt and disown in the PLL manager) and G1/G2 (system suspend and
resume, runtime PM with DC9 and Wa_14010685332, the FBC reaction to an underrun, the full display reset with Wa_14022081154).
Review after pass 10: register offsets, fields and the DSB/flip-queue/DC-state sequences spot-checked against the document; the FBC
instance got a lock, because the FIFO underrun report (15.6) reaches it from the interrupt layer's thread half while the pipe's commit
uses it (an enable that had passed its underrun check could switch FBC back on after the report), and the suspend layer's underrun
counters became atomic; IntelDisplaySklFbcThreadsTest covers it (also run under ThreadSanitizer in `build/hosttmp/`, clean).
The unit check passes with 0 warnings.

## Checklist

In bring-up order (document section 18), each item small enough to implement and test in one sitting. `[x]` done and tested, `[ ]`
remaining, `[gap]` recorded under Open gaps with its cause.

### A. Registers and identification (sections 1, 3, 5)

- [x] A1 Register constants generated from the Registers and PhyRegisters companions (`generate_registers.py`,
  `IntelDisplaySklRegisters.hpp`, `IntelDisplaySklPhyRegisters.hpp`); offsets checked against the document in a test.
- [x] A2 PCI device ID tables of 1.2: platform, subplatform (ULT/ULX, RPL-U, RPL-S, ADL-N, RPL-P, DG2 G10/G11/G12, WCL, ARL),
  Ice Lake port F.
- [x] A3 Display version from the platform (versions 9-13) and from `GMD_ID_DISPLAY` (14+; known (version, release) pairs only; 0 = no
  display).
- [x] A4 Stepping from the PCI revision (per-platform tables of 1.3, "next known entry" rule) and from the GMD_ID stepping field.
- [x] A5 Per-version capability table of 1.1 (pipes, transcoders, ports, DBUF blocks/slices, planes per pipe, scalers, LUT sizes, FBC
  instances, HDCP/DMC/DSC presence).
- [x] A6 Fuses of 1.4 (`GU_CNTL_PROTECTED.DEPRESENT`, `SKL_DFSM` pipe/HDCP/PM/DMC/DSC/CDCLK-limit bits, `XE2LPD_DE_CAP`,
  `PICA_PHY_CONFIG_CONTROL.EDP_ON_TYPEC`).
- [x] A7 PCH detection of 1.5 (ISA bridge scan, virtual-machine bridges, "no PCH", south-display types DG1/DG2/MTL/LNL).
- [x] A8 Port to PHY mapping and combo/Type-C/Synopsys/C10/C20 PHY classification of 3.2.
- [x] A9 DMC firmware name and maximum payload per platform (8.2).

### B. Access patterns (section 6)

- [x] B1 Pcode mailbox (6.2): busy check, data, command, READY wait (500 µs busy then sleeps), error codes, read and write forms.
- [x] B2 Pcode "request until acknowledged" (6.2) and DG1+ pcode init-status wait.
- [x] B3 C10/C20 message bus (6.3): timers, read, committed/uncommitted write, bus reset, retries, per-version reset workaround, rmw,
  C20 SRAM access, C10 VDR access, display lanes in DP-alt pin assignment D.
- [x] B4 Dekel PHY index window (6.4) with its lock.
- [x] B5 DMC wakelock (6.5): ranges, take/release with ACK polls, enable/disable order around `DC_STATE_EN`.

### C. Firmware: DMC, VBT, OpRegion (section 8)

- [x] C1 DMC package parser (8.3): CSS header, package header v1/v2, entry selection by stepping, 0xFFFFFFFF "no firmware", DMC header
  v1/v3 checks (MMIO ranges, payload size, load address); truncation and bit-flip tests.
- [x] C2 DMC load sequence (8.4): event handlers disabled first (version 12+), payload, MMIO pairs with the Tiger Lake/ADL-S rewrites,
  `DC_STATE_DEBUG` masks, `DC_COUNT_EN` (35), Wa_16015201720 clock gating.
- [x] C3 DMC: flip-queue timestamp source (version 20+), pipe DMC enable per pipe (`PIPEDMC_CONTROL`, `MTL_PIPEDMC_CONTROL`,
  `PIPEDMC_INTERRUPT_MASK`, flip-queue reset of 10.2), pipe DMC reload on well power-up (12: payload and pairs; 13-14, 30+: pipe C/D
  pairs).
- [x] C4 DC residency counters (8.5) per platform.
- [x] C5 VBT header and BDB validation (8.6.2) and block walk (8.6.3, block 53 size rule); truncation and bit-flip tests.
- [x] C6 Child devices (8.6.4): entry sizes by BDB version, device type, port A TMDS rule, DVO port mapping per platform, AUX channel
  and DDC pin mapping per platform, the fields of the table.
- [x] C7 Defaults without a VBT (8.6.6).
- [x] C8 Finding the VBT (8.6.1): OpRegion mailbox 3 `rvda`/`rvds` (2.0 physical, 2.1+ relative), mailbox 4, SPI flash (discrete),
  option ROM scan.
- [x] C9 OpRegion (8.6.5): header, mailbox 1 `didl`/`cadl`/`drdy`, mailbox 3 ASLE requests and status, mailbox 5 EDID, SWSCI calls and
  discovery, `pcon` headless bit.
- [x] C10 Panel type selection and per-panel fields (8.6.7): blocks 40, 41/42 (validation, generated pointers), DTD decode, 58, 43, 27,
  12/44, 9, 1, 56, 57, 52, 53 (sequence parse, version 1-3, fix-up).

### D. Core initialisation and power (sections 7, 15)

- [x] D1 Power wells (15.1, PowerWells companion): per-platform well lists, request/state bits, BIOS request take-over, fuse
  distribution waits, AUX/DDI wells, PICA well, TC-cold.
- [x] D2 DC states (15.2): `DC_STATE_EN` rewrite loop, allowed states per platform, DC5/DC6/DC3CO/DC9 enable and disable sequences.
- [x] D3 Display core init and uninit (7.1) for versions 9, Broxton/Gemini Lake, 11-13, 14+, 20+, 35, with the workarounds named there.
- [x] D4 CD clock (12.8): tables per platform, minimum CD clock and voltage level, Skylake LCPLL/DPLL0, Broxton/GLK and 11+ CD PLL,
  crawl and squash, pcode notifications, raw clock (12.8.6).
- [x] D5 DBUF slices, MBUS ABOX credits, MBUS joining, BW buddy (12.9.5).
- [x] D6 PM demand (15.4).
- [x] D7 Clock gating and chicken bits (15.5), workaround list (16.2), device quirks (16.1).
- [x] D8 Firmware state read-out (7.2): wells, CD clock, PLLs, transcoders, planes, DBUF (DSI transcoders wait for F17, the PHY PLLs of version 14+ for F8).

### E. Interrupts and hot-plug (section 14)

- [x] E1 Interrupt tree and top-level registers (14.1): master, DE pipe/port/misc, HPD, PCH, PICA, GU misc.
- [x] E2 Interrupt bits and actions (14.2): vblank, flip done, FIFO underrun, AUX done, GSE, DMC errors.
- [x] E3 Hot-plug (14.3): pins per platform, detection enable, long/short pulse decode, storm handling.
- [x] E4 Vblank counter and timestamps (14.4).

### F. Outputs (section 12)

- [x] F1 AUX channels (12.16.1): control encoding per version, time-out, AUX mutex, native and I2C-over-AUX transfers.
- [x] F2 GMBUS (12.16.1): pins per PCH, index cycles, NAK reset; EDID over DDC; bit-banged fallback with Wa_16025573575.
- [x] F3 Pipe and transcoder timings (12.1.1), DP M/N (12.1.2), mode-set order (12.1.3), joiners (12.1.4).
- [x] F4 Universal planes and cursor (12.2): numbering, formats, tiling and modifiers (9.1, 9.2), rotation, programming order.
- [x] F5 Pipe scalers and panel fitter (12.3).
- [x] F6 Display PLLs: Skylake DPLLs (12.4.1), Broxton port PLLs (12.4.2), combo PLLs (12.4.3), MG/Dekel (12.4.4), DG2 MPLLB (12.4.5),
  C10/C20/LT (12.4.6, PllTables companion: states, selection, HDMI computations, read-out; the message-bus write sequence is F8).
- [ ] F7 DDI ports (12.5.1), DP enable sequence (12.5.2), signal levels and buffer translations (12.5.3, BufferTranslations
  companion), link training (12.5.4), MST (12.5.5), HDMI (12.5.6), LSPCON (12.5.7).
- [ ] F8 PHYs (combo PHY init/uninit, procmon and lane power-down of 12.6.1 done in pass 4): combo (12.6.1), Broxton DPIO (12.6.2), MG/Dekel (12.6.3), Synopsys (12.6.4), C10/C20 (12.6.5, including writing the F6 PLL states over the message bus), LT (12.6.6, likewise).
- [ ] F9 Type-C ports (12.7): modes, ownership, TC-cold, lane assignment.
- [x] F10 Panel power sequencer (12.16.4) and backlight PWM (12.16.5, PWM controllers and the Broxton utility pin).
- [ ] F10b Backlight over DPCD (12.16.5: source OUI, Intel HDR interface, VESA eDP interface) and DSI DCS backlight (needs F17).
- [x] F11 Watermarks: memory latency from pcode (12.9.2), computation (12.9.3), SAGV and QGV points (12.9.4), package C-state
  latency (12.9.6).
- [ ] F12 DSC (12.10): engines, picture parameters, rate-control tables (DscTables companion), enable with joiners.
- [ ] F13 PSR, Panel Replay, ALPM, selective fetch (12.11).
- [x] F14 VRR, CMRR, DC balance (12.12), with the CMTG.
- [x] F15 Colour management (12.13): CSC coefficient format, LUT formats and loading, mode choice.
- [ ] F16 HDCP 1.4 and 2.2/2.3 (12.14).
- [ ] F17 MIPI DSI, version 11+ and Broxton/Gemini Lake (12.15, DsiRegisters companion).
- [x] F18 DSB (10.1, 12.16.2), flip queues (10.2), DPT (9.3).
- [x] F19 FBC (12.16.3), infoframes and SDPs (12.16.6), audio (12.16.7), pipe CRC (12.16.8), legacy VGA plane (12.16.9).

### G. Power management and recovery (section 15)

- [x] G1 Suspend, resume and runtime suspend (15.3), DC9.
- [x] G2 FIFO underrun reporting and recovery, display reset (15.6). Reporting (mask after the first underrun, version 35 debug
  registers, re-enable after a mode set) is in `IntelDisplaySklInterrupts`; FBC off on underrun and the display reset in `IntelDisplaySklSuspend`.

### H. Upper interface and registration (contract 3.14, 4.2)

- [ ] H1 `IGraphicsProcessingUnit` (through `FramebufferGpu`), `IMonitorSource`, `IPanelOutput` offered to the family units.
- [ ] H2 Section 17 kernel-to-user interface items the OS has a place for (colour key, CRC capture).
- [ ] H3 Registration (only if the unit binds PCI functions itself; decided with the wave 2 family units).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers (Registers and PhyRegisters companions) | `IntelDisplaySklRegisters.hpp`, `IntelDisplaySklPhyRegisters.hpp` (generated by `generate_registers.py`) | IntelDisplaySklPlatformTest | complete (items listed at the end of each header are written as C expressions in the companion and were not generated) |
| 1.1-1.5 identification, fuses, PCH; 3.2 port and PHY mapping; 8.2 DMC files | `IntelDisplaySklPlatform.hpp/.cpp` | IntelDisplaySklPlatformTest | complete against the register model |
| 6.2 pcode mailbox | `IntelDisplaySklPcode.hpp/.cpp` | IntelDisplaySklPcodeTest, IntelDisplaySklPcodeThreadsTest | complete against the register model, and from four threads |
| 8.2-8.5 DMC firmware | `IntelDisplaySklDmc.hpp/.cpp` | IntelDisplaySklDmcTest | complete: parser, load, pipe DMC enable/disable/reload, DC counters. The parser also accepts every DMC image of linux-firmware (`skl_dmc_ver1_27` to `xe3p_lpd_dmc`, 19 platform/stepping pairs, read in place with a one-off host program; not copied into the tree) |
| 8.6.2-8.6.4, 8.6.6 VBT | `IntelDisplaySklVbt.hpp/.cpp` | IntelDisplaySklVbtTest | complete: header, blocks, child devices, defaults |
| 6.3 C10/C20 message bus | `IntelDisplaySklMsgBus.hpp/.cpp` | IntelDisplaySklAccessTest, IntelDisplaySklAccessThreadsTest | complete against the PHY model `tests/FakeIntelDisplaySklCx0Phy.hpp` (offsets, timers, read, committed and uncommitted writes, rmw, P2P on 35, retries, bus reset and the pre-30 reset workaround, C20 SRAM, C10 VDR, every failure kind) |
| 6.4 Dekel PHY index window | `IntelDisplaySklDekel.hpp/.cpp` | IntelDisplaySklAccessTest, IntelDisplaySklAccessThreadsTest | complete, one lock over index and window; four threads on different banks |
| 6.5 DMC wakelock | `IntelDisplaySklWakelock.hpp/.cpp` | IntelDisplaySklAccessTest, IntelDisplaySklAccessThreadsTest | complete: ranges per DC mode, take/release with ACK polls, order around `DC_STATE_EN`, a register-space wrapper that wakes around covered accesses |
| 8.6.1 finding the VBT, 8.6.5 OpRegion | `IntelDisplaySklOpRegion.hpp/.cpp` | IntelDisplaySklOpRegionTest | complete against `tests/FakeIntelDisplaySklOpRegion.hpp` (OpRegion memory and PCI config space with the SWSCI SMI): `rvda`/`rvds` 2.0 and 2.1+, mailbox 4, SPI flash, option ROM scan, mailbox 1, ASLE, mailbox 5 EDID, SWSCI calls and discovery, headless bit; header and pointer bit flips |
| 8.6.7 panel type and per-panel data | `IntelDisplaySklVbtPanel.hpp/.cpp` | IntelDisplaySklVbtPanelTest | complete: panel type (OpRegion, block 40, PnP match), block 41 validation and generated pointers, DTD and generic DTD, blocks 43, 27, 12/44, 9, 1, 56, 57, 52 (with the DSI pixel clock), 53 (versions 1-3, element reader, version 11 fix-up); every truncation and bit flip of a VBT with all of them |
| 15.1 power wells (PowerWells companion) | `IntelDisplaySklPowerWells.hpp/.cpp`, `IntelDisplaySklPowerWellTables.hpp` (generated by `generate_power_wells.py`) | IntelDisplaySklPowerTest, IntelDisplaySklPowerThreadsTest | complete against `tests/FakeIntelDisplaySklPower.hpp`: the 15 well lists, counted get/put with roll-back, fuse waits (PG0 first, ADL-P Wa_16013190616), BIOS take-over and sanitize, Skylake class, ICL combo and Type-C AUX (Wa #1178, TBT, legacy TC-cold exit), TGL TC-cold off, Dekel health, fixed enable delay, XELPDP AUX and PICA, Broxton DPIO common, a dead device; four threads |
| 15.2 DC states | `IntelDisplaySklDcStates.hpp/.cpp` | IntelDisplaySklPowerTest | complete: allowed states and levels per platform, DC3CO target and exit line, the `DC_STATE_EN` rewrite loop, DC5/DC6/DC3CO enable preconditions with roll-back, disable with the wakelock and verification hooks, DC9, the delayed re-allow after a DC-off well is released |
| 12.8 CD clock, 12.8.6 raw clock | `IntelDisplaySklCdclk.hpp/.cpp` | IntelDisplaySklCdclkTest | complete: every operating-point table (Broxton to Nova Lake, by reference), limits, voltage levels, pipe minimum, Skylake DPLL0 sequence and start-up (kept / decimal fixed / reprogrammed), Broxton PLL, version 11+ PLL, crawl, squash, the crawl+squash mid point, divider-only change on a pipe's vblank, pcode notifications (9/11-13, Broxton, DG2 word), audio time-stamp divider (13+), MDCLK ratio (20+), Wa_13012396614, raw clock per PCH |
| 12.9.5 DBUF, MBUS; 15.4 PM demand | `IntelDisplaySklDbuf.hpp/.cpp`, `IntelDisplaySklPmDemand.hpp/.cpp` | IntelDisplaySklDbufTest | complete: slice tables per version (joined and not), proportional pipe ranges per MBUS, slice power, trackers, ABOX credits, BW buddy page masks with Wa_1409767108, MBUS join/un-join, DBOX credits, MDCLK ratio fields; PM demand field layouts per version, caps, write-only-if-changed, busy/in-flight/no-response, the maximum around an update, Wa_14016740474 |
| 7.1 core init/uninit; 12.6.1 combo PHY init | `IntelDisplaySklCore.hpp/.cpp`, `IntelDisplaySklComboPhy.hpp/.cpp` | IntelDisplaySklCoreTest | complete against `tests/FakeIntelDisplaySklCore.hpp`: steps 1-16 for Skylake, Broxton, Ice Lake, Tiger Lake, DG2 (Synopsys calibration wait), Meteor Lake (handshake bits, DC latches, PM demand), Battlemage, Lunar Lake (PICA, Wa_15013987218), Nova Lake; DMC reload on resume; uninit in reverse; a failure at each step (dead device, DC state, PG0 fuses, PLL lock, DBUF slice, PM demand); combo PHY procmon table, masters first, verify-and-skip, EHL DDI D mux, lane power-down |
| 15.5 clock gating, 16.1 quirks, 16.2 workarounds | `IntelDisplaySklClockGating.hpp/.cpp`, `IntelDisplaySklWorkarounds.hpp/.cpp` | IntelDisplaySklCoreTest | complete: every workaround of 16.2 with its platform and stepping condition, PCI and DMI device quirks and sink quirks of 16.1, init-time gating per platform, pipe chicken bits, the version 11 plane-update gating pair, the GMBUS gating workaround |
| 14.1, 14.2 interrupts; 15.6 underrun reporting | `IntelDisplaySklInterrupts.hpp/.cpp` | IntelDisplaySklInterruptTest, IntelDisplaySklInterruptThreadsTest | complete against `tests/FakeIntelDisplaySklIrq.hpp`: the bit sets per version, group reset and postinstall (unclean IIR), the GEN8, GEN11 and DG1-tile top levels with GU_MISC and the GT hook, DE_MISC (PSR, GSE, PM demand, register time-out, DBUF overlap), DE_PORT (AUX per version, Broxton GMBUS and hot-plug, DSI TE with dual link), pipes (vblank, flip done, DSB, CRC, faults, pipe DMC with its vector), DE_PCH with the PICA IER dance; the fast routine only touches registers and atomics, the thread half delivers and owns every IMR under one mutex (vblank references, underrun, flip done, hot-plug pins, pipe wells with Wa_22021048059); four threads with no event lost |
| 14.3 hot-plug | `IntelDisplaySklHotplug.hpp/.cpp` | IntelDisplaySklInterruptTest | complete: pins per platform, bits per group, detection per PCH (SPT/CNP with Wa #1179 and filter, Broxton invert, ICP and later with filter and DG1/MTP invert, version 11-13 TC/TBT and 14+ XELPDP registers), write-one-to-clear-safe enables, long/short decode, storm filter (weights, MST, 1 s window, 2 min re-enable), live state |
| 12.16.1 AUX channels | `IntelDisplaySklAux.hpp/.cpp` | IntelDisplaySklDdcTest, IntelDisplaySklDdcThreadsTest | complete against `tests/FakeIntelDisplaySklDdc.hpp` (a DP sink behind DP_AUX_CH_CTL/DATA): the register table per version (9-11 A-F, 12-13 A-I, 14 A/B and USBC1-4 at 0x16F210, 20+ A/B at 0x16FA10), the control word (time-out 3, 32 sync and 18/20 fast-wake pulses, TBT IO, AUX power request on 14+, AKSV select), big-endian packing reloaded on every try, five tries (at once after a time-out, 500 µs after a receive error), every failure kind, the power/DC hooks (DC off on DDI A below 12, every channel from 12), the Skylake-class DDI_AUX_MUTEX (take, wait, release 11b, disable 01b); the DP protocol above it: native DPCD in 16-byte requests with DEFER/NACK and short-write continuation (`IDpcdAux`), I2C over AUX with MOT, WRITE_STATUS_UPDATE, I2C DEFER and the closing stop (`II2cBus`, so `i2c_edid::read` works over it); per-channel locks, four threads |
| 12.16.1 GMBUS and bit-banging | `IntelDisplaySklGmbus.hpp/.cpp` | IntelDisplaySklDdcTest, IntelDisplaySklDdcThreadsTest | complete against a GMBUS model and an open-drain GPIO model with an I2C slave state machine: pins per PCH (SPT GPIO numbering), 1-byte index in GMBUS1 and 2-byte index in GMBUS5, word-wise writes, chunks of 511, burst reads with the byte-count override and the 512-byte dummy byte (Kaby Lake, 10+), wait phase, stop and idle, NAK recovery with the first-message retry, #0868 clock gating, power hook, the switch to bit-banging after a time-out (and back after a bit-banged failure, unless forced), Wa_16025573575 masks, a stuck clock; `IntelDisplaySklGmbusBus` is the `II2cBus` for `i2c_edid` |
| 12.16.4 panel power sequencer | `IntelDisplaySklPps.hpp/.cpp` | IntelDisplaySklPanelTest | complete against a sequencer model that runs the power-up/down sequences in fake time: instances per PCH (second IO routing on ICP-ADP), firmware/VBT merge with the eDP limits and the 1300 ms quirk, ON/OFF delays with backlight steps 1, the cycle field in PP_DIVISOR (SPT, with the reference divider) or PP_CONTROL [8:4], VDD with the cycle wait and the 5-cycle deferred release, panel on with the DPLS gate on 13-14, T8 and T9 timed by the driver, panel off, time-outs, a dead device |
| 12.16.5 backlight PWM | `IntelDisplaySklBacklight.hpp/.cpp` | IntelDisplaySklPanelTest | complete for the PWM: SPT (16 or 128 increment), Broxton (19.2 MHz, utility pin for controller 1), CNP+ and discrete (raw clock); controllers per PCH, the firmware's period kept, the VBT minimum, user levels into [minimum, maximum], polarity, the invert quirk, the enable order. The DPCD and DCS interfaces are F10b |
| 12.13 colour management | `IntelDisplaySklColor.hpp/.cpp` | IntelDisplaySklColorTest | complete: coefficient encoding (worked values of 12.13.2, CTM from S31.32, 219/255 scaling), 13-bit offsets, the constant and plane input matrices, LUT entry formats (8-bit, 10-bit, 12.4, u0.16/u0.24), limited-range compression, the mode choice of 12.13.4 for 9, 10, 11-12, 13+ with the invalid combinations, the register writers (pipe and output CSC, arming registers, version 11 disarm read, legacy/10-bit/split/degamma/linear/multi-segment/3D LUTs, plane input CSC, plane CSC and plane LUTs) |
| 12.1 pipes, transcoders, timings, M/N, mode-set order, joiners | `IntelDisplaySklTranscoder.hpp/.cpp` | IntelDisplaySklTranscoderTest | complete against a pipe model whose PIPEDSL runs while TRANSCONF is enabled: the transcoder offset rule (EDP/DSI blocks, also for TRANSCONF at 0x7xxxx), CHICKEN_TRANS per version, timings per version (interlace and VSYNCSHIFT, SCL folded into vblank start on 12, the 13+ delayed vblank and TRANS_SET_CONTEXT_LATENCY with Wa_14015401596 and the 30+ minimum, DP_MIN_HBLANK_CTL, Nova Lake A vtotal, TRANS_MULT, frame start delay below 12) and their read-back, PIPE_MISC, DP M/N with TU 64 and the 24-bit reduction (LINK_N1 last), the joiner plan (2 pipes big/uncompressed, 4 ultra on Battlemage, the version, port A, Wildcat Lake, eDP/VBT/MSO and consecutive-pipe rules) and DSS_CTL1, the enable (version 14/20 CHICKEN_TRANS bits, ADL-P PIPE_ARB_CTL, pixel count x4 with DSC on 13+, PIPEDSL must move) and disable (100 ms stop wait, FECSTALL on 12+), and `IntelDisplaySklModeset`: the 12.1.3 order over `IModesetSteps` with roll-back at every failing step |
| 12.2 universal planes and cursor (9.1, 9.2) | `IntelDisplaySklPlane.hpp/.cpp` | IntelDisplaySklPlaneTest | complete: plane numbering (HDR planes, linked Y planes), the format table per version and plane (#0870, planes 1-2 of A/B before 11, HDR-only formats), the modifier table per version and plane (CCS plane rules, Wa_14010477008), tile geometry, alignment (9.1 with VT-d, ADL-P async, DPT x512), size/stride/minimum-width limits, rotation (DRM 90/270 swapped, the PRM's 90-degree worked example), #1175, Wa_16023981245, Wa_1606054188, PLANE_CTL/PLANE_COLOR_CTL for every format group and modifier, ADL-P arbitration slots, the arming order, the NV12 Y-plane link (bit 19, PLANE_CUS_CTL) and the pre-11 AUX surface, clear colour, pixel normalise, asynchronous flips (both forms), the firmware plane read-out, the cursor (non-square on 9-13, sign-magnitude position, write order) |
| 12.3 pipe scalers and panel fitter | `IntelDisplaySklScaler.hpp/.cpp` | IntelDisplaySklScalerTest | complete: the phase formula, the limits per version (sizes, 3.0 / 2.0 downscale, version 14+ scaler 1, 4:2:0 output, #0870), scaler assignment (vertical downscaler on scaler 0 on 14+, version 9 HQ), the fitted window (full, centred, aspect), PS_CTRL per version (NV12 mode, planar with the Y-plane binding, programmed filter), the nearest-neighbour coefficients before the arming PS_WIN_SZ, detach, the 30+ sharpness filter, ADL-P Wa_14011503117 and the version 10 clock-gating workaround around the first vblank |
| 12.4 display PLL states (PllTables and Dg2SnpsPhy companions) | `IntelDisplaySklPllCompute.hpp/.cpp`, `IntelDisplaySklPllTables.hpp` (generated by `generate_pll_tables.py`) | IntelDisplaySklPllComputeTest | complete: Skylake DP codes and the HDMI WRPLL search with its divider split and CFGCR1/2, Broxton DP dividers, the HDMI search and loop parameters, combo DP tables per reference, HDMI/DSI divider search, TBT values and the 38.4 MHz fraction halving, MG/Dekel divider search and both register sets, the DG2 and C10 HDMI TMDS algorithm (all 39 algorithmic DG2 table entries reproduced exactly), DG2 state selection (Linux and PRM tables, SSC, 38.4 MHz TC1, UHBR DP2 bits), C10/C20/LT table selection per version, the C20 and LT HDMI computations, every read-out formula (every table state decodes to its own clock), rate codes and symbol clocks; garbage register words decoded under UBSan |
| 12.4 display PLL manager (versions 9-13, DG2) | `IntelDisplaySklPll.hpp/.cpp` | IntelDisplaySklPllTest, IntelDisplaySklPllThreadsTest | complete against PLL models: the PLL list and enable/CFGCR addresses of every platform from Skylake to DG2, the port rules (eDP on DPLL0, port PLLs, EHL port A without DPLL4, DG1 PHY pairs, Type-C MG/Dekel, TBT), sharing of identical states with use counts, HTI PLL and PHY reservations, the enable and disable sequences (DPLL_CTRL1 and DPLL_STATUS, the Broxton/Gemini Lake port PLL steps with TX_DW5 and lane stagger, combo/TBT/MG/Dekel power-config-enable with the AFC override and Wa_16011069516, DG2 MPLLB with FORCE_EN after the enable), DPLL_CTRL2, DPCLKA per platform, DDI_CLK_SEL with the TC clock gates and the JSL/EHL port D case, TRANS_CLK_SEL per version, the hardware read-out for D8; lock and power time-outs, a dead device, a refused Dekel access; four threads sharing the TBT PLL and the routing register |
| 12.9.2 memory information, latency, SAGV block time | `IntelDisplaySklDram.hpp/.cpp` | IntelDisplaySklBandwidthTest | complete: MAD_DIMM decoders of 9 and 11 (16 Gb rule, ranks, symmetry), Broxton DUNITs, pcode global info (11 and 12+ type tables), MTL global info (ECC flag, GDDR), QGV points from pcode, MTL registers and DG1 MCHBAR, PSF points, latency from pcode or MTL registers with zero propagation, monotonic fix, read latency, 16 Gb +1, DG2 doubling, version 35 level 0; SAGV block time per version |
| 12.9.4 bandwidth, QGV/PSF, SAGV | `IntelDisplaySklBandwidth.hpp/.cpp` | IntelDisplaySklBandwidthTest | complete: SoC and memory parameter tables, the derated tables of 11 and 12+ (worked values for DDR4 and LPDDR4 by hand), DG2 fixed points, Battlemage with ECC, the version 30 synthetic point, group selection, required rate with the IOMMU margin, the point choice (masks on 11-13, PM demand bandwidth on 14+), restriction words, the restriction handshake (poll, rejected, time-out), union-before/new-after, SAGV enable/disable of 9/10 with Skylake "not controlled" |
| 12.9.1, 12.9.3, 12.9.6 watermarks and plane DBUF allocation | `IntelDisplaySklWatermark.hpp/.cpp` | IntelDisplaySklWatermarkTest | complete: plane parameters per tiling and version, levels (method 1/2, WA #1125/#1126, version 30 and 35 rules, minimum allocation, line limits), transition and SAGV watermarks, cursor allocation, the highest level that fits with proportional shares and disabled-level copies, planar ranges on 9/10, asynchronous flips on 13-20, version 30 minimums, the vblank/prefill check, SAGV tolerance per version, register writes (hardware SAGV pair on integrated 13+, software SAGV level 0 on 12 and discrete parts), WM_LINETIME, package C latency, IPC, DBUF update order |
| 12.12 VRR, CMRR, DC balance, CMTG | `IntelDisplaySklVrr.hpp/.cpp` | IntelDisplaySklVrrTest | complete: sink capability, vmin/vmax/flipline with the hardware values (below 13 minus SCL, vmin one lower), the vmax cap, guard band and pipeline full per version, VRR_CTL per version, TRANS_PUSH and the push-pending check, the always-on timing generator of 30+, CMRR M/N and vtotal (fixed timings on 30+), DC balance values and their pipe DMC registers with the DMC event switch (a failed switch undoes every write), the evasion window, the hardware read-out; the CMTG presence rules, sanitize at start-up, enable/disable |
| 12.16.3 FBC | `IntelDisplaySklFbc.hpp/.cpp` | IntelDisplaySklFbcTest, IntelDisplaySklFbcThreadsTest | complete (an instance lock orders the commit and the underrun report; two threads): every condition with its refusal reason, the CFB layout (stride minimum with Wa_16011863758, 2560-line cap, limits, override value), the stolen-memory search (2x, then halving to 4:1, 4 KiB alignment, 256 MiB and the version 9 8 MiB rule), the enable order per version (chicken workarounds, clock gating on DG2 and 14+, the version 35 system cache shared between instances, stride override in CHICKEN_MISC_4 or FBC_STRIDE, CPU fences, 20+ plane binding, 30+ dirty rectangles), flips that keep the layout (nuke), deactivation with the 10+ vblank hint, underrun block, a dead device |
| 12.16.6 infoframes and SDPs | `IntelDisplaySklDip.hpp/.cpp` | IntelDisplaySklDipTest | complete: the buffer table with sizes, enables and versions, HDMI infoframe packing with the checksum (every truncation), the write order (enable off, dwords 1.. zero padded, dword 0, enable on), the VSC header select and Wa_14013475917, GCP values, disable and disable-all, read-back, the EMP_AS_SDP_TL / CMN_SDP_TL / stagger lines |
| 12.16.7 audio | `IntelDisplaySklAudio.hpp/.cpp` | IntelDisplaySklAudioTest | complete for the display side: pixel clock index (the 12+ high clocks), the HDMI N tables (8/10/12 bpc), AUD_CONFIG_BE early hblank with the DSC 4K start count and samples per line (worked by hand), SDP split on DP 2.0 parts, Wa_14020863754, presence/ELD with the vblank waits, AUD_CFG and M/CTS, AUD_FREQ_CNTRL (12+, Tiger Lake / Rocket Lake firmware value), the pin buffer, the power count, the Gemini Lake 192 MHz CD clock floor, the codec wake. The HD audio controller and codec are the audio subsystem's |
| 12.16.8 pipe CRC, 12.16.9 VGA plane | `IntelDisplaySklCrc.hpp/.cpp` | IntelDisplaySklDipTest | complete: CRC source codes, start/stop, expected value, the two results dropped after an enable (lock-free, two threads); the VGA sequence (host bridge VGA_DISABLE, I/O decode toggle, sequencer screen off, miscellaneous output, 300 µs, CPU_VGACNTRL) with the discrete legacy-range rule |
| 14.4 vblank counter, 12.1.3 scan-out position | `IntelDisplaySklVblank.hpp/.cpp` | IntelDisplaySklInterruptTest | complete: hardware and DSI software counters, flip counter, PIPEDSL with the offsets per version and the spurious-0 retry, the frame-timestamp fallback (wrap, clamp, unstable reads), vblank start time |
| 10.1, 12.16.2 DSB; 10.2 flip queues; 9.3 DPT | `IntelDisplaySklDsb.hpp/.cpp`, `IntelDisplaySklFlipQueue.hpp/.cpp`, `IntelDisplaySklDpt.hpp/.cpp` | IntelDisplaySklDsbTest | complete against register models: every DSB instruction (write with byte enables, indexed write padded to 8 bytes, wait us/vblanks/scan line in and out, interrupt, poll with its NOOPs, non-posted prelude, GOSUB on 30+ with Wa_16024917128), the 64-byte tail, the engine start (busy check, CTRL, CHICKEN, interrupts, head/tail) and wait (1 ms busy poll, halt on time-out, error priority); the flip queue layout of the pipe DMC memory, the timing formula (version 20 and 30 factors, SAGV), the event switch, queue full, entries per version, pre-emption with its time-out, the DSB prologue and epilogue of Wa_18034343758; DPT use and POT remap rules, stride in tiles, plane layout at 512-entry boundaries with overflow checks, surface address, table alignment, the PTE fill through `IDptPages`, enable per version |
| 7.2 firmware take-over | `IntelDisplaySklTakeover.hpp/.cpp` | IntelDisplaySklTakeoverTest | complete for every transcoder that is not DSI: TRANS_DDI_FUNC_CTL decode per version (port, mode, bpc, sync, eDP input, MST master, lanes), the CD clock, DBUF slices, the pipes with their source, joiner role (DSS_CTL1), planes and DBUF ranges, the ports with their PLL (DPLL_CTRL2, Broxton/DG2 port PLLs, DPCLKA, DDI_CLK_SEL with TC gates and TBT clock), the BIOS well requests taken over first, `keep()` with conflict check and roll-back, the mode-set configuration for the first commit |
| 15.3 suspend, resume, runtime PM; 15.6 underrun reaction, display reset | `IntelDisplaySklSuspend.hpp/.cpp` | IntelDisplaySklSuspendTest | complete over `ISuspendHooks` for the output-level steps: the order of outputs, work flush, interrupts, Type-C early disconnect; the S0ix path that keeps the core with the DMC; uninit and DC9 (version 11+ and Broxton/Gemini Lake, with the PPS reset/unlock) with Wa_14010685332 around it; resume with the workaround bit and DC9 cleared, well sanitize, core init with the DMC reload, interrupts with the live-state check, outputs; runtime PM with hot-plug polling unless PME, the OpRegion state, DC6/DC5 allowed again; FBC off on an underrun; the display reset with clock gating and Wa_14022081154; every failure and wrong-state call |

The unit takes every register through `driver::IRegisterSpace` and every wait through `driver::ITimeSource`; the existing display code
(`Intel/IntelDisplay`, `IntelScanout`, `IntelDg2Display`, `IntelSnpsPhy`, `IntelSecondaryGpu`) is not changed (see the gap list).

### Gap list against the existing code

| Existing file | What it covers | What the unit adds |
|---|---|---|
| `Intel/IntelDisplay.hpp/.cpp`, `IntelScanout.hpp/.cpp` | Version 9-12: take over the firmware's lit pipe, reprogram only pipe source, primary plane and pipe scaler; linear XRGB8888 | Everything else: identification, power, CD clock, PLLs, ports, PHYs, every plane format, watermarks, DMC, VBT, interrupts, hot-plug, features of section 12 |
| `Intel/IntelDg2Display.hpp/.cpp`, `IntelDg2Registers.hpp` | DG2 only, pipe A only: core init, CD clock squash table, AUX, GMBUS, DP SST and HDMI on one port, one watermark level with an assumed latency, DC states always off | The other versions; DG2 multi-pipe, MST, DSC, real watermarks from pcode, DMC and DC states, interrupts and hot-plug |
| `Intel/IntelSnpsPhy.hpp/.cpp`, `IntelSnpsPhyTables.inc` | DG2 Synopsys PHY MPLLB tables and calibration wait | The 38.4 MHz TC1 and SSC tables of the Dg2SnpsPhy companion, TX equalisation presets |
| `Intel/IntelSecondaryGpu.hpp/.cpp` | `FramebufferGpu` over the DG2 engine | The upper interface for every version |

## Never run on hardware

Nothing here has been tried on an Intel GPU. QEMU emulates no Intel display engine (document section 18), so every item is tested
against register models that follow the document. The x86-64 kernel will reach the unit through the wave 2 Intel family units once
they and this unit are listed in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| Items of the generated register headers that the companion writes as C expressions (listed at the end of each header) | The companion could not reduce them; each is coded by hand in the file that uses it, from the main document's text |
| The open points of document section 19 (HDCP M0 select on DDI E, DC3CO enable bit, AUX time-out maximum on 13+, Battlemage `CHICKEN_MISC_2`, POT stride remap, combo PHY process corners, other LSPCON chips, Battlemage scan-line offset, DSI `RXCTL` bit 16, DG2 TC1 tables) | No public source; each needs the hardware check the document names |
| Everything validated against models written from the same document | No Intel display hardware in the unit workflow; QEMU has no model |
| DMC version 1 header length: the document gives 12 reserved bytes after the file name (132 bytes); every version 1 image in linux-firmware has header length 128 (8 reserved bytes), which is what the parser requires | Document discrepancy, resolved from the firmware files (data, read with a script) |
| DMC event ids `MAINDMC_EVENT_VBLANK_A` (0x32) and `MAINDMC_EVENT_CLK_MSEC` (0xBF): named by 8.4/8.5 without values, missing from the Registers companion | Taken from the reference header (`intel_dmc_regs.h`); only VBLANK_DELAYED_A (0x2E) is in the document |
| A "disabled" pipe DMC / main DMC handler keeps the image's ENABLE bit (bit 31) and gets event "false", edge 0->1 (the step 2 pattern) | 8.4 says the handlers are written disabled and that ENABLE is sticky, but not whether bit 31 is written; follows the reference so a read-back matches |
| `PIPEDMC_INTERRUPT_MASK` sets per version (20: flip-queue done, GTT, ATS; 30: those and error; 35: flip-queue done and error) | 8.4 step 9 says "depending on the version" without the sets; taken from the reference |
| Version 12 pipe C/D DMC MMIO ranges and event registers (`TGL_PIPE_MMIO_START/END(id)` = 0x8E000/0x8FFFF + 0x4000 x id, handlers at 0x8E004/0x8E034 + 0x4000 x id) | 8.3 and 8.4 list pipes A and B only; C and D follow the companion's formula. No version 12 image in linux-firmware has a pipe C or D program |
| A version 3 DMC header on version 11 is accepted, with the version 1 MMIO range 0x80000-0x8FFFF | The document gives version 3 for "Ice Lake and later" but its v3 ranges from version 12; every Ice Lake image in linux-firmware uses version 1 |
| The DMC CSS firmware version and the file name's major version are not enforced | 8.4: "none is enforced"; header layout versions (package 1/2, DMC 1/3) are checked instead |
| DG1 pcode `DG1_PCODE_STATUS` sub-command 0 ("get init status") and reply bit 0 ("complete") | 6.2 refers to the companion, which lacks them; taken from the reference header |
| VBT block walk after a MIPI sequence block of version 3+ steps over its 32-bit size only (not the 5-byte sequence header), as 8.6.3 and the reference do; the block view adds the 5 bytes | Followed as documented; a VBT whose block 53 is not the last block is walked as Linux walks it |
| VBT: at most 16 child devices are kept; extra entries are ignored | 8.6.4 gives no maximum; every board described in the document has far fewer outputs |
| VBT defaults (8.6.6): port E (letter E on the version 9-12 rows) gets no default child | The rule gives port E neither TMDS nor DP, so the child would describe nothing |
| VBT `dp_iboost_level`/`hdmi_iboost_level` codes above 2 read as 0 (no boost value) | 8.6.4 defines codes 0-2 only |
| Message bus: `kXe3plpdMsgbusTimeoutFastUs` is not used; every pending/response wait is 1 ms | 6.3 gives 1 ms; the fast time-out's use is not described |
| Message bus P2P write: "touch `P2M_MSGBUS_STATUS`" is done as clearing its response flags | 6.3 does not say what the touch writes |
| DMC wakelock is released with its last user, without the reference's 5 ms linger | 6.5 does not describe a linger; it only saves wake-ups |
| OpRegion `_DOD` device IDs set bit 31 ("ACPI scheme") | 8.6.5 omits the bit; it is the ACPI `_DOD` rule |
| OpRegion ASLE field offsets after `bclm` are derived from the field order (`plut` taken as 74 bytes) | The document lists the fields without offsets |
| SWSCI: the "requested callbacks" mask of GBDA 1 is used unshifted; a raw OpRegion VBT that fails validation falls back to mailbox 4; the option ROM scan stops at the first `$VBT` | 8.6.1/8.6.5 leave these open; chosen to match the reference's observable behaviour |
| OpRegion panel type: whether it is trusted on a machine is the caller's decision (`PanelTypeInputs::opregion_trusted`) | 8.6.7 names the OpRegion as the first source but not the machine list; the family units decide |
| Generic DTD (block 58) entries: the document says 24 bytes, the companion structure is 28; 28 is expected and any size of at least 25 is read, with `generic_dtd_size_unexpected` set | Document discrepancy |
| DSI burst mode: the target burst frequency must not be below the bit rate; no further clock tolerance is applied | 8.6.7 mentions a tolerance without a value |
| MIPI sequence block versions above 3 are refused; on version 3 a sequence's end element must be its last byte; version 1 has no I2C element | 8.6.7 describes versions 1-3 only |
| ABOX instance masks for MBUS credits (ICL/RKL ABOX0; version 12 ABOX0-2; DG2 ABOX0-1) and BW buddy masks (RKL 1; version 12 ABOX1-2; 13+ ABOX0-1); BW buddy registers are `0x45130 + 0x10 x instance`, so version 12 writes 0x45140/0x45150 where 12.9.5 says "0x45130/0x45140" | 12.9.5 does not give the masks; taken from the reference (`abox_mask`), whose formula decides the addresses |
| Wa_14016740474 (PM demand response time-out disable) applied to 14.00 steppings A0 up to before C0 | 15.4 names the workaround without the stepping range; range taken from the reference |
| XELPDP AUX `DP_AUX_CH_CTL` for USBC4 on version 20+ extrapolated with the 0x200 stride | The companion lists USBC1-3 only |
| DC3CO is offered on version 35 only | 15.2 describes the DC3CO encoding for 35; on 12-13 the enable bit is an open point of section 19 |
| Version 14 (Meteor Lake, Battlemage) default DC level 4 | The DC level table of 15.2 has no row for 14; it is treated like the other integrated 12-13 rows |
| PG6-PG9 fuse status bits (`SKL_FUSE_STATUS` bit 27 - n) | 15.1 gives the rule for PG0-PG5 only; extended by the same rule |
| Wells with a fixed enable delay (600 µs) and a listed time-out use the fixed delay only | The companion lists both for some wells without saying which wins |
| Dekel `DKL_CMN_UC_DW_27` not-ready after a Type-C AUX enable is counted (`dekel_not_ready()`), not a failure; an ICL legacy TC-cold exit that fails 3 times is counted too | 15.1 says to warn |
| DC5 enable with PG2 (PG3 on 12) still requested by the driver is refused (`PowerGateOn`), not only warned about | 15.2 lists it as a precondition |
| PM demand completion is polled (10 ms); the PM demand interrupt is reported through `IDisplayInterruptSink::pm_demand` but the PM demand object does not wait on it | 15.4 allows either |
| MBUS un-join also writes the pipe select "none" | 12.9.5 does not say what un-join leaves in the field |
| Watermark facts the document leaves open, taken from the reference (`skl_watermark.c`, `intel_bw.c`, `intel_dram.c`) | DG1 MCHBAR offsets and fields; the transition watermark's +1 also for Y-tiled planes; no SAGV watermark on Rocket Lake; the hardware SAGV pair (PLANE_WM_SAGV at 0x70258 = level 6's address) only on integrated 13+, so those parts have six levels and version 12 and discrete parts put the SAGV values in level 0 / PLANE_WM_TRANS; no SAGV on Broxton/Gemini Lake; the memory-bandwidth WA on all of version 9; WM_LINETIME in 1/8 µs rounded up and halved with IPC on Broxton/Gemini Lake (WA #1135); the prefill model (frame-start delay + 20 µs, 4 lines per scaler, the second only with the panel fitter, DSC 1.5, the adjustment factors, level 0 latency taken as 0 in the vblank check); on 9/10 PLANE_NV12_BUF_CFG takes the Y range and PLANE_BUF_CFG the UV range |
| Watermark choices where the reference and document differ or are silent | The PLANE_MIN_BUF_CFG interim (SAGV) field is not written (not in the companion); version 11 bandwidth has no LPDDR x2 and no cap; negative plane-count limits clamp to 0; on 14+ no bandwidth information blocks SAGV (PM demand 0xFFFF); asynchronous flips on 13-20 force level 0 and a zero relative rate; levels disabled by the vblank check are marked unusable before allocation (the reference only clears enable); the disabled-level copy workaround is applied on every version; the QGV restriction is polled for 1 ms and a rejection ends it at once; DDR3/LPDDR3 on 11+ is treated as unlimited |
| CD clock: the audio time-stamp divider M register's value field is taken as the low bits (M = 60), written after N; Broxton/Gemini Lake raw clock (no PCH) reported as 19.2 MHz; a version 30/35 CDCLK_CTL keeps the CD2X divider field 0 | 12.8.5/12.8.6 do not give the M field layout or a raw-clock rule without a PCH; the divider is "always 2" on 30+ |
| CD clock change order on version 20+ (MDCLK ratio before a decrease, after an increase) is relative to the whole PLL/squash sequence, including the mid point | 12.8.5 states the rule, the mid point is not mentioned |
| HDR DPCD refresh time-out (block 43, BDB 239+) is converted from 100 µs units to whole ms, rounded up; default 30 ms | The unit of the field is taken from the companion's comment |
| Hot-plug pin of each port (14.3.1): the ADL-S row of the table disagrees with its own rule; the rules are taken per platform from the reference (`*_hpd_pin`): 13+ by Type-C PHY, DG1 and RKL (non-TGP PCH) from pin C, EHL/JSL port D on pin A, a Skylake-class display on a TGP PCH uses the ICL rule | Document table ambiguous; resolved from the reference |
| DMI strings of the TST178 and Lindar quirks (16.1) | 16.1 names the machines without the match strings; taken from the reference |
| `TRANS_DDI_FUNC_CTL`/`_CTL2` of DSI transcoder 1 at 0x6BC00/0x6BC04 | The companion lists DSI 0 only; the 0x800 stride of the DSI blocks is assumed |
| The pin of an eDP port on a Type-C PHY on version 30 | 14.3.1 does not say; the Type-C rule of 13+ is used |
| Broxton `RM_TIMEOUT` written as 950 in the low bits; the version 35 reset handshake register is left untouched | 15.5 / 7.1 give the value and "nothing" without the field layout |
| GU_MISC GSE is enabled at postinstall on 11+ | 14.1 lists GU_MISC without its postinstall step; follows the reference |
| The DG1 tile register is written back with its value after it is read; only tile 0 is serviced | 14.1 gives the read; no part with a display has a second tile |
| Hot-plug storm re-enable is checked when `process()` runs; the caller schedules a `process()` at `reenable_due()`'s `next_us` (and polls the disabled pins, 14.3.3 step 4, with the connector code of section F) | The deferred-work timer belongs to the family units |
| PICA AUX bits are mapped to AUX channels as TC t -> channel 3 + t and DDI A/B -> 0/1 | 14.2 gives the bits without a channel numbering |
| AUX: SEND_BUSY is never written back in step 6 (a channel that did not finish is not restarted by the clearing write); the request is reloaded into DATA1-5 on every try, because the reply overwrites them | 12.16.1 says "write back the status"; a write of SEND_BUSY would start a new transfer. The reload follows from the shared DATA registers |
| AUX: the reply is truncated to the receiver's buffer; DDI_AUX_MUTEX waits at most 10 ms; AUX completion is polled (every 10 µs for 10 ms), the AUX-done interrupt bit is set in the control word but not waited on | 12.16.1 gives no truncation rule and no mutex time-out; it allows polling or the interrupt |
| AUX: the DisplayPort protocol (32 native tries, 7 I2C tries plus up to 7 more for I2C DEFERs, 500 µs pauses, WRITE_STATUS_UPDATE after a short or deferred I2C write) | 12.16.1 defers to the DisplayPort specification |
| GMBUS: burst reads drop the byte-count override when size - 4 bytes remain (the controller has fetched one word ahead), not "when 4 bytes remain" | The document's phrase would leave the override on for the whole read; the reference restores at size - 4, which this follows |
| GMBUS: a read longer than one cycle carries the index (GMBUS1 index or GMBUS5) in its first cycle only; a write longer than 511 bytes is split into cycles each with the same index (an I2C write cannot span GMBUS cycles) | 12.16.1 does not say; a repeated index would read the first bytes again |
| GMBUS: after a time-out the same transfer is repeated bit-banged at once, and the pin stays bit-banged until a bit-banged transfer fails; bit-banging has no address retries; GMBUS waits are polled (GMBUS4 stays 0) | 12.16.1 says "fall back to bit-banging" without saying for how long |
| PPS: the firmware's power cycle is read back as (field - 1) x 100 ms (the inverse of the documented encoding); VDD dropping with the panel off records a power-off time for the next cycle wait; panel_off clears force VDD even if a VDD user remains (step 1 clears it together with power) | 12.16.4 gives the encoding one way and does not say when T12 starts after VDD alone |
| Backlight: the VBT polarity goes into the control register's polarity bit; "maximum - level" is applied only for the invert-brightness quirk of 16.1 | 12.16.5 lists both for the VBT polarity, which would cancel out; the quirk is the case the inversion exists for |
| Colour: coefficients that round to a zero mantissa are written as 0 (as the constant tables are), not as exponent 3 with mantissa 0; the 10-bit and 8-bit LUT entries round to nearest (DRM's extraction rule); PREC_PAL_GC_MAX gets the last point's 16-bit value | 12.13 gives the formats without a rounding rule |
| Colour: version 9 with only a degamma LUT loads it as the single (post-CSC) LUT with the CSC after it; the SDR plane post-CSC LUT of plane p is at 0x704D8 + 0x100 x (p - 4) and its index auto-increment bit is bit 10 as for the other plane LUTs | 12.13.4 does not cover degamma alone on 9; 12.13.2 says "indexed by plane - 3" without the stride or the index bit |
| Transcoder: `CHICKEN_TRANS` of the DSI transcoders below version 14 (nothing is written for them) | 12.3/12.11 give A, B, C, D and EDP only; the DSI offsets come with F17 |
| Transcoder: TRANSCONF and the other per-transcoder registers at 0x70000+ use the transcoder block rule (EDP 0x7F008), not the companion's `0x70008 + trans x 0x1000` | 5.2 says the transcoder offsets are not a stride; the companion's formula is right for A-D only |
| Transcoder: version 12 has no SCL register, so a firmware mode read back on 12 reports its vblank start including the SCL; 36 bpp (12 bpc) is refused in PIPE_MISC below version 13 | 12.1.1 gives the 12 bpc code for 13+ only and no read-back rule |
| Transcoder: the DP overhead helper multiplies SSC (0.5 %) and 8b/10b FEC (2.4 %, the DisplayPort parity overhead) and takes the MST and DSC symbol overheads from the port as one factor; M/N round the data rate up | 12.1.2 defers to the DisplayPort standard and DRM's `drm_dp_bw_overhead` for the exact symbol accounting, which is the MST/DSC port work (F7, F12) |
| Transcoder: the PIPEDSL "moving"/"stopped" checks compare reads 5 µs apart, polled every 100 µs for 100 ms | 12.1.3 gives the 100 ms only |
| Joiner: with the ultra joiner each big-joined pair has its own primary (pipes 0 and 2 get `PRIMARY_BIG_JOINER_ENABLE`), and the set must start on pipe A | 12.10.4 says "primary on the primary pipe"; the pair rule is the reference's |
| Scaler: the nearest-neighbour coefficients are written before PS_CTRL (12.3 lists them as step 4) so that the arming PS_WIN_SZ write comes last; the version 10 pipe-scaler clock-gating bits are DPF, DPF RAM and DPFR of `CLKGATE_DIS_PSL`, applied when the panel fitter is enabled on version 10 | 12.3 names the companion without the bit list; taken from the reference. Coefficient order chosen so no write follows the arming one |
| Scaler: the linked-Y-plane binding is set on every 11+ planar SDR use, the version 14+ vertical downscaler is placed on scaler 0 by `assign_scalers` | 12.3 says "versions 11-12" for the field next to the plane numbering of those versions; RKL and 13+ link planes 4/5 the same way |
| Planes: render-compression modifiers are accepted with 8:8:8:8 RGB formats only and media compression with YUV formats only; Gen12 MC CCS is refused on DG1, Rocket Lake and Tiger Lake before D0 (Wa_14010477008) | 9.2 gives the 9-11 format rule only and names Wa_14010477008 without its range; the range is the reference's |
| Planes: plane gamma is disabled (PLANE_CTL bit 13 on 9, PLANE_COLOR_CTL bit 13 on 10+) unless a plane gamma LUT is used; version 9 YUV takes BT.709 (bit 18) and full range (bit 28) from PLANE_CTL; DRM's "premultiplied" blend maps to the software-premultiplied alpha mode and "coverage" to hardware-premultiplied | 12.2.1 lists the fields without these rules; taken from the reference |
| Planes: version 10 semi-planar formats only on planes 1-2 (every pipe), version 9 on planes 1-2 of pipes A/B; Yf tile widths 64/128/256 bytes for 1, 2-4, 8-16 bytes per pixel | 12.2.1 lists P01x for version 10 without the plane rule and 9.2 says Yf sub-tiles depend on the bpp; both taken from the reference |
| Planes: the linked Y plane of a semi-planar format is programmed and armed before the UV plane; on 9-10 the UV surface goes in `PLANE_AUX_DIST` (distance and UV stride) and `PLANE_AUX_OFFSET` (half the source position) | 12.2.2 gives the linkage without the order or the pre-11 layout |
| PLL: Dekel `CLKTOP2_HSCLKCTL` is written at window offset 0x20D4 (4 bytes below `CLKTOP2_CORECLKCTL1` at 0x20D8, as in the MG block) | The PHY companion names the register without its offset |
| PLL: the HDMI TMDS algorithm (DG2 MPLLB, C10) interpolates the curves exactly with signed arithmetic and evaluates the charge-pump formulas at full precision (128-bit products) instead of the companion's literal integer steps, which truncate k0/10^9 to 0 and wrap on falling curves; this reproduces all 39 algorithmic DG2 HDMI entries. For C10 the dividers of every table entry are reproduced but the charge-pump codes differ from the table by up to 2, so every listed clock uses its table state | The companion's integer recipe cannot produce its own tables; the C10 table was generated by a tool whose rounding is not documented |
| PLL: the LT HDMI computation follows 12.6.6 (and the reference) exactly and does not reproduce the 25.2 MHz table state (reg4 gets bit 4, the Q32 rounding gives a fraction where the table has none); listed clocks use their table states | The table was not made by the documented computation |
| PLL: DG2 DP state choice: 100 MHz without SSC uses the Linux tables (UHBR too), 100 MHz 8b/10b with SSC the PRM SSC column, TC1 in DP-alt mode the PRM 38.4 MHz tables (UHBR always the SSC column); PRM states get `FRACN_CGG_UPDATE_EN` like the Linux ones; DP2_MODE and SHIM_DIV32 are set for UHBR and cleared otherwise (12.6.4) | 12.4.5 lists the tables without a selection rule for SSC; the PRM columns have no CGG update field |
| PLL: the combo 38.4 MHz fraction halving (EHL B0+, version 12+) is applied to every combo and TBT state, the DP tables included; the ICL TBT PLL's CFGCR registers are taken at ICL index 2 (0x164100/0x164104) | 12.4.3 states the halving in the HDMI paragraph and gives no ICL TBT CFGCR address |
| PLL: Gemini Lake `BXT_PORT_TX_DW5` lane 0 is read at PHY base + 0x514 + 0x400 x channel | The PHY companion gives the group register only |
| PLL: HTI reservations are read on version 12+; the HDPORT DPLL mask bits are the combo PLLs' DPCLKA select ids; the DG2 TC1 MPLLB is PHY E's (`SNPS_PHY_*(4)`, enable 0x46030), as in the 3.2 gap above; Wa_16011069516 is not undone when DPLL0 is disabled | 12.4 gives the HTI register without the versions or bit meaning beyond the companion; the workaround text has no undo step |
| PLL: version 14+ PLLs are not managed by `IntelDisplaySklPll` (`init()` refuses them): their states are computed here, the message-bus writes and the PLL request handshake are the C10/C20/LT PHY sequences of F8 | 12.4.6 puts the programming in 12.6.5/12.6.6 |
| Cursor: `CURCNTR` at 0x70080 and `CURBASE` at 0x70084, modes 0x27/0x22/0x23 (64/128/256 ARGB), 180-degree bit 15, pipe gamma bit 26 and CSC bit 24 before 11, ADL-P arbitration slots [30:28]; a non-square cursor exists on 9-13 only | 12.2.3 names the registers and modes without the encodings (the companion has no CURCNTR row); taken from the reference's `intel_cursor_regs.h` |
| DC balance: the pipe DMC "adaptive DC balance trigger" event id 0x3D; the line-to-µs conversion of the slopes rounds up; the DMC event is switched by rewriting the program's own `DMC_EVT_CTL` word (`IDmcEventControl`) | 12.12 names the event without its id or the rounding; taken from the reference (`intel_dmc_regs.h`, `intel_vrr.c`) |
| VRR: CMRR is applied only with fixed timings on version 30+ and its vtotal uses the document's floor (the reference rounds up); the refresh-rate range check rounds as DRM's `drm_mode_vrefresh`; the evasion end uses the hardware vmin | 12.12 says "20+ with the always-on timing generator" and gives the formula without the rounding of the range check |
| CMTG: the sanitize and disable order (CMTG_CTL off, then the clock select of 14+, then the transcoder's CMTG secondary bit) and that the CMTG vblank IER bits are never set (only IMR changes) | 12.12 describes the CMTG without the order; taken from the reference (`intel_cmtg.c`) |
| FBC version 35 system cache: range 2 MiB (32 x 64 KiB units), tag "use reserved space" (3), base in 4 KiB units; the read-enable bit stays clear on all of version 35 (Wa_14025769978) | 12.16.3 names the register without its values; taken from the reference |
| FBC: the CFB is allocated by the caller's `IFbcStolenMemory` (the stolen-memory allocator is the family unit's); an underrun keeps FBC off until `clear_underrun()` (the caller clears it on the next mode set), and the caller turns FBC off from the underrun report of the interrupt tree (G2) | 12.16.3 / 15.6 give the rule, not who owns the stolen memory |
| Audio: the AUD_CONFIG_BE hblank start count and samples-per-line formulas (FEC 0.972261, 28-clock reserve, the 32/64/96/128 buckets) and their codes 2-5; AUD_FREQ_CNTRL on Tiger Lake / Rocket Lake keeps the firmware value unless it is 8T, pull 2, 96 MHz; AUD_M_CTS_ENABLE is cleared for DP too | 12.16.7 names "the link-clock and hblank calculation" without the formulas; taken from the reference (`intel_audio.c`) |
| Audio: the ELD bytes and the HD audio codec side (the component interface that tells the audio driver the ELD) belong to the audio subsystem; the unit sets presence and leaves ELD invalid until that driver validates it | 12.16.7 describes the display registers only |
| VGA: the miscellaneous output write clears memory enable and colour addressing (bits 1 and 0); without a host bridge config space the decode is taken as on | 12.16.9 gives the steps without the bit values; taken from the VGA standard |
| DSB: the end of a non-posted block writes plain `DSB_CTRL` ENABLE; the `DSB_CHICKEN` bits set for a VRR-safe window (15, 14, 7, 6) and bit 23 for skipped waits; the `DSB_POLLFUNC` wait count unit; Wa_16024917128 padding is applied on every version 30+ GOSUB | 10.1 lists the fields without these choices; read from the companion's field names |
| Flip queues: the second-buffer word of a version 20 entry is taken as id<<29 / size like the first; Wa_18034343758 is read as "version 20, or Panther Lake A0 to B0" | 10.2 shows the version 30 layout only; 16.2 gives the condition in prose |
| DPT: the PTE encoding comes from the family unit (`IDptPages`, MemoryAndSubmission document) | 9.3 leaves the GGTT/PTE format to the memory unit |
| Take-over: DSI transcoders are not read (F17), and on version 14+ a port's PLL is left unknown (the C10/C20/LT state read-out belongs to the F8 PHY sequences) | Their programming layers are not written yet |
| Suspend: the output-level steps (atomic commits, hot-plug live-state check, Type-C early disconnect, OpRegion state, the C10 PLL enable/disable of Wa_14022081154) are calls through `ISuspendHooks` that the upper layers (F7, F9, H1) implement; DC9 is also cleared on a resume this driver did not suspend (firmware may leave it set) | 15.3 / 15.6 describe steps that belong to layers above the core |

## Integration requests

None open.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater --test IntelDisplaySklVbtTest
```

Tests (all host tests under ASan and UBSan): IntelDisplaySklPlatformTest, IntelDisplaySklPcodeTest, IntelDisplaySklPcodeThreadsTest
(four threads on one mailbox), IntelDisplaySklDmcTest, IntelDisplaySklVbtTest, IntelDisplaySklAccessTest,
IntelDisplaySklAccessThreadsTest (four threads on the Dekel window, the message bus and the wakelock wrapper; also run once by hand
under ThreadSanitizer in `build/hosttmp/`, clean), IntelDisplaySklOpRegionTest, IntelDisplaySklVbtPanelTest, IntelDisplaySklPowerTest,
IntelDisplaySklPowerThreadsTest (four threads getting and putting overlapping power domains; also run under ThreadSanitizer, clean),
IntelDisplaySklDbufTest, IntelDisplaySklCdclkTest, IntelDisplaySklDsbTest, IntelDisplaySklTakeoverTest, IntelDisplaySklSuspendTest, IntelDisplaySklCoreTest, IntelDisplaySklInterruptTest,
IntelDisplaySklInterruptThreadsTest (an interrupt thread, a worker running the thread half and two threads changing masks; every
event delivered exactly once), IntelDisplaySklDdcTest, IntelDisplaySklDdcThreadsTest (two threads on each of two AUX channels and two
reading EDIDs over GMBUS; no transfer overlaps, every value read back is the thread's own), IntelDisplaySklPanelTest,
IntelDisplaySklColorTest, IntelDisplaySklTranscoderTest, IntelDisplaySklScalerTest, IntelDisplaySklPlaneTest,
IntelDisplaySklPllComputeTest, IntelDisplaySklPllTest, IntelDisplaySklPllThreadsTest (four Type-C ports switching between their MG PLL
and the shared TBT PLL; the use count and the shared DPCLKA bits stay exact), IntelDisplaySklBandwidthTest (memory decoders, latency,
bandwidth tables computed by hand, point choice, the SAGV and restriction protocols against a pcode model with its failures),
IntelDisplaySklWatermarkTest (levels and allocations computed by hand, vblank check, register writes per version, update order),
IntelDisplaySklVrrTest, IntelDisplaySklFbcTest, IntelDisplaySklFbcThreadsTest (a commit thread enabling, flipping and disabling
FBC against underrun reports from a second thread: once a report has returned FBC stays off until the commit clears it; also run under
ThreadSanitizer, clean), IntelDisplaySklDipTest (with pipe CRC from two threads and the VGA plane),
IntelDisplaySklAudioTest. The DMC and VBT tests
build their images with `tests/FakeIntelDisplaySklDmcImage.hpp` and `tests/FakeIntelDisplaySklVbt.hpp` and run every truncation and
every single-bit flip.

The register headers are regenerated (byte-identical) with `python3 -I generate_registers.py` in the unit folder, and the power-well
tables with `python3 -I generate_power_wells.py`, and the PLL tables with `python3 -I generate_pll_tables.py`.
