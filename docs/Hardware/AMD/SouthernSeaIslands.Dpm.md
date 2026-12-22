# AMD Southern Islands and Sea Islands: DPM table computation

Companion of [SouthernSeaIslands.md](SouthernSeaIslands.md), section 15.4. It describes how the Linux drivers turn the video
BIOS PowerPlay data into the per-level entries of the SMC tables whose layouts are in
[SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md). Sources: Linux commit 21eda3ea, radeon `si_dpm.c`, `ci_dpm.c`,
`kv_dpm.c`, `kv_smc.c`, `r600_dpm.c`, `radeon_atombios.c`, `rv770_dpm.c`, `sumo_dpm.c`, `si_dpm.h`, `ci_dpm.h`, `kv_dpm.h`,
`ni_dpm.h`, `trinity_dpm.h`, `sumo_dpm.h`, `sislands_smc.h`, `smu7.h`, `ppsmc.h`, `sid.h`, `cikd.h`, `radeon_mode.h`,
`atombios.h`. The amdgpu legacy DPM code (`amd/pm/legacy-dpm/si_dpm.c`, `kv_dpm.c`) and the CI PowerPlay SMU manager
(`amd/pm/powerplay/smumgr/ci_smumgr.c`) are ports of the same computations; where they differ it is said. The per-chip
PowerTune constant tables (CAC register lists, leakage coefficients, DTE filters, GFX7 BAPM defaults, DIDT lists) are in the
generated companion [SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md).

Units: clocks are in 10 kHz (so 40000 = 400 MHz), voltages in mV. All multi-byte fields of the SMC tables are big-endian.
"AtomBIOS" calls are command tables of [AtomBios.md](AtomBios.md): `ComputeMemoryEnginePLL` returns the engine-PLL dividers
(reference divider, post divider, feedback divider) for an engine clock; `ComputeMemoryClockParam` the memory-PLL parameters
(`clkf`, `clkfrac`, `vco_mode`, `bwcntl`, `post_div`, `yclk_sel`, `dll_speed`, `qdr`); `DynamicMemorySettings` programs the
memory arbiter timing registers for an engine/memory clock pair; the ASIC spread-spectrum table gives the spread rate and
percentage for engine (`ASIC_INTERNAL_ENGINE_SS`) and memory (`ASIC_INTERNAL_MEMORY_SS`) clocks.

## 1. GFX6 discrete (Tahiti, Pitcairn, Cape Verde, Oland, Hainan)

### 1.1 Constants and defaults

| Item | Value |
|---|---|
| Hardware performance levels per state | at most 5 (`SISLANDS_MAX_HARDWARE_POWERLEVELS`) |
| Arbiter set of driver level i | 3 + i (`SISLANDS_DRIVER_STATE_ARB_INDEX`); the MC register-table slot of level i is 3 + i when dynamic AC timing is on, else 0 |
| Strobe, stutter, EDC-read, EDC-write thresholds | 40000 each (stutter threshold 0 when stutter mode is not used) |
| ASI, PASI | 1000 (`RV770_ASI_DFLT`), 400000 (`CYPRESS_HASI_DFLT`) |
| VRC (written to `CG_FTV`, 0x7BC) | 0x00C000B3 (`SISLANDS_VRC_DFLT`) |
| ULV defaults | `CG_ULV_CONTROL` 0x1F007550, `CG_ULV_PARAMETER` 0x00040035, voltage change delay 1687 |
| Deep-sleep engine clock | 1350 (the driver's fixed "sclk in self refresh"), compared with the minimum 1350 |
| Display-clock voltage dependency (added by the driver) | 0 → 0 mV, 36000 → 720 mV, 54000 → 810 mV, 72000 → 900 mV |
| Clock-combination rules | memory clock / engine clock ratio limit 4, engine-memory delta 15000, VDDC - VDDCI delta 200 mV |

### 1.2 Timing registers programmed once (start-up order of section 15.4)

1. BSP: (bsu, bsp) = `calculate_u_and_p`(ASI, xclk, 16) and (pbsu, pbsp) = `calculate_u_and_p`(PASI, xclk, 16) (below).
   `dsp` = `BSP` (bits 15:0) bsp | `BSU` (from bit 16) bsu; `psp` the same with pbsp, pbsu. `CG_BSP` (0x7FC) = `dsp`.

   `calculate_u_and_p`(i, r, b): ic = i * r / 100; count the bits of ic >> b (bc = number of right shifts until it is 0);
   u = (bc + 1) / 2; p = ic / 4^u.
2. GIT: `CG_GIT` (0x804) `CG_GICST` (bits 15:0) = 0x200.
3. TP: for the 15 entries i of `CG_FFCT_0` (0x7C0 + 4 * i): `UTC_0` (bits 9:0) and `DTC_0` (from bit 10) = 0x24 for entry 0 and
   0x22 for the others (both). Trend detection default "auto": clear `FIR_FORCE_TREND_SEL` in `SCLK_PWRMGT_CNTL`.
4. TPP: `CG_TPC` (0x784) = 0x200.
5. SSTP: `CG_SSP` (0x80C) = `SST` (bits 15:0) 0x00C8 | `SSTU` (from bit 16) 0.
6. Display gap: `CG_DISPLAY_GAP_CNTL` (0x828): `DISP1_GAP` (1:0) and `DISP2_GAP` (3:2) = 3 (ignore), `DISP1_GAP_MCHG` (25:24) = 1
   (vertical blank), `DISP2_GAP_MCHG` (27:26) = 3. At each display change: `DISP1_GAP` = 0 (vertical blank or watermark) if at
   least one CRTC is active, else 3; `DISP2_GAP` likewise for two or more; and `DCCG_DISP_SLOW_SELECT_REG` points at an active
   CRTC. Then send the display-configuration message (has display or not).
7. Voltage change control: `CG_FTV` = VRC (cleared to 0 when DPM stops).
8. Spread spectrum: with engine-clock spread enabled set `DYN_SPREAD_SPECTRUM_EN` in `GENERAL_PWRMGT`.

### 1.3 State adjustment (before conversion)

Applied to every requested state (`si_apply_state_adjust_rules`):

1. Board limits: Hainan devices 0x6660, 0x6664, 0x6665, 0x6667, 0x666F or revisions 0x81, 0xC3: maximum engine clock 75000;
   revision 0xC3 or device 0x6665: maximum engine 60000 and memory 80000; device 0x666F revision 0: 80000 and 95000. Oland
   revisions 0xC7, 0x80, 0x81, 0x83, 0x87 or devices 0x6604, 0x6605: maximum engine 75000; Oland with more than one
   high-pixel-clock display: no engine-clock switching.
2. Memory-clock switching is disabled with more than one active CRTC or when the vertical blank is too short; both switchings
   are disabled while UVD runs (the state has video clocks).
3. Make VDDC non-increasing from the top level down; on battery clamp every level to the DC limits; clamp clocks to the
   highest clock in the VDDC-on-engine-clock, VDDCI-on-memory-clock and VDDC-on-memory-clock dependency tables and to the board
   limits.
4. Level 0 gets the engine clock and VDDC of the top level if engine switching is disabled, else its own; the same for memory
   clock and VDDCI; with VCE active, at least the VCE state's clocks.
5. With switching disabled set every level to the maximum clock and the level-0 voltage; otherwise make clocks and voltages
   non-decreasing upwards.
6. Adjust clock combinations (memory/engine ratio and delta rules above), then raise each level's VDDC to at least the VCE
   minimum and to the voltages the VDDC-on-engine-clock, VDDC-on-memory-clock and VDDC-on-display-clock (current display
   clock) tables require, and VDDCI to the VDDCI-on-memory-clock table, each capped at the AC/DC limit.
7. Apply the VDDC/VDDCI delta rule (VDDCI within 200 mV of VDDC), then mark the state DC-compatible when no level's VDDC
   exceeds the DC limit.

### 1.4 Converting one performance level (`si_convert_power_level_to_smc`)

1. PCIe: `gen2PCIE` = the level's PCIe generation (or the forced generation).
2. Engine clock (`si_calculate_sclk_params`, also used for the SPLL table):
   1. Ask AtomBIOS for dividers; reference divider r = 1 + ref_div; post divider pd.
   2. fbdiv = sclk * r * pd * 16384 / reference clock (64-bit arithmetic).
   3. `CG_SPLL_FUNC_CNTL` (0x600): `SPLL_REF_DIV` (9:4) = ref_div, `SPLL_PDIV_A` (26:20) = pd. `CG_SPLL_FUNC_CNTL_2`: `SCLK_MUX_SEL`
      (8:0) = 2. `CG_SPLL_FUNC_CNTL_3` (0x608): `SPLL_FB_DIV` (25:0) = fbdiv, `SPLL_DITHEN` (bit 28) = 1. `CG_SPLL_FUNC_CNTL_4`
      unchanged. All start from the values read at init.
   4. With engine spread spectrum and an entry for vco = sclk * pd: clk_s = reference * 5 / (r * rate); clk_v = 4 * percentage
      * fbdiv / (clk_s * 10000); `CG_SPLL_SPREAD_SPECTRUM` (0x620) `CLK_S` (15:4) = clk_s and `SSEN` (bit 0) = 1;
      `CG_SPLL_SPREAD_SPECTRUM_2` (0x624) `CLK_V` (25:0) = clk_v.
3. `mcFlags`: stutter enable (0x08) when the memory clock is at most the stutter threshold, UVD is off, `STUTTER_ENABLE` is set in
   `DPG_PIPE_STUTTER_CONTROL` (0x6CD4) and at most two CRTCs are active. GDDR5 only: EDC read (0x01) above the EDC threshold,
   EDC write (0x02) above the EDC-write threshold.
4. `strobeMode`: strobe mode when the memory clock is at most the strobe threshold. The low bits are a frequency-ratio index:
   GDDR5 strobe: 0 below 12500, 15 above 47500, else (mclk - 10000) / 2500; GDDR5 non-strobe: 0 below 65000, 15 above 135000,
   else (mclk - 60000) / 5000; DDR3: 0 below 10000, 15 from 80000, else (mclk - 10000) / 5000 + 1. Strobe mode adds 0x10.
5. DLL state: GDDR5 in strobe mode: if the strobe ratio index is at least bits 19:16 of `MC_SEQ_MISC7` (0x2A64), take bit 1 of
   `MC_SEQ_MISC5` (0x2A54), else bit 1 of `MC_SEQ_MISC6` (0x2A58); GDDR5 otherwise off; DDR3 bit 1 of `MC_SEQ_MISC5`.
6. Memory clock (`si_populate_mclk_value`): AtomBIOS memory-PLL parameters for (mclk, strobe). `MPLL_FUNC_CNTL` (0x2BB4)
   `BWCTRL` (27:20); `MPLL_FUNC_CNTL_1` (0x2BB8) `VCO_MODE` (1:0), `CLKFRAC` (15:4), `CLKF` (27:16); `MPLL_AD_FUNC_CNTL`
   (0x2BC0) `YCLK_POST_DIV` (2:0); GDDR5 also `MPLL_DQ_FUNC_CNTL` (0x2BC4) `YCLK_SEL` (bit 4) and `YCLK_POST_DIV`. With memory
   spread spectrum: nominal = mclk * 4 (GDDR5) or * 2; t = (nominal / reference)^2; with an entry for the nominal frequency
   clks = reference * 5 / rate, clkv = ((131 * percentage * rate / 100) * t) / nominal; `MPLL_SS1` (0x2BCC) `CLKV` (25:0),
   `MPLL_SS2` (0x2BD0) `CLKS` (11:0). `MCLK_PWRMGT_CNTL` (0x2BA0): `DLL_SPEED` (4:0) from the parameters; `MRDCK0_PDNB`
   (bit 8) and `MRDCK1_PDNB` (bit 9) set when the DLL is on. `DLL_CNTL` and `MPLL_FUNC_CNTL_2` unchanged.
7. VDDC: the first entry of the VDDC voltage table at or above the level's VDDC (index and value). Standard VDDC (the leakage
   reference): with a CAC leakage table and the "new CAC voltage" platform capability, find the VDDC in the
   VDDC-on-engine-clock table (exact match first, then first entry at or above) and take the leakage table's VDDC at that
   index (its last entry if shorter); without the capability, the leakage table entry at the VDDC index; else the VDDC itself.
