# Qualcomm display: PHY PLL, D-PHY timing and DisplayPort transfer-unit algorithms

Companion to [DisplayMdpDpu.md](DisplayMdpDpu.md). It describes, in prose and neutral pseudocode, the numeric algorithms a driver
needs for the DSI PHY PLLs, the DSI D-PHY and C-PHY lane timings, the HDMI 8996-family PLL divider search, the DisplayPort
transfer-unit (TU) parameters and the DisplayPort MVID/NVID values. Register names refer to
[DisplayMdpDpu.DsiRegisters.md](DisplayMdpDpu.DsiRegisters.md), [DisplayMdpDpu.HdmiEdpRegisters.md](DisplayMdpDpu.HdmiEdpRegisters.md)
and [DisplayMdpDpu.DpRegisters.md](DisplayMdpDpu.DpRegisters.md). All facts come from Linux commit 21eda3ea
(`drivers/gpu/drm/msm/dsi/phy/*`, `drivers/gpu/drm/msm/hdmi/hdmi_phy_8996.c`, `drivers/gpu/drm/msm/dp/dp_ctrl.c`); nothing here was
checked on hardware.

Notation: `ceil_div(a, b)` rounds a positive quotient up; `sdiv_up(a, b)` (b > 0) is a signed divide that rounds the magnitude up, i.e.
away from zero for both signs: `(a + b - 1) / b` for `a >= 0`, `(a - b + 1) / b` for `a < 0`, with C truncating division; integer
division truncates. "fx" values are 32.32 fixed point.

## 1. DSI D-PHY timing generators

All four generators take the bit clock `bitclk` (Hz) and the escape clock `escclk` (Hz) from the DSI host (section 7 of the main
document: `bitclk = byteclk * 8` for D-PHY, `byteclk * 7` for C-PHY). They work in picoseconds-times-1000 precision with
`coeff = 1000`:

```
ui  = 1000000 * coeff / (bitclk / 1000)        # one unit interval, scaled
lpx = 1000000 * coeff / (escclk / 1000)        # one escape-clock period, scaled (v1 only)
```

The common helper interpolates between a minimum and a maximum by a percentage:

```
interp(tmax, tmin, pct, min_result, even):
    v = sdiv_up((tmax - tmin) * pct, 100) + tmin
    if even and v is odd: return max(min_result, v - 1)
    return max(min_result, v)
```

`ta_go = 3`, `ta_sure = 0`, `ta_get = 4` in every generator that sets them.

### 1.1 Version 1 (28 nm, 28 nm-8960, 20 nm PHYs)

Percentages: `p0 = 10`; `p1 = 15` when `bitclk > 1.2 GHz` else 10; `p2 = 10`; `p3 = 40` when `bitclk <= 180 MHz` else 10.
All "even" flags are true except for clk_post and clk_pre.

| Field | tmin | tmax | pct | notes |
|---|---|---|---|---|
| clk_prepare | sdiv_up(38c, ui) - 2 | sdiv_up(95c, ui) - 2 | p0 | |
| hs_rqst | — | — | — | `t = lpx / ui`; odd `t` is used as is, even `t` becomes `max(0, t - 2)` |
| clk_zero | sdiv_up(300c - ((clk_prepare >> 1) + 1) * 2 * ui, ui) - 2 | 255, or 511 when tmin > 255 | p2 | when tmin > 255 interpolate between tmin and 2*tmin; then add `8 - ((hs_rqst + clk_prepare + clk_zero) & 7)` |
| clk_trail | sdiv_up(60c, ui) - 2 | sdiv_up(105c + 12ui - 20c, ui) - 2 | p3 | |
| hs_prepare | sdiv_up(40c + 4ui, ui) - 2 | sdiv_up(85c + 6ui, ui) - 2 | p1 | |
| hs_zero | sdiv_up(145c + 10ui - (((hs_prepare >> 1) + 1) * 2 * ui + 2ui), ui) - 2 | 255 | p2 | min_result 24 |
| hs_trail | ceil_div(60c + 4ui, ui) - 2 | sdiv_up(105c + 12ui - 20c, ui) - 2 | p3 | |
| hs_exit | sdiv_up(100c, ui) - 2 | 255 | p2 | |
| clk_post | sdiv_up(60c + 52ui - 24ui - ((hs_exit >> 1) + 1) * 2 * ui, 8ui) - 1 | 63 | p2 | not even |
| clk_pre | sdiv_up(((clk_prepare >> 1) + 1) * 2ui + ((clk_zero >> 1) + 1) * 2ui + 8ui + lpx, 8ui) - 1 | 63 | p2 | if tmin > 63: interpolate between tmin and 126, halve, and set `clk_pre_inc_by_2` |

(`c` stands for `coeff`.)

### 1.2 Version 2 (14 nm PHY)

Percentages: `p0 = 50`, `p1 = 50`, `p2 = 10`, `p3 = 30`, `p4 = 10`, `p5 = 2`. Half-byte mode is never enabled
(`hs_halfbyte_en = hs_halfbyte_en_ckln = 0`). Prepare delays: `hs_prep_dly_ckln = 0` when `bitclk > 100 MHz` else 3;
`hs_prep_dly = 0` when `bitclk > 120 MHz` else 1. `val = pd << 1`, `val_ckln = pd_ckln << 1`, `ui8 = 8 * ui`. No "even" rounding.

| Field | tmin | tmax | pct |
|---|---|---|---|
| clk_prepare | max(0, sdiv_up(38c - val_ckln*ui, ui8)) | max(0, (95c - val_ckln*ui) / ui8) | p0 |
| clk_zero | sdiv_up(300c - ((clk_prepare << 3) + val_ckln)*ui - 11ui, ui8) - 3 | 511 if tmin > 255 else 255 | p5 |
| clk_trail | ceil_div(60c + 3ui, ui8) | (105c + 12ui - 20c + 3ui) / ui8 | p3 |
| hs_prepare | max(0, sdiv_up(40c + 4ui - val*ui, ui8)) | max(0, (85c + 6ui - val*ui) / ui8) | p1 |
| hs_zero | sdiv_up(145c + 10ui - ((hs_prepare << 3) + val)*ui - 11ui, ui8) - 3 | 255 | p4 |
| hs_trail | ceil_div(60c + 7ui, ui8) | (105c + 12ui - 20c + 3ui) / ui8 | p3 |
| hs_rqst | `sdiv_up(50c - 8ui, ui8)` (direct) | | |
| hs_exit | ceil_div(100c, ui8) - 1 | 255 | p2 |
| hs_rqst_ckln | `sdiv_up(50c - 8ui, ui8)` (direct) | | |
| clk_post | ceil_div(60c + 9ui, ui8) - 1 | 63 | p2 |
| clk_pre | sdiv_up(8ui + ((clk_prepare << 3) + val_ckln)*ui + (((clk_zero + 3) << 3) + 11 - (pd_ckln << 1))*ui + ((hs_rqst_ckln << 3) + 8)*ui, ui8) - 1 | 63 | p2; when tmin > 63 interpolate to 126, halve, set clk_pre_inc_by_2 |

