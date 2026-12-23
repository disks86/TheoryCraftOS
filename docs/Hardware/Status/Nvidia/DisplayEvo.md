# NVIDIA display engines (NV04 CRTC, EVO, NVDisplay): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo` (manifest `Driver.unit`, name `NvEvo`, namespace `hardware::nv_evo`) is a
**library unit**: it has no `register` line and binds to no device. The display engine is a block inside BAR0 of an NVIDIA GPU, and the
wave 2 family units (NV30NV40, NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal, TuringAndLater) own the PCI function and BAR0; they hand
this unit an `IRegisterSpace` over BAR0, an `ITimeSource`, memory for the display's instance block, push buffers and notifiers
(`INvEvoMemory`) and the video BIOS services (`INvEvoBios`, written against [VideoBios.md](../../Nvidia/VideoBios.md) because VideoBios is
a unit of the same wave). It is built into every kernel image (`arch: all`): discrete GPUs sit on PCIe on every architecture. It is
written from [docs/Hardware/Nvidia/DisplayEvo.md](../../Nvidia/DisplayEvo.md) and its companions `DisplayEvo.Methods.md`,
`DisplayEvo.MethodsNvDisplay.md`, `DisplayEvo.Capabilities.md` and `DisplayEvo.Registers.md`. **It has never run on hardware.**
Everything is checked against register models and a display engine model written from the same document.