8. VDDCI: the first VDDCI table entry at or above (when VDDCI is controlled). Phase shedding: the index of the first entry of
   the phase-shedding limits table whose voltage, engine clock and memory clock are all at least the level's.
   `MaxPoweredUpCU` = the driver's `max_cu` value (4.1): 10 or 8 on the listed Cape Verde devices, 0 on every other chip.
   MVDD: index 0 when mclk is at most the MVDD split frequency, else the last entry.

### 1.5 Converting a state (`si_convert_power_state_to_smc`)

- Flags: UVD (0x02) when the state has video clocks and the SMU handles UVD; DC (0x01) for DC-compatible states.
- Per level: deep-sleep flags for level 0 (`DEEPSLEEP_BYPASS` 0x40, since the fixed 1350 is not above the minimum);
  `arbRefreshState` = 3 + i; `displayWatermark`: with power containment, high (1) when the level's engine clock is at least
  the top level's, else low (0); without it, low for levels 0 and 1 and high above. The `watermark_threshold` soft register =
  top engine clock / 512.
- `bSP`: `dsp` for every level but the last, `psp` for the last.
- aT (activity thresholds) for each pair of neighbouring levels i, i + 1 (`r600_calculate_at` with t = 10 * 100 * (i + 1)
  (50 / 5 rounded, times 100), h = 500, fh = sclk(i + 1), fl = sclk(i)):
  k = 100 * fh / fl; t1 = t * (k - 100); a = (1000 * (100 * h + t1)) / (10000 + t1 / 100), then (a + 5) / 10; ah = (a * t +
  5000) / 10000; al = a - ah; th = t - ah; tl = t + al. On failure (a clock of 0 or fl > fh) th = (i + 1) * 1000 - 250,
  tl = (i + 1) * 1000 + 250. Level i's `CG_R` (low 16 bits of aT) = tl * bsp / 20000; level i + 1's aT = `CG_R` 0xFFFF |
  `CG_L` (high 16 bits) = th * (pbsp for the last pair, else bsp) / 20000. Level 0 starts with aT = 0; a single-level state gets
  `CG_R` 0xFFFF, `CG_L` 0.
- Power containment (the DPM2 fields) and SQ ramping are filled in by the routines of sections 4.6 and 4.7; on failure the
  driver turns the feature off and keeps going. The MC register-table slot of each level is filled as in 4.10.

### 1.6 Memory arbiter timing

For each level i: refresh rate = ((sclk * 10) * dram_refresh / dram_rows - 32) / 64, where dram_rows = 16384 when
`NOOFROWS` (bits 5:3 of `MC_ARB_RAMCFG`, 0x2760) is 4 or more, else 1 << (NOOFROWS + 10), and dram_refresh = 1 << ((bits 1:0
of `MC_SEQ_MISC0`) + 3). Then the AtomBIOS `DynamicMemorySettings` table is run for (sclk, mclk) and `MC_ARB_DRAM_TIMING`
(0x2774), `MC_ARB_DRAM_TIMING2` (0x2778) and `MC_ARB_BURST_TIME` (0x2808) bits 4:0 are read back. The three values and the
refresh rate are written into arbiter set 3 + i of the SMC arbiter table. At start the arbiter table's first word gets
`MC_CG_ARB_FREQ_F1` in bits 31:24 after copying the boot timings from set F0 to F1.

### 1.7 SPLL table

256 entries for engine clocks 0, 512, 1024, ... (step 512): run the engine-clock computation; entry word 0 = fbdiv with its
low 13 bits cleared and shifted right by 1 (`FBDIV` bits 24:0) | post divider in bits 31:25; word 1 = clk_v >> 6 (bits 19:0) |
clk_s in bits 31:20. Any value that does not fit fails the table, and power containment is then disabled.

### 1.8 ULV (ultra-low voltage) state

When the BIOS gives a ULV level with a VDDC: write `CG_ULV_CONTROL` and `CG_ULV_PARAMETER`; the ULV state is one level built as
in 1.4 with the deep-sleep flag, PCIe x1 flag (0x08) when the BIOS asks for one lane, arbiter set of the ULV index, MC register
slot 1, standard VDDC = VDDC, and the DC flag. A new state may use ULV (message `EnableULV`) only if its level 0 has the ULV
memory clock, the ULV VDDC satisfies the display-clock dependency for the current display clock, and it has no video clocks.

### 1.9 Initial and ACPI states (`si_populate_smc_initial_state`, `si_populate_smc_acpi_state`)

Initial (boot) state, one level, flag DC (0x01):

- Clock words: the engine-PLL words (`CG_SPLL_FUNC_CNTL` to `_4`, `CG_SPLL_SPREAD_SPECTRUM`, `_2`) and memory-PLL words
  (`DLL_CNTL`, `MCLK_PWRMGT_CNTL`, `MPLL_AD_FUNC_CNTL`, `MPLL_DQ_FUNC_CNTL`, `MPLL_FUNC_CNTL`, `_1`, `_2`, `MPLL_SS1`, `MPLL_SS2`)
  exactly as read from the registers at driver start; `sclk_value` and `mclk_value` = the boot state's level-0 clocks.
- `arbRefreshState` 0 (arbiter set F0), `ACIndex` 0 (MC register-table slot 0).
- VDDC, standard VDDC, VDDCI, phase shedding as in 1.4 from the boot level; MVDD: the MVDD table entry for the BIOS boot MVDD
  (when MVDD is controlled).
- aT = `CG_R` 0xFFFF | `CG_L` 0; bSP = `dsp`; `gen2PCIE` = the boot PCIe generation.
- GDDR5: `strobeMode` as in 1.4 for the boot memory clock; `mcFlags` = EDC read | EDC write (0x03) above the EDC threshold,
  else 0.
- DPM2 fields `MaxPS`, `NearTDPDec`, `AboveSafeInc`, `BelowSafeInc`, `PwrEfficiencyRatio` 0; `SQPowerThrottle` =
  0x3FFF3FFF (minimum and maximum power fields all ones); `SQPowerThrottle_2` = 0x7BFF3FFF (maximum power delta 13:0, STI size
  25:16 and LTI ratio 30:27 all ones), i.e. SQ ramping off.

ACPI state: a copy of the initial state with these changes:

- Flag DC cleared.
- VDDC: the BIOS ACPI VDDC when the PowerPlay table gives one, with `gen2PCIE` = the BIOS ACPI PCIe generation; otherwise the
  lowest VDDC of the voltage table, with `gen2PCIE` = gen 1 limited by what the system and the boot generation allow. Standard
  VDDC and phase shedding (with engine and memory clock 0) for that voltage. VDDCI = the BIOS ACPI VDDCI when both ACPI values
  exist.
- `MCLK_PWRMGT_CNTL`: set `MRDCK0_RESET` (bit 16) and `MRDCK1_RESET` (bit 17), clear `MRDCK0_PDNB` and `MRDCK1_PDNB` (bits 8,
  9). `DLL_CNTL`: clear `MRDCK0_BYPASS` and `MRDCK1_BYPASS` (bits 24, 25). `CG_SPLL_FUNC_CNTL_2`: `SCLK_MUX_SEL` = 4. The other
  PLL words as read at start.
- `sclk_value` = `mclk_value` = 0; MVDD as in 1.4 for a memory clock of 0; `ACIndex` 0 with dynamic AC timing.
- The same DPM2 and SQ values as the initial state.

## 2. GFX7 discrete (Bonaire, Hawaii; SMU7 tables)

### 2.1 Defaults

| Item | Value |
|---|---|
| Graphics activity target per level | 30 (all 8 levels) |
| Memory activity target | 10; memory level 0 activity 0x1F |
| Strobe, stutter, EDC, EDC-write thresholds | 40000 |
| Deep-sleep minimum engine clock | 800; divider id search from 5 down |
| Thermal limits (m°C) | Hawaii 94500 low, 95000 high, 104000 shutdown; Bonaire 99500, 100000, 104000 |
| Voltage scale in the SMC table | mV * 4 |
| Display-clock dependency, clock-combination rules | as GFX6 |
| ULV parameter | 0x00040035 |
| Board quirk | memory-clock DPM disabled on device 0x6658 with the older (smaller) MC microcode |

### 2.2 Default DPM tables

1. Engine levels = the distinct clocks of the VDDC-on-engine-clock dependency table, in order; memory levels = the distinct
   clocks of the VDDC-on-memory-clock table; only the first level of each starts enabled. VDDC, VDDCI and MVDD tables copy the
   voltages of their dependency tables (the VDDC entries also carry the leakage value).
2. PCIe levels, six entries (generation, lanes): (power-saving min gen, power-saving min lanes; Bonaire: max lanes),
   (performance min, performance min), (power-saving min, power-saving max), (performance min, performance max),
   (power-saving max, power-saving max), (performance max, performance max). Each `LinkLevel` has `DownT` 5, `UpT` 30,
   enabled for activity, and the lane count encoded as for the PCIe lane register.
3. Boot levels: the levels whose clocks equal the BIOS boot clocks; `PCIeBootLinkLevel` = last link level.

### 2.3 Graphics level i

- Engine clock: AtomBIOS dividers (the GPU-clock variant); fbdiv = the returned feedback divider & 0x3FFFFFF into
  `CgSpllFuncCntl3` with `SPLL_DITHEN`; spread spectrum as GFX6 into `SpllSpreadSpectrum` / `_2`; `SclkDid` = the returned post
  divider; `CgSpllFuncCntl4` as read at init.
- `MinVddc` = the voltage of the first VDDC-on-engine-clock entry whose clock is at least the level's (the last entry if none),
  times 4. `MinVddcPhases` = 1, or the phase-shedding index by engine clock.
- `ActivityLevel` = 30; `EnabledForThrottle` 1; `UpH` 0, `DownH` 0, `VoltageDownH` 0, `PowerThrottle` 0, `CcPwrDynRm` 0.
- `DeepSleepDivId` (levels 0 and 1 only): the largest i from 5 down to 0 for which sclk >> i is at least 800, or 0 below 800.
- `DisplayWatermark` low, high for the last level. Level 0 `EnabledForActivity` = 1.

### 2.4 Memory level i

- `MinVddc`, `MinVddci`, `MinMvdd` from the VDDC-, VDDCI- and MVDD-on-memory-clock tables (first entry at or above), times 4.
  Hawaii devices 0x67B0 / 0x67B1 revision 0: level 1 takes level 0's `MinVddc` and phases.
- `EnabledForThrottle` 1, `UpH` 0, `DownH` 100, `ActivityLevel` 10 (level 0: 0x1F), `DisplayWatermark` low (high for the
  last level).