### 1.3 Version 3 (10 nm PHY)

Same percentages as version 2, no prepare delays. Differences from version 2:

- clk_prepare: tmin `max(0, sdiv_up(38c, ui8))`, tmax `max(0, 95c / ui8)`.
- clk_zero: tmin `sdiv_up(300c - (clk_prepare << 3)*ui, ui8) - 1`.
- hs_prepare: tmin `max(0, sdiv_up(40c + 4ui, ui8))`, tmax `max(0, (85c + 6ui) / ui8)`.
- hs_zero: tmin `sdiv_up(145c + 10ui - (hs_prepare << 3)*ui, ui8) - 1`.
- hs_trail: tmin `ceil_div(60c + 4ui, ui8) - 1`, tmax `(105c + 12ui - 20c) / ui8 - 1`.
- clk_pre: tmin `sdiv_up(8ui + (clk_prepare << 3)*ui + (((clk_zero + 3) << 3) + 11)*ui + ((hs_rqst_ckln << 3) + 8)*ui, ui8) - 1`.
- `byte_intf_clk_div_2 = true` (the DSI host then runs the byte interface clock at half the byte clock).

### 1.4 Version 4 (7 nm family: 7 nm, 5 nm, 4 nm, 3 nm PHYs)

Percentages: clk_prepare 50, clk_zero 2, clk_trail 30, hs_prepare 50, hs_zero 10, hs_trail 30, hs_exit 10. clk_prepare, clk_zero,
clk_trail, hs_prepare, hs_zero, hs_trail, hs_rqst and hs_exit use the version 3 formulas. The shared timings differ:

```
clk_post: tmin = ceil_div(60c + 52ui + (hs_trail + 1) * ui8, 16ui) - 1;  tmax = 255;  clk_post = interp(tmax, tmin, 5)
clk_pre:  tmin = ceil_div(52c + (clk_prepare + clk_zero + 1) * ui8 + 54c, 16ui) - 1;  tmax = 255
          clk_pre = ceil_div((tmax - tmin) * 125, 10000) + tmin          # 1.25 % of the range
byte_intf_clk_div_2 = true
```

The Linux source flags these formulas as not yet compared with the vendor driver. The comparison with the downstream driver
(SRC2 `dsi_phy_timing_calc.c` and `dsi_phy_timing_v4_0.c`, the generic calculator with its v4 hooks) gives:

- Same percentages (clk_prepare 50, clk_zero 2, clk_trail 30, hs_prepare 50, hs_zero 10, hs_trail 30, hs_rqst 0, hs_exit 10,
  clk_pre 1.25 %, clk_post 5 %) and the same expressions for clk_post and clk_pre minimum and maximum.
- For clk_post and clk_pre, downstream (`calc_clk_post`, `calc_clk_pre`) computes the times in integer nanoseconds and rounds
  the minimum down (truncating division) where Linux rounds it up (`ceil_div`). A Linux value can therefore be one count higher
  than the vendor value for the same rate; both lie inside the D-PHY limits, since each is interpolated between the minimum and
  maximum of that parameter. The other parameters are not uniformly different: downstream's clk_prepare minimum, for example,
  is rounded up as in Linux.
- Register order written by downstream for v4 D-PHY: TIMING_CTRL_0 = 0, then clk_zero, clk_prepare, clk_trail, hs_exit, hs_zero,
  hs_prepare, hs_trail, hs_rqst, 0x02, 0x04, 0x00, clk_pre, clk_post, the same as Linux (main document 15.4 step 8). C-PHY
  order: 0, 0, 0, 0, hs_exit, clk_pre, clk_prepare, clk_post, hs_rqst, 0x02, 0x04, 0x00, also the same.

Which rounding the hardware prefers cannot be settled from the sources; it is on the hardware-test list of the main document
(section 19).

### 1.5 C-PHY (7 nm family)

`ui7 = 7 * ui`.

| Field | value |
|---|---|
| clk_prepare | interp(max(0, 95c / ui7), max(0, sdiv_up(38c, ui7)), 50) |
| hs_rqst | interp(255, ceil_div(50c, ui7), 1) |
| hs_exit | interp(255, ceil_div(100c, ui7) - 1, 10) |
| clk_post | interp(32, 1, 80) |
| clk_pre | interp(64, min(64, sdiv_up(262c, ui7) - 1), 20) |

The downstream C-PHY calculator (SRC2 `dsi_phy_timing_v4_0.c`) uses the same percentages (clk_prepare 50, clk_pre 20, clk_post
80, hs_rqst 1, hs_exit 10). Its clk_pre limits are written in UI rather than in the units above: minimum `min(300 ns - 38 ns -
7 ui, 448 ui)`, maximum `448 ui`; clk_post minimum `7 ui`, maximum `224 ui`; results are counted in units of `7 ui`. Divided by
`7 ui`, these give the same maxima as the table (64 and 32).

## 2. DSI PHY PLLs

### 2.1 7 nm family PLL (SM8150 and later, SC7180/SC7280, SM8350 to SM8750, Kaanapali)

Reference clock 19.2 MHz, fractional divider with 18 fraction bits, VCO range from the PHY configuration (section 7.9 of the main
document; 600 MHz to 5 GHz except SM8150 1.0 to 3.5 GHz).

Divider tree (rates in Hz):

```
VCO --(PLL_OUTDIV_RATE[1:0], power of two 1/2/4/8)--> pll_out_div
pll_out_div --(CMN_CLK_CFG0[3:0], 1..15)--> pll_bit
pll_bit / 8 (D-PHY) or / 7 (C-PHY) = byte clock (provided to the DSI host)
pll_bit / 2 = pll_by_2_bit
D-PHY: CMN_CLK_CFG1[0] selects pll_bit (0) or pll_by_2_bit (1) -> dsiclk mux
C-PHY: pll_out_div * 2 / 7 = post_out_div, CMN_CLK_CFG1 DSICLK_SEL is written with 3 and the pixel source is post_out_div
D-PHY 7nm: pll_out_div / 4 = post_out_div (not used by the pixel path)
dsiclk mux --(CMN_CLK_CFG0[7:4], 1..15)--> pixel clock (provided to the DSI host)
```

Choose the dividers so that the VCO stays inside its range: the byte clock fixes `pll_bit = byteclk * 8`, and the driver tries
the out divider and bit divider combinations and keeps one whose VCO rate lies in range. Linux leaves this choice to its generic
clock framework (`drivers/clk/clk-divider.c`). How that resolves, stage by stage from the output back to the VCO:

1. Pixel divider (CMN_CLK_CFG0 [7:4], one-based 1..15) does not propagate to its parent: it takes the current parent rate and
   uses `div = ceil(parent / rate)` clamped to 1..15.
