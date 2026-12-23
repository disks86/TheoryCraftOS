# Intel display engine, Skylake and later: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater` (manifest `Driver.unit`, name `IntelDisplaySkl`, namespace
`hardware::intel_display_skl`) is the display engine of Intel GPUs from display version 9 (Skylake) to 35 (Nova Lake), written from
[docs/Hardware/Intel/DisplaySkylakeAndLater.md](../../Intel/DisplaySkylakeAndLater.md) and its companions. It is a wave 1 unit: a
library the Intel family units of wave 2 (Gen9Skylake, Gen11IceLake, Gen12XeLP, XeHPG, Xe2Xe3) build on; it has no `register` line
yet (the family units bind the PCI function and hand the display its register space). It is built into the x86-64 image only once
listed in `Units.list`. **Nothing in it has run on hardware**: QEMU emulates no Intel display engine, and everything is tested on the
host against register models written from the document.

State: implementation pass 22 done (wave 1d, pass 1; pass 16 ended the third series of 6). The checklist below is the plan; ticked items are implemented and tested. Pass 1 finished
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
Pass 11 finished F7: the buffer translation tables (generated from the BufferTranslations companion), their selection per platform,
PHY, output and rate with the VBT override, the signal levels written per PHY (Skylake DDI_BUF_TRANS and I-boost, Broxton DPIO, combo,
MG, Dekel, DG2 Synopsys; C10/C20/LT hand over to the F8 PHY layer through `IPhyLevels`), DisplayPort link training (receiver and
LTTPR capabilities, 8b/10b per hop with TPS2/3/4, 128b/132b EQ and CDS, fallback), the DDI register values and steps, the DP enable
and disable sequences of 12.5.2 over `IDdiHooks`, MST with the sink's payload table, HDMI with SCDC, and LSPCON.
Pass 12 finished F8: the Broxton/Gemini Lake DPIO PHYs (12.6.2: PHY power-on, GRC calibration copied from the RCOMP source PHY,
verification of a firmware-initialised PHY, uninit, the DPIO common lane wells, lane optimisation and status), the C10/C20 PHYs
(12.6.5: power-down changes with stuck-transaction recovery, lane reset, the PLL enable with the C10 and C20 message-bus programming
including the C20 context switch and the legacy-mode calibration-bank clear, the PLL request handshake, TBT clocks, LFPS, the version 30
power-save workaround, read-out, and signal levels through `IPhyLevels`), the LT PHY of version 35 (12.6.6: lane reset with the MacCLK,
the PLL programming of the configuration bytes and thirteen groups, the P2P rate update with the PHY pulse status, the default-rate
skip, the transmitter enables by lane rule, disable, read-out, signal levels through `IPhyLevels`), and the DG2 Synopsys PSR lane power
state (12.6.4). Battlemage port A is now a C20 port, as 12.6.5 says.
Pass 13 added the Type-C ports (F9, 12.7: live status per version with the legacy flag fix-up, FIA selection including the Tiger Lake
MODULAR_FIA read, TC-cold blocking per version, connect and disconnect for TBT, the FIA ownership of 11-12, the ADL-P DDI power domain
and TCSS ready wait, the version 14+ TCSS power request and mailbox, pin assignment and lane counts, main-link lane enables, the
firmware read-out with its reset rule, link references; the legacy flags are lock-free because an ICL AUX well asks for them while a
connect holds the port lock) and DSC (F12, 12.10: the source limits per version, the small/big/ultra joiner bpp bounds, slice counts and
engines per pipe, the rate-control parameters from the generated DscTables (sections 3 and 4) and the version 13+ computed path with
native 4:2:0, the derived VESA values, the PPS registers and rate-control registers per engine (DSC A/C on Ice Lake eDP/DSI, per pipe,
DSC2 on Battlemage), DSS_CTL2 engine enables and the DSS_CTL1 joiner enable, the 128-byte VESA PPS and its SDP, the sink's DPCD DSC
capabilities and enable, and the minimum CD clock), and F10b: the interface choice, the source OUI, the Intel HDR and VESA eDP
backlight interfaces over DPCD and the DSI DCS backlight.
Pass 14 added F13 (12.11): the sink's PSR, ALPM and Panel Replay capabilities with their defaults, the ALPM wake times (I/O and
fast wake per version, the version 20+ entry check, the AUX-less wake with the LFPS and silence parameters), the mode decision (Panel
Replay first, then PSR2 with selective fetch or hardware tracking, then PSR1) with every condition of 12.11.1 and its reason, the setup
time and entry setup frames, the SU granularity rules, the guard band, the register values (EDP_PSR_CTL, EDP_PSR2_CTL per version with
the ADL-P wake-code map, EDP_PSR_DEBUG, ALPM_CTL, PORT_ALPM_CTL/LFPS_CTL, PR_ALPM_CTL), the sink enable and disable over DPCD, the
source enable with CHICKEN_PAR1_1 and every workaround of 12.11.3 (undone on disable), activation and exit per mode with the 2 s idle
wait, pause and resume, the 50 ms wait before a pipe update, front-buffer invalidate and flush, the PSR interrupt (error: masked,
disabled, kept off; post-exit: PSR_EVENT), the sink's IRQ_HPD errors, LOBF, and PSR2 selective fetch (12.11.4: the SU area with every
workaround and the early-transport cursor growth, the plane, cursor, PSR2_MAN_TRK_CTL and early-transport registers).
It also did HDCP 1.4 of F16 (12.14.1, 12.14.2 1.4 part): the cipher units per port (below 12) or transcoder, availability (fuse, ports
A-D below 12, never eDP), line rekeying per version, the key load (pcode command 5 on version 9 except Broxton, HDCP_KEY_CONF
elsewhere, five attempts with key clear), An capture, AKSV and An to the receiver, BKSV check and revocation, the 300 ms R0' wait with
three tries, repeaters (KSV list ready within 5 s, topology, revocation of every device, V' through the SHA-1 engine with the M0 splice
for each leftover byte count, padding and length, three tries), MST stream select, the link check (DP BSTATUS, HDMI Ri'), the Kaby
Lake HDMI signalling toggle and the disable. HDCP 2.2/2.3 is left for the next pass.
The unit check passes with 0 warnings.
Pass 15 added the rest of F16 (12.14.3, HDCP 2.2/2.3: the firmware commands over the ME client or the GSC with its pending
resends, AKE with stored km, locality check, session key, repeater topology and stream management, DP and HDMI receiver transports,
MST stream types, link check and re-authentication) and the version 11+ part of F17 (12.15.1): the AFE and port clocks, the escape
dividers with the Alder Lake form, the D-PHY words, time-outs, DSI_TRANS_FUNC_CONF, the transcoder timings for single and dual link,
DSC and command mode with their constraints, DSS_CTL for dual link, the command host (short and long packets with credits, DCS reads
with BTA, dispatch wait, ULPS, command-mode frame updates; it is the `IDsiDcs` of the DCS backlight), the VBT sequence runner, and the
enable (steps 1-23) and disable (steps 1-10) orders with undo on failure.
Pass 16 finished F17 with Broxton/Gemini Lake (12.15.2, `IntelDisplaySklBxtDsi`: the MIPI register header generated from the
DsiRegisters companion, the DSI PLL ratio and control word, the Broxton MIPI clock dividers and the Gemini Lake one-hot escape
dividers, every port register of the prepare step with dual link, the generic FIFO host with reads, the enable with the Gemini Lake
cold/warm paths and the disable, with undo on failure) and the DSI part of the take-over read-out (D8: DSI0/DSI1 on 11+, MIPI ports
A/C with their DSI PLL on Broxton/Gemini Lake). It added H2 (`IntelDisplaySklUserApi`: I915_SET/GET_SPRITE_COLORKEY,
I915_GET_PIPE_FROM_CRTC_ID, CRC capture with its source names and a per-pipe ring fed by the CRC-done thread half) and wired the
72-bit DSC-to-DP interface cap into the MST stream enable (`mst_dpt_max_bpp_x16`). H1 and H3 are left for the wave 2 family units
(see the open gaps).
Review after pass 16: the unit check passes with --clean (65 sources, 0 warnings, 58 tests); the generators reproduce their headers
byte for byte; about a hundred hand-written offsets, fields and sequence steps (flip-queue registers, CHICKEN_TRANS, DPCLKA routing per
platform, the wakelock ranges, the DMC event registers, the HDCP list bounds) match the document; the six threaded tests not yet run
under ThreadSanitizer were run and are clean. Every status enum of the unit (51) is now `enum class [[nodiscard]]`, so no
caller can drop a status, private helpers included; the three roll-back calls of `IntelDisplaySklBxtPhy::init` that ignored
`uninit()` (which fails only for an index already checked) now say so with `(void)`, and a test that dropped a `put()` checks it. H1 remains: the unit is not usable from above until it is written.
Pass 17 (wave 1b, pass 1) wrote H1: `IntelDisplaySklDisplayDevice` (`FramebufferGpu`, `IMonitorSource`, `IPanelOutput`, `ISuspendHooks`,
and every layer hook: power wells with the Broxton DPIO PHY, DC states with the verification after DC exit, CD clock, AUX, GMBUS, the
Cx0 PHY transactions, the interrupt sink) over the host interface `IIntelDisplaySklHost` (`IntelDisplaySklDeviceHost.hpp`: scan-out
memory with its GGTT address, FBC stolen memory, the interrupt line, a service request), with a test double
(`tests/FakeIntelDisplaySklDevice.hpp`); the connector list from the VBT children with EDIDs over GMBUS, I2C-over-AUX or the OpRegion
(`IntelDisplaySklConnectors`); the commit of one output through `IntelDisplaySklModeset` / `IModesetSteps` (`IntelDisplaySklOutput`:
HDMI, DVI, DP SST and eDP with the PPS and the backlight); the take-over at start-up through `keep()` with the plane moved to the host's
surface, and a firmware pipe that cannot be kept switched off first (`IntelDisplaySklOutput::retire`); and on version 14+ the
take-over reads the port's PLL from the C10/C20 or LT PHY (`FirmwarePort::phy`, `cx0`, `lt`, `port_clock`). `kNoPort` and `DdiMode`
now have one definition each (`IntelDisplaySklPlatform.hpp`, `IntelDisplaySklDdi.hpp`; `DdiMode::Reserved` for the reserved code).
After pass 17 the unit check passes with --clean: 68 sources, 0 warnings, 60 tests. Open: H3 (registration, the family units') and
H4 (several displays at once).
Review after pass 17: H4 written (`apply_layout`, `supports_multiple_displays`: one rectangle of one picture per pipe through
PLANE_OFFSET, the set lit together with the CD clock raised once for all of it and each pipe's DBUF range its share of the final split;
a layout that cannot be lit puts the old one back). Fixed on the way: a take-over of two or more lit pipes gave the other pipes a DBUF
weight of 0 (`dbuf_pipe_range` refused it, so every lit pipe was switched off and the device fell back to one mode set), and a resume of
several pipes lit them with overlapping DBUF ranges (each pipe's range was computed as if the pipes after it did not exist); every
commit now passes the final set's widths (`SklPipeWidths`). The commit never powered the DBUF slices its pipe set needs (pipe A alone
uses S1+S2 on version 12-13 and DG2, where the core only powers S1), never wrote `PIPE_MBUS_DBOX_CTL` (12.9.5: for every active pipe
whenever the set changes), and on 13+ left a bus the firmware had joined joined while computing un-joined ranges; all three are now
done, and the slices the last commit no longer needs go off when the pipes stop. `IntelDisplaySklCdclk::set` was given the pipe mask
where it takes the pipe count (DG2's pcode word), and a raise could lower the voltage level another pipe needed. A "current size"
mode entry could keep a stale timing of an earlier mode list. The interrupt events the device does not use (vblank, flip done, CRC for
`IntelDisplaySklUserApi`, ...) were dropped; they now go to `IntelDisplaySklDeviceConfig::events`. The unit check passes with --clean (68 sources, 0 warnings, 60 tests).
Still open after this review (not gaps with an outside cause; listed in the open gaps): the device object does not choose UHBR, MST,
DSC, the joiners, VRR, PSR/Panel Replay, HDCP or LSPCON for a monitor, and lists no MIPI DSI panel as a connector, although each of
those layers is implemented and tested on its own.
Pass 18 (wave 1c, pass 1): the device's commit now chooses DSC, the big and ultra joiners, uncompressed joining and 128b/132b UHBR
links. The plan moved to `IntelDisplaySklOutputPlan.cpp` (`skl_output_plan` with `SklPlanExtras`: the sink's FEC and DSC capabilities
read once per connector with `skl_read_plan_extras`, Thunderbolt mode, the VBT's eDP DSC and joiner permissions): an uncompressed link
is used when one fits (the lowest 8b/10b, then the UHBR rates source and sink share, `skl_source_uhbr_rates` per PHY), else DSC on
the widest link (the engines of the transcoder, FEC on external 8b/10b, the slice count of 12.10, the highest bpp the sink, the joiner,
the 72-bit interface and the CD clock allow), with 2 or 4 pipes when one pipe's width or rate is too much (12.9.5 / 12.10 joiner rules;
`plan_on` tries the next pipes for a transcoder without an engine). The commit (`IntelDisplaySklOutput`) powers and programs every pipe
of a joined set (planes showing their slice, watermarks and DBUF per pipe, DSS_CTL joiner bits through `IntelDisplaySklModeset`), the
DSC engines and their power domain, the sink's DSC enable (DPCD 0x160, undone on failure and on disable), the PPS (DIP or SDP), the
128b/132b DDI mode with its MST master, VC payload and ACT, and FEC. On version 13+ (not DG2) a single pipe A or B now runs with the
MBUS joined (MBUS_CTL join, 1x4 hashing, joined DBOX credits and slice table, the 20+ MDCLK ratio fields), and a joined bus is
un-joined before any other set (the take-over of a joined pipe un-joins after its DBUF update). Tests: IntelDisplaySklOutputPlanTest
(new: source rates, uncompressed and UHBR plans, DSC plans and every refusal, eDP DSC, the big joiner, reading the extras with every
truncation and bit flip) and in IntelDisplaySklDisplayDeviceTest an ICL eDP panel on two HBR2 lanes lit with DSC (engines, PPS,
sink enable, release and a failed training undo it) and an Alder Lake-P device that joins the MBUS for pipe A, keeps it over
suspend/resume and un-joins it on take-over. The unit check passes (69 sources, 0 warnings, 61 tests).
Pass 19 (wave 1c, pass 2): the device's commit now runs self refresh (12.11) on an eDP panel and on a DisplayPort sink with Panel
Replay. The connector's PSR plan (`SklPsrPlan`: the sink's capabilities read at detect with `read_psr_sink_caps`, the VBT's block 9 and
44 values for the panel) goes with the output plan; `IntelDisplaySklOutput::start_psr` (after the light, and after a take-over for the
adopted pipes) makes the decision with the commit's facts (guard band, set-context latency, watermark levels, no VRR/CRC/HDCP/DC3CO),
writes the VSC SDP (`skl_psr_vsc_header`), enables PSR1, PSR2 with hardware tracking or Panel Replay through `IntelDisplaySklPsr` with
the DG2 Synopsys lane-power hooks, and `alpm_configure` writes the 20+ AUX-less `PORT_ALPM_CTL`/`PORT_ALPM_LFPS_CTL`. Every disable,
suspend and panel release stops it first; flips wait for the PSR update window; `present()` sends the front-buffer flush
(`CURSURFLIVE`); PHY transactions and CD clock changes pause and resume it; the PSR error interrupt and the sink's IRQ_HPD errors (the
eDP hot-plug pin is now enabled for its short pulses) keep it off until the next light. The take-over now also switches off what it
cannot keep (7.2): a big or ultra joined set (every pipe with its power domain, DSC engines and DSS_CTL joiner bits), a 128b/132b
stream (VC payload) and MST streams (12.5.5: `VC_PAYLOAD_ALLOC` and ACT on the master's `DP_TP_CTL`, the port kept up until its last
stream, then the sink's payload table cleared and the link taken down with MST off), before the rest is adopted with the DBUF of the
set that stays; a retired port without an AUX channel is still switched off on the source side (`retire()` had skipped the DP link
teardown for every firmware DP port: fixed). Tests (IntelDisplaySklDisplayDeviceTest): PSR1 on an ICL eDP panel (registers, sink
configuration, VSC, front-buffer flush, release and light again, error interrupt), PSR2 with hardware tracking (IRQ_HPD link CRC
error, suspend/resume), the refusals (no VBT PSR, no sink PSR, a NACK on the sink enable undone), the take-over of an MST stream next to
an adopted HDMI pipe, and of an Alder Lake-P big-joiner set. The unit check passes (69 sources, 0 warnings, 61 tests).
Pass 20 (wave 1c, pass 3): PSR2 and Panel Replay selective fetch (12.11.4) are driven from `present()`: the device hands FramebufferGpu's
dirty rectangle to each output (`IntelDisplaySklOutput::present_damage`), which maps it into the pipe, computes the SU area
(`compute_su_area`: Y granularity or DSC slice height, the pipe scaler and version 30 external Panel Replay cases), waits for the
update window, writes `PSR2_MAN_TRK_CTL`, the early-transport registers and plane 1's SEL_FETCH registers, and arms them with the
plane's surface write (20+: the `TRANS_PUSH` frame change); a full update is programmed before the enable (12.11.3) and on every flip,
and stopping self refresh clears every plane's selective-fetch enable. The commit now asks for selective fetch on 12+ (PSR2 on 12-13
no longer needs hardware tracking, Panel Replay gets SU from 14) and SU early transport on 20+. LSPCON (12.5.7) is driven: a VBT child
with the flag becomes an HDMI connector ("HDMI-n") driven as DP; detection probes the chip once (ID, PCON mode, vendor OUI) before
reading the EDID and DPCD over AUX; the plan applies the HDMI sink's TMDS limits (340 MHz without SCDC, the HF-VSDB maximum, HDMI 2.0's
600 MHz, the VBT cap) and refuses DSC and 128b/132b towards the chip; the commit writes the AVI infoframe through the chip's MCA or
Parade window (a failure undoes the mode set) instead of the DIP slot; resume waits for the port's live state and switches the chip
back to PCON. Tests: IntelDisplaySklDisplayDeviceTest (ADL-P eDP PSR2 with selective fetch: the full update before the enable, SU
areas of drawn lines, nothing sent when nothing was drawn, release and relight, the error that keeps it off; an MCA LSPCON from LS
mode to a lit HDMI monitor, suspend/resume with the chip back in LS mode, a resume whose live state never comes; an unknown vendor, a
chip that answers only later, a Parade chip that stays busy and then takes the frame, the board without the flag),
IntelDisplaySklOutputPlanTest (the LSPCON limits) and IntelDisplaySklConnectorsTest (LSPCON children). The unit check passes (69 sources, 0
warnings, 61 tests).
Pass 21 (wave 1c, pass 4): EDID timings beyond the DTDs. `skl_edid_timings` now also takes the timings of DisplayID sections in EDID
extension blocks (tag 0x70; type I timings in 1.x, type VII in 2.x, the CTA DisplayID block 0x81) and the CTA-861 short video
descriptors of CTA revision 3+ data block collections (`skl_cta_vic_timing` on a table generated by `generate_cta_vics.py` into
`IntelDisplaySklCtaVics.hpp`: 129 progressive VICs, native-VIC bytes 129-192 understood), in that order after the DTDs, de-duplicated,
with the preferred timing the first DTD on EDID 1.3+, else the first DisplayID timing marked preferred, else the first native VIC.
The device offers only timings a plan can drive (`drivable`: a mode a monitor names but the source cannot reach is not listed, and
the preferred timing falls back to a drivable one of the same size). eDP MSO (12.5.2) is driven: an eDP 1.4+ panel on version 12+
whose DPCD 0x7A4 names 2 or 4 links (even, no more than its lanes) is split; the overlap comes from the EDID's VESA DisplayID block
(`skl_edid_mso`); the EDID's segment timings become the whole picture (`skl_mso_full_timing`); the plan runs the transcoder on one
segment (`ModesetConfig::segment`, `transcoder_timing()`), every lane, uncompressed, never joined, on the pipes `mso_allowed` names,
with link M/N from the segment clock and data M times the links; `IntelDisplaySklOutput::mso_configure` writes the splitter of
`ICL_PIPE_DSS_CTL1` (cleared when the link goes down or a commit fails); Wa_14014971492 starts the PSR2 SU area at line 0; a firmware
split is read by the take-over and switched off for a mode set of ours. Tests: IntelDisplaySklConnectorsTest (VIC values by hand,
reserved and interlaced codes, the video data block rules, DisplayID type I/VII by hand, both preferred rules, bad checksums, version
and tag mismatches, odd lengths, blocks past their section, capacity, the MSO block and the segment/full timings, every truncation and
bit flip), IntelDisplaySklDisplayDeviceTest (4K60 HDMI 2.0 from a VIC with scrambling, 120 Hz refused, HDMI 1.4 without 4K; a DisplayID
5K DP monitor on HBR3 through suspend/resume and refused on HBR2; an 8K VIC with DSC, FEC and the big joiner on pipes B+C and refused
without FEC; an ADL-P MSO panel with PSR2 selective fetch from line 0, release, relight, suspend/resume, a failed training and the
take-over; four refused splits and a four-link panel without an overlap block). The unit check passes (69 sources, 0 warnings, 61
tests).
Review after pass 21: the unit check passes with --clean; the seven generators reproduce their headers byte for byte; all 284 register
rows of the Registers companion match the generated offsets (checked with a one-off script), and the hand-written MSO, DSS_CTL1,
pcode, CTA VIC and DisplayID facts match the document or the recorded gaps. Two defects in the device object were fixed. (1) 15.6 was
not wired into `IntelDisplaySklDisplayDevice`: no pipe ever had FIFO underrun reporting on (`IntelDisplaySklInterrupts` starts with
it off and nothing called `set_underrun_reporting`), so an underrun was never reported and FBC never reacted to one. The device now
turns reporting on for the pipes of every commit once they run (`light()`, and the adopted pipes after the take-over's postinstall)
and off for a pipe before it is switched off (`stop_all`, `disable_outputs`, `release_panel`), so a mode set re-arms it after the
first underrun masked it. (2) `fifo_underrun()` runs in `service()` before the device lock is taken and used `fbc_` while a commit on
another thread could be replacing it in `update_fbc()`; it now takes the device lock (order device lock, then the FBC instance lock,
as the commit). Tests: `test_fifo_underrun` in IntelDisplaySklDisplayDeviceTest (IMR bit 31 open after the light, the report, FBC off,
a second underrun not reported, re-armed by the next mode set and after suspend/resume) and the new IntelDisplaySklDisplayDeviceThreadsTest
(a commit thread switching modes, an interrupt thread raising underruns through the line and `service()`, a thread re-reading the
connectors and the EDID; run under ThreadSanitizer as well, clean). The device test's stolen-memory fake reuses its space once
everything is released (a bump allocator ran out after many mode sets).
Pass 22 (wave 1d, pass 1), the three defects of the wave 1c review. (1) The built-in MIPI DSI panel is a connector of the device:
`skl_build_dsi_connector` makes "DSI-1" (kind `SklOutputKind::Dsi`, type Internal, listed after an eDP panel and before the external
connectors) from the first VBT MIPI child on a part with DSI (11-13, Broxton, Gemini Lake), with the VBT's panel timing (block 42 or
the generic DTD) as its only mode. `IntelDisplaySklDsiPanel` (new) owns the DSI host, the VBT sequence runner and the engine of 12.15.1
or 12.15.2, plans the panel's timing on a pipe as an `SklOutputPlan` (DSI 0/1 transcoder, AFE / 5 port clock with a combo DPLL state on
11+, the Broxton DSI PLL ratio, DSC from block 56, the pipe bpp of the pixel format), and lights it in the same commits as the DDI
outputs (`light()` with the CD clock for the whole set first): the pipe's wells and PORT_DSI, the pipe DMC, the DSC engines (VDSC PW2
where 12.10.1 puts them), PIPESRC/PIPE_MISC, WM_LINETIME, plane 1's watermarks and DBUF range of the final set, the DBOX credits, the
engine's enable order, periodic frame updates for a command-mode panel (and the DSI TE interrupt in the interrupt configuration), then
plane 1. It implements the engine's hooks: the DDI IO wells, the DPLL acquired for both ports of a dual-link panel with its DPCLKA
mapping and gate, combo lane power, the PPS long packet and compression-mode command of DSC, the backlight (DCS when block 43 says
type 3, else the PWM), and the panel side of the sequences: the native GPIOs of 8.6.7 on 11+ (panel reset on the HPD pin of DDI A/B in
SHOTPLUG_CTL_DDI without touching its write-one-to-clear status bits, AVDD and backlight enable in PP_CONTROL, AVEE and VIO on the
clock and data pins of GPIO(1)/(2)), and every other GPIO, I2C and PMIC element through `IIntelDisplaySklPanelBus` (new in
`IntelDisplaySklDeviceHost.hpp`, the `panel_bus` of the device configuration; integration request below). A DSI pipe the firmware lit
is adopted with the panel's plan when the VBT describes the panel on those ports; release, light again, suspend/resume, set_mode,
layouts and FBC treat the panel like any pipe. `IntelDisplaySklDsi`'s dual-link DSS_CTL1 write is now a masked update (it cleared the
small joiner bit DSC sets before it), and both engines gained `adopt()`. (2) Device tests for version 14+: `tests/FakeIntelDisplaySklXelpd.hpp`
adds the C10/C20 message bus, PORT_BUF_CTL1/2 (SOC PHY ready, D2D, lane resets and power states), PORT_CLOCK_CTL acknowledges, the
version 20 AUX B channel and DP_TP_STATUS (idle done, FEC live, ACT sent) to the device model. (3) `present()` no longer reads FBC
without the lock: it takes the device lock around the dirty rectangle, the FBC nuke and the self-refresh damage, so a present() on
another thread waits for a mode set (which replaces the framebuffer and FBC under the same lock) and the reverse; after
`take_over_for_panic()` (an atomic flag, FBC switched off) it only tries the lock and does nothing when a stopped core holds it.
Tests: IntelDisplaySklDisplayDeviceDsiTest (new: an Ice Lake tablet panel lit at a cold start with the DPLL, the VBT's DCS writes, the
panel reset GPIO, TRANSCONF of DSI 0, PIPESRC, the line time and the plane; release and light again; a link that never comes ready with
everything undone; the DCS backlight; a command-mode panel's periodic frame updates; a PMIC element without a panel bus (refused,
nothing left on) and with one (the values passed); suspend/resume; a layout of the panel and an HDMI monitor on pipes A and B and back;
present() after a panic take-over; and in IntelDisplaySklDisplayDeviceThreadsTest a fourth thread calling present() during the mode
sets; a Broxton panel through the BXT controller and DSI PLL with its GPIO on the panel bus, released and
lit again) and IntelDisplaySklDisplayDeviceXelpdTest (new: a DP monitor on port B of Meteor Lake and Lunar Lake lit through the C10
PLL over the message bus, the PLL request, PM demand, the transcoder and buffer, and set again; Battlemage's C20 port A with a DP 2.0
monitor that only UHBR10 can carry: 128b/132b EQ and CDS, the 40-bit data path, the VC payload and ACT; a PLL that never acknowledges
with nothing left on). The unit check passes (70 sources, 0 warnings, 64 tests). Still covered only in their own layers' tests,
not by a device test: Panel Replay, AUX-less ALPM, the version 20+ `TRANS_PUSH` arming and the LT PHY (version 30+) device path.
Review after pass 22: the unit check passes with --clean (70 sources, 0 warnings, 64 tests); the DSI panel's native GPIOs (HPD pin
bits of `SHOTPLUG_CTL_DDI`, `PP_CONTROL` 0xC7204/0xC7304 bits 0 and 2, `GPIO(1)`/`GPIO(2)` 0xC5014/0xC5018 clock and data bits),
`DSS_CTL1/2` fields, the version 11+ DSI transcoder registers, the audio, HDCP 1.4 and VRR/CMRR/DC-balance offsets were checked
against the document (about 60 values, no difference). The LT PHY device path is now covered: IntelDisplaySklDisplayDeviceXelpdTest
lights the DP monitor on a Panther Lake (version 30, C10) and a Nova Lake part (version 35: AUX power status wait, MacCLK out of reset,
the PLL over the message bus, the P2P rate update and its pulse), with `FakeIntelDisplaySklXelpd.hpp` modelling the version 35
`PORT_BUF_CTL2` pulse status and `PORT_BUF_CTL5`, and `FakeAuxSink` the version 35 AUX power status. IntelDisplaySklDisplayDeviceThreadsTest
with its present() thread was run under ThreadSanitizer (`build/hosttmp/sklrev22`): clean.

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
- [x] D8 Firmware state read-out (7.2): wells, CD clock, PLLs, transcoders (DSI included since pass 16), planes, DBUF (the PHY PLLs of version 14+ come from the Cx0/LT PHY read-outs, see the open gaps).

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
- [x] F7 DDI ports (12.5.1), DP enable sequence (12.5.2), signal levels and buffer translations (12.5.3, BufferTranslations
  companion), link training (12.5.4), MST (12.5.5), HDMI (12.5.6), LSPCON (12.5.7). MST through branch devices further down needs
  the DisplayPort sideband messages (open gap).