- `StutterEnable`, `StrobeEnable`, `EdcReadEnable`, `EdcWriteEnable`, `StrobeRatio` and the DLL state as GFX6 (DDR3: the DDR3
  ratio; GDDR5 not in strobe mode: the driver's default, off).
- Arbiter timings (`ci_do_program_memory_timing_parameters`): one entry `[i][j]` of the SMC arbiter table for every engine
  level i and memory level j. For each pair run `DynamicMemorySettings` and read back `MC_ARB_DRAM_TIMING`,
  `MC_ARB_DRAM_TIMING2` and `MC_ARB_BURST_TIME` bits 4:0 as in 1.6 (there is no refresh-rate field on GFX7), with one patch
  (`ci_register_patching_mc_arb`): on Hawaii 0x67B0 / 0x67B1 revision 0 with
  bits 11:8 of `MC_SEQ_MISC0` equal to 3, bits 23:16 of the `MC_ARB_DRAM_TIMING2` value are replaced by
  ((0x31 * sclk) / 125000 - 1) & 0xFF for memory clocks above 100000 up to 125000, and by ((0x36 * sclk) / 137500 - 1) & 0xFF
  above 125000 up to 137500.
- Memory-PLL words as GFX6, except the spread-spectrum nominal frequency = mclk * 4 * 2^post_div when the memory is quad data
  rate, else mclk * 2 * 2^post_div.

### 2.5 Table header fields (`ci_init_smc_table`)

`SystemFlags`: GPIO DC (hardware AC/DC switch), step VDDC, GDDR5 by platform capability; `UVDInterval`, `VCEInterval`,
`ACPInterval`, `SAMUInterval`, `GraphicsInterval`, `VoltageInterval`, `ThermalInterval`, `MemoryInterval`, `PCIeGenInterval`
= 1; `GraphicsVoltageChangeEnable`, `GraphicsThermThrottleEnable`, `MemoryVoltageChangeEnable`, `MemoryThermThrottleEnable` = 1;
`TemperatureLimitHigh` / `Low` = limit (m°C) * 256 / 1000 (8.8 fixed point); `VoltageResponseTime` 0; `PhaseResponseTime` 0;
`VddcVddciDelta` 4000; `SVI2Enable` 1 when voltage is controlled through SVI2; `ThermGpio` 17; `SclkStepSize` 0x4000;
`BootVddc`, `BootVddci`, `BootMVdd` = BIOS boot voltages * 4; `VRHotGpio` and `AcDcGpio` = the BIOS GPIO pin shifts, or
0x7F when absent. The table from `SystemFlags` to the end, minus the three PID controller blocks, is copied to SMC RAM.

## 3. GFX7 APUs (Kaveri, Kabini, Mullins)

Voltages on these chips are 8-bit VID codes; V (mV) = 6200 - 25 * VID (`kv_convert_8bit_index_to_voltage`). The BIOS integrated
system-info table maps 2-bit VID indices to 7-bit VIDs (`vid_mapping_table`).

Graphics level i (`kv_init_graphics_levels`):

1. Source: entry i of the VDDC-on-engine-clock dependency table (its voltages are VID codes), or, when that table is empty,
   entry i of the system-info engine-clock/voltage mapping table (clock and 2-bit VID index).
2. Stop at the first entry whose voltage (converted to mV) exceeds the high-voltage limit, when a limit is set.
3. `SclkDid` = the AtomBIOS engine-PLL post divider for the clock; `SclkFrequency` = the clock (big-endian).
4. VID: with the dependency table, its VID is first converted to the 2-bit index (`kv_convert_vid7_to_vid2`: the index of the
   mapping-table entry with that 7-bit VID); then `MinVddNb` = the voltage of the 2-bit index, where the 2-bit index selects
   the dependency table's entry at that index (or its last entry) when the dependency table exists, else the mapping table's
   7-bit VID for it. `VoltageDownH` = 0 (`voltage_drop_t`).
5. `AT` = the per-level activity target (default 30, `TRINITY_AT_DFLT`); `EnabledForThrottle` = 1.
6. After all levels: `EnabledForActivity` = 0 for all eight, then set for the levels between the lowest and highest valid level
   of the requested state.

DFS bypass (`ClkBypassCntl`), only when the platform enables it, chosen by the clock within 200 (2 MHz) of: graphics levels
40000 → 3, 30000 → 2, 26600 → 7, 20000 → 6, 10000 → 8, else 0; UVD, VCE and SAMU levels (`kv_get_clk_bypass`) 40000 → 3,
30000 → 2, 20000 → 7, 15000 → 6, 10000 → 8, else 0.

## 4. GFX6 PowerTune, leakage, MC register table and fan (`si_dpm.c`)

PowerTune is the SMC's power estimator and limiter. The driver gives it three inputs: register weights for the dynamic
(switching) power of each block (CAC, "capacitance times activity times clock"), a leakage lookup table indexed by voltage and
temperature, and power limits. With DTE (digital temperature estimation) the SMC also models die temperature from power. The
SMC then clamps the performance levels (power containment) and throttles SQ instruction issue (SQ ramping). All PowerTune
words in SMC RAM are big-endian. The SMC table offsets come from the firmware header (main document section 15.4); the table
layouts are in [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md).

### 4.1 Per-chip defaults (`si_initialize_powertune_defaults`)

The chip family and PCI device id select five constant sets: the CAC weight list, the LCAC (local CAC) list, the CAC override
list, the PowerTune data and the DTE data. Their values are in
[SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md). "PL2" marks the sets for which the DTE data is then
rescaled from the PowerPlay TDP limits (4.4).

| Family | Device ids | Weights | LCAC | Override | PowerTune data | DTE data | PL2 |
|---|---|---|---|---|---|---|---|
| Tahiti | 0x6798 | tahiti | tahiti | tahiti | tahiti | tahiti, with DTE turned on by default | no |
| Tahiti | 0x6799 | tahiti | tahiti | tahiti | tahiti | new_zealand | no |
| Tahiti | 0x6790, 0x6791, 0x6792, 0x679E | tahiti | tahiti | tahiti | tahiti | aruba_pro | yes |
| Tahiti | 0x679B | tahiti | tahiti | tahiti | tahiti | malta | yes |
| Tahiti | 0x679A | tahiti | tahiti | tahiti | tahiti | tahiti_pro | yes |
| Tahiti | others | tahiti | tahiti | tahiti | tahiti | tahiti | no |
| Pitcairn | 0x6810, 0x6818 | pitcairn | pitcairn | pitcairn | pitcairn | curacao_xt | yes |
| Pitcairn | 0x6819, 0x6811 | pitcairn | pitcairn | pitcairn | pitcairn | curacao_pro | yes |
| Pitcairn | 0x6800, 0x6806 | pitcairn | pitcairn | pitcairn | pitcairn | neptune_xt | yes |
| Pitcairn | others | pitcairn | pitcairn | pitcairn | pitcairn | pitcairn | no |
| Cape Verde | 0x683B, 0x683F, 0x6829, 0x6835 | cape_verde_pro | cape_verde | cape_verde | cape_verde | cape_verde | no |
| Cape Verde | 0x682C | cape_verde_pro | cape_verde | cape_verde | cape_verde | sun_xt | yes |
| Cape Verde | 0x6825, 0x6827 | heathrow | cape_verde | cape_verde | cape_verde | cape_verde | no |
| Cape Verde | 0x6824, 0x682D | chelsea_xt | cape_verde | cape_verde | cape_verde | cape_verde | no |
| Cape Verde | 0x682F | chelsea_pro | cape_verde | cape_verde | cape_verde | cape_verde | no |
| Cape Verde | 0x6820 | heathrow | cape_verde | cape_verde | cape_verde | venus_xtx | no |
| Cape Verde | 0x6821 | heathrow | cape_verde | cape_verde | cape_verde | venus_xt | no |
| Cape Verde | 0x6823, 0x682B, 0x6822, 0x682A | chelsea_pro | cape_verde | cape_verde | cape_verde | venus_pro | no |
| Cape Verde | others | cape_verde | cape_verde | cape_verde | cape_verde | cape_verde | no |
| Oland | 0x6601, 0x6621, 0x6603, 0x6605 | mars_pro | mars_pro | oland | mars_pro | mars_pro | yes |
| Oland | 0x6600, 0x6606, 0x6620, 0x6604 | mars_xt | mars_pro | oland | mars_pro | mars_pro | yes |
| Oland | 0x6611, 0x6613, 0x6608 | oland_pro | mars_pro | oland | mars_pro | mars_pro | yes |
| Oland | 0x6610 | oland_xt | mars_pro | oland | mars_pro | mars_pro | yes |
| Oland | others | oland | oland | oland | oland | oland | no |
| Hainan | all | hainan | oland | oland | hainan | sun_xt | yes |

Feature switches that follow:

- All PowerTune data sets have "PowerTune by default" set, so power containment, CAC and SQ ramping are turned on. DTE is
  turned on only when the chosen DTE set has its own enable flag set (in the tables: tahiti_pro, new_zealand, aruba_pro, malta,
  curacao_xt, curacao_pro, neptune_xt, venus_xtx, venus_xt, venus_pro, mars_pro, sun_xt and the 0x6798 copy of tahiti; see the
  companion); the PL2 rescale is applied only then.
- The driver always computes the leakage table itself (`driver_calculate_cac_leakage`) and always programs the CAC registers
  (`cac_configuration_required`).
- The CAC long-term average is supported; its window (`l2_lta_window_size`) and truncation (`lts_truncate`) come from the
  PowerTune data. `disable_uvd_powertune` is false: with it set, containment and CAC would be left off for states with video
  clocks.
- `enable_ppm` (platform power management, PAPM) is never set by radeon.
- `max_cu` (`si_set_max_cu_value`), written to each level's `MaxPoweredUpCU`, is set only on Cape Verde:
  - 10 for devices 0x6820, 0x6825, 0x6821, 0x6823, 0x6827, 0x6828, 0x6830, 0x6831, 0x6838, 0x6839 and 0x683D.
  - 8 for 0x682D, 0x6824, 0x682F, 0x6826, 0x683B, 0x683F and 0x6829.
  - 0 for every other device and every other chip.

### 4.2 Hardware CAC manager (`si_initialize_hardware_cac_manager`)

Only when CAC is on. The LCAC list is programmed first, then the override list, then the weight list. Each list entry is
(offset, mask, shift, value, type) and ends at offset 0xFFFFFFFF. Each entry is one read-modify-write: the register is read,
the mask bits are cleared and (value << shift) & mask is ORed in.

- Type 0 (MMR): the offset is a dword index, so the register is at byte address offset * 4.
- Type 1 (CGIND): the register is in the SMC indirect space at 0xC0030000 + offset. Only addresses below 0xC0040000 are
  accessed. For a larger offset the read and the write are both skipped.

All lists that radeon carries use type 1. The override lists are empty.

### 4.3 CAC table and leakage lookup table (`si_initialize_smc_cac_tables`)

Only when CAC is on. The 1064-byte `PP_SIslands_CacConfig` is built as follows:

1. `CG_CAC_CTRL` (0x8B8) `CAC_WINDOW` (bits 23:0) = the PowerTune data's `cac_window`. The window is then read back from the
   register: `WinTime` = (bits 23:16 times bits 15:0 of the window) * 100 / xclk (xclk is the reference clock in 10 kHz; 0 if
   xclk is 0). Every set uses (1 << 16) | 27027.
2. Leakage voltage range: VDDCmax and VDDCmin are the largest and smallest VDDC of the PowerPlay CAC leakage table. VDDCmin is
   then lowered to VDDCmin * (100 - `lkge_lut_v0_percent`) / 100 (12 % in every set). Failure cases: the percentage is above 100,
   the result is above 0xFFFF, min > max, or either is 0. Then Vstep = (VDDCmax - VDDCmin + 31) / 32, and VDDCmin is re-derived as
   VDDCmax - 31 * Vstep.
3. Temperature axis: T0 = 60 °C, Tstep = 4 °C, 16 rows. Voltage axis: 32 columns.
4. Leakage at (V mV, t m°C), with `ileak` = the PowerPlay `ulCACLeakage` (POWERPLAYTABLE5) and the coefficients of the
   PowerTune data. The arithmetic is drm 32.32 fixed point (signed 64-bit). The coefficients `av`, `bv`, `t_slope` and
   `t_intercept` are divided by 10^8; `ileak` by 100; V by 1000; t by 1000.
   - s = t_slope * V + t_intercept
   - kt = exp(s * T) / exp(s * t_ref)
   - kv = av * exp(bv * V)
   - leakage = integer part of (ileak * kt * kv * V * 1000)
5. The simplified form uses kt = `fixed_kt` / 10^8 for every temperature. The driver uses the full form whenever DTE is on or
   the driver computes the leakage. That is always true, so the simplified form is never used.
6. Filling: row i (0..15) uses t = 1000 * (60 + 4 * i). Column j (0..31) uses V = VDDCmax - Vstep * j. The value leakage / 4,
   clamped to 0xFFFF, goes to `cac_lkge_lut[i][31 - j]`, so column 0 is VDDCmin and column 31 is VDDCmax. The simplified form
   writes the same value into all 16 rows.
7. Header: `R_LL` = (PowerPlay `usLoadLineSlope` << 12) / 100. `l2numWin_TDP` = `l2_lta_window_size`. `lts_truncate_n`.
   `SHIFT_N` = `shift_n_default`. `lkge_lut_V0` = VDDCmin. `lkge_lut_Vstep` = Vstep. `WinTime`. `calculation_repeats` = 2.
   `dc_cac` = 0. `log2_PG_LKG_SCALE` = 12. `cac_temp` = `operating_temp`. `lkge_lut_T0` = 60. `lkge_lut_Tstep` = 4.
8. The table is copied to `cac_table_start`. The soft register `ticks_per_us` (offset 0xA8) = xclk / 100.

On any failure CAC and power containment are both turned off. The routine itself still reports success. The fixed values
`dc_pwr_value` (`dc_cac[0]`, 0 in every set) and leakage minimum temperature (80000 m°C) are kept in the driver but are not
written to the SMC.

### 4.4 DTE (`si_initialize_smc_dte_tables`, `si_update_dte_from_pl2`)

Only when DTE is on. An error is returned if the DTE data's `k` is 0.

- `K` = min(k, 5). `T0`, `MaxT`, `WindowSize`, `temp_select`, `DTE_mode` and `Tthreshold` are copied from the data.
- `Tdep_count` = min(tdep_count, 16).
- The filter stages: `tau[i]` and `R[i]` for i below K. When `Tdep_count` is not 0, only K - 1 stages are copied, although
  `K` still holds the uncut value.
- `T_limits[i]`, `Tdep_tau[i]` and `Tdep_R[i]` are copied for i below `Tdep_count`.
- The 204-byte table is copied to `dte_table_start`.

PL2 rescale, applied at init for the sets marked PL2 when DTE is on. Let p1 = PowerPlay `ulTDPLimit` and p2 =
`ulNearTDPLimit`.

- If p2 is not 0 and p2 <= p1:
  - `tdep_count` = 3.
  - For i below k: r[i] = t_split[i] * (max_t - t0 / 1000) * 16384 / (p2 * 100), with t_split = {10, 15, 20, 25, 30}.
  - `tdep_r[1]` = 2 * r[4], and `tdep_r[2..15]` = r[4].
- Otherwise the driver logs an error and leaves the data unchanged.

### 4.5 TDP limits and PAPM (`si_populate_smc_tdp_limits`, `_2`)

Only when power containment is on. Inputs from POWERPLAYTABLE5: `tdp_limit` (`ulTDPLimit`), `near_tdp_limit`
(`ulNearTDPLimit`, also the initial "adjusted" value), `tdp_od_limit` (`usTDPODLimit`); `tdp_adjustment` starts at 0.

- Adjusted limits (`si_calculate_adjusted_tdp_limits`): fail if the adjustment exceeds `tdp_od_limit`. Let max = 2 * tdp.
  - Raising (unused by radeon): tdp' = (100 + adj) * tdp / 100, and near' = near_adjusted + (tdp' - tdp).
  - Lowering (what radeon calls): tdp' = (100 - adj) * tdp / 100. With d = tdp - tdp', near' = near_adjusted - d if
    d < near_adjusted, else 0.
  - Fail if tdp' is 0 or above max, or if near' is 0 or above tdp'.
- The DPM2 parameters (scaling factor 1, the values are in watts):
  - `TDPLimit` = tdp' * 1000.
  - `NearTDPLimit` = near' * 1000.
  - `SafePowerLimit` = (near' * 80 / 100) * 1000.
  - These three consecutive dwords are written at `state_table_start` + the `dpm2Params` offset + the `TDPLimit` offset.
- PAPM, only with `enable_ppm` (never in radeon):
  - `NearTDPLimitTherm` = PPM `dgpu_tdp`; `dGPU_T_Limit` = PPM `tj_max`; `dGPU_T_Warning` = 95; `dGPU_T_Hysteresis` = 5.
  - `PlatformPowerLimit` = `NearTDPLimitPAPM` = 0xFFFFFFFF.
  - The table is written to `papm_cfg_table_start`.
- The `_2` variant rewrites only `NearTDPLimit` and `SafePowerLimit` (two dwords), from `near_tdp_limit_adjusted`.

### 4.6 Power containment values per level (`si_populate_power_containment_values`)

Only when power containment is on. These are the DPM2 fields of each SMC performance level.

- Level 0 gets `MaxPS` 0, `NearTDPDec` 0, `AboveSafeInc` 0, `BelowSafeInc` 0 and `PwrEfficiencyRatio` 0.
- For each level i >= 1, with prev = level i - 1:
  1. max_sclk = the level's engine clock. The pulse-skip percentage is 99 (both the "M" and "H" constants).
  2. min_sclk = max_sclk if the percentage is 0, if prev's clock equals max_sclk, or if UVD PowerTune is disabled for the
     state. Otherwise min_sclk = prev's clock for i = 1, and prev's clock * 99 / 100 for higher levels.
  3. min_sclk is raised to at least level 0's engine clock.
  4. Errors: prev's clock > max_sclk, or min_sclk = 0.
  5. `MaxPS` = 256 * (max_sclk - min_sclk) / max_sclk (8 bits).
  6. `NearTDPDec` = 10, `AboveSafeInc` = 5, `BelowSafeInc` = 20.
  7. `PwrEfficiencyRatio` = 1024 * Vcur² * 1010 / 1000 / Vprev², where Vcur and Vprev are the standard VDDC (1.4) of the
     level and of prev. The value is 0 if either voltage is 0 or the result exceeds 0xFFFF. 1010 is 1000 plus the 10 ‰
     efficiency margin.
- Enable (4.8) sends `PPSMC_TDPClampingActive` (0x59). It is skipped for a state with video clocks when UVD PowerTune is
  disabled. Disable sends `PPSMC_TDPClampingInactive` (0x5A).

### 4.7 SQ ramping (`si_populate_sq_ramping_values`)

The SQ throttle of each level goes into `SQPowerThrottle` and `SQPowerThrottle_2`. These are the fields of `SQ_POWER_THROTTLE`
(0x8E58) and `SQ_POWER_THROTTLE2` (0x8E5C):

| Word | Field | Bits | Value when ramping |
|---|---|---|---|
| `SQPowerThrottle` | `MIN_POWER` | 13:0 | 0x12 |
| `SQPowerThrottle` | `MAX_POWER` | 29:16 | 0x3FFF |
| `SQPowerThrottle_2` | `MAX_POWER_DELTA` | 13:0 | 0x15 |
| `SQPowerThrottle_2` | `SHORT_TERM_INTERVAL_SIZE` | 25:16 | 0x1E |
| `SQPowerThrottle_2` | `LONG_TERM_INTERVAL_RATIO` | 30:27 | 0xF |

- Ramping is on only if it is enabled and the PowerPlay `ulSQRampingThreshold` (POWERPLAYTABLE5) is not 0. If the threshold
  is 0, or any constant does not fit its field, ramping is turned off.
- A level whose engine clock is at least the threshold gets the values above.
- Every other level gets all field bits set: 0x3FFF3FFF and 0x7BFF3FFF, which means no throttling.

### 4.8 Enable and disable order

Start-up (`si_dpm_enable`). The MC register table is parsed (4.10 steps 1 to 6) right after the voltage tables, before the
firmware upload. After the SMC table, the SPLL table and the arbiter index:

1. MC register table upload (4.10 step 7), if dynamic AC timing is on.
2. CAC table (4.3).
3. Hardware CAC manager (4.2).
4. DTE table (4.4).
5. TDP limits, then the `_2` variant (4.5).
6. Response times, deep sleep, SMC start.
7. Thermal controller (4.11), after DPM has started.

CAC enable (`si_enable_smc_cac`), only when CAC is on and UVD PowerTune is not disabled for the state:

1. `PPSMC_CACLongTermAvgEnable` (0x6E). If it fails, long-term-average support is dropped.
2. `PPSMC_MSG_EnableCac` (0x53).
3. `PPSMC_MSG_EnableDTE` (0x87) when DTE is on.

Disable (only if CAC was enabled): `DisableDTE` (0x88), then `DisableCac` (0x54), then `CACLongTermAvgDisable` (0x6F).

A state change (`si_dpm_set_power_state`) runs:

1. Disable ULV and restrict the levels.
2. Request the PCIe link speed.
3. If the video clocks change and the top engine clock goes down, set the video clocks now.
4. Power containment off, CAC off.
5. Halt the SMC.
6. Upload:
   - the software state;
   - the soft registers `crtc_index` (0xC4), `mclk_change_block_cp_min` (0xC8) and `mclk_change_block_cp_max` (0xCC). The
     first two come from the display watermark-high and watermark-low divided by the line time;
   - the ULV state;
   - the MC register slots (4.10);
   - the arbiter timings.
7. Set the PCIe lane width (soft register `non_ulv_pcie_link_width`, 0xF4).
8. Resume the SMC and switch to the new software state.
9. If the video clocks change and the top engine clock does not go down, set them now. Then set the VCE clocks.
10. Notify the PCIe change.
11. Re-enable ULV.
12. CAC on, then power containment on.
13. `si_power_control_set_level`: restrict, halt the SMC, write the TDP limits and the `_2` variant, resume, and switch to the
    software state again.

### 4.9 Leakage voltages and patching of the dependency tables

Some PowerPlay voltage entries are not millivolts but "virtual" leakage ids 0xFF01 and up. The real voltage depends on the
fused leakage bin of the chip.

- `si_get_leakage_vddc`: for i = 0..3, run the AtomBIOS `SetVoltage` command table for id 0xFF01 + i.
  - Table revision 2: voltage type 6 (`SET_VOLTAGE_GET_MAX_VOLTAGE`), mode 0, level 0. The id is not passed, so all four ids
    get the chip's maximum VDDC.
  - Revision 3: type `VOLTAGE_TYPE_VDDC` (1), mode `ATOM_GET_VOLTAGE_LEVEL` (6), level = the id.
  - The returned `usVoltageLevel` is kept (voltage, id) when it is not 0 and not equal to the id.
- Patching (`si_patch_dependency_tables_based_on_leakage`) runs on the VDDC-on-engine-clock, VDDC-on-memory-clock and
  VDDCI-on-memory-clock tables. An entry v is a leakage id when bits 15:8 are 0xFF, bits 7:0 are at most 5, and v >= 0xFF01.
  - A leakage id found in the list is replaced by its voltage.
  - An id that is not in the list (for example 0xFF05) stops that table with an error. `si_dpm_init` ignores the error.
  - After a table is patched, it is made non-decreasing from the top: each entry from count - 2 down to 0 becomes min(v[j],
    v[j + 1]). This step is skipped for a table that stopped with an error.
- VCE: the minimum VDDC for VCE states is the lower of the VCE table's voltage and the highest leakage voltage found.
- Special 1 GB board (`si_is_special_1gb_platform`): device 0x6819 with GDDR5 (`MC_SEQ_MISC0` bits 31:28 = 5), memory vendor
  bits 11:8 = 3 and revision bits 15:12 = 1, and a total size of 0x400 MB. On such a board the stutter threshold is 0.
  - The width comes from `MC_SEQ_IO_DEBUG_INDEX` (0x2A44) = 0xB: if bit 1 of `MC_SEQ_IO_DEBUG_DATA` (0x2A48) is set the width is
    16, else 32.
  - The size in MB is (1 << (rows + 10 + cols + 8 - 20 + banks + 2)) * width, using `MC_ARB_RAMCFG` (0x2760) `NOOFBANK` (1:0),
    `NOOFROWS` (5:3) and `NOOFCOLS` (7:6).

### 4.10 MC register table (dynamic AC timing)

At each memory clock the SMC rewrites a set of memory-controller sequencer registers (timings and DRAM mode registers). The
video BIOS supplies the values per memory-clock range. The driver turns that into the 1348-byte `SMC_SIslands_MCRegisters`
(`last` byte plus 3 bytes of padding, 16 address pairs of 4 bytes, 20 slots of 16 dwords). Steps 1 to 6 run early in
start-up, before the firmware upload; if any of them fails, dynamic AC timing is turned off and every level's `ACIndex` is 0
(slot 0). Step 7 runs after the SMC table is built; a failed upload there fails the whole DPM start.

1. Copy the live registers into their low-power (`_LP`) shadows, which the SMC uses as the "s0" side of each pair:

   | Live register | Address | Shadow (`_LP`) | Address |
   |---|---|---|---|
   | `MC_SEQ_RAS_TIMING` | 0x28A0 | `MC_SEQ_RAS_TIMING_LP` | 0x2A6C |
   | `MC_SEQ_CAS_TIMING` | 0x28A4 | `MC_SEQ_CAS_TIMING_LP` | 0x2A70 |
   | `MC_SEQ_MISC_TIMING` | 0x28A8 | `MC_SEQ_MISC_TIMING_LP` | 0x2A74 |
   | `MC_SEQ_MISC_TIMING2` | 0x28AC | `MC_SEQ_MISC_TIMING2_LP` | 0x2A78 |
   | `MC_PMG_CMD_EMRS` | 0x2A0C | `MC_SEQ_PMG_CMD_EMRS_LP` | 0x2A84 |
   | `MC_PMG_CMD_MRS` | 0x2AAC | `MC_SEQ_PMG_CMD_MRS_LP` | 0x2A88 |
   | `MC_PMG_CMD_MRS1` | 0x2B44 | `MC_SEQ_PMG_CMD_MRS1_LP` | 0x2B48 |
   | `MC_SEQ_WR_CTL_D0` | 0x28BC | `MC_SEQ_WR_CTL_D0_LP` | 0x2A7C |
   | `MC_SEQ_WR_CTL_D1` | 0x28C0 | `MC_SEQ_WR_CTL_D1_LP` | 0x2A80 |
   | `MC_SEQ_RD_CTL_D0` | 0x28B4 | `MC_SEQ_RD_CTL_D0_LP` | 0x2B1C |
   | `MC_SEQ_RD_CTL_D1` | 0x28B8 | `MC_SEQ_RD_CTL_D1_LP` | 0x2B20 |
   | `MC_SEQ_PMG_TIMING` | 0x28B0 | `MC_SEQ_PMG_TIMING_LP` | 0x2B4C |
   | `MC_PMG_CMD_MRS2` | 0x2B5C | `MC_SEQ_PMG_CMD_MRS2_LP` | 0x2B60 |
   | `MC_SEQ_WR_CTL_2` | 0x2B54 | `MC_SEQ_WR_CTL_2_LP` | 0x2B58 |

2. Parse the BIOS table (`radeon_atom_init_mc_reg_table`). The format is in [AtomBios.DataTables.md](AtomBios.DataTables.md)
   (`ATOM_INIT_REG_BLOCK`).
   - The table must be `VRAM_Info` revision 2.1. The memory module index is bits 23:16 of `BIOS_SCRATCH_4` (0x1734) and must
     be below `ucNumOfVRAMModule`.
   - The register block is at the `VRAM_Info` start + `usMemClkPatchTblOffset`.
   - Register list: the 3-byte `ATOM_INIT_REG_INDEX_FORMAT` entries (`usRegIndex`, a dword index, and `ucPreRegDataLength`).
     There are `usRegIndexTblSize` / 3 - 1 entries, at most 32, and the list stops early at an entry with bit 7 (0x80,
     placeholder) set in `ucPreRegDataLength`.
   - Data blocks start at the register block + 4 (its two 16-bit size fields) + `usRegIndexTblSize`, and are
     `usRegDataBlkSize` bytes apart. The
     first dword of each block has the memory module id in bits 31:24 and the highest memory clock of the range in bits 23:0.
     A first dword of 0 ends the list.
   - Only blocks whose id equals the module index are used, at most 20 of them. If 20 have been used and the terminator has not
     been reached, the parse fails.
   - Inside a matching block, the low nibble of each register's `ucPreRegDataLength` says where its value comes from: 4 takes
     the next dword of the block, 0 repeats the previous register's value, and any other value leaves 0.
3. Copy into the driver table. This fails with more than 16 registers (`SMC_SISLANDS_MC_REGISTER_ARRAY_SIZE`) or more than 16
   ranges (`MAX_AC_TIMING_ENTRIES`).
4. s0 of each register: its shadow from the table above, else the register itself. s1 is always the register itself. Both are
   dword indices.
5. Special registers appended after the BIOS list (`si_set_mc_special_registers`). This fails if the count would reach 16, so a
   BIOS list of exactly 16 registers also fails here.
   - For `MC_SEQ_MISC1` (0x2A04) in the list, three registers are added (the third only for DDR3):
     - `MC_PMG_CMD_EMRS` with s0 = its shadow: the live EMRS bits 31:16, and bits 15:0 = the MISC1 value's bits 31:16.
     - `MC_PMG_CMD_MRS` with s0 = its shadow: the live MRS bits 31:16, and bits 15:0 = the MISC1 value's bits 15:0. For
       non-GDDR5 memory, bit 8 (0x100) is also set.
     - Non-GDDR5 only: `MC_PMG_AUTO_CMD` (0x28D0), with s0 = s1, value = the MISC1 value's bits 31:16.
   - For `MC_SEQ_RESERVE_M` (0x2A08), one register is added: `MC_PMG_CMD_MRS1` with s0 = its shadow, value = the live MRS1
     bits 31:16 with bits 15:0 = the RESERVE_M value's bits 15:0.
6. Valid mask: bit i is set when register i differs between any two neighbouring ranges. Only valid registers are given to
   the SMC; `last` is their count, and `address[]` lists their (s0, s1) pairs in order, big-endian.
7. Slots, each a set of up to 16 values in the order of `address[]`. The range used for a memory clock m is the first one with
   m <= its highest clock, or the last range if none.
   - Slot 0 (initial): the range for the boot state's level-0 memory clock.
   - Slot 1 (ACPI): range 0.
   - Slot 2 (ULV): the range for the ULV level's memory clock when ULV is supported with a VDDC, else range 0.
   - Slots 3 + i: level i of the boot state.
   Before upload the soft register `seq_index` (0x5C) is set to 1, and the whole table is copied to `mc_reg_table_start`.
8. At each state change only the slots from 3 up are rewritten, one per level of the new state.

### 4.11 Fan and thermal controller

Thermal registers on GFX6 are MMIO. The same fields exist on GFX7 in the SMC space (5.11):

| Register | GFX6 | GFX7 (SMC) | Fields |
|---|---|---|---|
| `CG_THERMAL_CTRL` | 0x700 | 0xC0300004 | `DPM_EVENT_SRC` 2:0, `DIG_THERM_DPM` 21:14 |
| `CG_THERMAL_STATUS` | 0x704 | 0xC0300008 | `FDO_PWM_DUTY` 16:9 |
| `CG_THERMAL_INT` | 0x708 | 0xC030000C | `DIG_THERM_INTH` 15:8, `DIG_THERM_INTL` 23:16, `THERM_INT_MASK_HIGH` 24, `THERM_INT_MASK_LOW` 25 |
| `CG_MULT_THERMAL_CTRL` | 0x710 | 0xC0300010 | `TEMP_SEL` 27:20 |
| `CG_FDO_CTRL0` | 0x754 | 0xC0300064 | `FDO_STATIC_DUTY` 7:0 |
| `CG_FDO_CTRL1` | 0x758 | 0xC0300068 | `FMAX_DUTY100` 7:0 |
| `CG_FDO_CTRL2` | 0x75C | 0xC030006C | `TMIN` 7:0, `FDO_PWM_MODE` 13:11, `TACH_PWM_RESP_RATE` 31:25 |
| `CG_TACH_CTRL` | 0x770 | 0xC0300070 | `EDGE_PER_REV` 2:0, `TARGET_PERIOD` 31:3 |
| `CG_TACH_STATUS` | 0x774 | 0xC0300074 | `TACH_PERIOD` 31:0 |

Fan inputs (`r600_parse_extended_power_table`), from the PowerPlay fan table when the PowerPlay table is at least as large as
POWERPLAYTABLE3 and has a fan table offset ([AtomBios.PowerPlay.md](AtomBios.PowerPlay.md)):

- `t_hyst`, `t_min`, `t_med`, `t_high`, `pwm_min`, `pwm_med` and `pwm_high`.
- `t_max` comes from the table for format 2 and later, else it is 10900.
- `cycle_delay` = 100000.
- Format 3 adds `control_mode`, the maximum fan PWM and the output sensitivity; the default sensitivity is 4836.
- A fan table turns on SMC ("ucode") fan control.

Fan table (`si_thermal_setup_fan_table`; the GFX7 version is identical apart from the field names). The fan table is not
built, and SMC fan control is turned off, if `fan_table_start` is 0 or `FMAX_DUTY100` is 0. Otherwise, with duty100 =
`FMAX_DUTY100`:

| Field | Value |
|---|---|
| `fdo_mode` | 0 (hardware) |
| `fdo_min` | pwm_min * duty100 / 10000 |
| `slope1` | (50 + 16 * duty100 * (pwm_med - pwm_min) / (t_med - t_min)) / 100 |
| `slope2` | (50 + 16 * duty100 * (pwm_high - pwm_med) / (t_high - t_med)) / 100 |
| `temp_min`, `temp_med`, `temp_max` | (50 + t_min) / 100, (50 + t_med) / 100, (50 + t_max) / 100 |
| `hys_down`, `hys_up`, `hys_slope` | t_hyst, 1, 1 |
| `temp_resp_lim` | 5 |
| `refresh_period` | cycle_delay * xclk / 1600 |
| `fdo_max` | duty100 |
| `temp_src` | `CG_MULT_THERMAL_CTRL.TEMP_SEL` |

If the upload fails, SMC fan control is turned off.

Thermal controller start (`si_thermal_start_thermal_controller`):

1. If the board reports fan pulses per revolution, `EDGE_PER_REV` = pulses - 1. `TACH_PWM_RESP_RATE` = 0x28.
2. Temperature range: clamp the request to 0..255 °C (the driver asks for 90..120 °C). Write `DIG_THERM_INTH` = high, and
   `DIG_THERM_INTL` = low. GFX6 also writes `CG_THERMAL_CTRL.DIG_THERM_DPM` = high.
3. Alert: clear `THERM_INT_MASK_HIGH` and `THERM_INT_MASK_LOW`, then send `PPSMC_MSG_EnableThermalInterrupt` (0x16).
4. With SMC fan control: halt the SMC, upload the fan table, resume.
5. Send `PPSMC_StartFanControl` (0x5B) and set the static mode `FDO_PWM_MODE_STATIC` (1).
   - Static mode saves the current `FDO_PWM_MODE` and `TMIN` once, then sets `TMIN` = 0 and the requested mode.
   - The default mode restores both.

Manual fan control:

- Fan speed in percent: `FDO_PWM_DUTY` * 100 / duty100, at most 100.
- Selecting a manual mode stops SMC fan control (`PPSMC_StopFanControl`, 0x5C) and sets that static mode. Choosing automatic
  again restarts SMC fan control, or restores the default mode when there is none.
- Setting a percent is refused while the SMC controls the fan, or for more than 100 %. Otherwise it writes `FDO_STATIC_DUTY` =
  percent * duty100 / 100.
- RPM: 60 * xclk * 10000 / `TACH_PERIOD`. The target period for an RPM r is 60 * xclk * 10000 / (8 * r). The RPM functions are
  compiled out in radeon on both generations.

## 5. GFX7 discrete: PowerTune, MC registers, ACPI, ULV, boot and multimedia levels (`ci_dpm.c`)

### 5.1 Defaults

- PowerTune defaults by device ([SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md) section 5):
  - Hawaii XT: 0x67B8, 0x67B0.
  - Hawaii Pro: 0x67BA, 0x67B1.
  - Saturn XT: 0x6640, 0x6641, 0x6646, 0x6647.
  - Bonaire XT: every other device. The radeon list names 0x6649, 0x6650, 0x6651, 0x6658, 0x665C, 0x665D, 0x67A0, 0x67A1,
    0x67A2, 0x67A8, 0x67A9, 0x67AA, 0x67B9, 0x67BE.
- Caps:
  - The power-containment cap is on, so CAC is on.
  - BAPM (bidirectional application power management) is on except on Hawaii.
  - The TDC limit and package-power tracking are on.
  - SQ, DB, TD and TCP ramping are all off, so DIDT is never programmed.
  - `dte_tj_offset` = 0.
  - Fuzzy fan control is never turned on in radeon.
  - UVD and VCE DPM are on.
  - Deep sleep is on.
  - Thermal-throttle-low notification and FPS limits are off.
- ULV parameter (`CG_ULV_PARAMETER`, SMC) = 0x00040035, set when a PowerPlay state carries the ULV class.
- Phase-shedding control is on (`vddc_phase_shed_control`).
- PCC GPIO (`VDDC_PCC_GPIO_PINID` in the BIOS GPIO table): its bit shift sets a field of `CNB_PWRMGT_CNTL` (SMC 0xC0200004):
  - 0: `GNB_SLOW_MODE` (bits 1:0) = 1.
  - 1: `GNB_SLOW_MODE` = 2.
  - 2: `GNB_SLOW`.
  - 3: `FORCE_NB_PS1`.
  - 4: `DPM_ENABLED`.

### 5.2 PmFuses (`ci_populate_pm_base`)

Only with power containment. The offset of the 76-byte `SMU7_Discrete_PmFuses` is read from the firmware header field
`PmFuseTable`. VID(v mV) = (6200 - 4 * v) / 25 (`ci_convert_to_vid`, SVI2 6.25 mV steps).

- `BapmVddCVidHiSidd[]`, `BapmVddCVidLoSidd[]`, `BapmVddCVidHiSidd2[]`:
  - This fails unless the CAC leakage table has at most 8 entries and the same count as the VDDC-on-engine-clock table.
  - With the EVV platform cap: Lo = VID(vddc1), Hi = VID(vddc2), Hi2 = VID(vddc3).
  - Otherwise: Lo = VID(vddc), Hi = VID(leakage).
- `VddCVid[]`: VID of each VDDC voltage-table entry (at most 8).
- `SviLoadLineEn` and `SviLoadLineVddC` from the defaults; `SviLoadLineTrimVddC` = 3; `SviLoadLineOffsetVddC` = 0.
- `TDC_VDDC_PkgLimit` = PowerPlay TDC (`usTDC` of the PowerTune table) * 256. `TDC_VDDC_ThrottleReleaseLimitPerc` and
  `TDC_MAWt` from the defaults.
- `TdcWaterfallCtl`: the default value (5 in every set); see section 7 for the read that precedes it.
- `FuzzyFan_PwmSetDelta` = the fan output sensitivity. radeon replaces it with the default 4836 when it is 0 or has bit 15 set.
- `GnbLPMLMaxVid` and `GnbLPMLMinVid` = the largest and smallest non-zero Hi and Lo VIDs over the 8 entries. It fails if
  either is 0.
- `BapmVddCBaseLeakageHiSidd` and `LoSidd` = (high and low CAC leakage of the PowerTune table / 100) * 256.
- The structure is copied whole to the fuse-table offset.

### 5.3 BAPM fields of the DPM table (`ci_populate_bapm_parameters_in_dpm_table`)

- `DefaultTdp` = PowerTune `usTDP` * 256; `TargetTdp` = `usConfigurableTDP` * 256 (8.8 watts).
- `DTETjOffset` = 0; `GpuTjMax` = high thermal limit / 1000 (°C); `GpuTjHyst` = 8.
- `DTEAmbientTempBase` from the defaults.
- `PPM_PkgPwrLimit` = PPM `dgpu_tdp` * 256 / 1000 and `PPM_TemperatureLimit` = PPM `tj_max` * 256 when a PPM table exists.
  Both are 0 without one.
- `BAPM_TEMP_GRADIENT` from the defaults.
- `BAPMTI_R[5][3][1]` and `BAPMTI_RC[5][3][1]` from the defaults in order, each a big-endian 16-bit value.

### 5.4 Power containment, CAC and DIDT enable

Containment enable (`ci_enable_power_containment`), with the containment cap:

The driver keeps a private feature mask (not a hardware register): 0x1 BAPM, 0x2 TDC limit, 0x4 package-power limit.

1. With the BAPM cap: `PPSMC_MSG_EnableDTE` (0x87). Success sets feature flag 0x1.
2. With the TDC cap: `PPSMC_MSG_TDCLimitEnable` (0x169). Success sets flag 0x2.
3. With the package-power cap: `PPSMC_MSG_PkgPwrLimitEnable` (0x185). On success, flag 0x4 is set and `PPSMC_MSG_PkgPwrSetLimit`
   (0x187) is sent with the maximum power delivery limit * 256. That limit is `usMaximumPowerDeliveryLimit` of a revision 1 or
   later PowerTune table, or 255 for revision 0.

Disable sends `TDCLimitDisable` (0x16A), `DisableDTE` (0x88) and `PkgPwrLimitDisable` (0x186), in that order, for the flags
that are set, then clears the mask.

- CAC: `PPSMC_MSG_EnableCac` (0x53) / `DisableCac` (0x54) with the CAC cap.
- Level control (`ci_power_control_set_level`, with the containment cap): target TDP = (100 - adjustment) *
  `usConfigurableTDP` / 100, in watts with no 8.8 scaling. It is always sent with `PPSMC_MSG_OverDriveSetTargetTdp` (0x188).
- DIDT (never active by default): inside RLC safe mode, program the `didt_config_ci` list (companion section 6), then set
  `DIDT_CTRL_EN` (bit 0) of the CTRL0 register of each block whose ramping cap is set.
  - List entry types: 0 MMR (byte address = offset * 4); 1 SMC indirect; 2 DIDT indirect (`CIK_DIDT_IND_INDEX` 0xCA00,
    `CIK_DIDT_IND_DATA` 0xCA04).
  - Type 3 is "cache": its (value << shift) & mask bits are collected and ORed into the next entry of another type. That entry
    is still a read-modify-write. The collected bits are then cleared.

### 5.5 Leakage voltages (`ci_get_leakage_voltages`, `ci_patch_dependency_tables_with_leakage`)

There are 8 virtual ids, 0xFF01 to 0xFF08. A result is kept when it is not 0 and not equal to the id.

- With the EVV platform cap, for each id: find the VDDC-on-engine-clock entry whose voltage equals the id, and ask AtomBIOS
  `GetVoltageInfo` for the EVV voltage (mode `ATOM_GET_VOLTAGE_EVV_VOLTAGE`, 9) of VDDC at that entry's engine clock.
- Otherwise:
  1. `SetVoltage` revision 3 or 4 in mode `ATOM_GET_LEAKAGE_ID` (8) returns the chip's leakage id.
  2. The `ASIC_ProfilingInfo` table revision 2.1 lists `ucLeakageBinNum` bin limits at `usLeakageBinArrayOffset`, the VDDC
     ids at `usElbVDDC_IdArrayOffset` and the voltage levels at `usElbVDDC_LevelArrayOffset`, with the same layout for VDDCI.
  3. For a virtual id at VDDC position i, the first bin j with leakage id <= bin[j] gives level[j * ElbVDDC_Num + i]. VDDCI
     uses its own arrays.
- The VDDC list patches:
  - the VDDC-on-engine-clock, VDDC-on-memory-clock and VDDC-on-display-clock tables (radeon fills the display-clock table with
    its fixed four entries only after the patching, so that call sees an empty table and does nothing);
  - the UVD, VCE, SAMU and ACP tables;
  - the phase-shedding limits table;
  - the AC and DC maximum VDDC;
  - the CAC leakage table's `vddc`.
- The VDDCI list patches the VDDCI-on-memory-clock table and the AC/DC maximum VDDCI.
- Then (`ci_set_private_data_variables_based_on_pptable`):
  - min and max VDDC = the first and last entries of the VDDC-on-engine-clock table;
  - min and max VDDCI = the first and last entries of the VDDCI-on-memory-clock table;
  - the AC maximum engine clock, memory clock and VDDC are taken at the last index of the VDDC-on-engine-clock table (the
    memory clock from the VDDC-on-memory-clock table at that index, section 7);
  - the AC maximum VDDCI is the last VDDCI-on-memory-clock entry.

### 5.6 MC register table

Built as in 4.10, with these differences:

- More shadows are copied first:

  | Live register | Address | Shadow (`_LP`) | Address |
  |---|---|---|---|
  | `MC_SEQ_DLL_STBY` | 0x3638 | `MC_SEQ_DLL_STBY_LP` | 0x363C |
  | `MC_SEQ_G5PDX_CMD0` | 0x360C | `MC_SEQ_G5PDX_CMD0_LP` | 0x3610 |
  | `MC_SEQ_G5PDX_CMD1` | 0x3614 | `MC_SEQ_G5PDX_CMD1_LP` | 0x3618 |
  | `MC_SEQ_G5PDX_CTRL` | 0x3604 | `MC_SEQ_G5PDX_CTRL_LP` | 0x3608 |
  | `MC_SEQ_PMG_DVS_CMD` | 0x3630 | `MC_SEQ_PMG_DVS_CMD_LP` | 0x3634 |
  | `MC_SEQ_PMG_DVS_CTL` | 0x3628 | `MC_SEQ_PMG_DVS_CTL_LP` | 0x362C |

- The array limit is 16 (`SMU7_DISCRETE_MC_REGISTER_ARRAY_SIZE`) and there are 6 sets (`SMU7_MAX_LEVELS_MEMORY`). Set i
  belongs to memory DPM level i.
- Hawaii 0x67B0 and 0x67B1 revision 0 with `MC_SEQ_MISC0` bits 11:8 = 3 run `ci_register_patching_mc_seq` before the special
  registers. The intended patches apply to ranges whose highest clock is 125000 or 137500:
  - `MC_SEQ_MISC1`: bits 2:0 = 7.
  - `MC_SEQ_WR_CTL_D0` and `_D1`: keep the 0xFFFF0F00 bits and OR in 0xD0DD.
  - `MC_SEQ_WR_CTL_2`: 0.
  - `MC_SEQ_CAS_TIMING`: keep the 0xFFE0FE0F bits and OR in 0x000C0140 (125000) or 0x000C0150 (137500).
  - `MC_SEQ_MISC_TIMING`: keep the 0xFFFFFFE0 bits and OR in 0x30 or 0x35.

  These patches never take effect in radeon (section 7). What does happen: `MC_SEQ_IO_DEBUG_INDEX` = 3, then
  `MC_SEQ_IO_DEBUG_DATA` bits 18:16 = 1. The routine also fails with 16 or more registers. amdgpu's CI SMU manager has no such
  patch.
- Initial upload: the addresses and every memory level's set are copied whole to `mc_reg_table_start`. Later, only when the
  memory-clock table changed through overdrive, only the sets of the memory levels are rewritten.

### 5.7 ACPI level (`ci_populate_smc_acpi_level`)

Graphics ACPI level:

- `Flags` loses the DC bit.
- `MinVddc` = (PowerPlay ACPI VDDC, or else the lowest VDDC of the PowerPlay table) * 4.
- `MinVddcPhases` = 0 with phase-shedding control, else 1.
- `SclkFrequency` = the reference clock. `SclkDid` = the AtomBIOS engine-PLL post divider for it.
- `DisplayWatermark` low; `DeepSleepDivId` 0.
- `CgSpllFuncCntl`: `SPLL_PWRON` cleared, `SPLL_RESET` set. `CgSpllFuncCntl2`: `SCLK_MUX_SEL` = 4.
- `CgSpllFuncCntl3`, `_4` and both spread-spectrum words as read at init.
- `CcPwrDynRm` = `CcPwrDynRm1` = 0.

Memory ACPI level:

- `MinVddc` and `MinVddcPhases` as above.
- `MinVddci` = (ACPI VDDCI, or else the lowest VDDCI) * 4 when VDDCI is controlled; amdgpu copies `MinVddc` when it is not.
- `MinMvdd` = the MVDD for memory clock 0 * 4, or 0. radeon's lookup for this always reports failure, so radeon writes 0.
- `MclkPwrmgtCntl`: `MRDCK0_RESET` and `MRDCK1_RESET` set, `MRDCK0_PDNB` and `MRDCK1_PDNB` cleared. `DllCntl`: `MRDCK0_BYPASS`
  and `MRDCK1_BYPASS` cleared. The MPLL words are as read at init.
- `EnabledForThrottle` 0, `EnabledForActivity` 0, `UpH` 0, `DownH` 100, `VoltageDownH` 0, `ActivityLevel` = the memory activity
  target (10).
- `StutterEnable`, `StrobeEnable`, `EdcReadEnable`, `EdcWriteEnable` and `RttEnable` all 0.

### 5.8 ULV level (`ci_populate_ulv_level`)

- The ULV voltage is the PowerPlay table's `usBackbiasTime` field. radeon stores it as `backbias_response_time` and reads it
  back as the ULV voltage in mV. 0 means no ULV.
- d = VDDC-on-engine-clock entry 0 voltage - ULV voltage, or 0 when the ULV voltage is higher.
  - Without SVI2: `VddcOffset` = d (mV, 16-bit).
  - With SVI2: `VddcOffsetVid` = d * 100 / 625.
- `VddcPhase`: radeon writes 0 with phase-shedding control, else 1; amdgpu always writes 1.
- `CcPwrDynRm` = `CcPwrDynRm1` = 0.
- `CG_ULV_PARAMETER` = 0x00040035. Messages: `EnableULV` (0x62) / `DisableULV` (0x63).

### 5.9 Boot levels and table order (`ci_init_smc_table`)

Order of population:

1. Default DPM tables (2.2).
2. Voltage tables.
3. FPS limits (with the FPS cap: `FpsHighT` 45, `FpsLowT` 30).
4. `SystemFlags`.
5. ULV.
6. Graphics levels, memory levels, link levels.
7. ACPI level.
8. VCE, ACP and SAMU levels.
9. Arbiter timings.
10. UVD levels.
11. Boot levels.
12. Initial state.
13. BAPM fields.
14. The header fields of 2.5.

- `UvdBootLevel`, `VceBootLevel`, `AcpBootLevel` and `SamuBootLevel` = 0.
- `GraphicsBootLevel` and `MemoryBootLevel` first come from the default DPM tables of 2.2 (the level matching the BIOS boot
  clock). `ci_populate_smc_initial_state` then replaces them with the first index of the VDDC-on-engine-clock (and
  VDDC-on-memory-clock) table whose clock is at least the boot power state's level-0 engine (memory) clock. If no entry
  qualifies, the earlier value stays.
- `LowSclkInterruptT` is not part of the initial table: with the throttle-low cap (off in radeon) it is written into the DPM
  table in SMC RAM at each state change (`ci_update_sclk_t`).

Start-up order (`ci_dpm_enable`):

1. Voltage control and voltage tables.
2. MC register table.
3. Spread spectrum, thermal protection, SSTP, display gap, VC.
4. Firmware upload, header, arbiter switch to F1.
5. The SMC table; then the arbiter index, the MC register slots, PmFuses.
6. SMC start, VR-hot GPIO, display change notify, engine-clock control.
7. ULV, deep-sleep master switch, DPM start.
8. DIDT, CAC, power containment, `ci_power_control_set_level`.
9. Thermal auto-throttle source, thermal-based engine DPM.
10. Thermal controller (5.11).

### 5.10 UVD, VCE, ACP and SAMU levels

Built from the PowerPlay multimedia dependency tables (voltages after leakage patching, 5.5). Each table has at most 8 levels
(`SMU7_MAX_LEVELS_UVD`, `_VCE`, `_ACP`, `_SAMU`). Dividers are the post dividers that AtomBIOS returns for the clock (the
GPU-clock divider query).

| Level | Fields |
|---|---|
| UVD | `VclkFrequency`, `DclkFrequency`, `MinVddc` = v * 4, `MinVddcPhases` 1, `VclkDivider`, `DclkDivider` |
| VCE | `Frequency` = evclk, `MinVoltage` = v * 4, `MinPhases` 1, `Divider` |
| ACP | `Frequency`, `MinVoltage` = v (radeon and amdgpu do not multiply by 4 here), `MinPhases` 1, `Divider` |
| SAMU | `Frequency`, `MinVoltage` = v * 4, `MinPhases` 1, `Divider` |

The level counts are the table counts. In radeon each of the four routines reports failure for an empty table, which fails
the whole SMC table; amdgpu does this for VCE and ACP only.

Boot levels at run time live in `DPM_TABLE_475` (SMC 0x3F768):

| Field | Bits |
|---|---|
| `SamuBootLevel` | 7:0 |
| `AcpBootLevel` | 15:8 |
| `VceBootLevel` | 23:16 |
| `UvdBootLevel` | 31:24 |

UVD on (ungate):

1. `UvdBootLevel` = 0 with UVD DPM (the default) or an empty table, else count - 1.
2. The UVD enable mask has bit i set for each entry, walking from the top, whose voltage is at most the AC (or, on battery,
   DC) maximum VDDC. Without UVD DPM only the highest such entry is set.
3. Send `PPSMC_MSG_UVDDPM_SetEnabledMask` (0x12D).
4. If memory level 0 was enabled, clear bit 0 of the memory mask and send `MCLKDPM_SetEnabledMask` (0x146).
5. `UVDDPM_Enable` (0x154).

UVD off: restore memory bit 0 if it was cleared, then `UVDDPM_Disable` (0x155).

VCE, on a change of the encode clock:

- Encoding starts:
  1. Turn the VCE clock gating off.
  2. `VceBootLevel` = the first entry with evclk >= 30000, else the last.
  3. Set the mask as for UVD with `VCEDPM_SetEnabledMask` (0x12E).
  4. `VCEDPM_Enable` (0x15A).
- Encoding stops: clock gating back on, then `VCEDPM_Disable` (0x15B).

The SAMU and ACP enable paths are compiled out in radeon, so their levels are uploaded but never enabled.

### 5.11 Fan and thermal

As GFX6 (4.11), with these differences:

- The registers are in the SMC space.
- The temperature range writes only `DIG_THERM_INTH` and `DIG_THERM_INTL`.
- The alert message is `PPSMC_MSG_Thermal_Cntl_Enable` (0x10A); `Thermal_Cntl_Disable` is 0x133.
- The fan table is uploaded without halting the SMC.
- Fan control starts with `PPSMC_StartFanControl` and a parameter:
  - `FAN_CONTROL_FUZZY` (0), followed by `PPSMC_MSG_SetFanPwmMax` (0x19A) with the BIOS maximum PWM, when fuzzy fan control is
    supported (never in radeon);
  - otherwise `FAN_CONTROL_TABLE` (1).
- Static RPM mode is `FDO_PWM_MODE_STATIC_RPM` (5).
- Thermal limits written into the DPM table: Hawaii 94.5/95 °C, others 99.5/100 °C (2.1); shutdown 104 °C.

## 6. GFX7 APUs: remaining SMU fields (`kv_dpm.c`, `kv_smc.c`)

### 6.1 Defaults (`kv_dpm_init`)

- Activity target 30 for all 8 levels (`TRINITY_AT_DFLT`). Voltage drop time 0. SMC RAM end 0x40000.
- NB DPM is allowed (`enable_nb_dpm`) except on boards whose PCI subsystem vendor is 0x1849.
- Power containment and CAC caps on. DIDT off, so no ramping caps.
- Deep sleep on, auto thermal throttling on, "disable NB PS3 on battery" off.
- BAPM follows the `radeon_bapm` module parameter: -1 (default) turns it on only on Kabini and Mullins.
- FPS cap off. UVD power gating on. UVD DPM on. VCE, SAMU and ACP power gating off (amdgpu takes them from its power-gating
  flags). Stable P-state off.
- The high-voltage limit `high_voltage_t` is never set in radeon (0), so the "stop at the high-voltage limit" checks never
  trigger.
- `IntegratedSystemInfo` must be revision 8 (`kv_parse_sys_info_table`):
  - Boot engine clock, boot UMA clock and boot NB voltage index.
  - `htc_tmp_lmt` (203 if 0) and `htc_hyst_lmt` (5 if 0). The parse fails unless the limit is above the hysteresis.
  - NB DPM present = `ulSystemConfig` bit 3.
  - Four NB P-state memory clocks and N clocks (`KV_NUM_NBPSTATES` = 4).
  - DFS bypass allowed when `ulGPUCapInfo` has bit 0x10 (`SYS_INFO_GPUCAPS__ENABLE_DFS_BYPASS`).
  - The engine-clock/voltage mapping (up to 5 entries with strictly increasing clocks) and the 2-bit to 7-bit VID mapping (up
    to 4 entries, compacted) come from `sAvail_SCLK`.
- AC limits: the engine clock and voltage of the last mapping entry; memory clock = NB P-state 0's memory clock.
- `kv_patch_voltage_values`: the UVD, VCE, SAMU and ACP table voltages are VID codes. They are converted to mV once (6200 - 25
  * VID).
- Boot level: engine clock = boot engine clock, voltage index = boot NB voltage index, GNB slow allowed. The ACPI level is the
  same.

### 6.2 Start-up and shut-down order

`kv_dpm_enable`:

1. Firmware header: `DpmTable` and `SoftRegisters` offsets.
2. FPS limits (with the FPS cap: `FpsHighT` 45, `FpsLowT` 30).
3. Graphics levels (section 3).
4. Boot level: from the top down, the first level whose clock equals the boot engine clock, or level 0. It becomes
   `graphics_boot_level` and is enabled for activity.
5. DFS bypass per level (section 3).
6. Upload all 8 `GraphicsLevel` entries and `GraphicsDpmLevelCount`.
7. UVD, VCE, SAMU and ACP tables (6.3).
8. `CG_FTV_0` (SMC 0xC02001A8) = 0x3FFFC100.
9. Activity monitor start: `SCLK_PWRMGT_CNTL` (SMC 0xC0200008), clear `RESET_SCLK_CNT` (bit 5) and `RESET_BUSY_CNT` (bit 4),
   set `DYNAMIC_PM_EN` (bit 21).
10. `GraphicsThermThrottleEnable` = 1 (with auto throttling), `GraphicsVoltageChangeEnable` = 1, `GraphicsInterval` = 1,
    `GraphicsBootLevel`.
11. `EnableULV` (0x62).
12. `GENERAL_PWRMGT.GLOBAL_PWRMGT_EN`, then `PPSMC_MSG_DPM_Enable` (0x14E).
13. DIDT (never active), `EnableCac` (0x53).
14. Forget the ACP boot level (0xFF), so the next update always sends it.
15. `PPSMC_MSG_DisableBAPM` (0x121).

Late enable:

1. With the IRQ installed and an internal sensor:
   - Temperature range into `CG_THERMAL_INT_CTRL` (SMC 0xC2100028): `DIG_THERM_INTH` (bits 7:0) = 49 + high °C and
     `DIG_THERM_INTL` (bits 15:8) = 49 + low °C, after clamping to 0..255 °C. The range asked for is 90..120 °C.
   - Thermal interrupt enable sets bits 24 (`THERM_INTH_MASK`) and 25 (`THERM_INTL_MASK`); disable clears them. The driver
     sets the "mask" bits to enable.
2. Power-gate ACP, SAMU, VCE and UVD (6.4).

`kv_dpm_disable`:

1. `DisableBAPM`; on Mullins also NB DPM off.
2. Un-gate ACP, SAMU, VCE and UVD.
3. CAC off, DIDT off.
4. `CG_FTV_0` = 0.
5. `DPM_Disable` (0x14F), `DisableULV`.
6. Reset the activity monitor (set the two reset bits).
7. Thermal interrupt off.

### 6.3 Multimedia tables (`kv_populate_uvd_table` and the others)

Each routine does nothing for an empty table.

| Table | Per-level fields | Count, interval |
|---|---|---|
| UVD | `VclkFrequency`, `DclkFrequency` (32-bit), `MinVddNb` = voltage in mV (16-bit), `VClkBypassCntl`, `DClkBypassCntl` (section 3, by clock), `VclkDivider`, `DclkDivider` | `UvdLevelCount`, `UVDInterval` = 1 |
| VCE | `Frequency` = evclk, `MinVoltage` (mV), `ClkBypassCntl`, `Divider` | `VceLevelCount`, `VCEInterval` = 1 |
| SAMU | `Frequency`, `MinVoltage`, `ClkBypassCntl`, `Divider` | `SamuLevelCount`, `SAMUInterval` = 1 |
| ACP | `Frequency`, `MinVoltage`, `Divider` (no bypass, no high-voltage stop) | `AcpLevelCount`, `ACPInterval` = 1 |

- Dividers are the post dividers of the AtomBIOS engine-PLL parameter query (`COMPUTE_ENGINE_PLL_PARAM`).
- All 8 level slots are copied each time, whatever the count.

### 6.4 Multimedia power gating and boot levels

UVD:

- Gate:
  1. With UVD power gating: stop UVD and its clock gating.
  2. Disable UVD DPM (`UVDDPM_Disable` 0x155).
  3. `PPSMC_MSG_UVDPowerOFF` (0x60).
- Un-gate:
  1. `UVDPowerON` (0x61); resume and start UVD; clock gating on.
  2. `UvdBootLevel` = count - 1, or 0 for an empty table.
  3. The mask is 1 << boot level without UVD DPM or with stable P-state, else 0x1F.
  4. Write `UvdBootLevel`, send `UVDDPM_SetEnabledMask` (0x12D), then `UVDDPM_Enable` (0x154).

VCE (on a change of the encode clock):

- Starting:
  1. Un-gate VCE (`VCEPowerON` 0x10F with VCE power gating), clock gating off.
  2. `VceBootLevel` = count - 1 for stable P-state, else the first entry with evclk >= the requested evclk.
  3. With stable P-state, `VCEDPM_SetEnabledMask` with that one bit.
  4. `VCEDPM_Enable`.
- Stopping: `VCEDPM_Disable`, clock gating on, gate (`VCEPowerOFF` 0x10E).

SAMU:

- `SamuBootLevel` = count - 1 for stable P-state, else 0. With stable P-state, `SAMUDPM_SetEnabledMask` with that bit.
- Then `SAMUDPM_Enable` or `_Disable`.
- `SAMPowerON` / `SAMPowerOFF` (0x13A / 0x139) with SAMU power gating.

ACP:

- Same shape as SAMU, with `ACPPowerON` / `ACPPowerOFF` (0x138 / 0x137).
- The boot level is the first entry with a clock >= 0, which is always entry 0.
- On Kaveri every state change also sends `ACPDPM_SetEnabledMask` with 1 << boot level when it changed.
- Every ACP gating call returns at once on Kabini and Mullins.

### 6.5 Valid level range, DFS bypass and deep sleep

For a new state with levels 0..n-1:

- Valid range (`kv_set_valid_clock_range`):
  - lowest = the first graphics level whose clock is at least the state's level-0 clock, or the last level.
  - highest = from the top, the first level whose clock is at most the state's top clock, or level 0.
  - If lowest > highest, both become the one closer to the request: highest becomes lowest if (state low clock - clock of
    highest) > (clock of lowest - state top clock), else lowest becomes highest.
- DFS bypass (`kv_update_dfs_bypass_settings`, when DFS bypass is allowed): write into the boot level's `ClkBypassCntl` in SMC
  RAM. The value is that level's bypass code when the state needs DFS bypass (always, after 6.7), else 0.
- Deep-sleep divider (`kv_calculate_ds_divider`), for each valid level:
  - The minimum is max(10000, 800) = 10000.
  - With deep sleep and an engine clock at or above the minimum: `DeepSleepDivId` = the largest id from 5 down to 1 for
    which clock >> id is at least the minimum, else 0.
  - Without deep sleep, or below the minimum: 0.
  - The divider is 1 << id.
- `DisplayWatermark` = 1 for the highest valid level, 0 for the others in range.

### 6.6 NB P-state settings

Per valid level (`kv_calculate_nbps_level_settings`), with mclk = the AC maximum memory clock:

- Every valid level starts with `GnbSlow` = 1, `ForceNbPs1` = 0, `UpH` = 0.
- Kabini and Mullins, when the system-info table says NB DPM is present:
  - force_high = mclk >= NB P-state 3 memory clock, or 3 or more active CRTCs, or video running.
  - With force_high: `GnbSlow` = 0 on every valid level.
  - Without: on battery `ForceNbPs1` = 1 on level 0, and levels 1 to 4 get `GnbSlow` = 0.
- Kaveri, with NB DPM present and on battery: the lowest valid level gets `UpH` = 0x28 and `GnbSlow` = 0. It also gets
  `ForceNbPs1` = 1 when lowest and highest differ.

`NB_DPM_CONFIG_1` (SMC 0x3F9E8), written on Kaveri only, when NB DPM is present:

| Field | Bits |
|---|---|
| `Dpm0PgNbPsLo` | 7:0 |
| `Dpm0PgNbPsHi` | 15:8 |
| `DpmXNbPsLo` | 23:16 |
| `DpmXNbPsHi` | 31:24 |

| Chip, condition | Lo, Hi, XLo, XHi |
|---|---|
| Kabini, Mullins | 1, 0, 1, 0 (computed, never written) |
| Kaveri without NB DPM | 3, 0, 3, 0 (computed, never written) |
| Kaveri with NB DPM, force_high | 2, 2, 2, 2 |
| Kaveri with NB DPM, otherwise | 3, 2, 3, 2 |

For Kaveri, force_high is mclk >= NB P-state 3 memory clock, or video running, or 3 or more CRTCs, or "disable NB PS3 on
battery" set.

NB DPM is turned on with `PPSMC_MSG_NBDPM_Enable` (0x140) and off with `NBDPM_Disable` (0x141), both only when allowed.

### 6.7 State adjustment and state change

State adjustment (`kv_apply_state_adjust_rules`):

1. VCE clocks come from the current VCE state when VCE is active, else 0.
2. The floor engine clock is 10000.
3. With stable P-state, the floor is 75 % of the AC maximum, snapped down to a table entry. Because of a quirk it ends up as
   entry 0's clock whenever the match is not at index 0 (section 7).
4. With VCE active, the floor is raised to the VCE state's engine clock.
5. Every level is raised to the floor.
6. A level whose voltage is above the high-voltage limit is lowered to the clock of the highest entry within the limit (never
   active in radeon).
7. The state needs DFS bypass. Video is running if any of vclk, dclk, evclk or ecclk is set. The battery state follows the
   battery UI class.

State change (`kv_dpm_set_power_state`):

- First, if BAPM is allowed: `EnableBAPM` (0x120) on AC power, `DisableBAPM` on battery.
- Kabini and Mullins:
  1. Valid range, DFS bypass, deep-sleep divider, NB settings, watermarks.
  2. Force the lowest valid level, enable the new levels for activity, upload the levels and the count.
  3. `PPSMC_MSG_NoForcedLevel` (0x41).
  4. Set the enabled mask (bits lowest..highest) with `SCLKDPM_SetEnabledMask` (0x145).
  5. Force the lowest level again, then `NoForcedLevel` again.
  6. VCE update, `LowSclkInterruptT` (with the throttle-low cap).
  7. On Mullins, NB DPM on.
- Kaveri:
  1. Valid range, DFS bypass, deep-sleep divider, NB settings, watermarks.
  2. `PPSMC_MSG_SCLKDPM_FreezeLevel` (0x189); upload; `NB_DPM_CONFIG_1`; `SCLKDPM_UnfreezeLevel` (0x18A).
  3. Set the enabled mask.
  4. VCE update, ACP boot level, `LowSclkInterruptT`.
  5. NB DPM on.

Forcing a level:

- `PPSMC_MSG_SCLKDPM_GetEnabledMask` (0x162) returns the enabled mask in `SMC_SYSCON_MSG_ARG_0` (SMC 0x80000068).
- To force the highest or lowest enabled level i:
  - Kabini and Mullins send `PPSMC_MSG_DPM_ForceState` (0x104) with i.
  - Kaveri sends `SCLKDPM_SetEnabledMask` with 1 << i.
- "Auto" is `NoForcedLevel` on Kabini and Mullins, and the full valid mask on Kaveri.

## 7. Inconsistencies in the sources

These are behaviours of the Linux code as written. An implementation that follows the hardware intent should note them
rather than copy them blindly.

- `ci_register_patching_mc_seq` (radeon) compares the register's dword index shifted right by two more bits (s1 >> 2) against
  byte addresses. No register matches, so none of the 125000/137500 patches is applied; only the `MC_SEQ_IO_DEBUG` write
  happens. amdgpu has no such patch at all.
- The GFX7 ACP level's `MinVoltage` is not scaled by 4, unlike the other three multimedia tables (radeon and amdgpu).
- radeon's `ci_populate_smc_uvd_level`, `_vce_level`, `_acp_level` and `_samu_level` start with an error status, so an empty
  dependency table fails the SMC table initialisation.
- radeon `ci_populate_dw8` reads a dword at the firmware header address + the `PmFuseTable` field offset + the
  `TdcWaterfallCtl` offset. That is an address inside the header, not the fuse table, and the dword lands on
  `TdcWaterfallCtl` and the three bytes after it (`LPMLTemperatureMin`, `LPMLTemperatureMax`, `Reserved`).
  `TdcWaterfallCtl` is then overwritten with the default; the other three bytes keep what was read. amdgpu reads from the
  fuse table itself.
- Fuzzy-fan delta: radeon uses the default 4836 when the BIOS sensitivity is 0 or has bit 15 set. amdgpu's CI SMU manager
  does the opposite: it keeps the BIOS value in those cases and uses the default otherwise.
- `ci_populate_mvdd_value` (radeon) returns failure on every path, so the memory ACPI level's `MinMvdd` is always 0. The
  normal memory levels use another lookup and are not affected.
- `ci_set_private_data_variables_based_on_pptable` takes the AC maximum memory clock from the memory table at the engine
  table's last index.
- SI: `enable_ppm` is never set, so PAPM is never written; `si_patch_dependency_tables_based_on_leakage` errors are ignored;
  `si_initialize_smc_cac_tables` reports success even when it turned CAC off.
- SI and CI special MC registers: the bound check runs before each source register, so a BIOS list that already has 16
  registers fails. CI's last two checks use > instead of >=.
- KV stable P-state: after the search for an entry at or below 75 %, any match above index 0 is replaced by entry 0.
- KV `kv_get_vce_boot_level` can return the table count (one past the end) when no entry reaches the requested clock.
- KV `kv_get_acp_boot_level` tests clk >= 0, which is always true.
- KV sets the bits named `THERM_INTH_MASK` and `THERM_INTL_MASK` to enable the thermal interrupt.