2. Bit divider (CMN_CLK_CFG0 [3:0], one-based 1..15) and out divider (PLL_OUTDIV_RATE [1:0], power of two 1, 2, 4, 8) both
   propagate to their parent. For each, the framework tries the dividers in ascending order. For divider `i`: if `rate * i`
   equals the parent's current rate, it takes `i` at once; otherwise it asks the parent to round `rate * i`, computes the
   resulting output `ceil(parent_rounded / i)`, and keeps `i` if that output is not above the request and strictly closer to it
   than the best so far. Ties therefore go to the smallest divider.
3. The VCO's round-rate clamps to the PHY's VCO range, so a request below the minimum is pushed up through a larger divider and a
   request inside the range is met with divider 1 at the stage nearest the VCO.

In practice, for a D-PHY byte clock `b`: the bit clock `8b` is produced with bit divider 1 and the smallest out divider for which
`8b * outdiv` is inside the VCO range; the pixel divider then follows from the VCO rate. The 10 nm PLL (2.2) has the same tree
and the same rules.

Decimal and fractional start values:

```
dec_x = vco * 2^18 / (2 * 19.2 MHz)
dec   = dec_x >> 18                  -> PLL_DECIMAL_DIV_START_1
frac  = dec_x & 0x3ffff              -> FRAC_DIV_START_LOW_1 [7:0], MID_1 [15:8], HIGH_1 [17:16]
read back: vco = dec * 38.4 MHz + 38.4 MHz * frac / 2^18
```

`PLL_CLOCK_INVERTERS_1` by PHY generation (`vco` in Hz):

| Generation (quirk) | value |
|---|---|
| V4_0 (SM8150) | 0x28 always |
| V4_1 (7 nm, SC7280, SM6375) | <= 1.0 GHz 0xa0; <= 2.5 GHz 0x20; <= 3.02 GHz 0x00; above 0x40 |
| V4_2 (SM8350, SA8775P), V4_3 (SM8450) | <= 1.0 GHz 0xa0; <= 2.5 GHz 0x20; <= 3.5 GHz 0x00; above 0x40 |
| V5_2 (4 nm, SAR2130P, Milos) | <= 1.3 GHz 0xa0; <= 2.5 GHz 0x20; <= 4.0 GHz 0x00; above 0x40 |
| V7_2 (3 nm) | < 163 MHz 0xa0; < 175 MHz 0x20; < 325 MHz 0xa0; < 350 MHz 0x20; < 650 MHz 0xa0; < 700 MHz 0x20; < 1.3 GHz 0xa0; < 2.5 GHz 0x20; < 4.0 GHz 0x00; else 0x40 |

Set-rate sequence (bias must be on while the PLL registers are written):

1. Enable the PLL bias: set `CMN_CTRL_0.PLL_SHUTDOWNB`, write `PLL_SYSTEM_MUXES = 0xc0`, wait 250 ns. (A reference count keeps the bias
   on while any user needs it; it is turned off by clearing `PLL_SHUTDOWNB`, writing `PLL_SYSTEM_MUXES = 0`, waiting 250 ns.)
2. Commit the dividers: `PLL_CORE_INPUT_OVERRIDE = 0x12`; decimal and fraction registers as above; `PLL_LOCKDET_RATE_1 = 0x40`;
   `PLL_LOCK_DELAY = 0x06`; `PLL_CMODE_1 = 0x10` (D-PHY) or `0x00` (C-PHY); `PLL_CLOCK_INVERTERS_1` from the table.
3. Frequency-independent registers: `ANALOG_CONTROLS_FIVE_1 = 0x01`, or `0x03` when not V4_0 and VCO >= 3.1 GHz;
   `VCO_CONFIG_1`: V4_1: 0x08 below 1.52 GHz, 0x01 below 2.99 GHz, else 0x00; V4_2/V4_3: 0x08 below 1.52 GHz, 0x01 from 2.99 GHz,
   else 0x00; V5_2/V7_2: 0x08 below 1.557 GHz else 0x01; others 0x00. Then in order: `ANALOG_CONTROLS_FIVE = 0x01`,
   `ANALOG_CONTROLS_TWO = 0x03`, `ANALOG_CONTROLS_THREE = 0x00`, `DSM_DIVIDER = 0x00`, `FEEDBACK_DIVIDER = 0x4e`,
   `CALIBRATION_SETTINGS = 0x40`, `BAND_SEL_CAL_SETTINGS_THREE = 0xba`, `FREQ_DETECT_SETTINGS_ONE = 0x0c`, `OUTDIV = 0x00`,
   `CORE_OVERRIDE = 0x00`, `PLL_DIGITAL_TIMERS_TWO = 0x08`, `PLL_PROP_GAIN_RATE_1 = 0x0a`, `PLL_BAND_SEL_RATE_1 = 0xc0`,
   `PLL_INT_GAIN_IFILT_BAND_1 = 0x84` then `0x82`, `PLL_FL_INT_GAIN_PFILT_BAND_1 = 0x4c`, `PLL_LOCK_OVERRIDE = 0x80`,
   `PFILT = 0x29` then `0x2f`, `IFILT = 0x2a` then `0x3f` (V4_0: `0x22`); when not V4_0, `PERF_OPTIMIZE = 0x22` on this PHY and, in
   bonded mode, on the slave PHY.
4. Spread spectrum (Linux never enables it; defaults 31.5 kHz, 4800 ppm offset, adjust period 2):
   `per = round(19.2 MHz / ssc_freq) / 2 - 1`, reduced by `(per + 1) mod (adj_per + 1)`;
   `step = ((dec << 18) + frac) * offset_ppm * (adj_per + 1) / (per + 1) / 1e6` rounded to nearest. Write STEPSIZE_LOW/HIGH_1,
   DIV_PER_LOW/HIGH_1, ADJPER_LOW/HIGH_1, then `SSC_CONTROL = BIT(1) | center ? BIT(0)`.
5. Drop the bias reference.

Prepare (lock) sequence:

1. Bias on (and on the slave in bonded mode).
2. `CMN_PLL_CNTRL = 1`.
3. Poll `PLL_COMMON_STATUS_ONE` bit 0 every 100 µs for up to 5 ms; on timeout report lock failure.
4. Digital reset of the PHY (and the slave): `CMN_GLBL_DIGTOP_SPARE4 = 1` then `0`.
5. Enable the global clock (and the slave's): `CMN_CTRL_3 = 0x04`, then set `CMN_CLK_CFG1.CLK_EN | CLK_EN_SEL`.
6. `CMN_RBUF_CTRL = 1` (and on the slave).

Unprepare: clear `CMN_CLK_CFG1.CLK_EN`, `CMN_PLL_CNTRL = 0`, `CMN_RBUF_CTRL = 0`, drop the bias; the same on the slave.

Bonded (dual DSI) use: the master PHY's `CMN_CLK_CFG1.BITCLK_SEL = 0` (own PLL), the slave's `BITCLK_SEL = 1` (external PLL). On
V7_2 the master also writes `CMN_CTRL_5 = 0x07`.

State save/restore across power collapse: save `PLL_OUTDIV_RATE[1:0]`, `CMN_CLK_CFG0[3:0]` and `[7:4]`, and
`CMN_CLK_CFG1.DSICLK_SEL`; on restore write them back and repeat the set-rate sequence with the saved VCO rate.

### 2.2 10 nm PLL (SDM845, SDM670, MSM8998)

Same structure and the same decimal/fraction formula as 7 nm (19.2 MHz reference, 18 fraction bits). VCO range 1.0 to 3.5 GHz.
Differences:

- Proportional gain: 8 when VCO <= 1.9 GHz, 10 when <= 3.0 GHz, else 12 (written to `PLL_PROP_GAIN_RATE_1`).
- Clock inverters: 8 below 1.1 GHz, else 0 (`PLL_CLOCK_INVERTERS`). `PLL_CMODE = 0x10`. `PLL_LOCKDET_RATE_1 = 64`.
- Frequency-independent registers: `ANALOG_CONTROLS_ONE = 0x80`, `TWO = 0x03`, `THREE = 0x00`, `DSM_DIVIDER = 0`,
  `FEEDBACK_DIVIDER = 0x4e`, `CALIBRATION_SETTINGS = 0x40`, `BAND_SEL_CAL_SETTINGS_THREE = 0xba`, `FREQ_DETECT_SETTINGS_ONE = 0x0c`,
  `OUTDIV = 0`, `CORE_OVERRIDE = 0`, `PLL_DIGITAL_TIMERS_TWO = 0x08`, `PLL_PROP_GAIN_RATE_1 = 0x08`, `PLL_BAND_SET_RATE_1 = 0xc0`,
  `PLL_INT_GAIN_IFILT_BAND_1 = 0xfa`, `PLL_FL_INT_GAIN_PFILT_BAND_1 = 0x4c`, `PLL_LOCK_OVERRIDE = 0x80`, `PFILT = 0x29`,
  `IFILT = 0x3f`.
- Bias enable writes `PLL_SYSTEM_MUXES = 0xc0`; lock and enable sequence as for 7 nm.

### 2.3 14 nm PLL (MSM8996, SDM660, SDM630, MSM8953, QCM2290, SM6125, SM6150)

Reference 19.2 MHz, VCO 1.3 to 2.6 GHz, 20 fraction bits.

```
dec_x = vco * 2^20 / 19.2 MHz;   dec_start = dec_x >> 20;   div_frac_start = dec_x & 0xfffff
plllock_cnt = 1 -> duration 256 (0 -> 1024, 2 -> 128, 3 -> 32)
plllock_cmp = duration * dec_x / 2^20 / 10
vco_div_ref  = (19.2e6 * 5 / 1e6) & 0x3ff - 2 = 94
vco_count    = (vco / 1 MHz) * 5 / 10
kvco_div_ref = (19.2e6 * 5 / 1e6) & 0x3ff - 1 = 95
kvco_slope   = 600 (1.3..1.8 GHz], 400 (1.8..2.3 GHz), 280 (2.3..2.6 GHz), else 0
kvco_count   = kvco_slope * 2 / 100 * 5
```

Spread spectrum is enabled by default: down spread, 5 (ppm/1000) spread, 31.5 kHz, adjust period 37.
`ssc_period = ceil_div(19200, 31500 / 500) - 1`; `step = ((vco / 19200) << 20) / 1000 * spread / 1000 * (adj + 1) / (period + 1)`
rounded up, low 16 bits.

Commit sequence: `CMN_LDO_CNTRL = 0x3c`; common block (`SYSCLK_EN_RESET = 0`, `TXCLK_EN = 1`, `RESETSM_CNTRL = 48`,
`RESETSM_CNTRL2 = 4 << 3`, `RESETSM_CNTRL5 = 5`, VCO_DIV_REF1/2, KVCO_DIV_REF1/2, `PLL_MISC1 = 16`, `IE_TRIM = 4`, `IP_TRIM = 4`,
`CP_SET_CUR = 0x09`, `PLL_ICPCSET = 0`, `PLL_ICPMSET = 0`, `PLL_ICP_SET = 0x24`, `PLL_LPF1 = 0x1b`, `IPTAT_TRIM = 7`,
`PLL_CRCTRL = 0x12`); software reset (`CMN_PLL_CNTRL = 0`, `CMN_CTRL_1 = 0x20`, wait 10 µs, `CMN_CTRL_1 = 0`);
`CMN_CLK_CFG1 = 1`; `CMN_CTRL_0 = 0xff`; DEC_START, DIV_FRAC_START1..3 (8/8/4 bits), PLLLOCK_CMP1..3 (8/8/2 bits),
`PLLLOCK_CMP_EN = plllock_cnt << 1`, VCO_COUNT1/2, KVCO_COUNT1/2, `PLL_LPF2_POSTDIV = 3`; then the SSC registers
(ADJ_PER1/2, PER1/2, STEP_SIZE1/2, `SSC_EN_CENTER = 1 | center << 1`).

Lock: poll `RESET_SM_READY_STATUS` bit 5 (locked) and then bit 0 (ready), each up to `n` tries with a fixed delay.

Divider tree: VCO -> N1 post-divider (CMN_CLK_CFG0 [3:0], one-based 1..15, propagates to the VCO) -> /8 = byte clock; N1 output
-> fixed /2 (Linux forces CMN_CLK_CFG1 DSICLK_SEL = 1 instead of modelling the mux) -> N2 post-divider (CMN_CLK_CFG0 [7:4],
one-based 1..15, does not propagate) = pixel clock. The dividers are chosen by the rules of 2.1. In bonded mode the master copies
its CMN_CLK_CFG0 value to the slave PHY.

### 2.4 28 nm PLL (MSM8974, APQ8084, MSM8916, MSM8226, MSM8937, MSM8x26 family)

Reference 19.2 MHz, VCO 350 to 750 MHz. Loop-filter resistance by VCO rate (first row whose limit is >= the rate):

| VCO <= (Hz) | LPFR_CFG |
|---|---|
| 479500000 | 8 |
| 480000000 | 11 |
| 575500000 | 8 |
| 576000000 | 12 |
| 610500000 | 8 |
| 659500000 | 9 |
| 671500000 | 10 |
| 672000000 | 14 |
| 708500000 | 10 |
| 750000000 | 11 |

Divider computation:

```
if vco mod 19.2 MHz != 0:   # fractional
    REFCLK_CFG = DBLR; frac_mode = 1
    div_fb_x1000 = vco / (19.2 MHz / 500);  gen_vco = div_fb_x1000 * (19.2 MHz / 500)
else:
    REFCLK_CFG = 0; frac_mode = 0
    div_fb_x1000 = vco / (19.2 MHz / 1000); gen_vco = div_fb_x1000 * (19.2 MHz / 1000)
frac_n = ((div_fb_x1000 mod 1000) << 16) / 1000
fractional: SDM_CFG0 = BYP_DIV(0); SDM_CFG1.DC_OFFSET = (div_fb_x1000 / 1000 & 0x3f) - 1; SDM_CFG3 = frac_n >> 8; SDM_CFG2 = frac_n & 0xff
integer:    SDM_CFG0 = BYP | BYP_DIV((div_fb_x1000 / 1000 & 0x3f) - 1); DC_OFFSET 0; SDM_CFG2 = SDM_CFG3 = 0
CAL_CFG11 = gen_vco / 256 MHz;  CAL_CFG10 = (gen_vco mod 256 MHz) / 1 MHz
```

Write order: `POSTDIV2_CFG = 3`; `LPFR_CFG`; `LPFC1_CFG = 0x70`; `LPFC2_CFG = 0x15`; `CHGPUMP_CFG = 0x02`; `CAL_CFG3 = 0x2b`;
`CAL_CFG4 = 0x06`; `LKDET_CFG2 = 0x0d`; SDM_CFG1, SDM_CFG2, SDM_CFG3, `SDM_CFG4 = 0`; wait 1 ms (LP PHY) or 1 µs; REFCLK_CFG;
`PWRGEN_CFG = 0`; `VCOLPF_CFG = 0x31`; SDM_CFG0; `CAL_CFG0 = 0x12`; `CAL_CFG6 = 0x30`; `CAL_CFG7 = 0`; `CAL_CFG8 = 0x60`;
`CAL_CFG9 = 0`; CAL_CFG10; CAL_CFG11; `EFUSE_CFG = 0x20`.

Lock (HPM variant), up to two attempts: software reset; `GLB_CFG = PWRDN_B`, wait 1 µs; add `PWRGEN_PWRDN_B`, wait 200 µs; add
`LDO_PWRDN_B`, wait 500 µs; add `ENABLE`, wait 600 µs; then `LKDET_CFG2 = 0x0c`, wait 100 µs, `LKDET_CFG2 = 0x0d` and poll for
lock (5 reads, 100 µs apart). The retry powers up again with an extra LDO toggle (LDO on, 250 µs, LDO off, 200 µs, LDO on, 500 µs)
before ENABLE.

Software reset (all variants): TEST_CFG = PLL_SW_RESET (bit 0), wait 1 µs, TEST_CFG = 0, wait 1 µs. GLB_CFG bits: PLL_PWRDN_B 0,
PLL_LDO_PWRDN_B 1, PLL_PWRGEN_PWRDN_B 2, PLL_ENABLE 3. Lock status: PLL STATUS bit 0 (PLL_RDY). Unprepare: GLB_CFG = 0.

8226 variant (MSM8226), up to seven attempts: software reset; CAL_CFG1 = 0x34; GLB_CFG = PWRDN_B, wait 200 µs; add PWRGEN_PWRDN_B,
wait 200 µs; add LDO_PWRDN_B and ENABLE together, wait 600 µs. Each attempt: LKDET_CFG2 = 0x0d, then 0x0c, wait 100 µs, 0x0d;
poll PLL_RDY 5 times 100 µs apart. On failure: software reset, PWRGEN_CFG = 0, wait 50 µs, GLB_CFG = PWRDN_B | PWRGEN_PWRDN_B,
wait 100 µs, add LDO_PWRDN_B | ENABLE, wait 600 µs, and try again.

LP variant (MSM8916 class "28 nm LP", MSM8937), one attempt: software reset; CAL_CFG1 = 0x34, wait 500 ns; GLB_CFG = PWRDN_B,
500 ns; add PWRGEN_PWRDN_B, 500 ns; add LDO_PWRDN_B | ENABLE, 500 ns; LKDET_CFG2 = 0x04, 500 ns, 0x05, wait 512 µs; poll
PLL_RDY 10 times 50 µs apart. (The LP variant also waits 1 ms instead of 1 µs in the write order above.)

Divider tree (28 nm): VCO -> analog post-divider POSTDIV1_CFG [3:0] (value + 1, 1..16, propagates) -> fixed /2 =
`indirect_path_div2`; byte mux VREG_CFG bit 1 selects the VCO (0) or `indirect_path_div2` (1), then a fixed /4 gives the byte
clock (so byte = VCO / 4 directly, or VCO / (2 * postdiv1) / 4); pixel clock = VCO / (POSTDIV3_CFG [7:0] + 1), not propagating.
Divider choice follows the rules of 2.1.

#### 2.4.1 28 nm-8960 PLL (APQ8064, MSM8960)

Reference 27 MHz (PXO), VCO 600 to 1200 MHz, fixed reference pre-divider 27 (so the comparison frequency is 1 MHz).

1. Set rate: `fb = (vco / 10) * 27 / (27 MHz / 10) / 2 - 1`; PLL_CTRL_1 = `fb & 0xff`; PLL_CTRL_2 |= `(fb >> 8) & 0x07`;
   PLL_CTRL_3 |= `27 - 1` (6-bit reference divider); PLL_CTRL_6 = 0x0f; PLL_CTRL_8 |= `0x7 << 4`. (Linux ORs into CTRL_2, CTRL_3
   and CTRL_8 without clearing the field first.) Read back: `vco = 27 MHz / (CTRL_3[5:0] + 1) * ((CTRL_2[2:0] << 8 | CTRL_1) + 1)
   * 2` when PLL_CTRL_0.ENABLE is set.
2. Byte divider PLL_CTRL_9 [7:0] (value + 1) chosen from the byte rate: with bit rate `8 * byte` below 125 Mb/s the VCO factor is
   64, below 250 Mb/s 32, below 600 Mb/s 16, otherwise 8; VCO = byte * factor, CTRL_9 |= `factor - 1`.
3. Prepare: bit divider = (CTRL_9 + 1) / 8; PLL_CTRL_8 [3:0] = `bit_div - 1`; PLL_CTRL_0 = ENABLE; poll PLL_RDY register bit 0 up
   to 1000 times, 100 µs apart.
4. Pixel (DSI) clock: VCO / (PLL_CTRL_10 [7:0] + 1).
5. Unprepare: PLL_CTRL_0 = 0. Power-collapse state: save CTRL_8, CTRL_9, CTRL_10 and the VCO rate; restore by set rate then
   writing them back.

### 2.5 20 nm PLL (MSM8994; downstream SRC1 `pll/dsi_pll_20nm.c`, `pll/dsi_20nm_pll_util.c`)

Linux has a 20 nm DSI PHY but no driver for its PLL; the values below are from the downstream driver. Reference 19.2 MHz, VCO
300 MHz to 1.5 GHz. Register offsets (PLL block): SYS_CLK_CTRL 0x000, PLL_VCOTAIL_EN 0x004, CMN_MODE 0x008, IE_TRIM 0x00c, IP_TRIM
0x010, PLL_CNTRL 0x014, PLL_PHSEL_CONTROL 0x018, IPTAT_TRIM_VCCA_TX_SEL 0x01c, PLL_IP_SETI 0x024, PLL_BKG_KVCO_CAL_EN 0x02c,
BIAS_EN_CLKBUFLR_EN 0x030, PLL_CP_SETI 0x034, PLL_IP_SETP 0x038, PLL_CP_SETP 0x03c, SYSCLK_EN_SEL_TXBAND 0x048, RESETSM_CNTRL
0x04c, RESETSM_CNTRL2 0x050, RESETSM_CNTRL3 0x054, DIV_REF1/2 0x060/0x064, KVCO_COUNT1 0x068, KVCO_CAL_CNTRL 0x070, KVCO_CODE
0x074, VREF_CFG3 0x080, PLLLOCK_CMP1/2/3 0x090/0x094/0x098, PLLLOCK_CMP_EN 0x09c, PLL_VCO_TUNE 0x0a8, DEC_START1 0x0ac,
SSC_EN_CENTER 0x0b4, FAUX_EN 0x0fc, DIV_FRAC_START1/2/3 0x100/0x104/0x108, DEC_START2 0x10c, PLL_RXTXEPCLK_EN 0x110, PLL_CRCTRL
0x114, LOW_POWER_RO_CONTROL 0x13c, POST_DIVIDER_CONTROL 0x140, HR_OCLK2_DIVIDER 0x144, HR_OCLK3_DIVIDER 0x148, RESET_SM 0x150,
CORE_VCO_TUNE 0x160, CORE_KVCO_CODE 0x168.

Divider tree: VCO -> mux (POST_DIVIDER_CONTROL bit 5: 0 direct, 1 indirect; bit 7 is set with every mux write) whose indirect
input is VCO / N (POST_DIVIDER_CONTROL [3:0], 1..15) / 2 -> HR_OCLK2 divider fixed at 4 (register = 3) -> /2 = byte clock. Pixel:
VCO -> HR_OCLK3 divider (register = div - 1, 1..255) -> /2 = pixel clock.

Rate values (integer arithmetic, `m = 2^20`):

```
x          = vco * m / (2 * 19.2 MHz)
dec        = x / m;                frac = x mod m
DEC_START1 = (dec & 0x7f) | 0x80;  DEC_START2 = ((dec >> 7) & 1) | 0x02
DIV_FRAC_START1 = (frac & 0x7f) | 0x80;  START2 = ((frac >> 7) & 0x7f) | 0x80;  START3 = ((frac >> 14) & 0x3f) | 0x40
cmp        = x * 2 * 1024 / (10 * m) - 1     -> PLLLOCK_CMP1/2/3 = bytes 0, 1, 2;  PLLLOCK_CMP_EN = 0x01
read back: vco = 2 * 19.2 MHz * dec + 2 * 19.2 MHz * frac / m
```

Enable sequence (bonded mode also programs the second PLL's common block 1 first, and powers it down again after locking):

1. Common block 1: PLL_VCOTAIL_EN = 0x82, BIAS_EN_CLKBUFLR_EN = 0x2a then 0x2b, RESETSM_CNTRL3 = 0x02.
2. Common block 2: SYS_CLK_CTRL 0x40, IE_TRIM 0x0f, IP_TRIM 0x0f, PLL_PHSEL_CONTROL 0x08, IPTAT_TRIM_VCCA_TX_SEL 0x0e,
   PLL_BKG_KVCO_CAL_EN 0x08, SYSCLK_EN_SEL_TXBAND 0x4a, DIV_REF1 0x00, DIV_REF2 0x01, PLL_CNTRL 0x07, KVCO_CAL_CNTRL 0x1f,
   KVCO_COUNT1 0x8a, VREF_CFG3 0x10, SSC_EN_CENTER 0x00, FAUX_EN 0x0c, PLL_RXTXEPCLK_EN 0x0a, LOW_POWER_RO_CONTROL 0x0f, CMN_MODE
   0x00.
3. Loop bandwidth: PLL_IP_SETI 0x03, PLL_CP_SETI 0x3f, PLL_IP_SETP 0x03, PLL_CP_SETP 0x1f, PLL_CRCTRL 0x77.
4. Rate registers as above.
5. First lock at this rate: RESETSM_CNTRL = 0x24, RESETSM_CNTRL2 = 0x07; start the VCO (PLL_VCOTAIL_EN = 0x03, RESETSM_CNTRL3 =
   0x02, wait 10 µs, RESETSM_CNTRL3 = 0x03); poll RESET_SM bit 5, then bit 6, each every 1 ms for up to 15 ms. On success save
   the calibration results CORE_KVCO_CODE and CORE_VCO_TUNE.
6. Re-lock at a rate that already locked once: write KVCO_CODE = `(saved_kvco & 0x3f) | 0x20` and PLL_VCO_TUNE = `(saved_tune &
   0x7f) | 0x80` (override with the saved codes), bypass calibration (RESETSM_CNTRL = 0xac, PLL_BKG_KVCO_CAL_EN = 0x28), start the
   VCO and poll as in step 5.
7. Disable: PLL_VCOTAIL_EN = 0x02, RESETSM_CNTRL3 = 0x06; then power down: SYS_CLK_CTRL = 0x00, CMN_MODE = 0x01,
   PLL_VCOTAIL_EN = 0x82, BIAS_EN_CLKBUFLR_EN = 0x02.

## 3. HDMI 8996-family PLL (MSM8996, also used as the model for 8998)

Constants: VCO 8 to 12 GHz, reference 19.2 MHz, lock compare count 1024, core clock divider 5. Bit clock `bclk = 10 * pixclk`;
above 3.4 GHz (HDMI 2.0 scrambled rates) the TMDS clock is `pixclk / 4`, otherwise `pixclk`.

Post-divider search:

```
ratios     = [2, 3, 4, 5, 6, 9, 10, 12, 14, 15, 20, 21, 25, 28, 35]
hs_divsel  = [0, 4, 8, 12, 1, 5, 2, 9, 3, 13, 10, 7, 14, 11, 15]     # register code for each ratio
half_rate = 0
repeat:
    for i in 0..14, for band in 0..3:
        vco = (bclk >> half_rate) * (ratios[i] << band)
    pick the smallest vco in [8 GHz, 12 GHz] (ties: the later candidate in ratio-major, band-minor order wins)
    if none and half_rate == 0: half_rate = 1 and repeat
result: vco, tx_band_sel = band, vco_ratio = ratios[i], hsclk_divsel = hs_divsel[i]
```

Loop values:

```
dec_start  = vco / (4 * ref)
frac_start = round(vco * 2^20 / (4 * ref)) - dec_start * 2^20
cpctrl     = (frac or ssc) ? 11000000 / (ref / 20) : 0x23
rctrl      = (frac or ssc) ? 0x16 : 0x10
cctrl      = (frac or ssc) ? 0x28 : 0x01
dig_divsel = 1 if bclk >= 1.5 GHz else 2
gain       = ((frac or ssc) ? 64 * ref / 19.2 MHz : 1022 * ref / 100) << dig_divsel, capped at 2046
fdata      = vco / vco_ratio;  pll_cmp = round(1024 * fdata / (ref * 10)) - 1
svs_mode_clk_sel = 1 if bclk > 1.5 GHz else 2;  hsclk_sel = 0x20 | hsclk_divsel
lock_cmp_en = 0
```

Register values: `DEC_START_MODE0 = dec_start`, `DIV_FRAC_START1/2/3_MODE0 = frac[7:0] / [15:8] / [19:16]`,
`INTEGLOOP_GAIN0/1_MODE0 = gain[7:0] / [11:8]`, `LOCK_CMP1/2/3_MODE0 = pll_cmp[7:0] / [15:8] / [17:16]`. `frac_start` and `pll_cmp` are
rounded half down (incremented only when the remainder exceeds half the divisor). Spread spectrum is never generated.

Further values: `CORE_CLK_EN = 0x2c`, `CORECLK_DIV = 5`, `VCO_TUNE_CTRL = 0`, PHY_MODE = 0x10 when `bclk > 3.4 GHz` else 0;
per lane `TX_BAND = tx_band_sel + 4`; `LANE_MODE = 0x43` on lanes 0 and 2 only; `HP_PD_ENABLES = 0x0c` on lanes 0..2 and 0x03 on
lane 3. Drive levels by bit clock:

| bclk | TX_DRV_LVL (lanes 0-2 / 3) | TX_EMP_POST1_LVL (0-2 / 3) | VMODE_CTRL1 | VMODE_CTRL2 (0-2 / 3) |
|---|---|---|---|---|
| > 3.4 GHz | 0x25 / 0x22 | 0x23 / 0x27 | 0x00 | 0x0d / 0x00 |
| > 750 MHz | 0x25 / 0x25 | 0x23 / 0x23 | 0x00 | 0x0d / 0x00 |
| <= 750 MHz | 0x20 / 0x20 | 0x20 / 0x20 | 0x00 | 0x0e / 0x0e |

Set-rate (programming) sequence; `PHY_*` registers are in the HDMI_8996_PHY block, `COM_*` in QSERDES_COM, `TXn_*` in the per-lane
QSERDES_TX blocks:

1. PHY_PD_CTL = 0 (PHY off); wait 500 µs.
2. COM_BG_CTRL = 0x04; PHY_PD_CTL = 0x01; COM_RESETSM_CNTRL = 0x20; PHY_TX0_TX1_LANE_CTL = 0x0f; PHY_TX2_TX3_LANE_CTL = 0x0f.
3. For each lane: CLKBUF_ENABLE = 0x03, TX_BAND, RESET_TSYNC_EN = 0x03. Then LANE_MODE on lanes 0 and 2.
4. COM_SYSCLK_BUF_ENABLE = 0x1e, BIAS_EN_CLKBUFLR_EN = 0x07, SYSCLK_EN_SEL = 0x37, SYS_CLK_CTRL = 0x02, CLK_ENABLE1 = 0x0e.
5. VCO calibration bypass: SVS_MODE_CLK_SEL, BG_TRIM = 0x0f, PLL_IVCO = 0x0f, VCO_TUNE_CTRL = 0, BG_CTRL = 0x06,
   CLK_SELECT = 0x30, HSCLK_SEL, LOCK_CMP_EN = 0, PLL_CCTRL_MODE0, PLL_RCTRL_MODE0, CP_CTRL_MODE0, DEC_START_MODE0,
   DIV_FRAC_START1..3_MODE0, INTEGLOOP_GAIN0/1_MODE0, LOCK_CMP1..3_MODE0, VCO_TUNE_MAP = 0, CORE_CLK_EN, CORECLK_DIV,
   CMN_CONFIG = 0x02, RESCODE_DIV_NUM = 0x15.
6. For each lane: TX_DRV_LVL, TX_EMP_POST1_LVL, VMODE_CTRL1, VMODE_CTRL2, TX_DRV_LVL_OFFSET = 0, RES_CODE_LANE_OFFSET = 0,
   TRAN_DRVR_EMP_EN = 0x03, PARRATE_REC_DETECT_IDLE_EN = 0x40, HP_PD_ENABLES.
7. PHY_MODE; PHY_PD_CTL = 0x1f; write barrier.

Prepare (lock): PHY_CFG = 0x01, wait 100 µs; PHY_CFG = 0x19, wait 100 µs; poll COM_C_READY_STATUS bit 0 (up to 100 reads,
150 µs apart; failure aborts); each lane HIGHZ_TRANSCEIVEREN_BIAS_DRVR_EN = 0x6f; SSC off (SSC_PER1 = SSC_PER2 = SSC_STEP_SIZE1 =
SSC_STEP_SIZE2 = 0, SSC_EN_CENTER = 0x02); poll PHY_STATUS bit 0 (same limits); restart the retiming buffer: PHY_CFG = 0x18,
wait 1 µs, PHY_CFG = 0x19. Unprepare: PHY_CFG = 0x06, wait 100 to 150 µs. The PLL is enabled when COM_C_READY_STATUS bit 0 is set.

## 4. DisplayPort transfer unit (TU) parameters

The DP controller packs pixel data into transfer units of 32 to 64 link symbols per lane; the hardware needs the TU size, the number
of valid symbols per TU, optional boundary moderation (alternating TUs with `valid` and `valid - 1` symbols), and the start delay.
The results go to three registers in the link block:

```
DP_TU             = tu_size - 1
DP_VALID_BOUNDARY = valid_boundary_link | delay_start_link << 16
DP_VALID_BOUNDARY_2 = boundary_moderation_en (bit 0) | valid_lower_boundary_link << 1
                    | upper_boundary_count << 16 | lower_boundary_count << 20
```

Inputs: link rate `lclk` in MHz (link rate in kHz / 1000, so 162, 270, 540, 810), pixel clock `pclk` in MHz (mode clock in kHz /
1000), `hactive`, `hporch = htotal - hactive`, lane count, bits per pixel, pixel encoding (444 or 420). DSC, FEC and asynchronous
mode are off in the Linux driver (their branches exist: FEC multiplies `lclk` by 0.976; DSC recomputes the pixel clock and width
from the compressed bytes per line, see 4.3).

All arithmetic is 32.32 fixed point. Constants: `fast_skew = 0.0006`, ratio scale 1.001, brute-force threshold 0.1, extra pixel
clock delay 4, hblank margin 4 (8 when DSC is on and 0.49 <= ratio <= 0.56).

### 4.1 First pass

```
for 4:2:0: pclk /= 2, hactive /= 2, hporch /= 2
bpc = bpp / 3 (for 4:2:2: bpp 24 -> 16 with bpc 8, 30 -> 20 with bpc 10)
extra_buffer_margin = ceil(4 * lclk / pclk)
ratio = (pclk * bpp / 8 / lanes) / lclk                  # fraction of link symbols that carry data
if hactive mod lanes != 0 and int(ratio) == 0 and not dsc: ratio *= 1.001
if int(ratio) >= 1: ratio = 1 and skip the DSC hblank-margin adjustment (the TU size search below still runs)
best error = 1000
for tu in 32..64:
    err = ceil(ratio * tu) - ratio * tu
    if err < best error: best error = err; tu_size_desired = tu
valid_boundary_link = ceil(ratio * tu_size_desired)
n_tus = int(hactive * bpp / 8 / valid_boundary_link)   (+1 when the fraction is > 0.99998)
even_distribution_legacy = (n_tus mod lanes == 0)
extra_bytes = ceil((valid_boundary_link - original_ratio * tu_size_desired) * (n_tus + 1)) when non-zero
extra_pclk_cycles = ceil(extra_bytes * 8 / bpp)
extra_pclk_cycles_in_link_clk = ceil(extra_pclk_cycles * lclk / pclk)
filler_size = tu_size_desired - valid_boundary_link
delay_start_link = extra_pclk_cycles_in_link_clk + filler_size + extra_buffer_margin
hbp_time = (hporch - hblank_margin) / pclk;  delay_start_time = delay_start_link / lclk
min_hblank_violated = hbp_time < delay_start_time  or  hactive / pclk < delay_start_time
diff_abs = |valid_boundary_link - ratio * tu_size_desired|  (treated as 0 when its integer part is 0 and it is <= 0xffff in 32.32)
```

### 4.2 Boundary moderation (brute force)

Run when `diff_abs != 0` (the brute-force switch is always on) or when the minimum blanking is violated:

```
repeat with extra_pixclk = 4, 3, 2, 1 while no solution was found and a lower-error candidate was seen:
    err = 1000
    extra_buffer_margin = ceil(extra_pixclk * lclk / pclk)
    n_symbols = ceil(hactive * bpp / 8)
    for tu in 32..64, upper in 1..15, lower in 1..15:
        evaluate the candidate (below)
```

Candidate evaluation for `(tu, upper, lower)`:

```
nvb   = ceil(ratio * tu)                                        # valid symbols in an "upper" TU
avg   = (upper * nvb + lower * (nvb - 1)) / (upper + lower)
n_tus = int(hactive * bpp / 8 / avg)  (+1 when fraction > 0.99998)
rem_per_lane = (n_symbols - n_tus * avg) / lanes;  last_partial = rem_per_lane / tu
tus_per_lane = int(n_tus / lanes);  paired = tus_per_lane / (upper + lower)
remainder = tus_per_lane - paired * (upper + lower)
rem_upper = min(remainder, upper);  rem_lower = remainder - rem_upper
total_valid = paired * (upper * nvb + lower * (nvb - 1)) + rem_upper * nvb + rem_lower * (nvb - 1)
effective = (total_valid + rem_per_lane) / (tus_per_lane + last_partial)   if rem_per_lane != 0
          = total_valid / tus_per_lane                                     otherwise
nn_err = effective - ratio * tu;   n_err = avg - ratio * tu
even = (n_tus mod lanes == 0)
n_tus_incl = ceil(hactive * bpp / 8 / avg)
extra_bytes = ceil((avg - original_ratio * tu) * n_tus_incl) + ceil(upper * lanes * (nvb - original_ratio * tu))
extra_pclk = ceil(extra_bytes * 8 / bpp);  extra_lclk = ceil(extra_pclk * lclk / pclk)
delay = extra_lclk + (tu - nvb + 1) + extra_buffer_margin
accept when all hold:
    (even, or no earlier brute-force and legacy distribution was uneven)
    n_err >= 0 and nn_err >= 0 and nn_err < err
    (nn_err < diff_abs or min_hblank_violated)
    nvb - 1 > 0
    hbp_time >= delay / lclk
    delay <= 1023
on accept: record upper, lower, err = nn_err, tu_size_desired = tu, valid_boundary_link = nvb,
           delay_start_link = delay, boundary_moderation_en = 1, even_distribution_BF = 1
otherwise, if no lower-error flag yet and nn_err < diff_abs: set the lower-error flag
```

After the search, when moderation is enabled: `valid_lower_boundary_link = valid_boundary_link - 1`,
`tu_size_minus1 = tu_size_desired - 1`. In asynchronous mode (not used) the delay grows by
`int(ceil(0.0006 * hactive) * (bpp / 8) / (original_ratio * lanes))`.

### 4.3 DSC adjustment (not used by Linux; for reference)

```
bytes = int(hactive * bpp / compress_ratio / 8);  per_slice = bytes / slices
eoc = per_slice mod lanes
dwidth_bytes = per_slice * slices + lanes * slices + (eoc ? (lanes - eoc) * slices : 0)
width' = dwidth_bytes / 3;  pclk' = pclk * width' / hactive;  hporch' = hporch * pclk' / pclk
```

## 5. DisplayPort MVID and NVID (synchronous clock mode)

The stream clock is derived from the link clock by a fixed pixel divider, and the M/N values are computed from the best rational
approximation of `stream / dispcc_input`:

```
pixel_div = 6 (HBR3 810000), 4 (HBR2 540000), 2 (RBR 162000, HBR 270000); any other rate: error, registers not written
dispcc_input = link_rate_khz * 10 / pixel_div
(P, Q) = best_rational(dispcc_input, stream_khz, max 65535, max 65535)   # P / Q ~ dispcc_input / stream_khz
num = Q   (stream side, becomes M);  den = P   (dispcc side)
n   = ~(den - num) & 0xffff
mvid = (num & 0xffff) * 5
nvid = (~n & 0xffff) + (num & 0xffff)          # = den when den >= num
if nvid < 0x8000: k = 0x8000 / nvid (integer);  mvid *= k;  nvid *= k
4:2:0 output: mvid /= 2
HBR2: nvid *= 2;  HBR3: nvid *= 3
write DP_SOFTWARE_MVID = mvid, DP_SOFTWARE_NVID = nvid (per stream)
```

`best_rational(N, D, maxP, maxQ)` is the continued-fraction best approximation of N / D with `P <= maxP` and `Q <= maxQ`:

```
n = N; d = D; p0 = 0; p1 = 1; q0 = 1; q1 = 0
loop while d != 0:
    dp = d; a = n / d; d = n % d; n = dp
    p2 = p0 + a * p1;  q2 = q0 + a * q1
    if p2 > maxP or q2 > maxQ:
        t = infinity; if q1 != 0: t = (maxQ - q0) / q1; if p1 != 0: t = min(t, (maxP - p0) / p1)
        if q1 == 0 or 2t > a or (2t == a and q0 * dp > q1 * d): p1 = p0 + t * p1; q1 = q0 + t * q1   # semi-convergent
        stop
    p0 = p1; p1 = p2; q0 = q1; q1 = q2
result P = p1, Q = q1
```

Example: HBR (270000 kHz) with a 148500 kHz stream: dispcc_input = 1350000, ratio 1350000/148500 = 100/11, so P = 100, Q = 11,
mvid = 55, nvid = 100, scaled by k = 327 to mvid = 17985, nvid = 32700 (computed from the steps above, not measured).