- [x] F8 PHYs (combo PHY init/uninit, procmon and lane power-down of 12.6.1 done in pass 4, the ICL AUX lane enable and WA #1178 in the AUX wells of D1): combo (12.6.1), Broxton DPIO (12.6.2), MG/Dekel (12.6.3: PLL in F6, DP mode and levels in F7; the FIA lane count is F9), Synopsys (12.6.4: calibration in D3, MPLLB with dp2_mode in F6, TX_EQ in F7, PSR lane power state here), C10/C20 (12.6.5, including writing the F6 PLL states over the message bus), LT (12.6.6, likewise).
- [x] F9 Type-C ports (12.7): modes, ownership, TC-cold, lane assignment.
- [x] F10 Panel power sequencer (12.16.4) and backlight PWM (12.16.5, PWM controllers and the Broxton utility pin).
- [x] F10b Backlight over DPCD (12.16.5: source OUI, Intel HDR interface, VESA eDP interface) and DSI DCS backlight (the DCS
  commands go through `IDsiDcs`, which the DSI host of F17 implements).
- [x] F11 Watermarks: memory latency from pcode (12.9.2), computation (12.9.3), SAGV and QGV points (12.9.4), package C-state
  latency (12.9.6).
- [x] F12 DSC (12.10): engines, picture parameters, rate-control tables (DscTables companion), enable with joiners.
- [x] F13 PSR, Panel Replay, ALPM, selective fetch (12.11).
- [x] F14 VRR, CMRR, DC balance (12.12), with the CMTG.
- [x] F15 Colour management (12.13): CSC coefficient format, LUT formats and loading, mode choice.
- [x] F16 HDCP 1.4 and 2.2/2.3 (12.14). HDCP 1.4 in `IntelDisplaySklHdcp` (pass 14); 2.2/2.3 in `IntelDisplaySklHdcp2` (pass 15).
- [x] F17 MIPI DSI, version 11+ and Broxton/Gemini Lake (12.15, DsiRegisters companion). Version 11+ (12.15.1) with its DSC path in
  `IntelDisplaySklDsi` (pass 15); Broxton/Gemini Lake (12.15.2) in `IntelDisplaySklBxtDsi` and the take-over read-out of the DSI
  transcoders (pass 16); the panel as a connector of the device object (`IntelDisplaySklDsiPanel`, pass 22).
- [x] F18 DSB (10.1, 12.16.2), flip queues (10.2), DPT (9.3).
- [x] F19 FBC (12.16.3), infoframes and SDPs (12.16.6), audio (12.16.7), pipe CRC (12.16.8), legacy VGA plane (12.16.9).

### G. Power management and recovery (section 15)

- [x] G1 Suspend, resume and runtime suspend (15.3), DC9.
- [x] G2 FIFO underrun reporting and recovery, display reset (15.6). Reporting (mask after the first underrun, version 35 debug
  registers, re-enable after a mode set) is in `IntelDisplaySklInterrupts`; FBC off on underrun and the display reset in `IntelDisplaySklSuspend`;
  the device arms reporting after each commit and masks it before a pipe stops (review after pass 21).

### H. Upper interface and registration (contract 3.14, 4.2)

- [x] H1 `IGraphicsProcessingUnit` (through `FramebufferGpu`), `IMonitorSource`, `IPanelOutput` offered to the family units:
  `IntelDisplaySklDisplayDevice` over `IIntelDisplaySklHost` (pass 17). Its parts, each tested:
  - [x] H1a the host interface and its test double: scan-out memory (CPU view, GGTT address), `IFbcStolenMemory`, the interrupt
    line (attach/detach, a routine the line calls), a service request for the thread half. No `IDptPages`: the device scans out a
    linear surface, which never uses a DPT (9.3).
  - [x] H1b connectors from the VBT children (one per DDI; eDP, DP, DP++, HDMI, DVI; names "eDP-1", "HDMI-1"; the default pin pairs of
    12.16.1 for the defaults of 8.6.6), EDID over AUX (I2C-over-AUX), GMBUS (DP++ and TMDS) or the OpRegion for an eDP panel, through
    `i2c_edid`; detailed timings, polarities, the preferred one and the HDMI / HF vendor blocks.
  - [x] H1c take-over at start-up: read, `keep()`, the lit pipes adopted with a plan made from the firmware state (timings, port
    clock, M/N), the plane pointed at the host's surface, no mode set; a pipe on a port no connector names is switched off first.
  - [x] H1d mode sets through `IntelDisplaySklModeset` and `IModesetSteps`, with the CD clock raised, PM demand on 14+, the PLL
    (manager below 14, Cx0/LT PHY from 14), the port (HDMI enable with SCDC and infoframes, DP link and training, eDP panel power),
    watermarks and the plane; every failure undone.
  - [x] H1e `IPanelOutput` on the PPS and the backlight (light, release, the failure kinds: no panel, busy, no EDID, power, training).
  - [x] H1f `ISuspendHooks` driving `IntelDisplaySklSuspend` (outputs saved, disabled and restored on the host's surface, work flushed,
    interrupts off and on, Type-C early disconnect, the OpRegion adapter state, Wa_14022081154 over the C10 PHYs).
  - [x] H1g on 14+ the Cx0 / LT PLL read-outs feed the take-over.
  - [x] H1h `IntelDisplaySklBxtPhy` plugged into `IPowerWellHooks` (`dpio_common_power` / `dpio_common_enabled`).
  - [x] H1i host tests: IntelDisplaySklDisplayDeviceTest (Ice Lake model) and IntelDisplaySklConnectorsTest.
- [x] H4 several displays at once (`supports_multiple_displays`, `apply_layout`): one pipe per monitor, each showing its rectangle of
  one desktop (PLANE_OFFSET), lit as one set (CD clock for all, DBUF split of the final set, slices and DBOX credits); refusals change
  nothing and a failed layout puts the previous one back; suspend/resume and the take-over keep several pipes (review after pass 17).
- [x] H2 Section 17 kernel-to-user interface items the OS has a place for (colour key, CRC capture), in `IntelDisplaySklUserApi`.
- [gap] H3 Registration (only if the unit binds PCI functions itself). The unit binds no PCI function: the wave 2 Intel family units
  find the function, map BAR 0, own the GTT, stolen memory and the interrupt line, implement `IIntelDisplaySklHost`, construct
  `IntelDisplaySklDisplayDevice` and register it (contract 3.14).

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
| 12.5.3 buffer translations (BufferTranslations companion) | `IntelDisplaySklBufTrans.hpp/.cpp`, `IntelDisplaySklBufTransTables.hpp` (generated by `generate_buffer_translations.py`) | IntelDisplaySklBufTransTest | complete: all 53 tables (535 rows), selection for every platform/PHY/output/rate (Skylake ULT/ULX and Kaby Lake, the port A/E tenth level, Broxton, the combo rows of ICL/EHL/JSL/TGL with UY/DG1/RKL/ADL-S/ADL-P with HOBL and low swing, MG, Dekel, DG2, C10, C20, LT), the VBT override of block 57 (C10, C20, EHL/JSL combo; truncations), DP levels from swing and pre-emphasis, maximum swing, HDMI level with the VBT and default entry |
| 12.5.3 signal levels | `IntelDisplaySklSignalLevels.hpp/.cpp` | IntelDisplaySklBufTransTest | complete for versions 9-13 and DG2: Skylake DDI_BUF_TRANS loading (DP entries with the balance leg, HDMI entry 9), TRANS_SELECT, I-boost (VBT or table, the DDI A x4 copy to E, values 0/1/3/7); Broxton PCS calc-init group dance and TX_DW2/3/4 per lane; combo steps 1-6 (keeper, load generator, SUS clock, training off, CL_DW10 HOBL, TX_DW5/2/4/7, training on); MG link params, swing and driver control per TX, clock hub, DCC, PISO calcinit; Dekel through the window with Wa_16011342517 and the ADL-P load generator selects; Synopsys TX_EQ; Thunderbolt mode writes nothing; C10/C20/LT go to the F8 PHY layer |
| 12.5.4 link training (DPCD side) | `IntelDisplaySklLinkTraining.hpp/.cpp` | IntelDisplaySklLinkTrainingTest | complete against a sink model (`tests/FakeIntelDisplaySklDpSink.hpp`): receiver capabilities with the extended field, 128b/132b rates and interval, MSTM_CAP, the eDP rate table (bit flips and truncations), LTTPR detection and transparent/non-transparent mode, the link configuration (LINK_BW_SET or LINK_RATE_SET, lanes, enhanced framing, downspread, channel coding), 8b/10b clock recovery (80 tries, five at one swing, maximum swing) and equalisation (TPS2/3/4 by both ends, five tries) per hop from LTTPR(count) down to the DPRX, per-lane or single levels, 128b/132b EQ (LT failed, time-out) and CDS with the per-hop time-out, the intra-hop wait, the idle pattern, finish(); fallback by rate then lanes |
| 12.5.1, 12.5.2 DDI ports and the DP sequence | `IntelDisplaySklDdi.hpp/.cpp` | IntelDisplaySklDdiTest | complete: DDI_BUF_CTL (width, reversal, DDI-A x4, ADL-P Type-C rate code and ownership, the 11-13 Type-C lane stagger, 14+ data width), PORT_BUF_CTL1 per version, TRANS_DDI_FUNC_CTL/_CTL2 (port select per version, modes incl. 128b/132b, bpc, sync, eDP input, MST master, HDMI scrambling, width, port sync with Wa_16024710867), DP_TP_CTL/STATUS placement, MSA MISC, Type-C DP mode (MG, Dekel with Wa_14018221282), voltage levels, MSO; prepare link retrain on 9 (fixed wait), 10-13 (ADL-P Dekel soft reset) and 14+ (D2D, PORT_BUF_CTL1), patterns, idle wait (port A rule), FEC with the version 30 retries, buffer disable (Broxton 16 µs), DP2 VFREQ, VC payload/ACT, WA #1143, IO select TBT; `IntelDisplaySklDdiLinkSource` (train sets to levels); `IntelDisplaySklDpPort` enable/disable of 12.5.2 per version over `IDdiHooks` with roll-back at every step, and the port half for MST |
| 12.5.5 DP MST | `IntelDisplaySklMst.hpp/.cpp` | IntelDisplaySklMstTest | complete for the first branch: PBN (with the FEC overhead) and slots for 8b/10b and 128b/132b, where MST is offered, the slot table and VC ids, the sink's payload table and ACT, the port up with the first stream (MSTM_CTRL before training) and down with the last, per stream the order of 12.5.5 (clock, M/N, CTL configured first on 13+, VFREQ, ADL-P CHICKEN_MISC_3 D0+/E0+, MSA, CTL enable, VRR, ACT and the sink's ACT, FEC wait on the first stream, FECSTALL in CHICKEN_TRANS, TRANSCONF), the master last, roll-back at every step |
| 12.5.6 HDMI | `IntelDisplaySklHdmi.hpp/.cpp` | IntelDisplaySklHdmiTest | complete: SCDC (TMDS config, scrambling status) over `II2cBus`, the enable order (pre-enable, transcoder, sink scrambling, entry 9, D2D, levels, WA #1143, combo lanes, buffer, the scrambling-status poll reported as `ScramblingNotLive`), the disable with the 100 ms quirk, roll-back at every step |
| 12.5.7 LSPCON | `IntelDisplaySklLspcon.hpp/.cpp` | IntelDisplaySklHdmiTest | complete: dual-mode ID and adaptor type, probe (six ID reads, the expected-mode wait, the switch to PCON, MCA/Parade by branch OUI), resume with the hot-plug wait, HDR byte, the MCA AVI writes with retries and the kick, the Parade 4 x 8-byte blocks with the busy bit, AVI read-back |
| 12.6.2 Broxton / Gemini Lake DPIO PHYs | `IntelDisplaySklBxtPhy.hpp/.cpp` | IntelDisplaySklBxtPhyTest | complete against a PHY model: PHY count, dual channel and RCOMP source per platform, `BXT_P_CR_GT_DISP_PWRON` bits, the enabled check and the verification (DW28, CL2CM_DW6, GRC code copy, GRC_DIS / GRC_RDY_OVRD), init with the source PHY brought up and released, power-good and GRC waits, COMMON_RESET_DIS, uninit, the DPIO common well mapping for `IPowerWellHooks`, lane optimisation (TX_DW14) and lane status |
| 12.6.5 C10/C20 PHYs | `IntelDisplaySklCx0Phy.hpp/.cpp` | IntelDisplaySklCx0PhyTest | complete against `tests/FakeIntelDisplaySklCx0Phy.hpp` and a PORT_BUF_CTL/CLOCK_CTL model: offsets for every version (A/B below 20, the Type-C formula), power-down changes with the pending-transaction bus reset, lane reset, the PLL enable (clock control, reversal, SSC, C10 VDR programming with commit, C20 context A/B with the toggle, the legacy-mode SRAM clear, custom width, serdes/HDMI rate), lane TX disables, VALFREQ and the request/acknowledge, the C10 HDMI P0-P2 workaround, disable, TBT clocks, LFPS (20+), the version 30 power-save workaround, read-out of both PHYs, signal levels (C10 vboost and termination, per-lane cursors) as `IPhyLevels`; every time-out and bus failure |
| 12.6.6 LT PHY (version 35) | `IntelDisplaySklLtPhy.hpp/.cpp` | IntelDisplaySklLtPhyTest | complete against the same message-bus model and a lane model with the pulse status: lane reset (MacCLK rate and reset, PHY mode, PCLK request), the PLL programming (VDR configuration, thirteen groups), the P2P rate update and its pulse, the skip at the default DP 1.62 Gbit/s state, P0 and the transmitter enables per lane rule (DP-alt, pin D, reversal), disable, read-out, signal levels as `IPhyLevels`; every time-out, bus failure and refused hook |
| 12.7 Type-C ports | `IntelDisplaySklTypeC.hpp/.cpp` | IntelDisplaySklTypeCTest, IntelDisplaySklTypeCThreadsTest | complete against `tests/FakeIntelDisplaySklTypeC.hpp` (a TCSS/FIA model with the ownership, ready and mailbox behaviour of each version and a power-domain counter): every mode, connect/disconnect failure, read-out and link reset; four ports from four threads |
| 12.10 DSC | `IntelDisplaySklDsc.hpp/.cpp`, `IntelDisplaySklDscTables.hpp` (generated by `generate_dsc_tables.py`) | IntelDisplaySklDscTest | complete: parameters checked against values worked by hand from 12.10.3 for the table path, the computed path and native 4:2:0, a sweep of every bpp/bpc/format/slice height under UBSan, register packing, PPS bytes, sink capability truncation and bit flips, engine placement and enable/disable against a register model |
| 12.16.5 backlight over DPCD and DSI DCS | `IntelDisplaySklAuxBacklight.hpp/.cpp` | IntelDisplaySklAuxBacklightTest | complete against a DPCD model and a DCS recorder: interface choice, source OUI with the refresh wait, Intel HDR probe/override/level/control bits per mode and version with MaxCLL/MaxFALL, VESA 8/16-bit and luminance control with the enable over AUX or the pin, DCS levels, control bits and CABC ports, every failed transfer |
| 12.6.4 DG2 Synopsys PSR lane power | `IntelDisplaySklSnpsPhy.hpp/.cpp` | IntelDisplaySklSnpsPhyTest | complete: `SNPS_PHY_TX_REQ` per lane, 2 or 3 in [31:30] |
| 12.11.1-12.11.3, 12.11.5 PSR, Panel Replay, ALPM, LOBF | `IntelDisplaySklPsr.hpp/.cpp` | IntelDisplaySklPsrTest, IntelDisplaySklPsrThreadsTest | complete against a register model and the DPCD sink model: capability read with the granularity and latency defaults (every required read failing, bit flips), wake times worked by hand (9, 12, 20 and AUX-less at RBR and HBR2), the decision with each refusal and fallback per platform, register values computed by hand (PSR1 TP codes, PSR2 per version, ADL-P code map, ALPM per mode), sequences of enable/disable/pause/resume/invalidate/flush, the workarounds per platform and stepping and their undoing, DG2's PHY lane state, interrupts on 9 and 12, IRQ_HPD errors, LOBF; four threads (commit, interrupt, front buffer, update wait) |
| 12.11.4 PSR2 selective fetch | `IntelDisplaySklSelFetch.hpp/.cpp` | IntelDisplaySklSelFetchTest | complete: SU area (damage clipped to planes, moved/vanished planes and cursor, full-update cases, line 0, version 30 Panel Replay one-line rule, slice-height alignment on ADL-P/14+, early-transport cursor growth), 2000 random commits always aligned and inside the pipe, plane registers by hand (early transport, UV half lines, linked Y), PSR2_MAN_TRK_CTL per version, the exact write sequence of a commit, the continuous-full-frame hold below 20, early transport with two DSC engines |
| 12.14.1, 12.14.2 HDCP 1.4 | `IntelDisplaySklHdcp.hpp/.cpp` | IntelDisplaySklHdcpTest | complete against a cipher and SHA-1 model and DP/HDMI receiver models: unit tables, availability, line rekeying per version, key load by HDCP_KEY_CONF and by pcode (five failures), the authentication with byte orders and the 300 ms R0' wait, each refusal (capability, BKSV, revocation, An and R0 time-outs, Ri three times, AUX), repeaters (SHA-1 word streams for 0-3 leftover bytes worked by hand, 65-byte lists across two blocks, V' three times, topology, no devices, 5 s KSV time-out, the 15-byte DP FIFO window), DP and HDMI link checks, the Kaby Lake signalling toggle, MST streams, disable |
| 12.14.3 HDCP 2.2 / 2.3 | `IntelDisplaySklHdcp2.hpp/.cpp` | IntelDisplaySklHdcp2Test | complete against a firmware model (`tests/FakeIntelDisplaySklHdcp2.hpp`: every request's header, length, port id and payload size checked, values relayed between receiver and firmware compared byte for byte), DP and HDMI receiver models and a cipher register model: port ids per version, RxInfo, availability (no firmware, firmware not ready, Skylake, eDP), the AKE with and without a stored km, the locality check with its three tries, SKE and the 200 ms wait before signalling, the DP stream type, line rekeying, Enable auth, the encryption request, repeaters (receiver ID list with the seq_num_V rules, the fixed 155-byte id field of Verify repeater, the content-type refusal, Ack, Stream_Manage / Stream_Ready with seq_num_M), MST streams with the stream type check before and from version 30 and the per-pipe stream status below 12, every refusal and time-out with Close session and three attempts, the 500 ms link check (reauthentication request, link failure, encryption lost, topology change re-running the repeater step, seq_num_V going back), the disable, the ME transport and the GSC transport (memory header, session id, pending resends with the handle 50 ms apart, 20 at most, bad marker, status, size) |
| 12.15.1 MIPI DSI, version 11+ | `IntelDisplaySklDsi.hpp/.cpp` | IntelDisplaySklDsiTest | complete for version 11+ against a model of the two DSI transcoders (credits, command FIFO, LP_MSG with BTA and ULPS, receive registers with a panel answering reads, link ready, TRANSCONF state, DDI buffer idle) and hook/panel recorders: every computed value worked by hand, packets, reads with each failure, dispatch, ULPS, frame updates, VBT sequences, the enable and disable orders, a failure at each enable step with its undo (Broxton/Gemini Lake is the next row) |
| 12.15.2 MIPI DSI, Broxton/Gemini Lake | `IntelDisplaySklBxtDsi.hpp/.cpp`, `IntelDisplaySklBxtDsiRegisters.hpp` (generated by `generate_dsi_registers.py`) | IntelDisplaySklBxtDsiTest | complete against `tests/FakeIntelDisplaySklBxtDsi.hpp` (DSI PLL lock, MIPI port ready, FIFOs with a panel answering reads, the Gemini Lake AFE/ULPS bits): rates and PLL words, escape clocks, the prepare values for single and dual link, video and command mode, the host (`IDsiDcs` and `IDsiPacketHost` for the VBT sequences), enable and disable with every failure undone |
| 12.15 DSI panel in the device (8.6.7 sequences' panel side, 12.1.3 pipe side) | `IntelDisplaySklDsiPanel.hpp/.cpp` | IntelDisplaySklDisplayDeviceDsiTest | complete against the Ice Lake device model with the DSI transcoders and against the Broxton MIPI controller: the plan (transcoder, port clock and DPLL state, DSI PLL, DSC, pipe bpp), enable with its undo at each step, adopt, disable, flip, the native GPIOs, the panel bus elements, DSC packets, DCS or PWM backlight |
| Section 17 kernel-to-user items | `IntelDisplaySklUserApi.hpp/.cpp` | IntelDisplaySklUserApiTest, IntelDisplaySklCrcThreadsTest | complete: sprite colour key (flag rules, overlay-only, plane-2 destination key from version 9, KEYVAL/KEYMAX/KEYMSK with the plane alpha), the obsolete GET, the pipe of a CRTC, CRC capture (source names, the two dropped results, ring with overflow count, open/close/busy, dead device); the errno values are Linux's |
| 7.2 firmware take-over | `IntelDisplaySklTakeover.hpp/.cpp` | IntelDisplaySklTakeoverTest | complete for every transcoder (on 14+ the port's PLL read from its C10/C20 or LT PHY, off, unknown without the PHY layer, a dead device), DSI included (DSI0/DSI1 on 11+ with dual link and command mode, MIPI ports A/C with the DSI PLL on Broxton/Gemini Lake): TRANS_DDI_FUNC_CTL decode per version (port, mode, bpc, sync, eDP input, MST master, lanes), the CD clock, DBUF slices, the pipes with their source, joiner role (DSS_CTL1), planes and DBUF ranges, the ports with their PLL (DPLL_CTRL2, Broxton/DG2 port PLLs, DPCLKA, DDI_CLK_SEL with TC gates and TBT clock), the BIOS well requests taken over first, `keep()` with conflict check and roll-back, the mode-set configuration for the first commit |
| 15.3 suspend, resume, runtime PM; 15.6 underrun reaction, display reset | `IntelDisplaySklSuspend.hpp/.cpp` | IntelDisplaySklSuspendTest | complete over `ISuspendHooks` for the output-level steps: the order of outputs, work flush, interrupts, Type-C early disconnect; the S0ix path that keeps the core with the DMC; uninit and DC9 (version 11+ and Broxton/Gemini Lake, with the PPS reset/unlock) with Wa_14010685332 around it; resume with the workaround bit and DC9 cleared, well sanitize, core init with the DMC reload, interrupts with the live-state check, outputs; runtime PM with hot-plug polling unless PME, the OpRegion state, DC6/DC5 allowed again; FBC off on an underrun; the display reset with clock gating and Wa_14022081154; every failure and wrong-state call |
| Contract 4.2 upper interface (`FramebufferGpu`, `IMonitorSource`, `IPanelOutput`, the `ISuspendHooks` implementation) | `IntelDisplaySklDeviceHost.hpp`, `IntelDisplaySklDisplayDevice.hpp/.cpp` | IntelDisplaySklDisplayDeviceTest, IntelDisplaySklDisplayDeviceDsiTest, IntelDisplaySklDisplayDeviceXelpdTest, IntelDisplaySklDisplayDeviceThreadsTest | complete against an Ice Lake model (plus the DSI transcoders of `tests/FakeIntelDisplaySklDsi.hpp` and the Broxton MIPI controller for the DSI panel connector, and the version 14+ model of `tests/FakeIntelDisplaySklXelpd.hpp` for Meteor Lake, Lunar Lake, Panther Lake, Nova Lake (LT PHY) and a Battlemage UHBR10 monitor) (FIFO underrun reporting per commit, from three threads in the threads test); a layout of an eDP panel and an HDMI monitor on one 3840 x 1080 desktop (pipes A and B, PLANE_OFFSET, S1/S2 powered with their DBUF ranges, DBOX credits, every refusal, suspend/resume with the same split, a failed layout, back to one monitor with S2 released) and the take-over of both pipes; external monitors from CTA VICs (4K60 HDMI 2.0 with scrambling, an 8K DP monitor with DSC, FEC and the big joiner) and DisplayID (5K on HBR3), an ADL-P eDP MSO panel with PSR2; (`tests/FakeIntelDisplaySklDevice.hpp`: the core model, PLLs that lock, DDI buffers leaving idle, TRANSCONF state, a running pipe, the PPS, GMBUS with a monitor per pin, AUX A with an eDP panel that trains): cold start on an HDMI monitor at its preferred timing with the plane on the host's surface and the buffer cleared, the connector list, EDIDs and modes, mode changes and refusals, the firmware's mode kept (no mode set, the plane moved), a firmware pipe on an unknown port switched off, FBC with `present()`, suspend and resume onto a moved surface, hot-plug polling without an interrupt line, the eDP panel lit, released and lit again, a link that never trains, a buffer stuck idle, no monitor, no or misaligned scan-out memory, a broken VBT |
| Connectors, EDID reading, the plan and the commit of one output | `IntelDisplaySklConnectors.hpp/.cpp`, `IntelDisplaySklOutput.hpp/.cpp`, `IntelDisplaySklOutputPlan.cpp` | IntelDisplaySklConnectorsTest, IntelDisplaySklOutputPlanTest, IntelDisplaySklDisplayDeviceTest | complete for SST: connectors per VBT child, default pins, EDID timings (DTDs, DisplayID type I/VII, CTA VICs from `generate_cta_vics.py`) and vendor blocks (HDMI, the VESA MSO block) with every truncation and every single-bit flip, the plans (TMDS limits, scrambling, the lowest DP link, the eDP rate table, transcoder EDP below 12, UHBR, DSC, the joiners, PSR/Panel Replay) and the commit of each, self refresh with selective fetch from `present()` damage and LSPCON ports included, and the retirement of firmware joined sets, 128b/132b and MST streams, eDP MSO (splitter, segment timing, M/N, Wa_14014971492, take-over); MST, VRR and HDCP in the commit are open gaps |
| Contract 3.14 registration | none | none | not written (H3, gap: the wave 2 Intel family units bind the PCI function) |

The unit takes every register through `driver::IRegisterSpace` and every wait through `driver::ITimeSource`; the existing display code
(`Intel/IntelDisplay`, `IntelScanout`, `IntelDg2Display`, `IntelSnpsPhy`, `IntelSecondaryGpu`) is not changed (see the gap list).

### Gap list against the existing code

| Existing file | What it covers | What the unit adds |
|---|---|---|
| `Intel/IntelDisplay.hpp/.cpp`, `IntelScanout.hpp/.cpp` | Version 9-12: take over the firmware's lit pipe, reprogram only pipe source, primary plane and pipe scaler; linear XRGB8888 | Everything else: identification, power, CD clock, PLLs, ports, PHYs, every plane format, watermarks, DMC, VBT, interrupts, hot-plug, features of section 12 |
| `Intel/IntelDg2Display.hpp/.cpp`, `IntelDg2Registers.hpp` | DG2 only, pipe A only: core init, CD clock squash table, AUX, GMBUS, DP SST and HDMI on one port, one watermark level with an assumed latency, DC states always off | The other versions; DG2 multi-pipe, MST, DSC, real watermarks from pcode, DMC and DC states, interrupts and hot-plug |
| `Intel/IntelSnpsPhy.hpp/.cpp`, `IntelSnpsPhyTables.inc` | DG2 Synopsys PHY MPLLB tables and calibration wait | The 38.4 MHz TC1 and SSC tables of the Dg2SnpsPhy companion, TX equalisation presets |
| `Intel/IntelSecondaryGpu.hpp/.cpp` | `FramebufferGpu` over the DG2 engine | The upper interface for every version |
| `AMD/Dpcd.hpp/.cpp`, `AMD/DpLinkTrain.hpp/.cpp` | `IDpcdAux` and an 8b/10b trainer (TPS1-3, no LTTPR, no 128b/132b) | `IDpcdAux` is shared; the unit's trainer adds TPS4, per-hop LTTPR training, 128b/132b EQ/CDS and the eDP rate table, behind `IDpLinkSource` so it runs on a sink model. The AMD trainer could move onto it later (not changed here) |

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
| PLL: version 14+ PLLs are not managed by `IntelDisplaySklPll` (`init()` refuses them): their states are computed in `IntelDisplaySklPllCompute` and written by `IntelDisplaySklCx0Phy` / `IntelDisplaySklLtPhy` (message bus, request handshake, read-out) | 12.4.6 puts the programming in 12.6.5/12.6.6 |
| C10/C20: `PORT_BUF_CTL2` new power-down state per lane at [23:20] (lane 0) and [19:16] (lane 1); `PHY_CX0_VDROVRD_CTL` at 0xD80 + (PHY lane XOR TX) x 0x10 + n (the companion's generated row adds them); the DDI clock select is [15:12] below 30 and [16:12] from 30 | The document does not give the BUF_CTL2 state fields; taken from the reference (`intel_cx0_phy_regs.h`) |
| C10/C20: a DP-alt port with one lane disables TX index 0 and enables index 1 (the reference, and the LT rule of 12.6.6), where 12.6.5's text reads "TX0 enabled and TX1 disabled"; the C20 calibration-bank clear runs when a Type-C port is in legacy mode, written on lane 0; the C10 read-out takes VDR access without naming a master lane | Followed the reference where the document is ambiguous; no hardware to tell which is right |
| LT: the configuration-changed test follows 12.6.6 (skip when DP, 1.62 Gbit/s, rate code 0); the reference compares the port clock with 1620000 and so always reprograms. The P2P MAC register (0xC00) is not read back (the reference passes it and never reads it). The pulse status bits [27:26] of PORT_BUF_CTL2 are treated as write one to clear. TX enables are written only to lanes the display owns (the reference writes all four) | 12.6.6 does not give the bit behaviour; the reference's 1620000 is a unit mistake |
| LT: the PHY lane reset's pipe-reset release and the pulse clear are one write; the MacCLK acknowledge waits are 2 ms on / 10 µs off; the pulse wait 1 ms | Times from 12.6.6; the single write follows the reference |
| BXT DPIO: the PHY power-on bits of `BXT_P_CR_GT_DISP_PWRON` (Broxton 1/2, Gemini Lake 1/8/2), the GRC wait of 10 ms and the Gemini Lake 20 µs delay before COMMON_RESET_DIS | 12.6.2 names the steps; the bit values come from the companion and the reference |
| Synopsys: `SNPS_PHY_TX_REQ` is per lane with the 0x10 lane stride of `SNPS_PHY_TX_EQ` | The companion lists it without the lane argument, 12.6.4 with it |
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
| H3 registration: no `register` line, no `IntelDisplaySklRegistration.cpp` | The unit binds no PCI function: the wave 2 Intel family units find it, implement `IIntelDisplaySklHost` (scan-out memory in the GGTT, stolen memory, the interrupt line) and construct and register `IntelDisplaySklDisplayDevice` (contract 3.14) |
| Layout (`apply_layout`): monitors are given pipes A, B, C, D in placement order; a layout is lit with every pipe off first (no seamless change of a running pipe); FBC runs only on a pipe that shows the picture from its top-left corner; the take-over keeps every lit pipe that can be adopted, all showing the framebuffer from its top-left corner (the firmware's per-pipe offsets are not read back); `set_mode`/`set_display_mode` go back to one monitor | 12.1.3 and 12.9.5 allow changing pipes one by one with the update order of 12.9.5; lighting the set from dark pipes satisfies that order trivially. The CD clock is raised once for the set while no pipe runs (`skl_layout_cdclk`) |
| MBUS: the joined bus serves no pipe (pipe select "none") after the device's own mode set, as 12.9.5 says for a pipe that has a mode set; it is not switched to the pipe afterwards | 12.9.5 names the pipe only when it stays active without a mode set, which the device's commits never do (every commit sets the mode) |
| `IntelDisplaySklDeviceConfig::events` forwarding is not exercised by the device test | The device model has no pipe or south interrupt registers; the events themselves are tested in IntelDisplaySklInterruptTest |
| The device's commit does not choose MST, VRR or HDCP (`IDdiHooks::vrr` is still empty in `IntelDisplaySklOutput`; the layers are implemented and tested in their own files) | Not written yet (pass 18 did DSC, joiners and UHBR, pass 19 PSR and the take-over, pass 20 selective fetch and LSPCON, pass 21 the EDID timings and eDP MSO). MST in the commit needs the DisplayPort sideband messages (topology, ALLOCATE_PAYLOAD), which the document does not describe (see the MST row below). A monitor whose mode needs MST is refused with `LinkTooSlow` / `BadMode`, never shown wrongly; without VRR/HDCP the picture is shown at a fixed rate and without content protection. The upper interfaces (`IMonitorSource`, `IGraphicsProcessingUnit`) have no request for adaptive sync or content protection, so VRR and HDCP in the device need one of those first (an integration request once the OS has such a request) |
| EDID: the CTA-861 VIC table (`generate_cta_vics.py`) is written from the CTA-861 standard's format list; its 129 progressive codes were checked value by value against the reference's table (no difference). Interlaced VICs (5, 6, 7, 10, 11, 20-22, 25, 26, 39, 40, 44, 45, 46, 50, 51, 54, 55, 58, 59) and the pixel-repeated 1440-wide ones are left out, because the device drives progressive timings only; VIC 0, 128, 254, 255 are reserved; a VDB in a CTA block of revision below 3 is ignored | The document names VICs without the table; the standard's table is not in the repository |
| EDID: the DisplayID layout (section header version/bytes/product/extension count, block tag/revision/length, the section checksum over header and payload), the type I (tag 0x03, 1.x, 10 kHz) and type VII (tag 0x22, 2.x, kHz) 20-byte descriptors with every field stored minus one and polarity in bit 15 of the offset fields, flags byte bit 7 preferred (type VII revision 2+: 4:2:0 instead, so no preferred bit), bit 4 interlaced (skipped), bits 6:5 = 1 stereo only (skipped), and the CTA DisplayID block 0x81 | Not in the document; taken from the VESA DisplayID 1.3/2.0 layouts as the reference's parser reads them |
| eDP MSO: the link count from DPCD 0x7A4 [2:0] (eDP 1.4+, DPCD 0x700 >= 3), refused when odd or above the panel's lanes; the overlap from the DisplayID 2.x VESA vendor block (tag 0x7E, OUI 3A-02-92, byte 4 [6:5] mode and [3:0] overlap, above 8 limited to 8; no block: overlap 0); the EDID and VBT timings describe one segment (full = (segment - overlap) x links for every horizontal field, clock x links); link M/N from the segment clock with data M times the links; MSO only uncompressed (no DSC across the splitter) and on all of the panel's lanes; a firmware split is never adopted (switched off and set again) | 12.5.2 and 12.10.4 give the splitter register and the allowed pipes only; the DPCD field, the EDID block, the segment arithmetic and the M/N scaling are the eDP standard's and the reference's. Never run on an MSO panel |
| PSR in the device: the VSC SDP header bytes (HB0 0, HB1 7, PSR1 revision 2 length 8, PSR2 revision 4 length 0x0E, Panel Replay revision 6 length 0x10) are the DisplayPort/eDP standards' (checked against the Linux driver); PSR is not started on a joined set of pipes; the 20+ paths through the device (AUX-less ALPM, Panel Replay, SU early transport, the `TRANS_PUSH` frame change of `present_damage`) are tested in IntelDisplaySklPsrTest / IntelDisplaySklSelFetchTest only: the version 14+ device model (`FakeIntelDisplaySklXelpd.hpp`) lights external DP monitors on versions 14-35 but has no eDP panel on the version 20+ AUX A channel with a PSR/Panel Replay sink, so no device test drives these paths yet (test coverage, not missing code) | 12.11 names the SDP without its header and does not say how PSR and the joiner combine |
| Take-over of MST streams: the sink's payload table is cleared with one ALLOCATE (VC id 0, slot 0, 63 slots), the DisplayPort standard's "clear the table" request; branch devices further down are not told (no sideband messages, as for MST in the commit) | 12.5.5 gives the per-stream order only |
| Joined pipes: each pipe of a joined set is given the pixel rate clock / pipes and htotal / pipes for its watermarks and CD clock need; DSC always uses the widest link of the plan's list (not the lowest that fits the compressed rate); a 128b/132b SST stream's time slots are the MST PBN computation (`dp_mst_slots`) | 12.9.3 and 12.10 give the per-pipe rules without the joined-set split; the document does not order DSC links |
| The device needs `DisplayInfo::reference_khz` filled in (the DSSM strap, read by the family unit's identify of 1.2-1.4); the device does not read it itself | Identification belongs to the family unit, which already reads the strap for `base_capabilities` |
| Without a VBT the defaults of 8.6.6 name no DDC pin: the device uses the pin pair wired to the port per the 12.16.1 table (`skl_default_gmbus_pin`) | The document gives the pins per platform, not per default child |
| Hot-plug through the interrupt line is wired (`IDisplayInterruptSink::hotplug` records the pins, `service()` re-reads those connectors) but the device test drives only the polling path; the interrupt path itself is tested in IntelDisplaySklInterruptTest | The device model has no south display interrupt registers |
| Colour key: the alpha written to KEYMAX [31:24] is the plane's alpha and KEYMSK [31] is set only for a translucent plane; "none" together with another flag is ignored (the other flag wins); the ioctl numbers are DRM_COMMAND_BASE + 0x25/0x2A/0x2B | Section 17 names the registers and flags, not the combination rules for the alpha |
| CRC capture: "auto" selects the pipe output; the ring holds 128 entries per pipe and drops the oldest when the reader falls behind (counted); the frame number is the caller's frame counter | 12.16.8 and section 17 list the sources only |
| BXT DSI: the BXT_MIPI_CLOCK_CTL field positions (port A tx [31:26] rx upper [22:21] by-3 [20:19] rx lower [17:16], port C 16 lower), the Gemini Lake one-hot escape dividers (1 << (n - 1)), the generic FIFO packet form (payload dwords then the header word: data type, VC [7:6], word count / parameters [23:8]), reads through GEN_READ_DATA_AVAIL, the DPI special packet through MIPI_DPI_CONTROL, VIDEO_MODE_FORMAT with IP_TG_CONFIG and RANDOM_DPI_DISPLAY_RESOLUTION, the disable order, the Gemini Lake ULPS/IO steps and TLPX shadow, dual-link halving, lane configuration B for Gemini Lake dual link on a pipe other than A, the device-ready waits, and turning a firmware-enabled DSI PLL off before reprogramming it | Taken from the reference driver because 12.15.2 leaves them open |
| BXT DSI: the DSIC divider is programmed "if port C is used" as 12.15.2 says (the reference programs it always on Broxton and never on Gemini Lake) | Followed the document |
| Link training: DisplayPort standard facts the document defers to the standard, taken from the reference's `drm_dp.h`: the DPCD addresses and bits used (receiver capabilities, 0x2200 extended field, 0x2215/0x2216 and their interval rule, LINK_BW codes incl. UHBR 0x01/0x04/0x02, TPS codes, 0x204 128b/132b align bits, 0x205 intra-hop bit, LTTPR block 0xF0000 with repeater mode 0x55/0xAA and 0x50-byte per-repeater blocks, payload table 0x1C0-0x1C2 and 0x2C0, MSTM_CTRL 0x07, SET_POWER, FEC_CONFIGURATION, the eDP rate table at 0x010 in 200 kHz units) | 12.5.4 says "per the DisplayPort standard"; no copy of the standard is available |
| Link training policy: 80 CR tries, five at one swing, five EQ tries, 100 µs CR wait on DP 1.4+, 400 µs default EQ wait; 128b/132b EQ 20 tries within 400 ms, CDS 20 ms per hop polled every 2 ms, intra-hop 500 ms; TPS4 offered from version 10, repeaters trained with TPS4 when the source has it; fallback lowers the rate first, then halves the lanes | Taken from the reference's policy; the document gives none |
| Signal levels: one level per port on the Skylake DDI (lane 0's, the trainer asks for the maximum of all lanes); Dekel `DKL_DP_MODE` uses the MG X1/X2 bits 6/7; Wa_16011342517 applied to all ADL-P steppings as 12.5.3 says; an LT HDMI table without a default entry uses entry 0 | 12.5.3 does not give the Dekel bits or the single-select rule |
| DDI: the Type-C lane stagger is applied on 11-13 only; the DDI_BUF_CTL [19:18] data width is also set on 14+; MSA MISC encoding (sync clock bit 0, bpc [7:5], CEA range bit 3, YCbCr 4:4:4 BT.709, VSC colorimetry bit 14) from the DisplayPort standard; DP_TP_CTL pattern codes (TPS1 0, TPS2 1, idle 2, normal 3, TPS3 4, TPS4 5) | 12.5.1/12.5.2 name the fields without these rules; taken from the companion's field names and the reference |
| DP sequence: a sink waking to D0 gets three SET_POWER tries 1 ms apart; on version 12+ TRANS_DDI_FUNC_CTL is written without its enable before training so the transcoder's DP_TP_CTL drives the port | 12.5.2 gives the order without the retry; the D0 retry is the standard's wake-up rule |
| MST: the FEC PBN overhead factor 0.972261 and the 0.6 % PBN margin; VC ids 1-4; only the first branch device's payload table is written: a topology with branch devices further down needs the DisplayPort sideband messages (ALLOCATE_PAYLOAD, link address, ENUM_PATH_RESOURCES), which the document does not describe | 12.5.5 refers to the DisplayPort standard's PBN formula and topology; the sideband protocol is DRM's topology manager, a separate piece of work |
| MST: the 128b/132b DSC 72-bit interface cap below version 20 (`mst_dpt_max_bpp_x16`, refused with `MstStatus::DscInterface`) uses the 128b/132b coding efficiency 96.71 % and a 3 % overhead | 12.5.5 says only that Linux computes it from the pixel clock and link rate; the factors are the reference's |
| Type-C: `XELPDP_PORT_BUF_CTL1` of TC4 (and above) is computed with the even-range rule of 6.3 (0x16F200 + 0x200 per port) | The PhyRegisters companion lists TC1-TC3 only |
| Type-C: the pin assignment is decoded as 0 none, 1-6 = A-F | 12.7 names the assignments without the field encoding |
| Type-C: the ADL-P "DDI power domain" is taken as `PORT_DDI_LANES_TCx`; a failed DP-alt or legacy connect is not retried in TBT mode; an unknown lane-assignment nibble gives 0 lanes (`BadLaneCount`) | 12.7 does not say |
| Type-C: poll intervals the document does not give: the 14+ mailbox every 100 µs, the 14+ TCSS ready every 1 ms | 12.7 gives the time-outs only |
| DSC: `DSCA/DSCC_PICTURE_PARAMETER_SET_n` for n >= 12 sit at base + 4 x (n + 12), after the RC block; the per-pipe engines at 0x78070 + 0x200 x pipe; DSC2 (Battlemage) has no RC registers, so only its PPS registers are written | The document gives base + 4n only and no DSC2 RC block; resolved from the reference tree |
| DSC: the range BPG offset interpolation rounds up as 12.10.3 says (the reference truncates negative quotients toward zero, so e.g. 4:4:4 13-14 bpp range 11 differs by one) | Followed the document |
| DSC: the VESA PPS byte layout (bytes 0-93) and the PPS SDP header 00 10 7F 00, and the DPCD DSC capability block 0x060-0x06F (slice bits, line buffer and bpp-increment codes, throughput codes) are from the VESA DSC 1.2a and DisplayPort standards | 12.10 and 12.16.6 refer to the standard |
| Backlight: the VBT block 43 control-type codes (0 PMIC, 1 LPSS, 2 display DDI, 3 DSI DCS, 4 panel driver, 5 VESA eDP AUX) and the eDP DPCD revision codes (5 = 1.4b, 6 = 1.5) | The document names the types without their codes; taken from the VBT enumeration and the eDP standard |
| Backlight: the VESA register bits (0x701 TCON adjust/pin/AUX enable, 0x702 AUX set and byte count, 0x703 bit 4 luminance, 0x720 bit 0, 0x721 mode [1:0] = 2 DPCD and bit 7 luminance, 0x722/0x723 MSB first, 0x734 24-bit millinits) are from the eDP standard; only the DPCD brightness mode is used (not the AUX PWM product mode with PWMGEN_BIT_COUNT) | 12.16.5 points to the standard for the VESA registers |
| Backlight: the Intel HDR enable keeps the sRGB-to-panel bit (5) as found; segmented backlight is set with PQ decode in HDR mode only | 12.16.5 lists bit 5 without a condition |
| Backlight: DCS reads go through `IntelDisplaySklDsiHost` on version 11+ and `IntelDisplaySklBxtDsiHost` on Broxton/Gemini Lake | Both hosts implement `IDsiDcs` |
| DSC on DSI: the transcoder side (compressed pixel format, timings scaled by compressed/uncompressed bpp, the PPS written through `IDsiHooks::write_dsc_pps` after the panel's init sequence) is in `IntelDisplaySklDsi`; the horizontal scaling rounds each count up | 12.15.1 gives the scaling without its rounding |
| HDMI: the scrambling status is polled for 200 ms every 10 ms and a sink that does not report it gives `ScramblingNotLive` with the port left enabled; SCDC is cleared on disable; the Type-C DP mode for TMDS uses four lanes | 12.5.6 says "poll the sink's scrambling status" without a time; the disable step follows the reference |
| Selective fetch in the device: the plane's SU area is re-armed by writing `PLANE_SURF` back with its own value after the SEL_FETCH and `PSR2_MAN_TRK_CTL` writes (and on 20+ the `TRANS_PUSH` send); a `present()` with no dirty rectangle sends nothing, as on the other FramebufferGpu devices (drawing that bypasses FramebufferGpu is not seen) | 12.11.4 says the registers are written per commit and armed, not which write arms a front-buffer update without a flip; the plane's surface write is the arming write of 9.2 |
| LSPCON in the device: the flag is honoured on any version the VBT sets it (the document names Gen9 boards); the AVI infoframe is the HDMI port's RGB one (default quantisation, VIC 0); the chip's HDR capability is not used (the device sends no HDR metadata); a chip that cannot be probed leaves the connector disconnected (probed again at the next look) | 12.5.7 does not restrict the flag to a version; the device drives 8 bpc RGB only |
| LSPCON: the expected-mode wait at probe uses the 400 ms settle time (the vendor is known only after the OUI read); a failed hot-plug wait on resume returns `HotplugTimeout` instead of continuing; the Parade token byte is 1 | 12.5.7 gives the order; the token value is "non-zero" |
| Suspend: the output-level steps (atomic commits, hot-plug live-state check, Type-C early disconnect, OpRegion state, the C10 PLL enable/disable of Wa_14022081154) are calls through `ISuspendHooks`, implemented by `IntelDisplaySklDisplayDevice` (H1f); DC9 is also cleared on a resume this driver did not suspend (firmware may leave it set) | 15.3 / 15.6 describe steps that belong to layers above the core |

| PSR: the DPCD positions of the sink side (0x070 values 1-4, 0x071 setup-time codes 330..0 µs and bits 4/5, 0x02E bits 0-2, 0x0B0/0x0B1 Panel Replay bits and the DSC decode field [2:1], 0x116 bits 0-2, 0x170 bits 0-7, 0x1B0/0x1B1 bits, 0x11A [7:6] = 0 for T1, 0x2006/0x2020 error bits, 0x2007 bit 0, 0x2008/0x2022 [2:0] = 7 internal error, 0x200B bit 0, 0x600 = 1 for D0) are from the eDP 1.5 and DisplayPort 2.1 standards | The document names the registers without their bit positions |
| PSR: below version 12 the eDP transcoder's bits of `EDP_PSR_IIR`/`IMR` are taken at 0-2 (A-C at 8 + 8n as the document says) | 12.11.1 gives the formula for A-C only, and below 12 only the eDP transcoder is used |
| PSR: front-buffer flush is read as "version 20+ without selective fetch: exit; selective fetch: single full frame (LNL_SFF_CTL on 20+) and force update; otherwise force update"; a forced update writes 0 to `CURSURFLIVE` | 12.11.3's flush sentence is ambiguous |
| PSR: `PR_ALPM_CTL` is written for Panel Replay on every version 20+ port; the AUX-less silence period and LFPS half cycle truncate; the 128b/132b symbol clock is 10/32 of the port clock; Panel Replay granularity defaults follow the PSR ones (X 0 -> 4, Y 0 -> 1); external-DP Panel Replay has no wake lines in the guard band | 12.11.5 does not say |
| PSR: the frame change of a version 20+ commit (`TRANS_PUSH` send, or a `CURSURFLIVE` write from the commit DSB) is the commit's (VRR push of F14, DSB of F18); `IntelDisplaySklSelFetch::program` gives the writes a DSB carries | Commit sequencing is the family units' |
| HDCP 1.4: the receiver offsets and bits (DPCD 0x68000 block, DDC 0x3A registers, BCAPS/BSTATUS/BINFO layouts) are the HDCP 1.4 specification's; the SHA-1 text-mode codes of `HDCP_REP_CTL` [3:1] (32 bits 1, complete 2, 24 bits 4, 16 bits 5, 8 bits 6, M0 only 7) and the M0 select codes per unit are taken as 12.14.1 lists them, and the tail splitting per leftover byte count follows 12.14.2 step 3.5 | Not in the document beyond 12.14.1/12.14.2; never run against a real receiver |
| HDCP 1.4: AKSV is read from `HDCP_AKSV_LO/HI` and written to the receiver by software (the hardware's own AKSV-send path through the AUX/DDC engine is not used); the Kaby Lake signalling toggle gives up after 50 ms without PIPEDSL passing 100-200 and leaves signalling on | 12.14.2 describes the hardware send only for some parts and gives no time-out for the PIPEDSL wait |
| HDCP 1.4: the 2048 ms link-check timer and the CP_IRQ hook are the caller's (`check_link` is the step); the revocation list (SRM) comes from the caller | Timers and the SRM store belong to the content-protection service above the unit |
| HDCP 2.2: the receiver side (message ids 2-17 and their sizes, the DPCD offsets of the 0x69000 block, RxCaps and RxStatus bits, the HDMI HDCP2Version bit 2 and RxStatus layout, RxInfo bits, seq_num_V/seq_num_M rules) and the message time-outs (certificate 100 ms, H' 1 s / 200 ms with a stored km, pairing 200 ms, L' 16 ms on DP and 20 ms on HDMI, receiver ID list 3 s, Stream_Ready 100 ms) are the HDCP 2.2 specification's (DP and HDMI mappings) | 12.14.3 defers to the specification; never run against a real receiver |
| HDCP 2.2 on DP: messages without an RxStatus availability bit (certificate, L', Stream_Ready) are read once their time-out has passed; H', pairing info and the receiver ID list are polled for every 5 ms (HDMI: RxStatus every 1 ms); a CP_IRQ is the caller's cue to run `check_link` early | The DP mapping signals availability by CP_IRQ, which reaches the unit only through the caller |
| HDCP 2.2 firmware: the reply of Verify receiver cert has a fixed 128-byte union (Ekpub(km), or Ekh(km) + m in its first 32 bytes); the Verify repeater request always carries 155 bytes of receiver ids (zero padded); `k` and the stream entries are sent to the firmware in the receiver's byte order (big-endian `k`); a reply is accepted when its command id matches and its status is 0 | 12.14.3 gives the fields and sizes but not the union layout, the padding or the byte order of `k` |
| HDCP 2.2 GSC: the host session id is a random 56-bit value with the HDCP client (18) in bits 63:56 (GuCHuC.md 8.12's rule), a new one per command (kept across its pending resends); the GSC submission itself (`IGscHeciSubmit`: the GSC_HECI_CMD_PKT batch, GGTT buffers, 1 s wait) and the MEI HDCP client (`IMeiHdcpClient`) are other units' | 12.14.3 says "random 64-bit"; the transports belong to the GuC/HuC unit and the MEI bus driver |
| HDCP 2.2: the seq_num_M wrap check (more than 0xFFFFFF stream managements in one session) is not exercised by a test | Reaching it needs 16 M link checks |
| HDCP 2.2: the 500 ms link-check timer and the SRM (revoked receiver ids) are the caller's | As for HDCP 1.4 |
| DSI: hs-zero is ceil((ths_prepare_hszero - ths_prepare) / tLPX) and clk-zero likewise, every D-PHY count is clamped to its field maximum instead of refusing the panel | 12.15.1 gives the fields and the VBT values, not the subtraction or what to do on overflow |
| DSI: the time-outs saturate at 16 bits; the dual-link front/back overlap is added to each half's hactive only; port sync is bit 4 of TRANS_DDI_FUNC_CTL2; the input pipe select of TRANS_DDI_FUNC_CTL uses A 0, B 5, C 6, D 7 in [14:12] | Read from the document's field tables; not confirmed on hardware |
| DSI: the maximum return packet size sent at power-up is 4 x DSI_CMD_RXCTL[7:0] as the document says, which is 0 while the receive queue is empty; reads set their own size first | Literal reading of 12.15.1 step 18 |
| DSI reads: the identity bits polled (30 data or BTA end, 27 acknowledge only, 15:0 peripheral errors), the 100 ms limit, RXHDR response types (0x21/0x22, 0x11/0x12 short, 0x1C/0x1A long, 0x02 acknowledge with error) are the MIPI DSI specification's; ECC/CRC error masking is not set (the VBT has no value for it) | 12.15.1 names the "Data Receipt Sequence" without the bits |
| DSI VBT sequences: read requests inside a sequence are sent without a turn-around (their answer is not used); a packet for a port that is not active goes to the first active port | The document does not say |
| DSI: the DPLL disable is not part of the DSI disable (the mode set's PLL release does it), and the panel power cycle delay is measured from the last power-off in this driver instance only (not across a firmware hand-over) | 12.15.1 lists the PLL with the other outputs' release |
| DSI panel in the device: the pipe runs at 24 bpp for RGB888 and at 18 bpp with dithering for every other pixel format; on Broxton/Gemini Lake the panel's pipe gets PIPESRC, PIPE_MISC and the plane but no TRANSCONF write (the MIPI port's timing generator drives the pipe) | Taken from the reference driver; 12.15 gives the link formats and says the pipe is the caller's without its settings |
| DSI DSC packets: the PPS goes to the panel as a PPS long packet (data type 0x0A, the 128-byte VESA payload) and compression is switched on with the compression-mode command (data type 0x07, parameter 1) | 12.10.4 names the commands; the data types are the MIPI DSI specification's |
| DSI VBT sequences: SPI elements are skipped (the sequence goes on); on Broxton/Gemini Lake every GPIO, and on 11+ GPIO numbers 10 and up, I2C and PMIC elements need the family unit's `IIntelDisplaySklPanelBus`; without one such an element fails and the panel is not lit | 8.6.7 says SPI is not executed; the other targets are board controllers outside the display engine |
| DSI panel: Broxton/Gemini Lake command-mode panels get no periodic frame update (the BXT controller has no such bit in 12.15.2; a `present()` does not send a frame) | 12.15.2 describes video mode timing only |

## Integration requests

| Request | For |
|---|---|
| Implement `IIntelDisplaySklPanelBus` (`IntelDisplaySklDeviceHost.hpp`: `gpio(index, number, level)`, `i2c_write(bus, address, register, payload)`, `pmic_update(address, register, value, mask)`) with the platform's GPIO controller, the ACPI-described I2C controller the VBT names and the PMIC driver, and pass it as `IntelDisplaySklDeviceConfig::panel_bus` | The wave 2 Intel family units of Broxton/Gemini Lake and of 11-13 tablets (Gen9Skylake, Gen11IceLake, Gen12XeLP): a DSI panel whose VBT sequences use board GPIOs, I2C or a PMIC lights only with it |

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
IntelDisplaySklAudioTest, IntelDisplaySklBufTransTest, IntelDisplaySklLinkTrainingTest, IntelDisplaySklDdiTest, IntelDisplaySklMstTest,
IntelDisplaySklHdmiTest (with LSPCON), IntelDisplaySklBxtPhyTest, IntelDisplaySklCx0PhyTest, IntelDisplaySklLtPhyTest,
IntelDisplaySklSnpsPhyTest, IntelDisplaySklTypeCTest, IntelDisplaySklTypeCThreadsTest (four ICL ports connecting, setting lanes and
disconnecting from four threads while a fifth reads the live status; the shared FIA registers stay exact), IntelDisplaySklDscTest, IntelDisplaySklAuxBacklightTest, IntelDisplaySklPsrTest, IntelDisplaySklPsrThreadsTest (commit, interrupt,
front-buffer and update-wait threads: after an error report PSR stays off until the commit enables again), IntelDisplaySklSelFetchTest, IntelDisplaySklHdcpTest, IntelDisplaySklHdcp2Test, IntelDisplaySklDsiTest, IntelDisplaySklBxtDsiTest,
IntelDisplaySklUserApiTest, IntelDisplaySklConnectorsTest (every truncation and single-bit flip of a two-block EDID, of a four-block
EDID with DisplayID 1.3 and 2.0 sections, and of the MSO block),
IntelDisplaySklDisplayDeviceTest (the device object on the Ice Lake model), IntelDisplaySklDisplayDeviceDsiTest (the DSI panel in the
device, Ice Lake and Broxton), IntelDisplaySklDisplayDeviceXelpdTest (Meteor Lake, Lunar Lake, Panther Lake, Nova Lake with the LT PHY and
Battlemage UHBR on the version 14+ model), IntelDisplaySklDisplayDeviceThreadsTest (mode sets,
FIFO underruns through the interrupt line and `service()`, and connector re-reads from three threads; also run under
ThreadSanitizer in `build/hosttmp/IntelDisplaySkl/tsan`, clean), IntelDisplaySklCrcThreadsTest (a producer and a reader per pipe and a thread closing and reopening one
capture: entries arrive in order, none lost beyond the drop count; also run under ThreadSanitizer, clean). The review after pass 16 also ran IntelDisplaySklPcodeThreadsTest, IntelDisplaySklInterruptThreadsTest,
IntelDisplaySklDdcThreadsTest, IntelDisplaySklPllThreadsTest, IntelDisplaySklTypeCThreadsTest and IntelDisplaySklPsrThreadsTest under
ThreadSanitizer (`-fsanitize=thread`, the flags of `tests/run_host_tests.sh` otherwise, in `build/hosttmp/sklrev/tsan`): all clean. The DMC and VBT tests
build their images with `tests/FakeIntelDisplaySklDmcImage.hpp` and `tests/FakeIntelDisplaySklVbt.hpp` and run every truncation and
every single-bit flip.

The register headers are regenerated (byte-identical) with `python3 -I generate_registers.py` in the unit folder, and the power-well
tables with `python3 -I generate_power_wells.py`, the PLL tables with `python3 -I generate_pll_tables.py`, the buffer translation
tables with `python3 -I generate_buffer_translations.py`, the DSC rate-control tables with `python3 -I generate_dsc_tables.py`, the Broxton MIPI registers with
`python3 -I generate_dsi_registers.py`, and the CTA-861 VIC table with `python3 -I generate_cta_vics.py` (it checks every format's
porches and refresh rate before writing).
