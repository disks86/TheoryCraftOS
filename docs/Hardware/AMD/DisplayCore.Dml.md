# AMD Display Core: the bandwidth model (DML) — latencies, watermarks, FAMS2

Companion of [DisplayCore.md](DisplayCore.md) (section 11.6 lists what the model outputs and where the registers are).
This file gives the formulas the Linux driver's display mode library ("DML") uses for the latencies, the watermarks
(display and writeback), their conversion into register values, the latency-hiding test that decides how memory clock
changes are scheduled, and the FAMS2 per-stream and global parameters that DMUB receives
([DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 6.3). It does not reproduce the whole model (prefetch
scheduling, swath and DET sizing, clock selection); those parts are summarised only where a formula here depends on
them.

All formulas are restated from Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/amd/display/dc/` (section 13).
Times are in microseconds, clocks in MHz, bandwidths in bytes per microsecond (= MB/s), sizes in bytes unless a name
says KB, unless stated otherwise. Where the source looks wrong, the formula is given as the source computes it and
section 11 notes it.

## 1. Model versions

| Display IP | Model | Source |
|---|---|---|
| DCN 1.0 | "dcn_calcs" (not covered here) | `dml/calcs/` |
| DCN 2.0, 2.0.1, 2.1 | DML1 ("display_mode_vba" per version) | `dml/dcn20/`, `dml/dcn21/` |
| DCN 3.0 .. 3.1.6 | DML1 | `dml/dcn30/`, `dcn31/`, `dcn314/` |
| DCN 3.2, 3.2.1 | DML1 (DCN 3.2 variant) or DML2 | `dml/dcn32/`, `dml2_0/display_mode_core.c` |
| DCN 3.5, 3.5.1, 3.6 | DML2 | `dml2_0/display_mode_core.c` |
| DCN 4.0.1, 4.2, 4.2.1 | DML2.1, core "dcn4" | `dml2_0/dml21/src/dml2_core/dml2_core_dcn4*.c` |
| DCN 6.0 | DML2.1, core "dcn6" (with DCN 5 parts) and UTM QoS model | `dml2_core_dcn6*.c`, `dml2_core_dcn5*.c`, `dml2_pmo_dcn6*.c` |

DML2.1 is organised as: **core** (mode support and mode programming: the formulas below), **PMO** (p-state method
optimiser: chooses per stream how memory clock changes are hidden and builds the FAMS2 timing, section 8), **DPMM**
(maps the result to clock requests) and **top** (drives the passes). The DC side
(`dc/dml2_wrapper/dml21_wrapper/`) translates DC state into DML input and copies results into DC (watermarks, DLG/TTU registers, FAMS2 commands).

## 2. Inputs

### 2.1 Where the numbers come from

- **SoC bounding box** (DML1/DML2: `soc` structure; DML2.1: `dml2_soc_bb`): clock tables, DRAM channel count, width and
  transactions per clock, derates, QoS parameters, power-management latencies (DRAM clock-change blackout, FCLK
  blackout, stutter enter/exit, Z8, G6 temperature read, G7 PPT), writeback base latency, return bus width, maximum
  outstanding requests.
- **IP parameters**: buffer sizes (ROB, CRB, DET segment, compressed buffer, line buffer, writeback interface
  buffer), chunk sizes, delays, pipe counts.
- **Run-time overrides**: for DCN 4.0.1 and DCN 6.0 the bounding box is patched in this order (later wins): values
  from DMUB firmware (a `dmub_soc_bb_params` block: DRAM clock-change blackout, read-only and write-only times, FCLK
  blackout, G7 PPT blackout, stutter enter+exit and exit, Z8 enter+exit, exit and minimum idle time, type-B DRAM and
  PPT blackouts, Vmin DISPCLK and DCFCLK limits, G7 temperature-read blackout; all ns, each applied only if non-zero),
  the clock manager (DPREFCLK, DENTIST VCO, MALL size, clock table when the SMU is present), the VBIOS (DCHUB
  reference clock, crystal, DRAM clock-change latency and stutter latencies in 100 ns units), and software overrides
  (`dc->bb_overrides`, which on DCN 6.0 include the low-power stutter latencies).

### 2.2 DCN 4.0.1 QoS parameters (the "dcn4x" QoS type)

From `dcn4_soc_bb.h` (`dml2_socbb_dcn401`):

| Parameter | Value |
|---|---|
| DF QoS response time | 300 FCLK cycles |
| Maximum round trip to the furthest channel | 350 FCLK cycles |
| MALL overhead | 50 FCLK cycles |
| Meta trip adder | 36 FCLK cycles |
| Average transport distance | 260 FCLK cycles (257 in the "variant A" table) |
| UMC urgent ramp latency margin | 50 % |
| UMC max latency margin | 30 % |
| UMC average latency margin | 20 % |
| Fabric max transport latency margin | 20 % |
| Fabric average transport latency margin | 10 % |
| Writeback base latency | 0 µs (12 µs in variant A) |
| DRAM clock-change blackout | 400 µs |
| Stutter enter+exit / exit | 54 / 41 µs |
| Return bus width, fabric data return | 64 / 64 bytes |
| Maximum outstanding requests | 512 |
| DRAM | 16 channels × 2 bytes × 16 transactions per clock |
| DCHUB reference clock | 50 MHz (replaced at run time, section 2.1) |
| MALL for DCN | 64 MB |
| DCC MCaches | 8 × 2048 bytes, 32-byte lines |
| Maximum FCLK for UCLK DPM | 1250 MHz |

Per UCLK DPM level (index 0..7), in UCLK cycles: urgent ramp 472, 546, 564, 613, 632, 665, 689, 716; trip to memory and
meta trip to memory 827, 848, 853, 869, 874, 885, 895, 902; maximum latency when urgent 72, 146, 164, 213, 232, 265,
289, 316 (average when urgent: the same); maximum latency when non-urgent = trip to memory; average when non-urgent
117, 133, 136, 149, 153, 161, 167, 174.

Derates (percent of the ideal bandwidth that is usable): system active urgent: DRAM 22, fabric 76, DCFCLK 100; MALL
prefetch urgent: 40, 83, 100; MALL prefetch average: 30 (33 in variant A), 62, 83; system idle average: 70, 83, 100.
Variant A also has a per-DPM table: DRAM 17, fabric 57, DCFCLK 75.

G6 temperature-read blackout when the bounding box gives none (`core_dcn4_g6_temp_read_blackout_table`), by UCLK at or
above: 96 MHz 23 µs, 435 MHz 10, 521 MHz 10, 731 MHz 8, 822 MHz 8, 962 MHz 5, 1069 MHz 5, 1187 MHz 5. The value for the
highest entry not above the current UCLK is used; with a bounding-box array, the entry at the minimum clock index.

### 2.3 DRAM bandwidth from UCLK

Bandwidth (MB/s) = UCLK (kHz) × channels × channel width (bytes) × transactions per clock / 1000, unless the bounding
box sets `alt_clock_bw_conversion`, in which case the first table entry whose minimum UCLK is at or above the clock
gives the pre-derate bandwidth. The inverse (bandwidth to UCLK MHz) divides by the same product and by 1000.

## 3. Latencies

### 3.1 Urgent latency

**Legacy QoS** (DML1, DML2, and DML2.1 with the older QoS type):

UrgentLatency = max(UrgentLatencyPixelDataOnly, UrgentLatencyPixelMixedWithVMData, UrgentLatencyVMDataOnly), plus, if
`do_urgent_latency_adjustment`, AdjustmentFabricClockComponent × (AdjustmentFabricClockReference / FCLK − 1).

DCN 2.0 instead uses UrgentLatencyPixelDataOnly directly (section 4.1).

**dcn4x QoS** (DCN 4.0.1, 4.2):

UrgentLatency = (DFResponse + MALLOverhead) / FCLK + MaxRoundTrip / FCLK × (1 + FabricMaxMargin / 100)
+ UrgentRamp / UCLK × (1 + UMCUrgentRampMargin / 100)

with DFResponse, MALLOverhead, MaxRoundTrip in FCLK cycles and UrgentRamp in UCLK cycles of the selected DPM level.

### 3.2 Trip to memory and meta trip

- Legacy: both equal UrgentLatency.
- dcn4x: TripToMemory = MALLOverhead / FCLK + MaxRoundTrip / FCLK × (1 + FabricMaxMargin / 100) + TripToMemoryUclk /
  UCLK × (1 + UMCMaxMargin / 100), then TripToMemory = max(TripToMemory, UrgentLatency).
  MetaTripToMemory = MetaTripAdderFclk / FCLK × (1 + FabricMaxMargin / 100) + MetaTripUclk / UCLK × (1 + UMCMaxMargin
  / 100).

### 3.3 Maximum urgent latency and DF response (dcn4x)

MaxUrgentLatency = MaxLatencyWhenUrgent (UCLK cycles of the minimum clock index) / UCLK × (1 + UMCMaxMargin / 100)
+ MALLOverhead / FCLK + MaxRoundTrip / FCLK × (1 + FabricMaxMargin / 100).

DFResponseTime = DFResponse / FCLK.

### 3.4 DCN 6.0 (UTM QoS)

DCN 6.0 takes the latencies from the chosen SoC operating point (SOP) of the UTM QoS model instead of computing them:
UrgentLatency = the SOP's urgent ramp, TripToMemory = max(urgent ramp, trip), MetaTripToMemory, MaxUrgentLatency
(maximum request latency when urgent) and DFResponseTime, all converted from picoseconds. The usable urgent bandwidth
is min(the SOP's minimum available urgent bandwidth, DCFCLK × urgent SDP derate % / 100 × return bus width); the
non-urgent bandwidth likewise with the nominal derate. The UTM tables are described in
[DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 5.2.

## 4. Extra latency

The extra latency is the time the return path needs beyond the urgent latency for requests already queued.

### 4.1 DCN 2.0

UrgentRoundTripAndOutOfOrderLatency = (RoundTripPingLatencyCycles + 32) / DCFCLK + UrgentOutOfOrderReturnPerChannel
× NumberOfChannels / ReturnBW.

UrgentExtraLatency = that + (TotalActiveDPP × PixelChunkKB + TotalDCCActiveDPP × MetaChunkKB) × 1024 / ReturnBW, plus
TotalActiveDPP × PTEGroupSize / ReturnBW with GPUVM.

LastPixelOfLineExtraWatermark = the largest, over planes and luma/chroma, of (data-fabric line delivery time −
display-pipe line delivery time), where the fabric time is swath width × swath height × bytes per pixel / (ReturnBW ×
the plane's share of the total read bandwidth), and the pipe time is swath width × DPPs / h-ratio / pixel clock (or
swath width / scaler throughput / DPPCLK when the vertical ratio exceeds 1; chroma uses half widths and ratios).

### 4.2 DCN 2.1 to 3.6 (DML1 from 3.0, DML2)

ExtraLatencyBytes = ReorderingBytes + (TotalActiveDPP × PixelChunkKB + TotalDCCActiveDPP × MetaChunkKB) × 1024, plus,
with GPUVM, for each surface NumberOfDPP × dpte_group_bytes × (1 + 8 × HostVMDynamicLevels) × HostVMInefficiency.

ExtraLatency = (RoundTripPingLatencyCycles + ArbToRetDelay) / DCFCLK + ExtraLatencyBytes / ReturnBW, with ArbToRetDelay
= 102 DCFCLK cycles (7 from arbiter to SDPIF plus 95 from SDPIF to DET).

HostVMDynamicLevels: 0 without both GPUVM and HostVM; otherwise HostVMMaxNonCachedPageTableLevels for a minimum HostVM
page below 2 KB, that minus 1 below 1 MB, that minus 2 otherwise (never below 0).

### 4.3 DML2.1

Tarb (arbitration time) = extra bytes / ReturnBW, where extra bytes = Σ over surfaces of NumberOfDPP × PixelChunkKB ×
1024, plus MetaChunkKB × 1024 if the surface uses DCC, plus the 3D-LUT bytes per group if it fetches a 3D LUT, plus
(with GPUVM) NumberOfDPP × dpte_group_bytes × (1 + 8 × HostVMDynamicLevels) × HostVMInefficiency. A prefetch variant
uses the prefetch HostVM inefficiency.

dcn4x QoS (DCN 4.x, and always for DCN 6.0):

- ExtraLatency_sr = ArbToRetDelay / DCFCLK.
- ExtraLatency = ExtraLatency_sr + (ROB KB × 1024 − MaxOutstandingRequests × largest request size) / ReturnBW, the
  second term only when "max outstanding when urgent expected" is on (default; an override disables it).

Legacy QoS: ExtraLatency_sr = ExtraLatency = ArbToRetDelay / DCFCLK + RoundTripPingLatencyCycles / FCLK +
ReorderingBytes / ReturnBW.

Then for both: ExtraLatency += Tex_trips (2 × TripToMemory when HostVM is on in HostVM mode 1, else 0);
ExtraLatencyPrefetch = ExtraLatency + Tarb_prefetch; ExtraLatency += Tarb; ExtraLatency_sr += Tarb.

ArbToRetDelay is 102 in the DCN 4 core's IP table (`dml2_core_dcn4.c`). The DCN 6 core's IP table
(`core_dcn6_ip_caps_base`) does not set it, so on DCN 6.0 in Linux 7.4 it is 0 and ExtraLatency_sr reduces to Tarb
(section 11). DCN 6 uses the DCN 5 implementation of these formulas, which is identical to the one above.

## 5. Display watermarks

All watermarks are times in µs. "DCFClkDeepSleep" is the deep-sleep DCFCLK in MHz, so 10 / DCFClkDeepSleep is ten of its
cycles.

### 5.1 DCN 2.0 (DML1)

| Watermark | Formula |
|---|---|
| Urgent | UrgentLatencyPixelDataOnly + LastPixelOfLineExtraWatermark + UrgentExtraLatency |
| DRAM clock change | DRAMClockChangeLatency + Urgent |
| Stutter exit | SRExitTime + LastPixelOfLineExtraWatermark + UrgentExtraLatency + 10 / DCFClkDeepSleep |
| Stutter enter+exit | SREnterPlusExitTime + LastPixelOfLineExtraWatermark + UrgentExtraLatency |

### 5.2 DCN 2.1 to 3.6 (DML1, DML2)

| Watermark | Formula |
|---|---|
| Urgent | UrgentLatency + ExtraLatency |
| USR retraining (DCN 3.2+) | UrgentLatency + ExtraLatency + USRRetrainingLatency + SMNLatency |
| DRAM clock change | DRAMClockChangeLatency + Urgent (DCN 3.0 uses the "final" latency, which FAMS may raise) |
| FCLK change (DCN 3.2+) | FCLKChangeLatency + Urgent |
| Stutter exit | SRExitTime + ExtraLatency + 10 / DCFClkDeepSleep |
| Stutter enter+exit | SREnterPlusExitTime + ExtraLatency + 10 / DCFClkDeepSleep (DCN 3.0: at least the time to finish the swath transfer of the stutter-critical plane) |
| Z8 stutter exit / enter+exit (DCN 3.1+) | SRExitZ8Time / SREnterPlusExitZ8Time + ExtraLatency + 10 / DCFClkDeepSleep |

### 5.3 DML2.1 DCN 4.x

| Watermark | Formula |
|---|---|
| Urgent | UrgentLatency + ExtraLatency |
| USR retraining | UrgentLatency + ExtraLatency + USR + SMN (both 0 in DCN 4) |
| DRAM clock change | DRAMClockChangeBlackout + Urgent |
| FCLK change | FCLKChangeBlackout + Urgent |
| Stutter exit | SRExitTime + ExtraLatency_sr + 10 / DCFClkDeepSleep |
| Stutter enter+exit | SREnterPlusExitTime + ExtraLatency_sr + 10 / DCFClkDeepSleep |
| Z8 exit, enter+exit | Z8 latencies + ExtraLatency_sr + 10 / DCFClkDeepSleep |
| Temperature read / PPT | G6TempReadBlackout (section 2.2) + Urgent |

With the dcn4x QoS type, each stutter and Z8 watermark additionally gets + MaxUrgentLatency + DFResponseTime.

### 5.4 DML2.1 DCN 6.0

As DCN 4.x, with:

- Two more watermarks: low-power stutter exit = SRExitTimeLowPower + ExtraLatency_sr + 10 / DCFClkDeepSleep and
  low-power stutter enter+exit = SREnterPlusExitTimeLowPower + ExtraLatency_sr + 10 / DCFClkDeepSleep; both also get
  + MaxUrgentLatency + DFResponseTime (DCN 6.0 is always dcn4x QoS).
- Temperature read / PPT = max(G7PPTBlackout, G7TemperatureReadBlackout) + Urgent.
- UrgentLatency, MaxUrgentLatency and DFResponseTime from the SOP (section 3.4).

## 6. Converting to register values

### 6.1 DML1 and DML2

The model's µs values are multiplied by 1000 into ns in DC's watermark set (`urgent_ns`, `cstate_enter_plus_exit_ns`,
`cstate_exit_ns`, `pstate_change_ns`, `pte_meta_urgent_ns` (= memory trip), `fclk_pstate_change_ns`,
`usr_retraining_ns`, Z8 values, `urgent_latency_ns`); the fractions of urgent bandwidth (normal and immediate flip)
are multiplied by 1000. HUBBUB converts each with register = ns × DCHUB reference clock MHz / 1000 (integer arithmetic),
clamped to the field: 0x3FFF for the 14-bit urgent-class fields of DCN 3.2, 0xFFFF for its 16-bit SR and p-state
fields, 0xFFFFF on DCN 3.5. Four sets A..D, one per clock state (DisplayCore.md section 11.6).

### 6.2 DML2.1

The core writes register values directly in reference-clock cycles (µs × DCHUB reference clock MHz, truncated):
fclk_pstate, sr_enter, sr_exit, sr_enter_z8, sr_exit_z8, temp_read_or_ppt, uclk_pstate, urgent, usr,
refcyc_per_trip_to_mem (from **UrgentLatency**, not TripToMemory), refcyc_per_meta_trip_to_mem (from
MetaTripToMemory), and frac_urg_bw_flip, frac_urg_bw_nom (and on DCN 4, frac_urg_bw_mall) × 1000. DCN 6.0 adds
sr_enter_low_power, sr_exit_low_power and a separate ppt value equal to temp_read_or_ppt. One watermark set is produced;
DCN 6.0's HUBBUB writes it into sets A and B ([DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 7.3).

Writeback watermarks (MCIF) are in ns: µs × 1000 (section 7.4).

### 6.3 Global sync and p-state keep-out (DML2.1)

Per OTG: VREADY offset (pixels), VSTARTUP (lines), VUPDATE offset and width (pixels), and the p-state keep-out start
in lines = ceil(DRAM clock-change watermark / line time), with line time = h_total × 1000 / pixel clock (kHz) in µs,
limited to v_total − 1.

## 7. Writeback (DWB) watermarks

### 7.1 Formulas

N = number of active writebacks. "Chunk time" = WritebackChunkSize (KB) × 1024 / 32 / SOCCLK.

| Model | Urgent | DRAM clock change | FCLK change | Temperature read / PPT |
|---|---|---|---|---|
| DCN 2.0, 2.1, 3.0, 3.1.x, 3.2 DML1, DML2, DML2.1 DCN 4 and DCN 6 | WritebackLatency; + chunk time when N > 1 | DRAMClockChangeLatency + WritebackLatency; + chunk time when N > 1 | FCLKChangeLatency + WritebackLatency; + chunk time when N > 1 (DCN 3.2+) | none (DCN 4 and DCN 6: never computed, stays 0) |
| DML2.1 DCN 5 (no DC resource selects this project in Linux 7.4) | WritebackLatency + (N − 1) × chunk time | DRAMClockChangeLatency + WritebackLatency + (N − 1) × chunk time | FCLKChangeLatency + WritebackLatency + (N − 1) × chunk time | TempReadOrPPTBlackout + (N − 1) × chunk time |

When USR retraining is required, DML2 and DML2.1 add the USR latency to the urgent, DRAM and FCLK writeback
watermarks; DML1 DCN 3.2 adds it to the DRAM and FCLK ones only (section 11). DCN 3.0 uses the "final" DRAM clock-change latency. WritebackLatency is the bounding box's writeback base
latency (DCN 4.0.1: 0 µs, so the single-writeback urgent watermark is 0).

How N is counted differs: DML1 counts planes with writeback enabled (DCN 2.0 adds each plane's writeback count);
DML2.1 DCN 4 counts planes whose stream has any writeback; DCN 6 counts every writeback of every plane's stream; DCN 5
adds each stream's writeback count once, for the plane whose index equals its stream index.

### 7.2 Writeback latency hiding

Hiding time = WritebackInterfaceBufferKB × 1024 / (destination width × destination height / (source height × line
time) × 4), halved for the 64-bit format; line time = h_total / pixel clock (MHz). The writeback margins are hiding
time − writeback DRAM watermark and − writeback FCLK watermark; the plane's active DRAM (FCLK) margin is the minimum of
its display margin and the writeback DRAM (FCLK) margin (DML2 crosses them, section 11).

### 7.3 Per-DWB arbitration values (DML2.1)

- max_scaled_time_ns = max(0, (hiding time − writeback urgent watermark) × 1000).
- time_per_pixel = 10^6 × 64 / pixel clock (kHz) (ns in 6.6 fixed point).
- slice_lines = 31, arbitration_slice = 2.

DML1/DML2 (DCN 3.0+ resource code): time_per_pixel = (10^6 << 6) / PHY pixel clock (kHz); slice lines 32 (written as
31); arbitration slice 2; max scaled time = (0xB40 × time per byte × 32) >> 6 − urgent watermark (ns), with time per
byte = time per pixel / 4 for 32-bit and / 8 for 64-bit output (minimum 1); DRAM speed change duration = the model's
writeback "allow DRAM clock change end position" (µs) × reference clock (MHz).

### 7.4 Programming MCIF_WB (DCN 4.0.1)

DCN 4.0.1 programs one value into all four sets:

1. `MCIF_WB_ARBITRATION_CONTROL.MCIF_WB_TIME_PER_PIXEL` = time_per_pixel.
2. For k = 0..3: `MCIF_WB_WATERMARK` {`MCIF_WB_CLI_WATERMARK_MASK` = k, `MCIF_WB_CLI_WATERMARK` = urgent ns}.
3. For k = 0..3: `MCIF_WB_NB_PSTATE_LATENCY_WATERMARK` {`NB_PSTATE_CHANGE_WATERMARK_MASK` = k,
   `NB_PSTATE_CHANGE_WATERMARK_TYPE` = 0 (UCLK), `NB_PSTATE_CHANGE_REFRESH_WATERMARK` = DRAM clock-change ns}.
4. Type 1 (FCLK) sets: k = 0 and 1 get the temperature-read/PPT value, k = 2 and 3 the FCLK-change value.
5. `MULTI_LEVEL_QOS_CTRL.MAX_SCALED_TIME_TO_URGENT` = max_scaled_time_ns.
6. `MCIF_WB_BUFMGR_VCE_CONTROL.MCIF_WB_BUFMGR_SLICE_SIZE` = slice_lines (31, written as is).
7. `MCIF_WB_ARBITRATION_CONTROL.MCIF_WB_CLIENT_ARBITRATION_SLICE` = 2 (0 = 2048, 1 = 4096, 2 = 8192 bytes, as the
   DCN 4.0.1 code states it; the DCN 3.0 code states 512/1024/2048, see DisplayCore.Sequences.md section 3.5).

DCN 2.0 and 3.0 programming is in [DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 3.5.

## 8. Latency hiding and memory clock-change support

### 8.1 Active (VActive) hiding per plane

For each plane k (line time = h_total / pixel clock):

1. LB lines that hide latency = min(MaxLineBufferLines, floor(LineBufferBits / LBBitsPerPixel / (swath width / max(h
   ratio, 1)))) − (v taps − 1). DML2.1 uses 57 bits per pixel; DML1/DML2 the per-plane value.
2. Effective LB hiding = those lines / v ratio × line time.
3. Effective DET (luma) = DET bytes; with unbounded requesting, + compressed buffer KB × 1024 × (this plane's luma
   bandwidth / total pixel bandwidth), where bandwidth = swath width × bytes per pixel × v ratio / line time (× DPPs).
4. Lines in DET = effective DET / bytes per pixel / swath width, rounded down to a multiple of the swath height.
5. Full DET buffering time = those lines × line time / v ratio.
6. Hiding = LB hiding + DET time − (DST_X_after_scaler / h_total + DST_Y_after_scaler) × line time; with more than one
   surface, minus (1 − 1 / surfaces) × swath height × line time / v ratio.
7. Chroma the same; the plane's hiding is the minimum of luma and chroma.

Margins: DRAM = hiding − DRAM clock-change watermark; FCLK = hiding − FCLK watermark; USR = hiding − USR watermark;
DML2.1 also temperature read = hiding − temperature-read watermark. DML2 subtracts the urgent watermark as well (section
11). Writeback planes take the minimum with the writeback margins (section 7.2). The maximum supported active DRAM
latency = DRAM margin + DRAM clock-change latency (0 for phantom pipes).

### 8.2 Classification (DML2)

- FCLK: a plane with negative FCLK margin needs vblank (if its prefetch mode allows); two unsynchronised such planes,
  a DRR plane after another, or a prefetch mode above 1 make FCLK change unsupported. Result: vactive, vblank or
  unsupported.
- DRAM: method 0 (no MALL), 1 (any plane uses full-frame MALL) or 2 (any plane uses sub-viewport MALL). Counting the
  planes that fail (negative margin for method 0; not using the method's MALL mode otherwise): none → vactive; one (or
  several synchronised) → vblank; a DRR plane with synchronised DRR → vblank DRR; otherwise unsupported. Each result
  exists with the "with MALL full frame" and "with MALL sub-viewport" suffix for methods 1 and 2.

### 8.3 Classification (DML2.1 core)

Per plane:

- FCLK: vactive if the FCLK margin > 0, else vblank if the plane's reserved vblank time ≥ FCLK blackout, else
  unsupported.
- DRAM, with the plane's strategy "auto": vblank-and-vactive if all streams are blanked or (margin > 0 and reserved
  vblank ≥ DRAM blackout); vactive if margin > 0; vblank if reserved vblank ≥ blackout; otherwise unsupported. Forced
  strategies select vactive (needs margin > 0), vblank (needs the reserved time), DRR, MALL SubVP or MALL full frame.
- Z8 stutter is globally unsupported if any non-phantom plane has neither reserved vblank > Z8 enter+exit nor hiding
  − Z8 enter+exit watermark > 0.

### 8.4 Lines needed in MALL for SubVP

dst_y_pstate = ceil((DRAM clock-change latency + UrgentLatency) / line time); source lines for p-state = ceil to the
swath height of dst_y_pstate × v ratio; lines ahead = DET lines rounded down to the swath height + LB hiding lines;
SubViewportLinesNeededInMALL = p-state lines + lines ahead + meta row height, the larger of luma and chroma (DML2.1:
for 4:2:0, chroma counts twice).

## 9. FAMS2 (firmware-assisted memory clock switching)

DML2.1's PMO decides per stream which method hides the memory clock change and computes a timing description that
DMUB uses to schedule the switch. DC copies it into the FAMS2 commands ([DisplayCore.Sequences.md](DisplayCore.Sequences.md)
section 6.3).

### 9.1 IP constants (DCN 4.0.1)

| Constant | Value |
|---|---|
| max_allow_delay_us | 100000 |
| scheduling_delay_us | 550 |
| vertical_interrupt_ack_delay_us | 40 |
| allow_programming_delay_us | 18 |
| min_allow_width_us | 20 |
| subvp_df_throttle_delay_us | 100 |
| subvp_programming_delay_us | 200 |
| subvp_prefetch_to_mall_delay_us | 18 |
| drr_programming_delay_us | 35 |
| lock_timeout_us | 5000 |
| recovery_timeout_us | 5000 |
| flip_programming_delay_us | 300 |
| max_vactive_det_fill_delay_us | 400 |

DCN 4.2 and 4.2.1 use the same values. Other DCN 4.0.1 IP limits used here: 4 pipes and OTGs, ROB 192 KB, CRB 1344 KB in
64 KB segments, maximum flip time 80 µs / 34 lines, SubVP DRR scheduling margin 100 µs.

### 9.2 Per-stream values (DCN 4.x)

For stream s with h_total, v_total, pixel clock (kHz), v_active, v_front_porch, v_blank_end:

| Value | Formula |
|---|---|
| contention delay (µs) | (vertical_interrupt_ack + max(subvp_programming, drr_programming, allow_programming)) × (streams − 1) |
| line time (µs) | h_total / pixel clock × 1000 |
| nominal v_total | v_total |
| nominal frame time | nominal v_total × line time |
| vblank start (line) | v_blank_end + v_active |
| maximum v_total | DRR enabled: floor(pixel clock / (minimum refresh µHz × h_total) × 10^9), with 48 Hz assumed when no minimum is given; else nominal |
| scheduling delay (lines) | ceil(scheduling_delay / line time) |
| interrupt ack delay (lines) | ceil(vertical_interrupt_ack / line time) |
| contention delay (lines) | ceil(contention delay / line time) |
| allow-to-target delay (lines) | ceil((vertical_interrupt_ack + contention + allow_programming) / line time) + 1 |
| minimum allow width (lines) | ceil(min_allow_width / line time) |
| blackout (lines) | ceil(DRAM clock-change blackout / line time) |

Per method (allow window in OTG lines; allow time = (end − start) × line time; disallow time = period − allow time,
or 0 when the allow time covers the period):

- **VActive**: DET fill delay (lines) = for one stream max(0, v_active − max(1, minimum allow width) − blackout), for
  several floor(max_vactive_det_fill_delay / line time). If positive: start = v_blank_end + fill delay, end = vblank
  start − blackout; otherwise start = end = 0. Period = frame time.
- **VBlank**: start = vblank start, end = start + 1.
- **SubVP**: programming delay, DF throttle delay and prefetch-to-MALL delay in lines (ceil of the IP constants / line
  time); phantom v_active = allow-to-target + minimum allow width + the core's minimum phantom v_active; phantom
  v_front = DF throttle lines; phantom v_total = phantom VSTARTUP + phantom v_front + 1 + DF throttle lines + phantom
  v_active; start = v_blank_end + contention + programming + phantom v_total + prefetch-to-MALL + allow-to-target;
  end = vblank start − blackout.
- **DRR**: programming delay lines; start = vblank start + allow-to-target; stretched v_total = nominal v_total (× 2
  with more than one stream) + allow-to-target + minimum allow width + blackout; end = stretched v_total − blackout.

### 9.3 Schedulability

Streams with identical timing that are synchronised form a timing group. A strategy (one method per stream) is
schedulable when:

1. Each group's allow window (the intersection of its streams' windows: latest start, earliest end) is non-empty, its
   allow time is positive and its disallow time is below max_allow_delay. With one group, that suffices.
2. Otherwise, sorting groups by disallow time (largest first): for each group with a disallow time, start from its
   allow time and, for every other group with a disallow time, take min(that group's allow time, (current − that
   group's disallow) / 2); it must stay positive. If it does and the sum of the disallow times is below
   max_allow_delay, the strategy passes.
3. Otherwise, sorting by period (largest first): each group's allow time must be at least the next group's period, and
   that next group must not be running DRR. Passes if the disallow sum is below max_allow_delay.
4. Otherwise, with exactly two groups both using hardware-only methods: with ratio = larger period / smaller period,
   shift per period = smaller period × fractional part of ratio, maximum shift = larger disallow − smaller allow, and
   delay = maximum shift / shift per period × larger period; it passes if 0 < shift per period < sum of both allow times
   and the delay < max_allow_delay.

### 9.4 Mapping to the DMUB stream configuration

`dmub_fams2_cmd_stream_static_base_state` (per stream):

| Field | Value |
|---|---|
| type | 1 VBLANK, 2 VACTIVE, 3 DRR, 4 SUBVP, 5 ALTERNATE (DCN 6) |
| otg_vline_time_ns | line time × 1000 |
| otg_vline_time_ticks | not filled by the DML path |
| htotal, vtotal | the stream timing |
| vblank_start | nominal v_total − v_front_porch |
| vblank_end | nominal v_total − v_front_porch − v_active |
| max_vtotal | section 9.2 |
| allow_start_otg_vline, allow_end_otg_vline | the method's window |
| drr_keepout_otg_vline | nominal v_total − v_front_porch − DRR programming delay lines |
| scheduling_delay, contention_delay, vline_int_ack_delay, allow_to_target_delay (lines) | section 9.2 |
| config.is_drr | DRR enabled |
| config.clamp_vtotal_min | 1 for VACTIVE, VBLANK, SUBVP and ALTERNATE; for DRR only with one stream |
| config.min_ttu_vblank_usable | 0 if any plane of the stream has MinTTUVBlank ≤ the DRAM clock-change watermark, else 1 |
| otg_inst, pipe_mask, num_planes, plane_pipe_masks[6] | filled by DC from its pipe assignment |

Note the two line numberings: the PMO windows count from the start of vertical sync (vblank start = v_blank_end +
v_active), while the DMUB vblank_start/end fields are written as v_total − front porch and v_total − front porch −
v_active.

Sub-states: VACTIVE {DET fill delay lines; DCN 6: disallow time µs}; VBLANK {DCN 6: disallow time µs}; DRR
{programming delay lines, nominal stretched v_total, only_stretch_if_required = 1}; SUBVP {v ratio × 1000 / 1000,
programming delay lines, prefetch-to-MALL lines, phantom v_total, phantom v_active, multi-planar and 4:2:0 flags;
phantom OTG and pipe mask from DC}.

Global configuration: enable = FAMS2 required; when enabled (DCN 6: or when legacy p-state information for DMUB is
requested) stall recovery on, allow-delay check from the start, max_allow_delay_us, lock_wait_time_us =
lock_timeout_us, recovery_timeout_us, hwfq_flip_programming_delay_us = flip_programming_delay_us, number of streams
(DC replaces it with the number of non-blanked, non-phantom streams it actually sends). DCN 6 adds
max_allow_to_target_delta_us = the largest over streams of ceil(SVP request limit lines × line time).

### 9.5 DCN 6.0 (FAMS version 3) differences

- Nominal v_total = vblank_nom + v_active (the stream's nominal vblank, see section 10), not the raw v_total.
- Contention delay = (vertical_interrupt_ack + max(drr_programming, allow_programming)) × (streams − 1) (SubVP no
  longer exists).
- Blackout and the margin watermark are passed per p-state type (UCLK, FCLK, temperature read, PPT); a maximum allow
  delay in lines = floor(max allow delay / line time).
- VActive: if the plane's active hiding is below the watermark, the stream reserves vblank: reserved time = blackout −
  hiding, reserved lines = max(0, ceil(reserved time / line time), the planes' minimum reserved lines); otherwise the
  minimum reserved lines. One stream: fill delay = max(0, v_active − max(1, minimum allow width) − (blackout −
  reserved lines)); several: floor(max_vactive_det_fill_delay / line time). The core's own required fill delay, when
  set, limits it; then it is limited to max(0, max-allow-delay lines + reserved lines − vblank_nom − blackout). The
  window ends at vblank start − blackout + reserved lines.
- ALTERNATE (alternate-channel memory training, UCLK only): programming delay = ceil(subvp_programming / line time),
  PMFW throttle delay = ceil(subvp_df_throttle / line time), window 0 .. nominal v_total. Its sub-state carries the
  copy description that DMUB hands to LSDMA: total bytes to copy (both SVP regions), per-stream SVP0/SVP1 destination
  lines, request limit, minimum lead lines, fw_delays = PMFW throttle + programming + scheduling + contention lines,
  maximum cursor size 128, VREADY offset lines = max over planes of ceil((VUPDATE offset + VUPDATE width + VREADY offset
  + 1) / h_total) + 1, and per plane (up to the stream's planes): recout height, VSTARTUP, viewport start/size (luma,
  chroma; along the scan direction, i.e. X for 90/270° rotation), pitch, surface height, element size (log2 of bytes
  per pixel), swath height, macro tile width, 256-byte block width/height, DST_Y_PREFETCH × 1000, total and prefetch
  swaths, prefetch and recout HDL deltas × 1000, DST_Y_PER_VM/ROW_VBLANK × 1000, DST_Y_AFTER_SCALER, VINIT pre-fill,
  v ratio × 1000, swizzle (as an `SW_*` hardware code), flags (prefetch relative to vblank 1, DCC, multi-planar,
  4:2:0, vertical access, access direction = 1 for 90° unmirrored, 270° mirrored or 180°), and per-pipe copy maximum
  sizes for both SVP regions. The allow-to-target delay becomes max(SVP request limit, maximum prefetch lines).
- DC (FAMS version 3) fills each pipe's viewport and the copy destination addresses: for each of the two SVP regions,
  addresses advance from the region base by each copy's size rounded up to 256 KB (stored as address bits [47:16]).

Swizzle codes used in the ALTERNATE sub-state: 0 linear, 1 256B_S, 2 256B_D, 3 256B_R_2D, 5 4KB_S, 6 4KB_D,
7 4KB_R_2D, 9 64KB_S, 10 64KB_D, 11 64KB_R_2D, 15 256KB_R_2D, 17 64KB_S_T, 18 64KB_D_T, 21 4KB_S_X, 22 4KB_D_X,
25 64KB_S_X, 26 64KB_D_X, 27 64KB_R_X, 31 VAR_R_X. The mapping from DML tiling: linear and 256B_2D → 3, 4KB_2D → 7,
64KB_2D → 11, 256KB (2D and GFX11 D_X/R_X) → 15, GFX11 64KB_D_T → 18, GFX11 64KB_R_X and D_X → 26, GFX11 64KB_D → 10
(section 11).

## 10. DCN 6.0 IP parameters

The DCN 6 core's built-in IP table (`core_dcn6_ip_caps_base`, described in the source as copied from DCN 4):

| Parameter | Value | Parameter | Value |
|---|---|---|---|
| vblank_nom default | 668 µs | remote IOMMU outstanding translations | 512 |
| ROB | 192 KB | CRB | 2112 KB |
| CRB segment, compressed buffer segment | 64 KB, 64 KB | DPTE buffer luma / chroma | 138 / 138 |
| pixel chunk | 8 KB | alpha pixel chunk | 4 KB |
| minimum pixel chunk | 1024 bytes | writeback chunk | 8 KB |
| line buffer | 937536 bits | maximum LB lines | 32 |
| writeback interface buffer | 90 KB | DPP / OPP / OTG | 4 / 4 / 4 |
| writeback units | 1 | zero-size buffer entries | 512 |
| compressed buffer reserved (zero-size) | 64 | DCC meta buffer | 6272 bytes |
| meta chunk | 2 KB | minimum meta chunk | 256 bytes |
| DCHUB-to-PSCL / PSCL-to-LB / LB-to-VSCL / VSCL-to-HSCL bandwidth | 4 / 2 / 4 / 4 pixels per clock | maximum h/v ratio | 6 |
| maximum taps | 8 | DISPCLK ramp margin | 1 % |
| DPPCLK delay subtotal / SCL / SCL LB-only / CNVC formatter / CNVC cursor | 41 / 50 / 16 / 28 / 2 | cursor buffer | 24 |
| cursor chunk | 2 | DISPCLK delay subtotal | 135 |
| inter-DCN tile repeaters | 8 | writeback scaling | none (ratios 1, 1 tap, no line buffer) |
| ODM modes | auto, bypass, 2:1, 3:1, 4:1, split 1:2, MSO 1:2, MSO 1:4 | DSC units | 4 |
| DSC slices per pipe | 8 | DSC maximum bpc | 12 |
| pixels per DSC unit | 5760 | native 4:2:2 | yes |
| DCC, PTOI, 64-bpp cursor | yes, no, yes | dynamic metadata VM | no |
| HDMI FRL outputs, DP 2.0 outputs, DP 2.0 streams | 1, 4, 4 | iMALL | yes (forced off below) |
| maximum flip time | 80 µs / 32 lines | words per channel | 16 |
| alt_chan_fw_delay | 955 µs (recomputed below) | | |

When no explicit IP table is passed (Linux 7.4 passes none), the core copies this table and then overwrites from the
IP capabilities the pipe count (DPP), OTG count (OPP and OTG), 33³ 3D-LUT count, DSC count, DP 2.0 streams and outputs,
HDMI FRL outputs, writeback count, ROB, CRB and CRB segment, meta FIFO, compressed buffer segment, cursor buffer, flip
time and lines, HostVM mode, `dcn_mrq_present`, FAMS2 maximum allow delay and minimum allow width, PPT and
temperature-read maximum allow delays, and sets alt_chan_fw_delay = scheduling + SubVP programming + SubVP DF throttle
+ (if vertical_interrupt_ack + drr_programming > allow_programming then drr_programming else allow_programming) ×
(OTGs − 1); iMALL is forced off. DCN 6.0's capability source returns all zeros
([DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 18), so in 7.4 these become 0.

vblank_nom (lines) = min(available vblank lines, vblank_nom default µs × 1000 / line time ns), raised to the back porch
lines + 2 for adaptive sync or Panel Replay.

DCN 6.0 SoC bounding box: the static tables (`dcn6_soc_bb.h`) are all zero in 7.4 for both variants; the run-time
sources of section 2.1 fill what they can. An unused helper in that header for the older version-2 UTM table
(`dcn6_n_minus_1_initialize_utm_qos_model`, which nothing in 7.4 calls; it is an example, not DCN 6.0 data) holds an
8-SOP table: FCLK/UCLK pairs (MHz) 300/97, 503.684/435, 1007.368/521, 1206.526/731,
1250/822, 1250/962, 1250/1069, 1250/1187; 64-byte return bus; DRAM 16 channels × 2 bytes × 16; derates fabric 57/75,
DRAM 17/22; per SOP (ps) urgent ramp 9865636, 3411495, 2388169, 1896062, 1769285, 1652902, 1582791, 1520802; trip
12650172, 3467378, 2594969, 1934965, 1769285, 1652902, 1582791, 1520802; meta trip 11227505, 2620137, 2171306, 1581238,
1416798, 1230505, 1122960, 1022428; maximum urgent 2531615, 1369447, 875775, 768344, 742910, 734108, 727450, 722083;
average urgent 1772436, 834368, 526390, 445581, 425284, 416888, 410145, 404088; maximum non-urgent 12650171, 3468646,
2595139, 1935135, 1758238, 1571945, 1464400, 1363868; average non-urgent 2548107, 970920, 630268, 506977, 475065, 451191,
436076, 422992; DF response 1000000, 595611, 297805, 248647, 240000, 240000, 240000, 240000; bandwidth budgets 100 %.

## 11. Quirks in the 7.4 source

1. DML2.1's register value `refcyc_per_trip_to_mem` is computed from UrgentLatency, not TripToMemory (DCN 4, 5 and 6).
2. DML2.1 DCN 4 never assigns the writeback temperature-read/PPT watermark, so it is 0 and DCN 4.0.1 programs 0 into
   MCIF_WB FCLK-type sets 0 and 1.
3. DML2.1's writeback latency hiding computes the line time as h_total / pixel clock (kHz) / 1000, which is in seconds,
   not microseconds; the hiding time and so `max_scaled_time_ns` come out a factor of 10^6 too small (in practice 0)
   and the writeback p-state margins negative. DML2 uses h_total / pixel clock (MHz), which is correct.
4. DML2 subtracts the urgent watermark from the active margins although the DRAM and FCLK watermarks already include
   it, and takes the minimum of the DRAM margin with the writeback FCLK margin and of the FCLK margin with the writeback
   DRAM margin (crossed).
5. DML1 DCN 3.2 adds the USR latency to the writeback DRAM watermark before assigning it, so that first addition is
   lost (the later one remains).
6. In the DCN 4 PMO the phantom v_total counts the DF throttle delay twice (as the front porch and again explicitly).
7. The DCN 6 ALTERNATE swizzle map sends DML's linear to `SW_256B_R_2D` (3), not 0, and GFX11 64KB_R_X to 64KB_D_X.
8. alt_chan_fw_delay compares (interrupt ack + DRR programming) with allow programming but adds only the DRR
   programming delay when the sum is larger (section 10).
9. The DMUB bounding-box carve-out search never updates (DisplayCore.Dcn60.md section 18).
10. The DCN 6 core IP table leaves `dchub_arb_to_ret_delay` at 0 (DCN 4 uses 102 DCFCLK cycles), so the arbiter-to-return
    term is missing from DCN 6.0's extra latency and therefore from its urgent and stutter watermarks.
11. The DCN 6 core reuses the DCN 4 writeback watermark formulas (one extra chunk time for any number of writebacks
    above one) and never computes the writeback temperature-read/PPT watermark, while the DCN 5 code it otherwise
    builds on scales by (N − 1). DCN 6.0's resource pool has no DWB, so this has no effect in 7.4.

## 12. Open gaps

Classes as in DisplayCore.md section 19.

- **DCN 6.0 static bounding box and IP capabilities** (*no public source*): zeros in Linux 7.4 (section 10); a real
  system supplies the values through DMUB, the PMFW `DalInitTable` and the VBIOS at run time (section 2.1).
- **Whether DMUB uses `otg_vline_time_ticks`** (*not needed by a driver*): no Linux path writes the field (it stays 0)
  and FAMS2 works with `otg_vline_time_ns`; what the firmware does with it is internal to the firmware image.
- **The rest of the model** (*not attempted*): prefetch scheduling, DET allocation, swath and request sizing, ODM/MPC
  decisions and clock selection are summarised in DisplayCore.md section 11.6 but not restated formula by formula
  here. They are ordinary arithmetic in the files of section 13 (for DCN 4.x and 6.0 mainly
  `dml2_core_dcn4_calcs.c`, `dml2_core_dcn5_calcs_*.c` and `dml2_core_dcn6_funcs_mode_support.c`) and can be ported
  from them; until then a driver can use the conservative fixed values described in DisplayCore.md section 11.6.
- **No formula here has been compared with register values captured on hardware** (*needs a hardware test*).

## 13. Sources

Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/amd/display/`:

- `dc/dml/dcn20/display_mode_vba_20.c`, `dcn21/display_mode_vba_21.c`, `dcn30/display_mode_vba_30.c`,
  `dcn31/display_mode_vba_31.c`, `dcn314/display_mode_vba_314.c`, `dcn32/display_mode_vba_util_32.c`,
  `dcn20/dcn20_fpu.c` (watermark sets in ns), `dcn30/dcn30_fpu.c` (MCIF values).
- `dc/dml2_0/display_mode_core.c`, `display_mode_lib_defines.h` (arbiter-to-return delay 102 and other constants).
- `dc/dml2_0/dml21/src/dml2_core/dml2_core_dcn4.c`, `dml2_core_dcn4_calcs.c` (latencies, extra latency, watermarks,
  hiding, register values, MCIF, FAMS2 programming), `dml2_core_dcn5_calcs_dchub.c`, `dml2_core_dcn5_funcs_*.c`,
  `dml2_core_dcn6_calcs_dchub.c`, `dml2_core_dcn6_funcs_initialize.c`, `dml2_core_dcn6_funcs_mode_support.c`,
  `dml2_core_dcn6_funcs_mode_programming.c`.
- `dc/dml2_0/dml21/src/dml2_pmo/dml2_pmo_dcn4_fams2.c`, `dml2_pmo_dcn6_stage_optimizers.c`.
- `dc/dml2_0/dml21/inc/bounding_boxes/dcn4_soc_bb.h`, `dcn42_soc_bb.h`, `dcn6_soc_bb.h`; `dc/dml2_0/dml21/inc/dml_top_dchub_registers.h`.
- `dc/dml2_0/dml21/src/dml2_utm_soc_bb/`, `dml2_top/`.
- `dc/dml2_wrapper/dml2_utils.c` (watermark sets, DWB values), `dc/dml2_wrapper/dml21_wrapper/dml21_utils.c` (FAMS2 copying, SVP
  addresses, MCIF copy).
- `dc/soc_and_ip_translator/dcn401/`, `dcn60/` (bounding-box patching).
- `dc/hubbub/dcn10/dcn10_hubbub.c`, `dcn32/dcn32_hubbub.c`, `dcn35/dcn35_hubbub.c` (conversion and clamps).
- `dc/mmhubbub/dcn401/dcn401_mmhubbub.c`, `dc/dcn30/dcn30_mmhubbub.c`, `dc/resource/dcn30/dcn30_resource.c`.
- `dmub/inc/dmub_cmd.h` (FAMS2 structures and stream types).