Implementation pass 1 of 6 did the generated tables, identification, instance memory, push buffers, engine init and every channel
kind, interrupt decode and the register side of the supervisor (A to F, G1 to G6, H1 to H3). Pass 2 added the interrupt path (fast
routine, deferred work, polling, PMC bits: G7, G8), GPIO with functions, reset and hot plug (O1 to O3), bit-banged I2C on every register
form with port selection from the CCB (N1 to N3), the AUX channel with DPCD access, I2C over AUX, pad modes and AUX interrupts (M1 to M3),
and the backlight (R1). Pass 3 added the supervisor's stage work with the VBIOS script key and the VPLL through `INvEvoBios`, run from
the deferred routine (H4 to H6), the output resources (protocol choice, GM200 routing and OR choice, DAC power and load detection, SOR
power and clocks, the G94 workaround, panel power, PIOR power and clock, RG divider: K2, K4 to K6 and the routing part of K3), the EVO1 transfer unit and watermark
(L5), HDA audio (Q1, Q2) and the head arithmetic (raster, viewport, dither, procamp: I1 to I3). Pass 4 added DisplayPort on the SORs
(`NvEvoDp`): the SOR's DP registers for every implementation, the GF119+ SST watermark and blanking symbols, DP audio, the MST time
slots, and the link training of 12.7.4 with LTTPRs, the VBIOS scripts, rate lists and drive table, the enable with its fall-back over
link configurations, link off and the first-start script (L1 to L4, L6 to L8, the rest of K3), and the core method batches with the OR
SET_CONTROL of every class family (`NvEvoCoreMethods`: K1), and the head methods of every layout (`NvEvoHeadMethods`: I4). Pass 5
added the core init methods and the capability read with the window and head usage bounds and the GB202 tiles (`NvEvoCoreInit`: I5),
cursors and LUTs (`NvEvoCursorLut`: I6, I7), the base, overlay and window flips with the usage bounds, every UPDATE and interlock
encoding and window ownership (`NvEvoPlane`: J1 to J3, J5), and the commit with its notifier waits (`NvEvoCommit`: J4); it also fixed
the 887d core notifier size (NOTIFIER_2, `0x124` words, like 857d; it was taken as `0x54`). Pass 6 added HDMI (`NvEvoHdmi`: the
infoframe packing, AVI, vendor, GCP, ACR, HDMI control for the G84, GT215, GF119, GK104, GV100 and GB202 forms, the GB202 generic
infoframe unit, the GM200+ scrambling register: P1, P2, P4), the SCDC sink side with scrambling in the right order and the FRL
sink-side training (`NvEvoScdc`, `NvEvoFrlTrainer`: P3, V2), CRC capture for every class family with the notifier parser and the
continuous double-buffered capture (`NvEvoCrc`: U1) and the ANX9805 external DP encoder over I2C (`NvEvoAnx9805`: T2); T1 was found
already covered by passes 3 and 4. Pass 7 added the NV04-style display (S1 to S11): register access with the lock, head ownership and
the NV11 owner quirk, sequencer reset, VGA protect and the CR53/CR54 retrace wait (`NvEvoNv04Vga`), the PLL decode and encode for the
one-register, NV30/NV35 folded and two-register forms with the write order, the reference clock with the C51 rule, PLL_COEFF_SELECT and
the NV11 VPLL check (`NvEvoNv04Pll`), the full head state save and load of 6.2 (`NvEvoNv04State`), the VGA timing values and encoding,
the extended state and scanout base, the FIFO arbitration of NV04, NV10, NV20 and C51 with its inputs, DPMS, the cursor, and init,
mode set and fini (`NvEvoNv04Mode`), both load detection methods (`NvEvoNv04Load`) and the PVIDEO and NV04 overlays
(`NvEvoNv04Overlay`), checked against a VGA port model (`tests/FakeNvEvoNv04.hpp`). Pass 8 added DSC (`NvEvoDsc`: the sink
capability decode from DPCD `0x060` and the HDMI Forum SCDS, the encoder capabilities from the c57d+ head capability block, the slice
count, the rate-control parameters and the 128-byte PPS of VESA DSC 1.2 with the RC tables generated into `NvEvoDscTables.hpp`, the DP
and HDMI head method sequences with the HDMI line and hblank values, the sink enable: V1), VRR (`NvEvoVrr`: the 110% rule, the G-SYNC
raster, minimum frame idle, STALL_LOCK on 947d to 987d and c37d+, DISPLAY_RATE, MIN_FRAME_IDLE, the media-VRR raster, the cursor
RELEASE_ELV, the Adaptive-Sync SDP through the AD102 shared generic slot and the GB202 generic infoframe slot, MSA ignore, the HDMI VTEM
payload and its c87d+ head methods: V3), DPMS on NV50+ and suspend and resume (`NvEvoPower`: W1, W2). It also removed the second
definition of `NvEvoOrType` from `NvEvoSupervisor.hpp` (it now takes the one of `NvEvoCoreMethods.hpp`), which kept a file from
including both. Pass 9 added the VBIOS takeover (`NvEvoTakeover`: W3): the boot state of every lit head read from the armed state of
12.3.6 with its OR, DCB output, mode, refresh and on DP the trained link read back from SOR_CLK and DP_CTRL (12.7.3), and the core
methods that restate it word for word (OR SET_CONTROL, raster, the exact clock in Hz, the output resource with polarities, depth and CRC
mode) so the first commit starts no supervisor; for that the armed head and OR words are now decoded for polarities and CRC mode
(`NvEvoHeadState`, `NvEvoOrState`) and `NvEvoRaster` carries `clock_hz`. It added the display object the family units offer upward
(`NvEvoDisplayDevice`: W4, a `FramebufferGpu` and `IMonitorSource`): connectors from the DCB (or RM's displays), EDID over the DDC pins
or I2C over AUX (`NvEvoDdcEdidSource`), the takeover commit, modes as scaler sizes of the lit raster, layouts, refresh; and the GSP-RM
boundary (`NvEvoGsp`: W5): the RM bring-up order of GspRm.md 12.2, the channel push-buffer and object parameters of both RM versions,
user channel IDs and areas, the PUT kept over a free, the display RAMHT with NVIDIA's hash, and RM's displays as outputs and EDIDs. The
next pass added full mode sets (W6, `NvEvoModeset`, `NvEvoRmOutput`): the EDID's detailed timings and the ELD, the attach and detach
core methods, an output engine interface with the host's engine (OR choice and GM200 routing, OR power, panel power, DP training with
the SST values, HDMI with infoframes and scrambling, HDA audio, backlight, and its release) and RM's (DFP_ASSIGN_SOR, AUX and DP_CTRL
with the LTTPR walk, DP_CONFIG_STREAM, HDMI and audio controls), and the display device driving them: an output the VBIOS left dark
lit on a free head, a raster or refresh changed to another EDID timing, a head turned off when a layout leaves it out, each as a
detach commit and an attach commit whose supervisor stages run from the polled interrupt work while the commit waits. See the
checklist for what is open. A review pass made a channel start that times out undo itself (CTRL enable bits and the channel's exception interrupt) and a failed RM bring-up free the display common object and drop the displays it had listed. A second review pass made the GA102+ SOR clock write div2 = 1
for a dual link as well as for high-speed TMDS (12.6.2; it was written for high speed only), and made a DP training that fails on an
AUX or register error mid-hop take the training pattern off the SOR and the hop before it returns (it left TPS1 to TPS4 with scrambling
disabled on the link); NvEvoOutputTest and NvEvoDpTest check both.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host test,
`[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Generated tables (companions; section 5)

- [x] A1 `generate_tables.py` writes `NvEvoMethodsEvo.hpp`: every method, field and named value of the 35 EVO classes (507a to 987d),
      and the notifier structures (core, base, overlay notifiers and capability words)
- [x] A2 the same script writes `NvEvoMethodsNvd.hpp`: the 35 NVDisplay classes (c37a to cc7e) and the software spare layouts
- [x] A3 `NvEvoCapClasses.hpp`: the SF user area classes 9171 to cc71, the capability classes c373 to cc73, the CRC notifier layouts
- [x] A4 `NvEvoRegsNvd.hpp`: the GV100 register file, the TU102 and GA102 differences, the head capability blocks, TU104 PMGR, the HDA
      codecs and the open-gpu-kernel-modules excerpts
- [x] A5 `NvEvoRegisters.hpp`: the EVO-era and NV04 register addresses of section 5 that have no companion table (5.1 to 5.9), as
      functions of the head, OR or channel index

### B. Identification (section 1)

- [x] B1 chipset (PMC_BOOT_0 bits 28:20) to the display, I2C and GPIO implementations of 1.1, including no display (GA100) and the
      GSP-RM requirement (optional TU10x/GA10x, required AD10x/GB20x)
- [x] B2 the classes per chip (1.2): root, core, base, overlay/window, overlay-immediate/window-immediate, cursor; the head method layout
      family (507d, 827d, 907d, 917d, c37d, c57d, ca7d); the capability class
- [x] B3 per-implementation facts used later: DP lane map (12.7.1), PIOR count (12.14.1), HDMI from G84, HDA (12.4.2), TPS3/TPS4 masking,
      push buffer tail bug, push buffer header format, RAMHT size, channel numbering
- [x] B4 resource counts (1.3): NV04 two-head rule by PCI device group, EVO1 `0x610184` masks, EVO2 `0x612004` and `0x022448`, NVDisplay
      `0x610060` / `0x610064` / `0x610074`

### C. Instance memory, RAMHT and ctxdma objects (6.5, 7.5, 9.4)

- [x] C1 RAMHT hash (fold by `bits`, channel XOR), linear probing with wrap, 512 / 1024 entries, entry words
- [x] C2 context word per generation (NV50, GF119, GV100)
- [x] C3 ctxdma object words per generation (NV50, GF100, GF119, GV100) with every documented flag (target, access, privilege, kind,
      compression, partition, page size); the system-memory target codes of GV100 follow the manual (gap listed)
- [x] C4 framebuffer ctxdma arguments by chipset (below 0x80, below 0xc0, below 0xd0, 0xd0+); handles SYNCBUF `0xf0000000`, VRAM
      `0xf0000001`, framebuffer `0xfb000000 | kind`, CRC `0xfc000000 | head << 1 | i`; GB202 has none
- [x] C5 the instance block: RAMHT first, objects after it (16-byte, GV100 32-byte alignment, the GV100 object area from `0x2000`)
- [x] C6 the sync buffer layout (9.4) and the notifier formats: core notifier reset and DONE (507d word 0 / word 1 capabilities, 907d
      CAPABILITIES_4), base/overlay notifier status, NVDisplay notifier status and reset

### D. Engine initialisation and VBIOS hand-over (7.2 to 7.4, 15)

- [x] D1 EVO1 init: capability copies, take ownership from the VBIOS (`0x610024` bit 8, `0x6194e8`, 2 s), instance pointer, interrupt
      enables; fini
- [x] D2 EVO2 init: capability copies, ownership, instance, interrupt enables, the GK104 underflow-reporting fix; fini
- [x] D3 NVDisplay init: ownership (`0x6254e8`), lock pins (TU102: `0x21`), SOR, head and window capability copies (GV100 and TU102
      layouts, `0x64000c` bit 8), IHUB words (4 or 3), FE_LOCK_CAPS, instance (`0x610010` / `0x610014`), interrupt routing; fini
- [gap] D4 the EVO1 PIO ("debug") core channel of xf86-video-nv (7.2): not implemented, see "Open gaps"

### E. Channels (5.5, 6.3, 6.4)

- [x] E1 channel numbering (control and user index) per generation, user area addresses and sizes
- [x] E2 EVO1 DMA channel start (core unstick, push word, `0x10000`, index, PUT enable, saved PUT, `0x13`/`0x01000013`, 2 s busy poll)
      and stop (`0x1010` mask, idle poll, saved PUT)
- [x] E3 EVO1 PIO channel start (`0x2000`, then 1) and stop
- [x] E4 EVO2 DMA and PIO channels (GP102 push registers at `0x611494`)
- [x] E5 NVDisplay core, window and window-immediate DMA channels (64-bit push word, subdevice 1, client `0x40`, idle states) and cursor
      channels; stop
- [x] E6 PIO method writes: wait for FREE (100 ms), then the method registers in the user area

### F. Push buffers (6.4, 10.1)

- [x] F1 header encoding: METHOD, NONINC_METHOD, JUMP, SET_SUBDEVICE_MASK, NOP, with the offset widths 11:2 (EVO), 13:2 (c37x to c87x),
      15:2 (c97b, GB202)
- [x] F2 free space and wrap (6.4): usable size, 12-word tail bug before GV100, GET waits with a 2 s timeout, JUMP to 0, BAR1 flush before
      kicking a VRAM push buffer, PUT
- [x] F3 push buffer decoder and validator (used by the model and the tests), with truncation and bit-flip tests

### G. Interrupts (section 14)

- [x] G1 NV04 to NV4x: per-head vblank, PVIDEO on chipsets 0x10 to 0x40, enable and acknowledge
- [x] G2 EVO1: channel errors (ERROR_ADDR / ERROR_DATA, clear), awaken, vblank, supervisor stages, VBIOS release request
- [x] G3 EVO2: awaken, exceptions (GP102 registers), supervisor, per-head vblank
- [x] G4 NVDisplay: head timing, window / window-immediate / other exceptions, CTRL_DISP (supervisor, VBIOS release, error, awaken);
      TU102+ under GSP-RM (vblank only, `0x611c00`), GB202 enable and re-arm
- [x] G5 exception decode (5.8 types, method, data, code) and acknowledge per generation
- [x] G6 vblank enable and disable per generation
- [x] G7 the fast routine / `DeferredWork` split, polling without an interrupt line, and the PMC routing bits (section 4)
- [x] G8 GPIO edge and AUX plug / unplug / IRQ / done interrupts (12.11.4, 12.13.1, 14.5)

### H. Supervisor (12.3)

- [x] H1 stage decode and release per generation (12.3.2), per-head affected and clock-change flags, writing them 0 after use
- [x] H2 armed and assembly head state per generation (12.3.6): raster, pixel clock, depth (GB202 stride and 1000/1001 bit)
- [x] H3 OR state per generation: head mask, protocol, depth; link mask from the protocol
- [x] H4 the stage work: 1 (OffInt1), 2.0 (OffInt2), 2.1 (VPLL), 2.2 (12.3.3: LVDS override, OnInt2, RG divider, DP TU and watermark, OR
      clock, G94 workaround), 3 (OnInt3 and the stage 3 workaround); a head without an OR (12.3.5)
- [x] H5 the VBIOS script key (12.3.4) through `INvEvoBios`, and the VPLL through `INvEvoBios` (VideoBios.md pll_set)
- [x] H6 run in a context that can sleep: acknowledge in the fast routine, the stage in the deferred work

### I. Heads (12.2, 9.2, 9.3, 7.5)

- [x] I1 timing translation (12.2.1), interlaced and frame-packed modes, VERT_BLANK_DMI
- [x] I2 viewport, scaling and underscan (12.2.3)
- [x] I3 dither (auto rule) and procamp saturation (12.2.4)
- [x] I4 head methods for each layout family: 507d, 827d, 907d, 917d, c37d, c57d, ca7d (view, mode, core surface, head usage bounds,
      dither, procamp, output resource, HEAD_SET_CONTROL `0x31ec6000`); the cursor methods are I6's, the LUT methods I7's, the base
      and overlay usage bounds J1's
- [x] I5 core init methods and the capability read (7.5 steps 4 and 5), window usage bounds, GB202 tiles and physical windows
- [x] I6 cursor images and methods (9.2), cursor PIO position, NV04 cursor conversion
- [x] I7 LUT tables (9.3) for every class, double buffering, the c57d identity OLUT

### J. Planes and commits (10.2 to 10.4)

- [x] J1 EVO base flip methods (507c to 917c) and overlay (507e to 917e), usage bounds
- [x] J2 NVDisplay window flip methods (c37e+), composition, CSC, window-immediate position
- [x] J3 UPDATE and interlock encodings per class
- [x] J4 the commit sequence of 10.3 with the core notifier and flip notifier waits (9.4)
- [x] J5 window ownership (7.5 step 6, 10.3 step 6)

### K. Output resources (12.4 to 12.6)

- [x] K1 DAC, SOR and PIOR SET_CONTROL per class family (12.4.1, 12.14.3), and the method batch that carries core methods to a push buffer
- [x] K2 protocol selection (12.4.2)
- [x] K3 GM200+ output routing read and write, the OR choice policy (NvEvoOutputTest), the disable-link-training script at first start
      (12.4.3, `NvEvoDpTrainer::first_start`, NvEvoDpTest)
- [x] K4 DAC power and load detection (12.5)
- [x] K5 SOR power, SOR clock for each generation (12.6.1, 12.6.2), the G94 TMDS workaround (12.6.3)
- [x] K6 eDP / LVDS panel power through the PANEL_POWER GPIO (12.6.4)

### L. DisplayPort (12.7)

- [x] L1 lane maps, DP_CTRL, pattern, drive, lane power registers per implementation (12.7.1, 12.7.2)
- [x] L2 link rate and lane setup per generation (12.7.3)
- [x] L3 link training (12.7.4) with LTTPRs, TPS3/TPS4 masking, post-cursor2, the VBIOS drive table and DP scripts, the GA100 per-rate script
- [x] L4 enable, disable, bpc choice (12.7.5); the SOR_SET_CONTROL write of enable and disable is K1's
- [x] L5 EVO1 transfer unit and watermark (12.7.6)
- [x] L6 GF119+ SST watermark and blanking symbols (12.7.7)
- [x] L7 MST: DP_CTRL bit 30, VCPI registers (12.7.8); the sink's payload table update is a gap (see Open gaps)
- [x] L8 DP audio enable (GT215 to GF116 per SOR, GF119+ per head) and symbols (G94 to GF116 in the supervisor, GF119+ `sst()`)

### M. AUX channel (12.11)

- [x] M1 transaction (acquire, sink check, auto-DPCD, data, start, status, retries, release) for G94 to GK1xx and GM200+
- [x] M2 I2C over AUX (16-byte chunks, MOT, address-only before / after GF119)
- [x] M3 pad mode (12.11.3) for shared pads

### N. I2C (12.10)

- [x] N1 bit-bang line access for NV04 (CRTC registers), NV4E, NV50 (port table), GF119+
- [x] N2 the bit-bang protocol (start, repeated start, stop, byte with ACK, clock stretching 2.2 ms, bus reset)
- [x] N3 port selection from the I2C/CCB table (12.10.1, 12.10.2) through `INvEvoBios`

### O. GPIO and hot plug (12.13)

- [x] O1 line get / set for NV10, NV50/G94, GF119, GA102; latch
- [x] O2 function lookup and polarity through the GPIO table; reset to defaults (12.13.1)
- [x] O3 GPIO interrupts and hot-plug handling (12.13.2)

### P. HDMI (12.8)

- [x] P1 infoframe packing (12.8.1)
- [x] P2 AVI, vendor, audio infoframes, GCP, ACR and HDMI control per generation (12.8.2)
- [x] P3 SCDC scrambling register (GM200+) and the sink SCDC writes over I2C
- [x] P4 GB202 generic infoframe unit and GCP (12.8.3)

### Q. HDA audio (12.9)

- [x] Q1 audio-capable SOR detection per chip
- [x] Q2 ELD upload, plug and unplug for GT215 to GF116 and GF119+

### R. Backlight (12.12)

- [x] R1 NV40 PMC, NV50 to GT200 and GT215+ SOR PWM; eDP AUX backlight capability (the eDP brightness registers are a gap)

### S. NV04-style display (6.1, 6.2, 7.1, 12.1, 13)

- [x] S1 indexed access, unlock, head ownership with the NV11 quirk, sequencer reset, VGA protect, CR53/CR54 retrace wait (`NvEvoNv04Vga`)
- [x] S2 VGA timing (12.1.2): `nv_evo_nv04_timing`, `nv_evo_nv04_encode_timing`
- [x] S3 extended state and scanout base (12.1.3): `nv_evo_nv04_compute`, `NvEvoNv04Display::set_scanout`; the flat-panel and TV
  encoder values come from the encoder code (see Open gaps)
- [x] S4 pixel PLL decode and encode for every register form, PLL_COEFF_SELECT (12.1.4) (`NvEvoNv04Pll`); new coefficients for a clock
  come from `INvEvoBios::set_vpll` (VideoBios.md's search and pll_set)
- [x] S5 FIFO arbitration NV04, NV10, NV20+, C51 (12.1.5) with the inputs from PFB / PEXTDEV or the nForce PCI words
- [x] S6 full register state save and load (6.2) (`NvEvoNv04StateIo`)
- [x] S7 DPMS (12.1.6)
- [x] S8 hardware cursor (12.1.7): address, enable, double scan, position, the NV40 fix-up; pixel conversion was I6
- [x] S9 analog load detection, both methods (12.1.8) (`NvEvoNv04LoadDetect`)
- [x] S10 init (7.1), the NV11 VPLL quirk, and fini (the saved state restored); step 5 (the VGA font) is a gap, see Open gaps
- [x] S11 PVIDEO overlay (13.1) and the NV04 overlay (13.2) (`NvEvoPvideo`, `NvEvoNv04Overlay`)

### T. External encoders (12.14)

- [x] T1 PIOR power and clock (`NvEvoOutputs::pior_power`, `pior_clock`), PIOR state readback (`nv_evo_read_or_state`), doubled clock
  (`nv_evo_choose_protocol`); EVO1 only, see Open gaps
- [x] T2 ANX9805 DDC, AUX and link training over I2C (`NvEvoAnx9805`)

### U. CRC capture (12.15)

- [x] U1 CRC methods per class, notifier parse, start / stop / continuous capture

### V. Turing and later extras (12.17 to 12.19)

- [x] V1 DSC methods and PPS generation, DP and HDMI sequences (`NvEvoDsc`; FEC enable, the RM capability call and fractional bpp: gaps)
- [x] V2 HDMI FRL: SCDC sink-side training (`NvEvoFrlTrainer` over `INvEvoFrlLink`); the transmitter side is RM's (gap)
- [x] V3 VRR: stall lock, display rate, min frame idle, Adaptive-Sync SDP and HDMI VTEM packets, RELEASE_ELV (`NvEvoVrr`; the RM
  controls and VTEM before c87d: gaps)
- [gap] V4 writeback (12.16): no public source

### W. Power and the upper interface (15, 4.2 of the contract)

- [x] W1 DPMS on NV50+ (15) (`NvEvoDpms`; the head detach is the caller's core commit with `nv_evo_or_control` owner none)
- [x] W2 suspend and resume (15) (`NvEvoPowerState`; the full mode set after resume and the NV04 state save are the caller's)
- [x] W3 the VBIOS takeover without blanking (12.3.6, 7.5 step 7) (`NvEvoTakeover`; interlaced boot modes and EVO1 DAC polarities:
  gaps)
- [x] W4 the display object family units offer upward (`NvEvoDisplayDevice`: `FramebufferGpu`, `IMonitorSource`), with EDID over I2C /
  AUX (`NvEvoDdcEdidSource`); it shows the picture on the heads the VBIOS lit, every mode a scaler size of the lit raster (W6 for the rest)
- [x] W5 the GSP-RM boundary (3.3; GspRm.md 12): every register-level part answers GspOwned (earlier passes), the host sees vblank only
  (NvEvoInterrupt), and `NvEvoGsp` does what stays the host's: the RM bring-up order, channels through RM, the display RAMHT, the
  displays as outputs and EDIDs for the display device (`INvEvoRmDisplay` is the family unit's, encoded with the GspRm unit)
- [x] W6 a full modeset from the display device (`NvEvoModeset`, `NvEvoRmOutput`, `NvEvoDisplayDevice` with an `INvEvoOutputEngine`):
  an output the VBIOS left dark is lit on a free head (OR chosen by `nv_evo_choose_sor` / the GM200 routing, OR power, LVDS/eDP panel
  power, DP training of L4 before the commit with the SST values and the link handed to the supervisor's stage 2.2, HDMI with AVI
  infoframe and GM200+ scrambling before the protocol, HDA plug with an ELD built from the EDID and the backlight after it); a head's
  raster or refresh is changed to one of the monitor's EDID timings (`set_display_mode`, `set_mode`, `set_refresh`, `apply_layout`); a
  head no longer used is turned off (OR owner none, audio and HDMI off, DP script 4, OR powered down, panel off). Each is a detach commit
  then an attach commit (10.3 order: planes and OR owner cleared, then ORs attached, rasters, surfaces or windows, the core UPDATE with
  its notifier), and while the commit waits for the notifier its time source polls `NvEvoIrq`, whose deferred work runs the supervisor
  stages 1, 2.0 to 2.2 and 3 (`NvEvoSuperSink`). Under GSP-RM `NvEvoRmOutputEngine` does the same through RM (DFP_ASSIGN_SOR with the
  other heads' SORs excluded, the sink's DPCD over DP_AUXCH_CTRL, DP_CTRL from the farthest LTTPR down to the sink, 3 tries each, the
  next link configuration when one fails, DP_GET_CAPS and DP_CONFIG_STREAM, SET_HDMI_ENABLE with the AVI infoframe in the SOR's
  registers, SET_ELD_AUDIO_CAPS and SET_AUDIO_ENABLE); the new `INvEvoRmDisplay` calls are in R4. Tested in NvEvoModesetTest (an EVO2
  supervisor and notifier model on GF119, the engine on GF119 and GM204, GV100 lit from nothing) and NvEvoRmOutputTest

## Existing code (gap list)

The contract names existing code for this unit: `NVIDIA/Nvkm/NvDisplay`, `NvDisplayHw`, `NvDisplayMode`, `NvAux`, `NvI2c`, `NvI2cEdid`,
`NvPanelPower`, `NvidiaSecondaryGpu`, `NvidiaNative`, `AMD/DpLinkTrain`, `AMD/Dpcd`. What they cover and what they lack against the document:

| Existing | Covers | Lacks against DisplayEvo.md |
|---|---|---|
| `Nvkm/NvDisplay` (`NvDisplayEngine`) | Probe, VBIOS hand-over, instance block with RAMHT and two ctxdmas, the core channel and one window channel (GF119+), surface programming of a firmware-lit head, polled notifier | NV04 display; EVO1 channels other than the core; base, overlay, cursor and PIO channels; channel stop with saved PUT; GP102 push registers; the 12-word tail rule and wrap (it never wraps a batch larger than one page); interrupts of any kind; exception decode; the GV100 caps area beyond what claim needs; ctxdma flag variants (GF100 form, kind, compression, pages) |
| `Nvkm/NvDisplayMode` (`NvModeSetter`) | GF119+ mode set on one head and one SOR, polled supervisor, DP training through `DpLinkTrainer`, GM200 routing, SOR clocks for GF119 to GA102 | EVO1 (NV50 to GF116) mode setting; DAC and PIOR; LTTPRs, TPS4, post-cursor2, the per-rate scripts of 12.7.4; HDMI infoframes and audio; MST; dither, procamp, LUTs, cursor, overlay; CRC, DSC, VRR; the supervisor in a deferred context |
| `Nvkm/NvAux`, `NvI2c`, `NvGpio`, `NvPanelPower` | AUX transactions, bit-bang I2C for NV50+, GPIO lines for NV50+, eDP panel power | NV04 and NV4E I2C, NV10 GPIO, GPIO and AUX interrupts, GPIO reset to defaults, auto-DPCD, I2C-over-AUX address-only rules per generation |
| `AMD/DpLinkTrain` | A DP training loop (amdgpu's) | The NVIDIA loop of 12.7.4 differs (abort on a lane at maximum swing, try count reset on lane 0 only, LTTPR walk, TPS4, post-cursor2): the unit has its own loop and reuses only `IDpcdAux` and the `Dpcd` parsers |

Structural decision: those classes are written against `nv::INvRegisters` and `nv::INvMemory` and drive the hardware as monoliths (one
class owns the core channel, the instance block and the supervisor). Extending them would need edits to pre-existing files, which the
contract forbids, and the unit could not then be driven through `IRegisterSpace` and the shared test helpers. The unit therefore has its
own layers on `IRegisterSpace` (channels, push buffers, instance memory, interrupts, supervisor, outputs) and reuses the vendor-neutral
helpers (`IDpcdAux`, `Dpcd`, `HdmiInfoframe`, `Edid`). Once a family unit drives the display through this unit, `NvDisplayEngine` and
`NvModeSetter` can be retired by the integrator (integration request R1).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| companions (methods, capability classes, NVDisplay registers) | `NvEvoMethodsEvo.hpp`, `NvEvoMethodsNvd.hpp`, `NvEvoCapClasses.hpp`, `NvEvoRegsNvd.hpp` (generated by `generate_tables.py`) | NvEvoTablesTest | complete |
| 5 register reference (EVO-era and NV04 addresses) | `NvEvoRegisters.hpp` | NvEvoTablesTest, NvEvoEngineTest | complete for the registers the implemented parts use |
| 1 identification, 1.3 counts, 5.5 channel numbering, 6.4 user areas | `NvEvoChip.hpp/.cpp` | NvEvoChipTest | complete |
| 6.5 RAMHT and ctxdma objects, 9.4 sync buffer and notifiers | `NvEvoInstance.hpp/.cpp` | NvEvoInstanceTest | complete |
| 6.4, 10.1 push buffers | `NvEvoPush.hpp/.cpp` | NvEvoPushTest | complete |
| 7.2 to 7.4 engine init and fini, 6.3 channels | `NvEvoEngine.hpp/.cpp` | NvEvoEngineTest | complete against the engine model; a channel start that times out is undone (CTRL enable bits cleared, its exception interrupt disabled) |
| 14 interrupts (decode and acknowledge) | `NvEvoInterrupt.hpp/.cpp` | NvEvoInterruptTest | complete (the deferred-work split, G7, is `NvEvoIrq`) |
| 12.3.2 supervisor flags and release, 12.3.6 armed and assembly state | `NvEvoSupervisor.hpp/.cpp` | NvEvoSupervisorTest | complete |
| 12.3.3 to 12.3.5 stage work, the script key, VPLL; the deferred sink (H6) | `NvEvoSuperStage.hpp/.cpp` (`NvEvoSuperStage`, `NvEvoSuperSink`) | NvEvoSuperStageTest | complete |
| 12.4.2, 12.4.3, 12.5, 12.6, 12.7.6, 12.9, 12.14.2 output resources, DP transfer unit, HDA | `NvEvoOutput.hpp/.cpp` | NvEvoOutputTest | complete for K2, K4 to K6, L5, Q1, Q2 and the routing of K3 (the SET_CONTROL methods are in NvEvoCoreMethods, the first-start DP script in NvEvoDp) |
| 12.7.1 to 12.7.5, 12.7.7, 12.7.8, 12.4.3 first start: DP registers, SST watermark, training, enable and disable | `NvEvoDp.hpp/.cpp` (`NvEvoDpSor`, `NvEvoDpTrainer`) | NvEvoDpTest | complete; the MST payload table update is a gap |
| 10.1 method batches, 12.4.1 and 12.14.3 OR SET_CONTROL | `NvEvoCoreMethods.hpp/.cpp` (`NvEvoMethodList`, `nv_evo_or_control`) | NvEvoCoreMethodsTest | complete |
| 12.2.2 head methods (view, mode, core surface, dither, procamp, output resource, head usage bounds) | `NvEvoHeadMethods.hpp/.cpp` | NvEvoHeadMethodsTest | complete for I4 |
| 12.2.1, 12.2.3, 12.2.4 head arithmetic | `NvEvoHead.hpp/.cpp` | NvEvoHeadTest | complete; the head methods are in NvEvoHeadMethods |
| 7.5 steps 4 and 5 core init methods, capability read (EVO notifier, NVDisplay caps area), window and head usage bounds, GB202 tiles | `NvEvoCoreInit.hpp/.cpp` | NvEvoCoreInitTest (with a GET_CAPABILITIES model on the engine model) | complete for I5 |
| 9.2 cursor methods, PIO position, NV04/NV11 cursor pixels; 9.3 LUT shapes, tables, methods, double buffer | `NvEvoCursorLut.hpp/.cpp` | NvEvoCursorLutTest | complete for I6, I7 |
| 10.2, 10.4 base, overlay and window flips, usage bounds, overlay-immediate and window-immediate position, UPDATE and interlocks, window ownership | `NvEvoPlane.hpp/.cpp` | NvEvoPlaneTest | complete for J1 to J3, J5 |
| 9.4 sync-buffer layout and notifier waits, 10.3 the update order | `NvEvoCommit.hpp/.cpp` | NvEvoCommitTest (with a model of the engine's notifier writes) | complete for J4 |
| section 4 PMC bits, the fast routine / deferred work split, polling | `NvEvoIrq.hpp/.cpp` | NvEvoIrqTest, NvEvoIrqThreadTest | complete |
| VBIOS services the unit needs: GPIO and CCB tables, DCB outputs, IED scripts by key, VPLL, LVDS panel data, DAC load value | `NvEvoBios.hpp` (`INvEvoBios`, implemented by the family unit from VideoBios) | `tests/FakeNvEvoBios.hpp` | interface complete for the implemented parts |
| 12.13.1 GPIO lines, functions, reset, power check, edge interrupts | `NvEvoGpio.hpp/.cpp` | NvEvoGpioTest | complete |
| 12.10 bit-banged I2C, CCB ports | `NvEvoI2c.hpp/.cpp` | NvEvoI2cTest | complete against the pin-level slave model |
| 12.11 AUX transactions, DPCD, I2C over AUX, pad modes, AUX interrupts | `NvEvoAux.hpp/.cpp` | NvEvoAuxTest | complete against the AUX channel model |
| 12.13.2 hot plug, DP IRQ_HPD status, 12.12 backlight | `NvEvoHotplug.hpp/.cpp` | NvEvoHotplugTest | complete; eDP brightness writes are a gap |
| 12.8 HDMI infoframes, GCP, ACR, HDMI control, GB202 generic unit, scrambling register | `NvEvoHdmi.hpp/.cpp` | NvEvoHdmiTest (AVI frames from the shared `AMD/HdmiInfoframe`) | complete for P1, P2, P4 and the SOR side of P3 |
| 12.8.2 SCDC (sink scrambling), 12.18.3 FRL sink-side training | `NvEvoScdc.hpp/.cpp` (`NvEvoScdc`, `nv_evo_hdmi_scrambling`, `NvEvoFrlTrainer`) | NvEvoScdcTest | complete for P3 and the sink side of V2 |
| 12.15 CRC capture: point codes, start and stop methods, notifier layouts and parser, continuous capture | `NvEvoCrc.hpp/.cpp` | NvEvoCrcTest | complete for U1 |
| 12.14.5, 12.14.6 the ANX9805: addresses, DDC, AUX, DPCD, I2C over AUX, link training | `NvEvoAnx9805.hpp/.cpp` | NvEvoAnx9805Test (EDID through `AMD/I2cEdid` on both buses) | complete for T2 |
| 3.1, 5.1 to 5.3, 6.1 NV04 chip facts and VGA port access, lock, CR44 ownership, sequencer reset, protect, retrace wait | `NvEvoNv04Vga.hpp/.cpp` | NvEvoNv04Test | complete for S1 |
| 12.1.4, 7.1 step 3, 16 PLL registers, coefficients, reference clock, PLL_COEFF_SELECT, NV11 VPLL check | `NvEvoNv04Pll.hpp/.cpp` | NvEvoNv04Test | complete for S4 and the NV11 quirk |
| 6.2 head state save and load | `NvEvoNv04State.hpp/.cpp` | NvEvoNv04Test | complete for S6 |
| 7.1, 12.1.1 to 12.1.7 timing, extended state, FIFO, DPMS, cursor, init / mode set / fini | `NvEvoNv04Mode.hpp/.cpp` (`NvEvoNv04Display`) | NvEvoNv04Test | complete for S2, S3, S5, S7, S8, S10 (font: gap) |
| 12.1.8 load detection | `NvEvoNv04Load.hpp/.cpp` | NvEvoNv04VideoTest | complete for S9 |
| 13.1, 13.2 overlays | `NvEvoNv04Overlay.hpp/.cpp` | NvEvoNv04VideoTest | complete for S11 |
| the VGA port model (CRTC, CR58, attribute flip-flop, sequencer, graphics, misc, palette, lock, NV11 owner quirk, retrace and blanking timing, DAC sense) | `tests/FakeNvEvoNv04.hpp` | NvEvoNv04Test, NvEvoNv04VideoTest | - |
| 12.17 DSC: sink caps (DPCD, HF-SCDS), encoder caps, slices, RC parameters, PPS, DP and HDMI methods, sink enable | `NvEvoDsc.hpp/.cpp`, `NvEvoDscTables.hpp` (generated) | NvEvoDscTest (PPS values checked against the Linux DRM helper as an oracle) | complete for V1 |
| 12.19 VRR: rules, stall lock, display rate, min frame idle, media raster, RELEASE_ELV, Adaptive-Sync SDP, VTEM | `NvEvoVrr.hpp/.cpp` | NvEvoVrrTest | complete for V3 |
| 15 DPMS (NV50+), suspend and resume | `NvEvoPower.hpp/.cpp` | NvEvoPowerTest (engine model, DP trainer, backlight, panel power) | complete for W1, W2 |
| 7.5 step 7, 12.3.6, 12.7.3 VBIOS takeover: boot state, mode from the raster, DP link read back, restating methods | `NvEvoTakeover.hpp/.cpp` | NvEvoTakeoverTest (G94, GF119, GV100, TU102, GA102 and AD102 register models; NV04 and failure paths) | complete for W3 |
| 4.2 of the contract: the display object (`FramebufferGpu`, `IMonitorSource`), connectors, EDID over DDC and AUX, takeover commit, scaler modes, layouts, full mode sets through an output engine | `NvEvoDisplayDevice.hpp/.cpp` | NvEvoDisplayDeviceTest (FakeNvEvoDisplay with a core notifier model, the I2C wire model), NvEvoModesetTest, NvEvoRmOutputTest | complete (W4, W6) |
| 10.3, 12.3 to 12.9, 12.12, 15: EDID timings and ELD, attach/detach methods, the boot route, the output engine interface and the host's engine, the CCB link provider | `NvEvoModeset.hpp/.cpp` | NvEvoModesetTest (EDID truncation and every bit flip; the engine on GF119 and GM204; the device with an EVO2 supervisor model; GV100 from dark) | complete (W6) |
| 3.3, GspRm.md 12.2 to 12.4: RM bring-up, channels through RM, user areas, display RAMHT, RM displays as outputs and EDIDs | `NvEvoGsp.hpp/.cpp` (`INvEvoRmDisplay` implemented by the family unit) | NvEvoGspTest (a recording RM double; the display device on RM; a failed bring-up frees the common object and keeps no displays) | complete (W5) |
| GspRm.md 12.4: the mode set through RM (SOR assignment, AUX, link training with the LTTPR walk, stream, HDMI, audio) | `NvEvoRmOutput.hpp/.cpp` | NvEvoRmOutputTest (an RM double answering AUX from `FakeNvEvoDpSink`; the device on AD102) | complete (W6) |
| the SCDC sink model (registers, FLT_UPDATE, per-rate lane request scripts, FRL_START) | `tests/FakeNvEvoScdc.hpp` | NvEvoScdcTest | - |
| the ANX9805 model (three register blocks, DDC reads, AUX against a DPCD and an EDID EEPROM, training) | `tests/FakeNvEvoAnx9805.hpp` | NvEvoAnx9805Test | - |
| the display engine model | `tests/FakeNvEvoDisplay.hpp` | NvEvoEngineTest | - |
| the I2C slave model (pin level, every register form; EDID EEPROM with segment pointer) | `tests/FakeNvEvoI2c.hpp` | NvEvoI2cTest, NvEvoAuxTest | - |
| the AUX channel model (grant, transaction, DPCD, I2C over AUX) | `tests/FakeNvEvoAux.hpp` | NvEvoAuxTest, NvEvoHotplugTest | - |
| the DP sink model (DPCD, up to eight LTTPRs, clock recovery and equalisation responses) | `tests/FakeNvEvoDpSink.hpp` | NvEvoDpTest | - |

## Never run on hardware

Nothing in this unit has run on an NVIDIA GPU. No QEMU machine models an NVIDIA display engine. The unit is a library: no kernel image
reaches it until a family unit includes it (wave 2) and the integrator lists both in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| GV100+ ctxdma system-memory target codes: the manual (2 non-coherent PCI, 3 coherent PCI) is followed, Linux swaps them | Document 6.5 and section 19 "Needs a hardware test"; only VRAM ctxdmas are used by the unit so far |
| EVO CHAN_CTRL bit 12 at teardown is written as 6.3 says; its meaning (ERRCHECK_WHEN_DISCONNECTED) is an inference | Document section 19 "Needs a hardware test" |
| NV50 fini leaves `0x61002c` / `0x610028` as Linux does | Document 7.2 and section 19 "Needs a hardware test" |
| GF100 ctxdma flags5 value 2 (word 5 bits 16+) is written as Linux does; its meaning is unknown | Document section 19 "No public source" |
| `0x64000c` bit 8 is set on TU102+ as Linux does | Document section 19 "Not needed by a driver" |
| EVO1 PIO core channel (xf86-video-nv's debug mode, `0x610300`, `0x610380` to `0x61038c`) is not implemented | Document section 19 "Not needed by a driver": the DMA channels of 6.3 replace it |
| The ctxdma object class word of the NV50 and GF100 forms (the document's "class" field in flags0) is `0x3d` (in-memory DMA object) | The document names the field but not its value; resolved from the reference tree. Needs a hardware test |
| The RAMHT hash is masked to the table size; the document's formula can reach past the table for user indexes of 16 and more (512 entries) or 32 and more (1024 entries) | Document 6.5 gives no rule for it; needs a hardware test with a window channel above 31 or an EVO2 GP102 cursor |
| NVDisplay PUT and GET are written and read as byte offsets (6.4); the c37a/c37b class headers name the field `9:0 PTR`, which may be in words | Document 6.4 and the companion disagree in form; the byte reading matches 6.4 and Linux. Needs a hardware test |
| GT200 is treated as having two SORs with the NV50 state address (5.4 "NV50 to GT200"); table 1.3 says "G94+: 4" by chipset order | The document is ambiguous for GT200 (chipset 0xa0, display based on G84's SOR block) |
| NVDisplay init sets the head bits of SYS_CAP (`0x640000` bit h) as 5.10 describes; 7.4 lists only the SOR bits | Document 7.4 and 5.10 differ; 5.10's layout is followed |
| EVO1 channel error and awaken interrupts exist only for channels 0 to 4 (`0x610020` bits 20:16 and 4:0); the PIO channels (5 to 8) get none | Document 5.4 and 14.2 |
| EVO1 interrupt service writes the VBIOS release bit (8) of `0x610024` back with the other bits | Document 14.2 lists no acknowledge for it; 5.4 says to write the bits back |
| The loongarch64 compile prints "warning: triple-implied ABI conflicts with provided target-abi 'lp64s', using target-abi" twice per source (78 for the 39 sources of this unit) | `cmake/` flags of `build-loongarch64`; the warning comes from the compiler driver over the build's flags, not from the unit's code. x86_64, aarch64 and riscv64 compile with 0 warnings |
| Writeback (12.16) | Document 12.16 and section 19 "No public source": no class, method set or notifier is published |
| The display engine model is a second reading of the document, not hardware | No NVIDIA GPU or QEMU model available |
| The I2C slave model and the AUX channel model were written by the same agent as the driver code, from the document; they are not an independent reading | Contract 7.2 asks for an independent model for large parts; none was available in this pass. Their assumptions are listed at the top of each file |
| GM200 AUX grant: the wait uses mask `0x07000000` (bits 26:24) | Document 12.11.2 gives the GM200 busy and request masks but the grant mask only for G94 (`0x03000000`); 12.11.1 gives the GM200 field as 26:24. Needs a hardware test |
| AUX channels before GM200: 4 (`0xe4c0 + ch * 0x50`, ch 0 to 3) | The document names 8 channels for GM200 only; 4 matches the 4 SORs of G94 and the pad register layout. Needs a hardware test |
| GF119 (and GF117's absent) AUX interrupt registers: GF119 uses `0xe068`/`0xe06c` | 12.11.4 lists "G94 to GF116" and "GK104+"; 5.9 puts GF119 in the GK104+ column only "(GK104+)". The G94 form is taken for GF119. Needs a hardware test |
| Auto-DPCD (GK110+) is set again at release only when it was on before the transaction | 12.11.2 step 11 says "if it was cleared in step 3"; the unit reads that as "if it had been on" |
| I2C over AUX: an ACK to a write is taken as every byte accepted; the write-status request (type 2, REPLY_M) is never sent | The document names the request and the REPLY_M field but gives no rule for when a source sends it |
| I2C over AUX before GF119: an empty message (a probe) answers Unsupported | 12.11.2 says the start/stop "is emulated in software" before GF119 without saying how; data-carrying messages work (MOT on all but the last chunk) |
| A hybrid pad's index is the AUX channel number of its CCB entry | 12.11.3 numbers pads but does not say how a CCB entry names its pad; the pad registers are the AUX block's `+0x40`/`+0x4c`, which fits |
| NV04 bit-bang: the drive CRTC register is read, bit 5 (SCL) or 4 (SDA) changed, bit 0 set, other bits kept; the caller must have unlocked the extended CRTC registers (CR1F, `NvEvoNv04Vga::set_locked` or `NvEvoNv04Display::init`) | 12.10.1 gives only the bits |
| NV10 GPIO: the direction flag D is written as given (VideoBios.md's open question whether bit 1/bit 4 is OE or its inverse) | VideoBios.md "Needs a hardware test" |
| NV10 GPIO reset to defaults answers Unsupported | 12.13.1 and VideoBios.md give reset forms for NV50 and GF119 only |
| GPIO on GF119 interrupt registers follow G94 (`0xe054`/`0xe074`) | VideoBios.md "GF119: as G94"; DisplayEvo.md 5.9's GF119 column lists only the GK104 registers |
| No PMC bit for GPIO/AUX before NV50 | Section 4 and 14.5: "the Linux driver lists no interrupt bit for them before NV50"; NV10 GPIO edges are serviced only through poll() |
| GA10x+ interrupt-tree leaf 4 and TU102+ GSP-RM vectors are decoded by the family unit, which passes the PMC-style bits to `NvEvoIrq::fast()` | Section 4: the tree belongs to MemoryAndFifo.md and GspRm.md |
| The fast routine admits one caller at a time (atomic flag); a second caller (another core, poll()) returns at once and relies on the level-triggered line or the next poll | Contract 3.11 allows only atomics in the fast routine |
| eDP AUX backlight: only the capability check (DPCD `0x701` bit 1, `0x702` bit 2) is implemented; setting the brightness over AUX is not | Document 12.12 names the capability bits but not the brightness, mode or enable registers; they are in the eDP specification, which the document does not cover |
| SOR backlight forms: `probe()` reports the block present; whether a panel's backlight is wired to the SOR PWM is not detected | 12.12 gives a presence rule only for NV40 |
| DP IRQ_HPD: DPCD `0x200`..`0x205` are read and reported; the service IRQ vector is not cleared and MST sideband messages are not read | Clearing belongs to the handler of each request; MST sideband is L7 (needs the MST protocol, document 12.7.8) |
| OR clock (12.6.2) is chosen from the head's pixel clock; a dual-link or deep-colour SOR clock is not derived | 12.6.2 gives the speed rule in pixel clock only |
| GF119+ DP watermark written with mask `0x0800003f` (bit 27 and bits 5:0), NVDisplay with `0x0c00003f` | 12.7.6/12.7.7 give the value written, not the mask of the other bits. Needs a hardware test |
| GM200 routing: a SOR's link mask is read as one bit per pad sublink from `0x612308 + l*0x80` (`FRONTEND_SOR`), the pad link of an output is its DCB sublink | 12.4.3 gives the register and field, not the mapping of DCB links to pads beyond "link" |
| EVO cursor A1R5G5B5 (format 0) is encoded on EVO1 too | 9.2 lists A8R8G8B8 only for EVO1; the class headers name both values. Needs a hardware test |
| The Kepler (GK104, GK110) cursor limit of 128x128 and the GM107+ limit of 256x256 are a policy from 9.2's chip list | 9.2 gives the sizes per class; the class field allows 256 from 917d |
| LUT entries are rounded from 16 bits with DRM's `drm_color_lut_extract` rule (round to nearest, saturating) | 9.3 gives the encodings (11-bit << 3, 14-bit + `0x6000`, 16-bit) but no rounding rule |
| c57d+ OLUT: a 256-entry gamma is expanded to 1024 by inserting three interpolated entries after each, the last toward itself; the identity ramp is `(i * 0xffff + 511) / 1023`; OLUT_CONTROL SIZE is 1029 (1024 entries, the header and the repeated last) | 9.3 names the 1025-entry interpolated form and the header without the expansion rule |
| The NVDisplay capability read reads the caps area at `0x640000` (5.10); mapping the CAPS object (c373 to ca73) is the family unit's | 7.5 step 5 allocates the object through RM on GSP-RM chips; the area is what the object maps |
| The EVO2 NOTIFIER_3 per-head capability words beyond PCLK_MAX, and the NOTIFIER_2 (857d/887d) head words, are not parsed | 7.5 and 9.4 name only the SOR, clock and head-usable words drivers use |
| GB202 cursor, LUT, notifier and plane surfaces default to the VRAM target | The caller passes the target; 9.1 gives the codes. Needs a hardware test |
| The 907c to 927c base CSC (`0x140` to `0x16c`) is not written; the base uses the head's colour pipe | 10.4 lists no CSC for the base; the reset value is the hardware's |
| Window flips program only single-plane formats (the RGB codes and the packed 4:2:2 YUV codes); semi-planar and planar YUV codes are rejected | 10.4 programs SET_PLANAR_STORAGE(0) and SET_OFFSET(0) only; planes 1 and 2 need the offsets the document does not describe for them |
| c57e+ windows: the CSC stages (CSC00, CSC0LUT, CSC01, CSC10, CSC1LUT, CSC11) are written disabled and a raw 3x4 matrix is rejected (c37e takes one) | 10.4 gives the c37e matrix (SET_CSC_RED2RED and 11 words, 19 bits); the 21-bit coefficient form of the c57e stages is not given |
| Window composition: three blend modes (opaque K1, premultiplied K1 / NEG_K1_TIMES_SRC, coverage K1_TIMES_SRC / NEG_K1_TIMES_SRC), the same factors for match and no-match; the colour key is off | 10.4 lists the methods and "source and destination factors" without the factor table of a mode; the factor names come from the class header |
| From c67e SET_STORAGE has no MEMORY_LAYOUT: pitch or block-linear is the ctxdma's (GA102, AD102) or the ISO address KIND bit (GB202) | Companion tables; a pitch surface on GA102 needs a pitch ctxdma, which the family unit creates (C4) |
| The overlay present control has no immediate mode (BEGIN_MODE ASAP or TIMESTAMP): an async overlay flip is interval 0 | Class header 507e to 917e |
| A flip wait accepts FINISHED as well as BEGUN | 9.4: "poll for status BEGUN"; a flip that has finished has begun |
| The commit resets only word 0 of an EVO core notifier (DONE); the capability words are the capability read's | 9.4 |
| The 12.7.6 transfer unit (EVO1) is also used for the supervisor's DP step on GF119+ | 12.7.7 (the GF119+ SST watermark and blanking symbols, L6) is open; until then the supervisor uses the EVO1 rule, which is what 12.3.3 names |
| DP transfer unit: a link rate whose symbol rate does not exceed the pixel stream is rejected (BadArgument) instead of programming a TU of 64 | 12.7.6 has no rule for an over-subscribed link |
| GT215 HDA presence is written without bit 31 | Document 12.9 |
| GF119+ HDA codec block handles heads 0 to 3 | 12.9 gives the per-head stride for four heads only |
| PIOR power and clock exist on EVO1 only; later generations answer Unsupported | 12.14.1 lists PIORs only up to GF116 |
| NVDisplay OR depth codes other than 1 and 5 are taken as 24 bpp, EVO code 0 as 24 bpp | 12.3.6 lists the codes used by the supervisor's DP and LVDS steps only |
| The LVDS link and depth override (12.3.3) also feeds OnInt3's flags | 12.3.3 names it for 2.2; the same script table key is used at stage 3 |
| A head whose new pixel clock is 0 gets no VPLL call | 12.3.3 2.1 does not say what a head being switched off does with the VPLL |
| VERT_BLANK_DMI is 0 when the vertical blank is shorter than two lines | 12.2.1 subtracts 2 lines without a rule for a shorter blank |
| DP training with LTTPRs: the SOR's drive levels are programmed while training the repeater next to the source (the highest-numbered one, trained first), not while training the sink | 12.7.4.2 step 3 says "for the sink (not for intermediate repeaters)", which only holds without repeaters; the electrical link the SOR drives ends at the first repeater. Resolved from the reference tree (Linux programs the SOR when the hop being trained is the LTTPR count). Needs a hardware test with an LTTPR |
| DP_PATTERN (`0x61c110`, `0x61c12c`), DP_POWER_TRIGGER (`0x61c034`) and DP_AUDIO (`0x61c1e0`) are at the SOR base without the sublink offset; DP_CTRL, the drive, pre-emphasis, post-cursor2 and lane power registers take it | The 12.7.2 table heads every register "(+ loff)", but DP_PATTERN_B exists for sublink B, which only makes sense without it; resolved from the reference tree |
| GF119 to GK1xx DP_PATTERN is written with mask `0x1f1f1f1f` as 12.7.2 gives it | The reference tree masks `0x0f0f0f0f` before GM107; the pattern codes fit both. Needs a hardware test |
| MST: the sink's payload table update (DPCD `0x1c0` to `0x1c2`, `0x2c0`, the ACT) and the sideband messages that allocate a stream's PBN are not in the unit | 12.7.8 names the update as "the DP 1.2 MST sideband protocol" without describing it: it is vendor-neutral DisplayPort topology management, which belongs to a shared DP MST layer (no such layer exists; integration request R2). The unit programs the source side (DP_CTRL bit 30, VCPI slots and PBN) |
| DP enable tries only the standard rates (RBR, HBR, HBR2, HBR3); the eDP intermediate rates are trained only when the caller passes them (or an eDP 1.4 rate index) to `train()` | 12.7.5 says "pick rate and lanes" without a rule for the eDP rate table (DPCD `0x010`), which the document does not cover |
| DP enable orders link configurations by bandwidth, more lanes first on a tie, and skips those that cannot carry the mode at the chosen bpc | 12.7.4 step 8 says only "retry with a lower rate or fewer lanes" |
| OR SET_CONTROL: a pixel depth or sync polarity asked for on a class whose method has no such field (507d and 827d depth; every polarity and depth from 907d) is not encoded rather than rejected; from 907d they go in HEAD_SET_CONTROL_OUTPUT_RESOURCE (I4) | 12.14.3: "a driver should leave bits 19:16 zero before 837d"; 12.2.2 moves the fields to the head |
| OR SET_CONTROL on 507d to 887d: SUB_OWNER is always 0 (none) and the 857d PIXEL_REPLICATE_MODE, the 907d+ PIXEL_REPLICATE_MODE and the DAC INVALIDATE_FIRST_FIELD stay 0 | 12.4.1 lists the fields drivers use (owner, protocol, polarities, depth); no driver the document cites sets the others |
| NVDisplay interlace: HEAD_SET_CONTROL STRUCTURE = 1 and the second-field blank at core `0x2074 + h*0x400` (end << 16 \| start), written only for interlaced modes | Document 10.1 and section 19: NVIDIA's headers define neither; the unit follows the Linux encoding the document records. Needs a hardware test |
| The 507d/827d core surface PARAMS: PART_STRIDE 256 and (827d on) SUPER_SAMPLE X1, GAMMA linear are written 0; HEAD_SET_OFFSET and VIEWPORT_POINT_IN use index 0 of their two-word arrays | 12.2.2 `core` gives these values; the second words (stereo right eye) are not used by any driver the document cites |
| ca7d pixel clocks of 2^31 Hz and above go in HEAD_SET_PIXEL_CLOCK_FREQUENCY_HI (bits 3:0 = Hz >> 31); the 0x2074 word and HEAD_SET_CONTROL are written at the ca7d head stride (0x800) as on c37d | The companion names the HI methods; 12.2.2 gives the stride; GB202 interlace is untested anywhere (section 19) |
| VERT_BLANK_DMI above 4095 µs is clamped to 4095 | 12.2.1: "an underestimate is safe"; the field is 12 bits |
| The first clock-recovery round of each hop drives level 0 (swing 0, pre-emphasis 0) | 12.7.4 step 6.1 does not say what the first drive is; every hop starts from the minimum |
| HDMI infoframe blocks on GK104 to GP10x and GV100+ are per head (SF area `0x690000 + h*0x400`, `0x6f0000 + h*0x400`), G84 per head, GT215 to GF116 per SOR, GF119 per head | 12.8.2 says "per SOR" in one place; the addresses it gives are head-strided. Needs a hardware test |
| GV100+ HDMI control is `0x6165c0 + h*0x800` with mask `0x401f007f`; MCP89 uses the GT215 form | Taken from 12.8.2's table rows; MCP89 is not named there, it has the GT215 display. Needs a hardware test |
| HDMI control MAX_AC_PACKET = (h_blank - 74) / 32, clamped to 0 to 31 | 12.8.2 gives the formula without the clamp; the field is 5 bits |
| The vendor infoframe is limited to 10 bytes (subpack 0 only, header + 7 bytes); the GB202 generic unit takes up to 31 bytes | The register layout of 12.8.2 has one VSI subpack pair; longer vendor frames (HDMI Forum VSIF) do not fit |
| `NvEvoHdmi::enable` writes the infoframes before the HDMI control word | 12.8.2 lists the units without an order |
| Under GSP-RM the host writes AVI, vendor and GCP; enable, disable, ACR, HDMI control and scrambling answer GspOwned | 12.8.3 leaves the split open; the one fact (infoframes and GCP written by the host on GB202) was read in the Linux reference tree (gb202 `gsp.` hooks), not copied |
| GB202 AVI uses the GV100 SF layout | Not in 12.8.3; from the Linux reference tree. Needs a hardware test |
| SCDC TMDS_CONFIG `0x20` and SCRAMBLER_STATUS `0x21`; the sink is written before the source SOR | Not in the document; from the HDMI 2.0 SCDC register map as in `drm_scdc.h`. The order follows the HDMI 2.0 rule that the source starts scrambling after the sink is set |
| FRL training: 220 ms for FLT_READY and for training, 200 ms for FRL_START, three timeout retries with 200 ms pauses, then TrainingFailed without lowering the rate; reserved lane requests 9 to 13 keep the previous pattern | 12.18.3 gives the steps but not every timeout or the reserved values |
| FRL transmitter side (link rate, patterns, FFE, the start) is behind `INvEvoFrlLink`; nothing in the unit programs it | The registers are RM's (12.18.3); a GSP-RM call implements the interface in the family unit |
| FEC for HDMI FRL and DP DSC is not enabled by the unit | RM's (12.17); no public register |
| CRC `flipped()` answers NoSpace (after draining what fits) when the caller's array is smaller than the entries of the old buffer; the GB202 notifier address needs 4 KiB alignment | 12.15 does not say what to do with a short array; the alignment follows from the HI/LO split |
| PIOR power, clock, state readback and the doubled clock (the ANX9805 path) exist for EVO1 (G80 to GF116) only | 12.14.2 gives the PIOR registers for EVO1 only; the DCB 4.x specification deprecates the ANX9805 from Fermi on |
| ANX9805 DDC: a read is limited to 255 bytes (one length register written, `0x45` = 0) | 12.14.6 step 4 writes `0x45` = 0 |
| ANX9805 I2C over AUX cannot send an address-only transaction (the size field has no zero): Unsupported | 12.14.6: `(size - 1) << 4` |
| ANX9805 GPIO dongle detect (external GPIO type 9) is not read | 12.14.6: no source says which ANX9805 register holds those GPIOs |
| NV04 7.1 step 5: the VGA font (planes 2 and 3 of the 64 KiB VGA window) is not saved | The step applies "if the console needs it": this OS's console is a framebuffer console and never runs VGA text mode on the GPU. Saving it needs the legacy VGA memory window, which the shared layer (contract 3) does not hand a unit; a hand-back to a VBIOS text console after the driver used VRAM at the font's place shows a corrupt font |
| NV04 GeForce4-class chips are the two-head chips other than NV11 (PCI group `0x0110`): NV17, NV18, NV1F, NV25, NV28, NV3x, NV4x; "NV17+" registers (630/634, 8C0, CR42 to CR5B) follow that rule, the CR53/CR54 retrace wait applies to those below chipset `0x20` | 6.1, 6.2 and 16 name "GF4-architecture", "NV17+" and "NV17 and NV18" without one rule; NV11 and NV20 lack registers past CR52 (16) |
| NV04 DITHER_NV11 is saved on chipset `0x11` and on the GeForce4-class chips below `0x20`; TV, flat-panel and FP_DITHER registers from NV10, the dither tables from NV30 | 6.2 step 1 names "NV11 and NV17 class", "NV30+ class" without chip numbers for the others |
| NV04 PLL register form: NV30 and NV35 fold the second stage into the first register; NV31, NV36 and Curie use the second register; NV34 and the others one register | DisplayEvo.md 12.1.4 says "NV31, NV34 and NV40 family" for the second register; NV30NV40.md "Writing a PLL" (the more detailed text) says 0x31, 0x36 and 0x40+, with NV34 single-register. NV30NV40.md is followed. Needs a hardware test on an NV34 and an NV36 |
| NV04 0x680580 one-stage flags exist on NV1x and on Curie above `0x40` | 12.1.4 names NV1x; NV30NV40.md names chips above 0x40 |
| A saved NV04 VPLL is restored by writing its registers (with the POWERCTRL_1 and `0x00c040` steps of NV30NV40.md); a computed one is programmed through `INvEvoBios::set_vpll` | 6.2 says "through the clock code, VBIOS PLL limits"; writing back the exact saved coefficients is the faithful restore |
| NV04 CR1F: the value read at init is written back at fini (the document says "restore the saved value"); CR21 likewise. CR1F's read value and CR21's "special value from the lock helper" are not given | 5.2 and 6.1. Needs a hardware test; the model reads CR1F as 0x03 unlocked and 0x01 locked |
| NV11 owner change: after kOwnerTries (4) rewrites that do not stick, Timeout | Errata 16 says "repeat until the head owner sticks" without a limit |
| CR53/CR54/CR58 are written right after the end of vertical retrace (start, then end, 650 ms each); a retrace that does not come skips them and the load answers Timeout | 6.1 and 16 |
| NV04 VGA load: SR00 is left to the protect (reset held), SR01 is loaded with bit 5 until the protect ends; CR11 is written with bit 7 clear first and last with its value | 6.2 step 4 says "unlock CR11 bit 7 first"; the rest is the standard VGA rule |
| C51 / C512 FIFO: burst 128 and watermark `0x480` are taken as the register values (CR1B = `0x80`, CR20 = `0x80`, CR47 = `0x04`) | 12.1.5 gives the two numbers after the NV20 encoding without saying whether they are encoded; the literal reading is used. Needs a hardware test |
| NV04 arbitration: the loop stops with the last watermark when `extra` reaches 0; a watermark that needs CR47 before NV20 is rejected (BadArgument); NV10 needs fill rate above drain rate and a burst of 16 or more | 12.1.5 has no rule for these cases |
| NV04 load detection (sense method): input status 0 is re-read up to 10 times (100 µs apart) until two reads agree | 12.1.8: "up to the HBLANK oscillation limit" without a number |
| NV17+ load detection: the test-point method is used on GeForce4-class chips; the VBIOS DAC and TV-DAC test values are per-channel 10-bit values replicated into R, G and B; the second DAC's TEST_CONTROL and DACCLK are at `+0x68` | 12.1.8 and VideoBios.md "DAC load detection" (the 'A' table entry is ANDed with `0x3ff`). The TV pin decode is section 19 "Needs a hardware test" |
| NV04 flat-panel timing generator (FP_* registers) and TV encoder values for a digital or TV output are not computed by the unit; `nv_evo_nv04_compute` keeps them from its base state | 12.1.1 step 2 names them without the values; they are in NV30NV40.md ("Digital outputs", "TV encoder"), the encoder side the family unit drives |
| PVIDEO prepare in a state load writes OFFSET_BUFF and UVPLANE_OFFSET_BUFF 0 and LIMIT, UVPLANE_LIMIT = VRAM size - 1 for both buffers | 6.2 step 2: "overlay offsets 0, limits = VRAM size - 1" |
| DSC rate-control tables (RC buffer thresholds, the per bpp / bpc parameter sets) are not in DisplayEvo.md; `generate_tables.py` takes the VESA values from `docs/Hardware/Intel/DisplaySkylakeAndLater.DscTables.md` sections 2 and 4 | 12.17 says RM builds the PPS; the VESA tables are vendor-neutral. Checked against the Linux DRM helper as a host oracle |
| DSC fractional bits per pixel are rejected (BadArgument); only the whole bpp of the table (8, 10, 12, 15 at 8/10/12 bpc) are generated | Fractional targets need interpolated RC sets that no document gives |
| The DPCD DSC capability bytes (`0x060` to `0x06f`) and the HDMI Forum SCDS DSC bytes 11 to 13 are decoded from the DP and HDMI 2.1 standards | Not in DisplayEvo.md; the SCDS byte layout was checked in the Linux EDID parser (reference tree) |
| DSC encoder limits not in the capability block (maximum slices per head, line buffer depth) come from the caller (`max_slices` and `line_buf_bit_depth` of `NvEvoDscEncoderCaps`, left 0 by the capability decode) | 12.17: RM's GET_CAPS control returns them; no register holds them |
| FEC enable and the HDMI FRL capacity computation for DSC are not done by the unit | 12.17 and 12.18: RM's (unpublished SOR registers, RM control) |
| DSC dual mode on c97d+ answers Unsupported | The c97d+ DSC_CONTROL has no MODE field and the document does not say how two heads share one stream there |
| The DSC slice width is ceil(width / slices); the slice height is the caller's choice | 12.17 does not give a rule |
| The GB202 generic infoframe OFFSET field is the slot index; the AD102 shared generic slot's NEW bit is not pulsed | 12.19.6 names the fields without the value of OFFSET (checked in the reference tree's nvhdmipkt) or whether NEW must be written. Needs a hardware test |
| HDMI VTEM before c87d answers Unsupported | Before c87d VTEM goes through RM's SendHdmiInfoFrame control (12.19.7), which has no published register interface |
| RM's VRR controls (display info, the p-state switch, the lightweight supervisor, the ELV block) are not done | 12.19: RM controls without a register interface |
| The core UPDATE is always written with bit 0 (RELEASE_ELV on NVDisplay) set | 10.2: the document says every core update releases the ELV |
| DPMS off turns off only a PANEL_POWER supply this driver turned on; a supply the VBIOS left on stays on | 15 says eDP panels drop panel power through the VBIOS scripts; the unit has no VBIOS script for it beyond the GPIO function (12.6.4) |
| Resume writes the instance block again only when it lives in VRAM and VRAM was not preserved; a push buffer in VRAM restarts at 0 (`fresh_push`) and its contents are the caller's | 15 says "restart at the saved PUT (or at 0 with a fresh push buffer)" |
| An interlaced mode the VBIOS left is read as progressive | 12.3.6 gives the raster words and clock but no structure bit; the takeover restates the armed raster words unchanged, so only VERT_BLANK2 and the STRUCTURE bit of an interlaced boot mode would be rewritten (VBIOS boot modes are progressive in practice) |
| The armed polarities of an EVO1 DAC are not restated | 12.3.6 gives the DAC's SET_CONTROL word; its polarities are in DAC_SET_POLARITY, whose armed copy the document does not locate |
| The polarity and CRC-mode bits of the armed words are decoded with the method layouts (SOR/PIOR_SET_CONTROL bits 12 to 14 on EVO1, HEAD_SET_CONTROL_OUTPUT_RESOURCE on 907d and NVDisplay) | 12.3.6 names only the head mask, protocol and depth fields; the rest is read on the strength of those fields matching the method layout bit for bit (the armed state is the method state). Hardware test: compare the armed words with the VBIOS's methods on one EVO1 and one NVDisplay board |
| Under GSP-RM the display device shows a picture only with an `NvEvoRmOutputEngine` | RM owns the heads and the boot state (3.3); without the engine there is nothing to take over. The mapping of RM's connector location to a connector index is taken as is (GspRm.md 12.2 step 8 gives "connector type and location" without their codes) |
| Full mode sets use only the monitor's detailed timings (EDID base block and CTA DTDs); interlaced and stereo timings are left out; established, standard and CTA VIC timings are offered only as scaler sizes | the document's raster programming (12.2) is for progressive modes taken over or given as full timings; a VIC or standard timing has no sync widths in the EDID (a CVT/DMT/CTA timing generator is shared work, not in this unit) |
| The ELD is built in the HDA ELD version 2 layout (header, CEA revision, name, SAD count, connection type, speakers, manufacturer and product, the monitor name and the SADs) | DisplayEvo.md 12.9 says only "the ELD"; the layout is the HDA specification's. Port ID, latency fields and the HDMI/DP audio sync delay are 0. Check against a real codec: the HDA unit reads it through its pin's ELD data |
| Under GSP-RM the AUX size field, the DP_CTRL reply data and the DFP_ASSIGN_SOR reply list are decoded by the implementer of `INvEvoRmDisplay` | GspRm.md gives the controls and the bit fields but not how `size` counts bytes or where in `sorAssignListWithTag` the display's SOR is; the interface takes plain byte counts and the SOR index |
| Under GSP-RM an eDP panel's power and backlight are RM's (the RM backlight controls are not driven by the engine) | GspRm.md 12.4 lists GET/SET_BACKLIGHT_BRIGHTNESS; the device has no backlight interface upward yet (IMonitorSource has none) |
| External DP outputs (an ANX9805 behind a PIOR) and TV/SDI outputs cannot be lit by a mode set (Unsupported / BadArgument) | the ANX9805 trains through its own I2C registers (`NvEvoAnx9805`, T); its use from the engine needs the encoder's I2C port, which the DCB entry gives but no family unit wires yet. TV and SDI have no OR protocol on chip (12.4.2) |
| A mode set that fails after its detach commit leaves the changed heads off (the failure is reported) | 10.3 detaches before attaching; restoring the old configuration would need a third commit with the old link trained again. The desktop sees the failure and asks again |
| The DP link of a mode set is trained once; a sink's later IRQ_HPD link loss is not retrained by the device | the retraining belongs to the hot plug path (O, 12.13), whose events go to the family unit's sink; the family unit calls `set_display_mode` again |
| A failed RM bring-up frees the display common object but not the hot-plug / DP IRQ event objects of step 9 when only the root display object (step 10) fails | `INvEvoRmDisplay` has no call that frees them (GspRm.md 14.3 allocates them under the subdevice); the family unit frees the RM client at teardown, which drops them |
| `INvEvoRmDisplay` is implemented by no one yet | the family unit encodes the RM controls with the GspRm unit (same wave); integration request R4 (with the output control calls added for W6) |

## Integration requests

### R1: retire the pre-unit NVIDIA display classes once a family unit drives the display through this unit
- File: `src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay.*`, `NvDisplayMode.*`, `NvidiaSecondaryGpu.*`, `NvidiaNative.*`
- Change: route `NvidiaSecondaryGpu` / `NvidiaNative` display bring-up through the family units' use of `hardware::nv_evo` and remove
  `NvDisplayEngine` / `NvModeSetter` when nothing uses them any more.
- Why: two drivers of the same display engine must never run on one GPU.
- Without it: the unit is a library and is not reached by any image yet; the existing classes keep working as before.

### R2: a vendor-neutral DisplayPort MST topology layer
- File: a new shared DP MST helper beside `src/Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp` (or under `src/Hardware/Driver/`).
- Change: sideband message transport, the payload table update (DPCD `0x1c0` to `0x1c2`, `0x2c0`, ACT) and PBN allocation, over `IDpcdAux`.
- Why: DisplayEvo.md 12.7.8 leaves the sink side of MST to "the DP 1.2 MST sideband protocol"; `NvEvoDpSor::vcpi()` and `links(.., mst)`
  program the source side and need it to bring up a stream.
- Without it: single-stream DP works; MST streams cannot be brought up.

### R3: two new `INvEvoBios` methods for the NV04-style display
- File: the family units (or the VideoBios unit) that implement `hardware::nv_evo::INvEvoBios` (`NvEvoBios.hpp`, this unit's interface).
- Change: implement `vpll_limits(head, NvEvoPllLimits&)` (the VBIOS PLL limits of VPLL1/VPLL2, VideoBios.md "PLL limits") and
  `tv_dac_load_value()` (the TV-DAC test value of the DAC load table, VideoBios.md "DAC load detection"; 0 when absent). Also fill the
  new `NvEvoDcbOutput::edp` field: true for a DP entry whose connector table entry is type 0x47 (embedded DisplayPort, VideoBios.md
  connector types), so that a mode set keeps the pad's own SOR for the panel and powers it first (12.4.3, 12.6.4).
- Why: the NV11 VPLL check (7.1 step 3, errata 16) and the NV17+ TV load detection (12.1.8) need them.
- Without it: an implementer of the interface no longer compiles; none exists outside this unit's test fake yet.

### R4: the family units hand the display device up and implement `INvEvoRmDisplay`
- File: the wave 2 family units (NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal, TuringAndLater).
- Change: after the engine init and the core init methods (7.5 steps 1 to 6), read `nv_evo_read_boot_state`, create an
  `NvEvoDisplayDevice` over the core channel, the window channels, the sync buffer and a BAR1-mapped VRAM range, and offer it through
  `IDriverInstance::display()`. For full mode sets give the device an output engine: when the host owns the display an
  `NvEvoOutputEngine` over `NvEvoOutputs`, the `NvEvoSuperStage`, `NvEvoCcbLinks`, the GPIO (panel power) and the `NvEvoIrq` whose
  `NvEvoSuperSink` runs the supervisor. TuringAndLater under GSP-RM: implement `INvEvoRmDisplay` with the GspRm unit's controls,
  including the output control calls (`dfp_assign_sor` = DFP_ASSIGN_SOR 0x731152, `dp_aux` = DP_AUXCH_CTRL 0x731341, `dp_ctrl` =
  DP_CTRL 0x731343, `dp_caps` = DP_GET_CAPS 0x731369, `dp_config_stream` = DP_CONFIG_STREAM 0x731362, `hdmi_enable` =
  SPECIFIC_SET_HDMI_ENABLE 0x730273, `eld_audio_caps` = DFP_SET_ELD_AUDIO_CAPS 0x731144, `audio_enable` = DFP_SET_AUDIO_ENABLE 0x731150),
  and hand an `NvEvoRmDisplay` to the device as its output list and EDID source, with an `NvEvoRmOutputEngine` as its engine.
- Why: the unit is a library; only a family unit owns BAR0, VRAM and the RM client.
- Without it: no NVIDIA display reaches the desktop through this unit (the pre-unit `NvidiaSecondaryGpu` keeps doing it, R1).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo --test NvEvoEngineTest
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/generate_tables.py      # regenerate the tables from the companions
```

Tests (all host tests under ASan and UBSan; single-threaded with `tests/KernelStubs.cpp` unless noted): NvEvoTablesTest, NvEvoChipTest,
NvEvoInstanceTest, NvEvoPushTest, NvEvoEngineTest, NvEvoInterruptTest, NvEvoSupervisorTest, NvEvoGpioTest, NvEvoI2cTest (EDID through
`AMD/I2cEdid`), NvEvoAuxTest, NvEvoIrqTest (DeferredWork pumped, `src/Kernel/Sync.cpp`), NvEvoIrqThreadTest (real threads with
`tests/HostThreads.cpp`: four raising threads and a polling thread; also built by hand with `-fsanitize=thread` instead of ASan/UBSan
and run three times: clean), NvEvoHotplugTest, NvEvoOutputTest, NvEvoSuperStageTest (with `src/Kernel/Sync.cpp`: the H6 path
through a pumped `NvEvoIrq`), NvEvoHeadTest, NvEvoDpTest (against `FakeNvEvoDpSink` and `FakeNvEvoBios`), NvEvoCoreMethodsTest (with the engine model), NvEvoHeadMethodsTest, NvEvoCoreInitTest, NvEvoCursorLutTest,
NvEvoPlaneTest, NvEvoCommitTest, NvEvoHdmiTest, NvEvoScdcTest (against `FakeNvEvoScdc`), NvEvoCrcTest, NvEvoAnx9805Test (against
`FakeNvEvoAnx9805`), NvEvoNv04Test and NvEvoNv04VideoTest (against `FakeNvEvoNv04`), NvEvoDscTest, NvEvoVrrTest (with `FakeNvEvoDpSink`)
NvEvoPowerTest (against `FakeNvEvoDisplay`, `FakeNvEvoDpSink` and `FakeNvEvoBios`), NvEvoTakeoverTest, NvEvoDisplayDeviceTest (against
`FakeNvEvoDisplay` and the I2C wire of `FakeNvEvoI2c`; links `FramebufferGpu`, `Font8x16`, `Monitor/Edid` and `src/Kernel/Sync.cpp`),
NvEvoGspTest (a recording RM double), NvEvoModesetTest (EDID timings and ELD with truncation and every single-bit flip, the attach and
detach methods, the host engine on GF119 and GM204, the display device with an EVO2 supervisor and notifier model, GV100 lit from
nothing; against `FakeNvEvoDisplay`, `FakeNvEvoDpSink` and `FakeNvEvoBios`) and NvEvoRmOutputTest (an RM double answering AUX from
`FakeNvEvoDpSink`; the display device on AD102). The last four also link `AMD/HdmiInfoframe`.

To run the threaded test under TSan:

```
D=src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo
g++ -std=c++20 -O1 -g -fsanitize=thread -I src -I tests tests/NvEvoIrqThreadTest.cpp tests/HostThreads.cpp $D/NvEvoChip.cpp \
    $D/NvEvoInterrupt.cpp $D/NvEvoGpio.cpp $D/NvEvoAux.cpp $D/NvEvoIrq.cpp -pthread -o build/hosttmp/nvevo-tsan/NvEvoIrqThreadTest
```

On real hardware look first at the EDID read on each DCB output (NvEvoI2cBus / NvEvoAux through `i2c_edid::read`), then at the AUX
grant (a Timeout from `NvEvoAux::transaction` means the grant mask is wrong for the chip, see Open gaps).
