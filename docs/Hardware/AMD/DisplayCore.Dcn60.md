# AMD Display Core: DCN 6.0

Companion of [DisplayCore.md](DisplayCore.md). DCN 6.0 is the display IP of the GC 13.0.1 family (family ID 153,
`DCE_HWIP` 6.0.0 in the IP discovery table). The Linux driver builds it mostly from DCN 4.0.1 parts, with pieces of DCN
4.2 and a DCN 5 lineage that has no own resource directory in Linux 7.4; this document describes what DCN 6.0 does
differently and what it takes from where. The register tables are in
[DisplayCore.RegistersDcn60.md](DisplayCore.RegistersDcn60.md); the bandwidth model that computes its watermarks,
DET and FAMS parameters is in [DisplayCore.Dml.md](DisplayCore.Dml.md).

Everything here comes from Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/amd/`; file list in section 20. Nothing
has been run on hardware. Where the driver behaves in a way that looks unintended, section 18 says so instead of
correcting it.

## 1. Identification

`amdgpu_dm` treats display IP 6.0.0 like DCN 4.0.1: DMUB firmware is required (`amdgpu/dcn_6_0_0_dmcub.bin`), PSR and
Panel Replay are enabled by default, the CRTC count is 4, interrupts are registered with the DCN 1.0 handler set, and
the cursor uses native mode (like DCN 4.0.1 and 4.2, no restriction against a cursor on a scaled or YUV plane). The
DRM 16-bit plane alpha is shifted right by 4 for DCN 6.0 (and DCN 4.2), i.e. the hardware global alpha is 12 bits
wide, where earlier DCNs take 8 bits. DC maps family `GC_13_0_1` (153) to `DCN_VERSION_6_0` for any revision.

Inside DC the internal revision ID (`hw_internal_rev`) selects a variant:

| Variant | Revision range | Named revisions | What changes |
|---|---|---|---|
| VARIANT0 | 0x00..0x0F | A0 = 0x01 | baseline |
| VARIANT1 | (no usable test, see section 18) | A0 = 0x01 (same value as VARIANT0 A0) | none in 7.4 |
| VARIANT2 | 0x10..0x1F | A0 = 0x10, B0 = 0x11 | none in 7.4 |
| VARIANT3 | 0x20..0x2F | - | none in 7.4 |
| (none) | 0x30..0x4F | - | matches no variant macro |
| LITE3 | 0x50..0xFE | A0 = 0x50, B0 = 0x51 | GPUVM and HostVM in the DML options; different clock defaults; DALSMC idle optimisations; separate DML project (`soc_var_b`) |
| UNKNOWN | 0xFF | - | |

LITE3 is the only variant the driver distinguishes in 7.4. The DML project ID is `dml2_project_dcn6x_soc_var_a` for
every non-LITE3 revision and `dml2_project_dcn6x_soc_var_b` for LITE3.

## 2. MMIO layout

Display registers are addressed as `(SEG_BASE[seg] + dword_offset) * 4` like every SOC15 display IP (DisplayCore.md
section 4). DCN 6.0 code uses three segments:

| Segment | Base (dwords) | Where the base comes from | Users |
|---|---|---|---|
| 1 | 0xC0 | hard-coded in the clock manager | DCCG (`OTG_PIXEL_RATE_DIV`, `DSCCLK_DTO_*`, `OTG_ADD_DROP_PIXEL_CNTL`, ...) |
| 2 | 0x34C0 | hard-coded in the interrupt service, GPIO and DMUB code | almost all of DCN |
| 3 | not stated (0x9000 on every earlier DCN with a published base; (unverified) for DCN 6.0) | IP discovery (`DCE_HWIP` instance 0, base index 3) | MPC/MPCC/MCM, RMCM, OGAM, OCSC, OPP ABM, HPO |

The resource code takes all bases from IP discovery at run time; the 0xC0 and 0x34C0 constants appear only in the clock
manager, IRQ, GPIO and DMUB files. No DCN 6.0 source states segment 3's value (section 19).

Registers outside the display IP that DCN 6.0 code reaches by absolute dword address:

| Register | Absolute dword | Fields | Used by |
|---|---|---|---|
| DALSMC message (MP1 `C2PMSG_*`) | 0x162A2 | message ID | clock manager (section 5.1) |
| DALSMC response | 0x162A3 | result code | |
| DALSMC argument 0..3 | 0x162A4..0x162A7 | 32-bit arguments; argument 0 also returns the result value | |
| `CLK8_CLK0_DS_CNTL` .. `CLK8_CLK4_DS_CNTL` | 0x1B810, 0x1B818, 0x1B820, 0x1B828, 0x1B830 | `DS_DIV_ID` [3:0], `ALLOW_DS` [4] | boot clock snapshot (section 5.4) |
| `CLK8_CLK0_BYPASS_CNTL` .. `CLK8_CLK4_BYPASS_CNTL` | 0x1B816, 0x1B81E, 0x1B826, 0x1B82E, 0x1B836 | `BYPASS_SEL` [2:0]: 0 DFS, 1 REFCLK, 2 error, 3 400 MHz from FCH, 4 600 MHz from FCH | |
| `CLK8_CLK_TICK_CNT_CONFIG` | 0x1B83D | `TIMER_THRESHOLD` [23:0] | |
| `CLK8_CLK0_CURRENT_CNT` .. `CLK8_CLK4_CURRENT_CNT` | 0x1B83F..0x1B843 | 32-bit count | |
| `MMMC_VM_FB_LOCATION_BASE` (MMHUB 5.0.1) | 0x1A000 + 0x05D0 | FB base [23:0], in 16 MB units | DMUB fallback (section 16) |
| `MMMC_VM_FB_OFFSET` (MMHUB 5.0.1) | 0x1A000 + 0x0803 | FB offset [23:0], in 16 MB units | |
| `DAGB0_WRCLI_OSD_PENDING` | 0x1A083 | bit 4: DMCUB writes outstanding | DMUB reset (section 16) |

CLK8 clock 0..4 are DCFCLK, DISPCLK, DPPCLK, DPREFCLK and DTBCLK.

## 3. Resource pool and capabilities

### 3.1 Counts

| Item | Count | Item | Count |
|---|---|---|---|
| Pipes (HUBP, DPP, MPCC) | 4 | Timing generators / OPPs | 4 / 4 |
| Video planes | 4 | Audio endpoints | 4 |
| DIG stream encoders | 4 | HPO HDMI FRL link/stream encoders | 1 |
| HPO DP stream encoders | 4 | HPO DP link encoders | 4 |
| PLLs (clock sources) | 4 (PLL0..PLL3; a PLL4 entry is commented out) | DWB | 0 |
| DDC (hardware I2C engines) | 2 | VMIDs | 16 |
| MPC 3D LUTs | 4 | DSC | 4 |
| AUX channels | 4 | RMCM (post-blend colour) | 2 |

`read_pipe_fuses` returns 0: the driver does not read per-pipe harvesting; `CC_DC_PIPE_DIS` is only consulted for the
"whole DCN fused off" case. The DP DTO of every PLL uses PLL0's register set.

### 3.2 Plane capabilities

| Item | Value |
|---|---|
| Formats | ARGB8888, NV12, FP16, P010 (no AYUV) |
| Upscale | 16× |
| Downscale | factor 167 (in the DC scale where 1000 = 1:1, i.e. 6:1) for ARGB8888, NV12 and FP16 |
| `max_downscale_ratio` | 600 (6:1) |
| Cursor | 64 × 64 max (`max_cursor_size` 64); cursor cache 64 × 64 × 8 bytes |

### 3.3 `dc->caps`

I2C speed 95 kHz (HDCP I2C 95 kHz), minimum horizontal blank 80 pixels, dynamic metadata 2048 bytes, cache line
64 bytes, 16 cache ways (`cache_num_ways`), 3 slave planes per pipe for MPO, HPO DP and HDMI FRL present, PCON support,
eDP DSC support, extended AUX timeout support (the software AUX timeout is 6 × 400 µs = 2400 µs), DMCUB support,
`utm_support`, maximum `V_TOTAL` 32767, maximum ODM combine 4:1. `dcc_plane_width_limit` is 7680, but it is set only
when the revision matches the DCN 4.0.1 test `ASICREV_IS_GC_12_0_1_A0` (section 18).

Colour capabilities:

| Stage | Present |
|---|---|
| DPP input CSC | yes |
| DPP degamma RAM | no; GAMCOR (the DCN 3 "gamma correction" PWL) is present, with ROM curves sRGB, BT.2020, gamma 2.2, PQ, HLG |
| DPP post CSC | yes |
| DPP chroma upsampler before the scaler (UPSP) | yes (section 10.4) |
| DPP 3D LUT, DPP OGAM | no |
| MPC gamut remap | yes |
| MPC 3D LUTs | 4 |
| MPC OGAM RAM | yes |
| MPC OCSC | yes |
| MPC preblend | yes |

### 3.4 Configuration and debug defaults

`dc->config`: `force_hdmi21_frl_enc_enable`, `use_spl` (scaler parameters from the SPL library), `prefer_easf`,
`enable_cursor_offload` (section 17.2), `dc_mode_clk_limit_support`, windowed MPO with ODM, `set_pipe_unlock_order`,
`dp_connector_no_native_i2c`, `fused_io_supported`, `sdpif_request_limit_words_per_umc` 16 unless already set.

Sharpness ranges (min / max / mid of the isharp slider): SDR RGB 0 / 1750 / 750, SDR YUV 0 / 3500 / 1500, HDR RGB
0 / 2750 / 1500. The "override" set used when the panel requests it differs only in SDR RGB: 0 / 3250 / 1250.

Debug defaults: pipe split policy "avoid MPC split", DML2 with the DML2.1 back end (`using_dml2`, `using_dml21`), FAMS
version 3.0, FAMS2 configuration bits enable, p-state-transition check, offload flip, stall recovery and the alternate
channel workaround all set; minimum prefetch in strobe mode 60000 ns; DCC meta propagation delay 10 µs; an extra cache
way for the cursor; memory low-power only for the OPTC; `limit_ffe` level 7 (HDMI FRL, section 14.1).

DML options: the native SoC bounding box (no firmware copy needed), minimise DISPCLK with ODM, force 3D-LUT enable
(`force_tdlut_enable`), at most 20 DET segments per HUBP, DET segment size 64 KB. LITE3 additionally sets
`gpuvm_enable` and `hostvm_enable` in the DML configuration.

### 3.5 MCache assignment

DCN 6.0 assigns MCache IDs itself (DCN 4.0.1 leaves it to DML2.1). For each plane that DML gives an MCache
allocation:

1. Hand out global IDs in ascending order: plane 0 (luma) slices first, then plane 1 (chroma). The last slice of a plane
   is a pseudo-slice that wraps to the plane's first ID. Dedicated MALL MCaches get their own IDs the same way; when
   the plane's MALL and main caches are combined (`mall_comb`), the MALL IDs equal the main IDs. When the last slice
   of plane 0 and plane 1 can share, plane 1's last ID is plane 0's.
2. For each pipe, find which MCache slices its viewport covers: the first slice is the one whose X offset range holds
   the viewport's left edge, the second the one that holds its right edge (`viewport.x + width - 1`); offsets are
   compared against `mcache_x_offsets`, with 0xFFFFFF as the end of the last range. A pipe whose viewport crosses more
   than two slices is a configuration error.
3. Program `DCHUBP_MCACHEID_CONFIG` (eight 4-bit IDs: read 1st/2nd half for P0 and P1, MALL prefetch 1st/2nd half for
   P0 and P1) and `DCSURF_VIEWPORT_MCACHE_SPLIT_COORDINATE` (`_COORDINATE` for luma, `_C` for chroma) = first slice's
   X end − 1. Unused IDs are 0xF; an undefined split is 0xFFFF.
4. Only planes with DCC enabled get MCache IDs.

## 4. Hardware sequencer initialisation

`dcn60_init_hw`, in order:

1. Clock manager `init_clocks` (section 5.4), then `dccg_init` (DCN 4.0.1's: route the four HPO stream encoders'
   SYMCLK32 to refclk so a disabled PHY cannot hang the HPO; optional root-clock gating of SYMCLK32_LE, DPSTREAMCLK,
   PHYSYMCLK; disable HDMISTREAMCLK and HDMICHARCLK0).
2. OPTC memory low power: `ODM_MEM_PWR_CTRL3.ODM_MEM_UNASSIGNED_PWR_MODE` = 3, `ODM_MEM_VBLANK_PWR_MODE` = 1.
3. If VGA memory power forcing is configured, apply it.
4. DSC fine-grain clock gating: `DSC_TOP_CONTROL.DSC_FGCG_REP_DIS` = 0 to enable (1 to disable) on every DSC.
5. Reference clocks from the VBIOS crystal (DCCG reference, DCHUB reference via `get_dccg_ref_freq`).
6. For each link encoder: `hw_init`. For DP and eDP links this writes `AUX_DPHY_RX_CONTROL0` = 0x103D1110,
   `AUX_DPHY_TX_CONTROL` = 0x21C7A and initialises the AUX engine; every DIG gets `TMDS_CTL_BITS.TMDS_CTL0` = 1.
7. Blank every DP display that firmware left lit (unless seamless boot).
8. If not in accelerated mode: `init_pipes` (disable all pipes, reset OTGs); otherwise keep the boot display. Then
   allow self refresh, apply DCN 4.0.1's minimum clocks and toggle the idle optimisation once.
9. Power down front ends if a DIG was enabled and the boot is not seamless.
10. Audio endpoint init; panel control and backlight init; for `force_to_use_aux` links route the HDCP interrupt
    destination to AUX.
11. ABM init per OPP; DIO memory power control on.
12. Clock gating: `DCFCLK_CNTL.DCFCLK_GATE_DIS` = 0.
13. HPO hardware control (DCN 4.0.1's `HPO_TOP_HW_CONTROL.HPO_IO_EN`).
14. If not accelerated: initialise watermarks (section 8.3: copy set A into set B and the SR1/SR2/SR3 copies). Notify
    the watermark ranges to the SMU. `force_pstate_change_control` off. `init_crb` (section 8.1).
15. SDPIF request limit: `SDPIF_REQUEST_RATE_LIMIT` = min(0xFFF, 3 × UMC channels × words / 4), where channels come
    from the VBIOS VRAM info and words = `sdpif_request_limit_words_per_umc` (16). Skipped when the result is 0.
16. If the debug override is set, write the three UTM client QC profiles into
    `UTM_CLIENT_TO_SYSTEM_PROFILE_MAPPING_0.SYSTEM_PROFILE_QC0/1/2` (6-bit fields at [5:0], [13:8], [21:16]).
17. `DCHUBBUB_SDPIF_CFG0.SDPIF_PORT_CONTROL` = 0 (do not ignore C-state requests).
18. Query DMUB capabilities. FAMS2 stays enabled only if the firmware's FAMS version equals the driver's (3.0 on
    DCN 6.0).
19. Update the bandwidth bounding box unconditionally (DML2.1 re-reads the clock table and picks up the alternate-channel
    region addresses).

## 5. Clock manager and PMFW interface

### 5.1 DALSMC mailbox

The display driver talks to the power-management firmware through its own mailbox (not the SMU 14 display messages
of DCN 4.0.1). Absolute dword addresses are in section 2.

Send procedure:

1. Wait until RESP is non-zero (previous message finished): poll every 10 µs, at most 200000 times (2 s).
2. Write RESP = 0.
3. Write ARG0..ARG3 (all four, unused ones 0).
4. Write the message ID to MSG.
5. Wait for RESP non-zero again (same limits).
6. Success when RESP = 0x01; the result value is in ARG0. The return of step 1 is not checked: the driver sends
   even if the previous message never finished.

Response codes: 0x01 OK, 0xFF failed, 0xFE unknown command, 0xFD rejected (prerequisite), 0xFC rejected (busy). Interface
version 1.0 (`DALSMC_VERSION` 1).

| ID | Message | Arguments (ARG0 unless noted) |
|---|---|---|
| 0x01 | TestMessage | |
| 0x02 | GetPmfwVersion | returns version |
| 0x03 | SetDispclkFreq | MHz |
| 0x04 | SetDppclkFreq | MHz |
| 0x05 | SetHardMinDcfclkByFreq | MHz |
| 0x06 | SetMinDeepSleepDcfclk | MHz |
| 0x07 | GetFclkFrequency | returns MHz |
| 0x08 | UpdatePmeRestore | |
| 0x09 | SetDramAddrHigh | upper 32 bits of the transfer buffer |
| 0x0A | SetDramAddrLow | lower 32 bits |
| 0x0B | TransferTableSmu2Dram | table ID, address low, address high (ARG0..2) |
| 0x0C | TransferTableDram2Smu | same |
| 0x0D | SetDisplayIdleOptimizations | bit 0 DF requests disabled, bit 1 PHY reference clock off, bit 2 S0i2 ready |
| 0x0E | GetDprefclkFreq | returns the frequency (see the note on units below) |
| 0x0F | GetDtbclkFreq | returns the frequency |
| 0x10 | AllowZstatesEntry (spare 0) | |
| 0x11 | SetDtbClk | MHz |
| 0x12 | DispIPS2Exit (spare 1) | |
| 0x13 | QueryIPS2Support | |
| 0x14 | BandWidthRequest | bits 1..15 urgent, bits 16..31 non-urgent bandwidth |
| 0x15 | UpdateUtmQosParams | ARG0 latency SOP index, ARG1 nominal KB/s, ARG2 urgent KB/s, ARG3 LSDMA KB/s |
| 0x16 | StutterEfficiency | bits [7:0] base percent, [15:8] low-power percent |
| 0x17 | GetMsgHeaderVersion | returns non-zero when PMFW is present |
| 0x18 | SacoAudioD3PME | |
| 0x19 | ReturnHardMinStatus | returns non-zero when the last hard minimum took effect |
| 0x1A | GetDispclkFreq | returns the frequency |
| 0x1B | GetDppclkFreq | returns the frequency |
| 0x1C | IndicatePstateStatus | bit 0 wait for response, bit 1 DRR enabled, bit 2 alternate channel, bit 16 allow UCLK switch, bit 17 allow FCLK switch |

Message count 0x1D.

Units of returned clocks: `dalsmc.h` describes the Get*Freq messages as returning MHz, while the clock manager
(`dcn60_clk_mgr_smu_msg.c`) treats the value in ARG0 of GetDispclkFreq, GetDppclkFreq and GetDtbclkFreq as kHz (it
rounds it up to MHz before comparing with the request) and documents SetDispclkFreq, SetDppclkFreq, SetDtbClk and
SetHardMinDcfclkByFreq as returning the clock actually set, in kHz. Both are in the 7.4 tree; the driver code follows
kHz. Which one PMFW returns needs a run on hardware (section 19). The Set messages take MHz in ARG0 (ARG1..3 = 0).

### 5.2 Tables

Table IDs: the generic driver-interface IDs 0..11 (PPTABLE 0, COMBO 1, WATERMARKS 2, ... ECCINFO 11) plus two display
tables: `TABLE_SOC_UTM` = 0x0C (the UTM QoS model, written to PMFW) and `TABLE_DAL_INIT` = 0x0D (read from PMFW at init).
A transfer is a single TransferTableSmu2Dram or TransferTableDram2Smu message with ARG0 = table ID, ARG1 = buffer
address bits [31:0], ARG2 = bits [63:32], ARG3 = 0; the buffer is driver-allocated GPU-visible memory. The driver
does not send SetDramAddrHigh/Low (0x09/0x0A) in 7.4.

`DalInitTable` layout (13380 bytes, little-endian, all fields 32-bit):

| Offset | Size | Field |
|---|---|---|
| 0 | 16 | header: PMFW version, driver-interface version, 2 reserved |
| 16 | 22 × 48 | `PPClocks[22]`, one `DpmClock` per clock domain: `Clocks[8]` in kHz, `DcMaxClock` (kHz), `NumClocks`, 2 reserved |
| 1072 | 12292 | `UtmTable`: header (bits [3:0] load-level count, [7:4] SOP count), then `Sops[16][16]` entries of 48 bytes |
| 13364 | 16 | `MemoryConfig`: UMC channel count, DRAM channel width in bytes, 2 reserved |

Clock domain indices: 0 GFXCLK, 1..3 NVECLK1..3, 4 LCLK, 5 UCLK, 6 FCLK, 7 G7FCLK, 8 SOCCLK, 9 ACLK, 10 DCFCLK,
11 VPECLK, 12 DISPCLK, 13 DPPCLK, 14 DPREFCLK, 15 CFPUCLK, 16 LOGANCLK, 17 MSPHCLK, 18 MSPLCLK, 19 MSPEDECLK, 20 MOVADCLK,
21 DTBCLK.

A `SocUtmSopEntry` (48 bytes): urgent ramp, trip to memory, meta trip to memory, maximum request latency when urgent,
average when urgent, maximum when non-urgent, average when non-urgent, DF response time (all picoseconds), urgent
bandwidth, nominal bandwidth, LSDMA bandwidth (KB/s), 1 reserved. Load levels: 0 idle, 1 active with alternate
p-state, 2 active.

### 5.3 Defaults

| Item | Non-LITE3 | LITE3 |
|---|---|---|
| DPREFCLK | 720000 kHz | 607407 kHz |
| DENTIST VCO | 4500000 kHz | 4100000 kHz |
| DFS reference | 100000 kHz | 100000 kHz |
| CLK8 reference | 48 MHz | 48 MHz |

The DENTIST VCO is meant to be read from hardware, but the 7.4 read function returns 0, so the default always applies.
DPREFCLK is replaced by the boot snapshot (section 5.4) when that measures a non-zero value.

### 5.4 `init_clocks`

1. Boot snapshot: for each CLK8 clock, kHz = `CURRENT_CNT` × 48000 / `TIMER_THRESHOLD`; record the bypass selections
   and the deep-sleep divider (section 18 for the mislabelled fields).
2. Spread-spectrum information from the VBIOS `GPU_PLL` entry.
3. `smu_present` = GetMsgHeaderVersion completes with RESP = 0x01 and the version it returns in ARG0 is non-zero
   (and SMU use is not forced off).
4. Read `DalInitTable` (TABLE_DAL_INIT). `dpm_present` = `smu_present`, the transfer succeeded, and the DCFCLK, DTBCLK
   and DISPCLK level counts are non-zero. The UMC channel count and DRAM channel width are taken from `MemoryConfig`.
   A clock counts as DPM-controlled only with more than one level (and SMU present); the Set messages are sent only
   for such clocks.
5. Build the DC clock table from the DCFCLK, SOCCLK, DTBCLK, DISPCLK, DPPCLK, UCLK and FCLK entries: each kHz value
   rounded up to MHz (at most 8 levels); the entry count is the larger of the memory-clock and FCLK level counts, at
   least 1. Unless LITE3, the DC-mode limit of each clock is its top level and the debug minimum DISPCLK/DPPCLK floors
   apply; the table's `DcMaxClock` values are not used in 7.4. If `dpm_present`, the bandwidth bounding box is updated
   from this table.
6. UTM QoS model: the driver replaces the model with an all-zero version-3 model (0 load levels, 0 SOPs) and sends that
   table to PMFW with `TABLE_SOC_UTM` (the temporary override is always on in 7.4; section 18). A PMFW-provided model
   is limited to 5 SOPs (workaround in the code).

### 5.5 `update_clocks`

Bandwidth part first (it runs before the display clocks are changed, and again after for decreases):

1. IndicatePstateStatus with the "enable" side of the new state (allow bits that become 1) before anything else.
2. Hard minimum DCFCLK (SetHardMinDcfclkByFreq), then poll ReturnHardMinStatus every 500 µs for up to 1 s.
3. Deep-sleep DCFCLK (SetMinDeepSleepDcfclk).
4. UTM QoS parameters (UpdateUtmQosParams) when they changed.
5. IndicatePstateStatus with the "disable" side (bits that become 0), wait-for-response bit clear.
6. StutterEfficiency with DML's base and low-power percentages.

Display clocks:

1. DTBCLK through SetDtbClk; when an HDMI FRL output is active the top DTBCLK level is used. Reprogram the DTB DTO of
   HPO pipes after a change.
2. DISPCLK through SetDispclkFreq with an "optimised" MHz value (rounded down; if the returned clock is below the
   request, sent again rounded up). Every Set of DISPCLK, DPPCLK or DTBCLK is followed by polling the matching Get
   message every 500 µs, for up to 1 s, until the reported clock (rounded up to MHz) reaches the request.
3. DPPCLK lowering: program each pipe's DPP DTO first, then the clock, then the DTOs again; raising: the clock first,
   then the DTOs.

### 5.6 Idle power optimisation

`set_idle_power_optimizations(allow)` sends SetDisplayIdleOptimizations with all three bits equal to `allow`, and only
on LITE3. `allow` is the requested state and-ed with "no active display".

## 6. DCCG

DCN 4.0.1's DCCG with these differences:

- **TMDS pixel rate divider**: only ÷2 and ÷4 exist. `OTG_PIXEL_RATE_DIV.OTGn_TMDS_PIXEL_RATE_DIV` is one bit per OTG
  (bits 0, 5, 10, 15): 0 = ÷2, 1 = ÷4. Other requests are ignored; the field is written only when it changes. The
  per-OTG DP DTO integer (`DPDTOn_INT`, 4 bits) shares the register.
- **DSCCLK**: the DTO is always phase 1, modulo 1 (pass-through): set `DSCCLK_DTO_CTRL.DSCCLKn_DTO_DB_EN` = 1, write
  `DSCCLKn_DTO_PARAM` (phase 1, modulo 1), set `DSCCLKn_EN` = 1, then `DSCCLK_SRC_SEL.DSCCLKn_SRC_SEL` = 1 (DPREFCLK)
  for one horizontal slice, 0 (DISPCLK) for two or more.
- **No DTBCLK DTO and no audio DTBCLK DTO**: audio always uses the wall-clock DTO (section 14.4).
- **Add/drop pixel** (DCN 4.2's): `OTG_ADD_DROP_PIXEL_CNTL` bits 0..3 add one pixel to OTG n, bits 8..11 drop one,
  bit 31 done.
- No valid-pixel-rate programming.

## 7. HUBBUB

### 7.1 CRB, DET and compressed buffer

| Item | Value |
|---|---|
| Configurable return buffer | 2112 KB (33 segments of 64 KB) |
| Default DET per pipe | 512 KB (8 segments) |
| Pixel chunk | 8 KB (`COMPBUF_RESERVED_SPACE_64B` = 8192 / 32 = 256) |

`init_crb`: read `DCHUBBUB_DETn_CTRL.DETn_SIZE_CURRENT` (6-bit, segments) for n = 0..3 and
`DCHUBBUB_COMPBUF_CTRL.COMPBUF_SIZE_CURRENT`, then write `COMPBUF_RESERVED_SPACE.COMPBUF_RESERVED_SPACE_64B` = pixel
chunk bytes / 32.

`program_det_segments(pipe, segments)`: write `DCHUBBUB_DETn_CTRL.DETn_SIZE`. `program_compbuf_segments(segments,
safe_to_increase)`: when growing, first wait (1 µs, 100 tries) for every `DETn_SIZE_CURRENT` to equal its request,
then write `COMPBUF_SIZE`; when shrinking, write it directly. `wait_for_det_update(pipe)`: poll `DETn_SIZE_CURRENT`
against the request, 1 µs × 100000.

### 7.2 HostVM prefetch (DCHVM)

1. If `DCHVM_RIOMMU_STAT0.HOSTVM_PREFETCH_DONE` is already 1, stop.
2. `DCHVM_CTRL0.HOSTVM_INIT_REQ` = 1.
3. Poll `DCHVM_RIOMMU_STAT0.RIOMMU_ACTIVE` = 1 (5 µs × 100).
4. Disable gating: `DCHVM_MEM_CTRL.HVM_GPUVMRET_FORCE_REQ` = 0, `HVM_GPUVMRET_PWR_REQ_DIS` = 1;
   `DCHVM_CLK_CTRL.HVM_DISPCLK_R_GATE_DIS`, `HVM_DISPCLK_G_GATE_DIS`, `HVM_DCFCLK_R_GATE_DIS`, `HVM_DCFCLK_G_GATE_DIS` = 1;
   wait 1 µs.
5. `DCHVM_PREFETCH_VFID.HOSTVM_PREFETCH_VFID` = 0x80000000.
6. `DCHVM_RIOMMU_CTRL0.HOSTVM_POWERSTATUS` = 1; wait 5 µs; `HOSTVM_PREFETCH_REQ` = 1.
7. Poll `HOSTVM_PREFETCH_DONE` = 1 (5 µs × 100).
8. Re-enable gating (the reverse of step 4).

### 7.3 Watermarks

DML2.1 for DCN 6 produces one set of watermarks in DCHUB reference-clock cycles ([DisplayCore.Dml.md](DisplayCore.Dml.md)
section 6). HUBBUB60 writes it to sets A and B:

| DML value | Register (set A shown; `_B` likewise) | Width |
|---|---|---|
| urgent | `DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A` | |
| fraction of urgent bandwidth, flip / nominal | `DCHUBBUB_ARB_FRAC_URG_BW_FLIP_A`, `_NOM_A` | |
| refcyc per trip to memory | `DCHUBBUB_ARB_REFCYC_PER_TRIP_TO_MEMORY_A` | |
| refcyc per meta trip | `DCHUBBUB_ARB_REFCYC_PER_META_TRIP_A` | |
| buffer fullness | `DCHUBBUB_ARB_BUFFER_FULLNESS_WATERMARK_A` | |
| UCLK p-state | `DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK_A` | 16 bits |
| FCLK p-state | `DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK1_A` | 16 bits |
| PPT (G7) | `DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK_A` | 16 bits |
| temperature read | `DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK1_A` | 16 bits |
| SR enter (base) | `DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_A`, copied into `..._WATERMARK2_A` and `..._WATERMARK3_A` | 20 bits |
| SR enter (low power) | `DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK1_A` | 20 bits |
| SR exit, SR exit low power | `DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_A` (+2, +3), `..._EXIT_WATERMARK1_A` | 20 bits |

The register names reuse DCN 4.0.1 names for different meanings (UCLK "WATERMARK1" holds the FCLK value, FCLK
"WATERMARK"/"WATERMARK1" hold PPT and temperature read). PMFW chooses between the base and low-power self-refresh
watermarks.

Rules: a value that increases is written at once; a value that decreases is written only when the caller says it is
safe to lower, otherwise it is left and a "pending" flag is returned so the caller retries after the update. After
programming, `allow_self_refresh_control` is applied. `force_wm_propagate` rewrites set A's urgent watermark to make
the hardware latch the sets. Init copies set A into B and fills the SR copies (section 4 step 14).

### 7.4 QoS and arbiter

- Force urgency: `DCHUBBUB_ARB_QOS_FORCE.DCHUBBUB_ARB_UTM_FORCE_URGENT` = 1 (urgent) or 0 (nominal) with
  `DCHUBBUB_ARB_UTM_FORCE_ENABLE` = 1; release by writing both 0.
- `program_arbiter` (DCN 4.0.1): `DCHUBBUB_TIMEOUT_DETECTION_CTRL2.DCHUBBUB_TIMEOUT_PSTATE_STALL_THRESHOLD` from DML;
  `DCHUBBUB_CTRL_STATUS.DCHUBBUB_HW_DEBUG` bit 5 = "allow SDPIF rate limit while a C-state is requested".
- Peak-bandwidth ramp debug defaults: ramp 0x100, window 5000.

### 7.5 Performance monitor

HUBBUB60 measures memory behaviour with the `DC_PERFMON5` block and `DCHUBBUB_PERFORMANCE_MEASUREMENT_CNTL(2)`.
Reset: write `PERFORMANCE_MEASUREMENT_CNTL` and `CNTL2` = 0; counters 0..7 get `PERFCOUNTER_CNTOFF` mask 1 and state 0;
`PERFMON_CVALUE_INT_MISC` = 0xFF00.

| Measurement | Setup | Result |
|---|---|---|
| Memory latency | `DCHUBBUB_LATENCY_CNT_EN` 1, `DCHUBBUB_DF_REQ_CMD_LATENCY_SEL` 1, `LATENCY_SOURCE_SEL` 2; counters 4/5 event 79 with increment modes 3/2; counters 6/7 event 74 with counted-value type 1 (max) / 2 (min), state select 1, count 3; report count 0xFFFFF | average = c5 / c4 / refclk, max = c6 / refclk, min = c7 / refclk (× 1000 for ns) |
| Urgent assertions | `LATENCY_SOURCE_SEL` 4; event 65, modes 3/4; counter 4 event 19 free-running as time base | count |
| Urgent ramp latency | source 4 (DF urgent), `UTM_FILTER` 1; event 257 (ROB output valid), `CVALUE_SEL` 7 | counter 7 × 1000 / refclk ns |
| Out-of-order bandwidth | source 2, event 259, counted values 1/2, counters chained | discard when c1 > 1.05 × c2 or c4 < 20 ticks; MB/s = c1 × 64 × 1000 / duration_ns |
| In-order bandwidth | source 8 (ROB latency), event 257, counter 4 event 19 | as above |
| Prefetch data size | `UTM_FILTER` 2, event 259 | bytes = c0 × 64 |

## 8. HUBP

DCN 5's surface address and surface configuration programming, DCN 4.0.1's viewport, cursor position, init, MCache
and 3D-LUT fast-load paths (with DCN 4.2's 3D-LUT config and crossbar), and three DCN 6.0 functions:

**Deadline (per pipe, OTG locked)**: write `HUBPREQ_DEBUG_DB` = 0, then `BLANK_OFFSET_0` (`REFCYC_H_BLANK_END`,
`DLG_V_BLANK_END`), `BLANK_OFFSET_1`, `DST_DIMENSIONS`, `DST_AFTER_SCALER`, `REF_FREQ_TO_PIX_FREQ`,
`VBLANK_PARAMETERS_1/2`, `NOM_PARAMETERS_0..7` (0..3 only if the register exists), `PER_LINE_DELIVERY`,
`DCN_SURF0/1_TTU_CNTL0` and `DCN_CUR0_TTU_CNTL0` (`REFCYC_PER_REQ_DELIVERY`, `URGENT_FORCE_VALUE` 0,
`URGENT_FORCE_EN` 0), `FLIP_PARAMETERS_1`, `HUBP_3DLUT_DLG_PARAM.REFCYC_PER_3DLUT_GROUP`,
`DCN_DMDATA_VM_CNTL.REFCYC_PER_VM_DMDATA`. There are no QoS-level fields: DCN 6.0 has no `QoS_LEVEL_FIXED`/`_LOW_WM`
programming (DCN 4.0.1 and earlier have).

Before the deadline, setup programs "VREADY at or after VSYNC" and the requestor (DCN 4.0.1 functions).

**Interdependent registers**: `PREFETCH_SETTINGS` (`DST_Y_PREFETCH`, `VRATIO_PREFETCH`, `FORCE_DISP_PREF_TO_VBLANK`),
`PREFETCH_SETTINGS_C`, `VBLANK_PARAMETERS_0/3/4`, `FLIP_PARAMETERS_0/2`, `PER_LINE_DELIVERY_PRE`,
`DCN_SURF0/1_TTU_CNTL1` and `DCN_CUR0_TTU_CNTL1` (`REFCYC_PER_REQ_DELIVERY_PRE`), `DCN_GLOBAL_TTU_CNTL.MIN_TTU_VBLANK`,
and two new registers: `DST_Y_DELTA_DRQ_LIMIT` (15 bits, from DML) and `DST_Y_ALT_CH_DRQ_LIMIT` (15 bits, DML's
alternate-channel / SubVP DRQ limit).

**Cursor attributes**: unless cursor offload is active (section 17.2), write `CURSOR_SURFACE_ADDRESS(_HIGH)`,
`CURSOR_SIZE`, `CURSOR_CONTROL` (mode, 2× magnify, pitch code, lines per chunk) and `CURSOR_SETTINGS`
(`CURSOR0_DST_Y_OFFSET` 0, `CURSOR0_CHUNK_HDL_ADJUST` 3, `FORCE_CURSOR_TO_DISP_PREF` from the attributes). Either way
the values are cached for the offload payload.

## 9. HUBP surface formats and tiling

The DCN 5 surface configuration is used unchanged; its pixel format codes and swizzle codes are the DCN 4.0.1 ones
(DisplayCore.md section 9).

## 10. DPP

### 10.1 Format conversion (`CNVC_SURFACE_PIXEL_FORMAT`)

`FORMAT_CONTROL`: `CNVC_BYPASS` 0, `FORMAT_EXPANSION_MODE` per request, `FORMAT_CNV16` 0, `CNVC_BYPASS_MSB_ALIGN` 0,
`CLAMP_POSITIVE(_C)` 0, crossbar R/G/B = 0/1/2, `ALPHA_EN` per format. Codes:

| Code | Format | Alpha | Input CSC |
|---|---|---|---|
| 1 | ARGB1555 | 1 | no |
| 3 | RGB565 | 0 | no |
| 8 | ARGB8888, ABGR8888 | 1 | no |
| 9 | RGBA8888 | 1 | no |
| 10 | ARGB2101010, ABGR2101010 (2-bit alpha LUT) | 1 | no |
| 12 | AYCrCb8888 | 1 | yes |
| 24 | ARGB16161616F | 1 | no |
| 25 | ABGR16161616F | 1 | no |
| 26 | ARGB16161616, ABGR16161616 (UNORM) | 1 | no |
| 64 | 4:2:0 YCrCb 8-bit; 4:2:2 planar CrCb P208 | 1 | yes |
| 65 | 4:2:0 YCbCr 8-bit (NV12); 4:2:2 planar CbCr P208 | 1 | yes |
| 66 | 4:2:0 YCrCb 10-bit; 4:2:2 planar CrCb P210 | 1 | yes |
| 67 | 4:2:0 YCbCr 10-bit (P010); 4:2:2 planar CbCr P210 | 1 | yes |
| 68 | 4:2:2 planar CrCb P212 | 1 | yes |
| 69 | 4:2:2 planar CbCr P212 | 1 | yes |
| 72..75 | 4:2:2 packed 8-bit YCrYCb, YCbYCr, CrYCbY, CbYCrY | 1 | yes |
| 76..79 | same orders, 10-bit | 1 | yes |
| 80..83 | same orders, 12-bit | 1 | yes |
| 112 | RGB111110 fixed | 0 | no |
| 113 | BGR101111 fixed | 0 | no |
| 114 | ACrYCb2101010 (2-bit alpha LUT) | 1 | yes |
| 115 | CrYCbA1010102 (2-bit alpha LUT) | 1 | yes |
| 116 | RGBE and RGBE with alpha | 1 | no |
| 118 | RGB111110 float | 0 | no |
| 119 | BGR101111 float | 0 | no |

For 2-bit alpha formats the four `ALPHA_2BIT_LUT0..3` values are written to `ALPHA_2BIT_LUT01/23` (12 bits each).
`PRE_DEALPHA` and `PRE_REALPHA` are written 0. YUV formats default to BT.709; the caller's colour space overrides. The
post-CSC (DCN 3) is programmed for RGB formats, for formats outside the subsampled range, or for any non-sRGB colour
space; with a caller matrix the post-CSC is bypassed for colour spaces that need none.

Full bypass: format code 8, `FORMAT_CONTROL` with bypass 0, alpha 0, expansion 0; `CM_CONTROL.CM_BYPASS_EN` (or
`CM_BYPASS`) = 1.

### 10.2 Scaler (DSCL)

1. Power: `DSCL_MEM_PWR_CTRL.LUT_MEM_PWR_FORCE` = 0, `LUT_MEM_PWR_DIS` = 1, wait `DSCL_MEM_PWR_STATUS.LUT_MEM_PWR_STATE`
   = 0 (1 µs × 100). Power-down is deferred to the next optimisation pass when DSCL memory low power is enabled.
2. Line buffer: `LB_DATA_FORMAT.ALPHA_EN`; `LB_MEMORY_CTRL.MEMORY_CONFIG` and `LB_MAX_PARTITIONS` = 63. The data
   processing format is floating point; the partition count comes from DCN 4.0.1's calculation.
3. Ratios and initial phases: with SPL (the default), its values are written as given; otherwise ratio = u3.19 << 5
   and init = (u0.19 fraction << 5, integer floor), for luma and chroma, horizontal and vertical.
4. A scale call whose scaler data equals the cached copy is skipped. Otherwise: isharp; `DSCL_AUTOCAL` = 0;
   `DSCL_CONTROL.SCL_BOUNDARY_MODE` = 0; recout; `MPC_SIZE`; `SCL_MODE.DSCL_MODE`. In bypass mode the DSCL memory is
   powered down and nothing else is written. Then the line buffer; for 4:4:4 bypass, EASF off and isharp only; the
   black colour (YCbCr or RGB form); `SCL_TAP_CONTROL`; isharp, filter coefficients and EASF.

### 10.3 GAMCOR

`dpp6_program_gamcor_lut`: enable the CM block. Without parameters, `CM_GAMCOR_CONTROL.CM_GAMCOR_MODE` = 0 and power the
memory down when CM low power is enabled. Otherwise power the GAMCOR memory on (`CM_MEM_PWR_CTRL.GAMCOR_MEM_PWR_FORCE`
= 0, `GAMCOR_MEM_PWR_DIS` = 1, wait `CM_MEM_PWR_STATUS.GAMCOR_MEM_PWR_STATE` = 0, 1 µs × 100), set mode 2 (RAM), pick
the bank not in use (RAM B if the current mode is bypass or RAM A), and load the PWL as on DCN 3.0
([DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 4).

### 10.4 Chroma upsampler (UPSP)

New in DCN 6.0: a chroma upsampler in each DPP's CNVC, before the scaler, at dword 0x0CF5 + n × 0x16B (segment 2):

| Register | Fields |
|---|---|
| `CNVC_UPSP_MODE` | `UPSP_MODE` [1:0] (0 bypass, 1 horizontal only, 2 vertical only, 3 both), `UPSP_BOUNDARY_MODE` [2] (0 repeat edge sample, 1 black = 0x800 at 12 bpc), `UPSP_V_NUM_TAPS` [4] (0 = 2 taps, 1 = 4), `UPSP_V_INIT_INT` [10:8], `UPSP_V_INIT_FRAC` [12], `UPSP_H_NUM_TAPS` [16], `UPSP_H_INIT_INT` [22:20], `UPSP_H_INIT_FRAC` [24] |
| `CNVC_UPSP_V_COEF_P0`, `_P1`, `CNVC_UPSP_H_COEF_P0`, `_P1` | tap 0..3 coefficients at [7:0], [15:8], [23:16], [31:24]; signed, 64 = 1.0; P0 and P1 are the two output phases |
| `CNVC_UPSP_CLAMP` | `UPSP_CLAMP_MAX` [11:0], `UPSP_CLAMP_MIN` [27:16] |
| `CNVC_UPSP_MEM_PWR_CTRL` | `UPSP_MEM_PWR_FORCE` [1:0], `UPSP_MEM_PWR_DIS` [2], `UPSP_MEM_PWR_STATE` [17:16] |

The SPL library computes the settings; DC requests UPSP for subsampled formats according to their scaling
linearity. SPL's values: bypass writes every field 0 (taps 2, edge mode). Otherwise 4 taps each way, edge mode, clamp
0..0xFFF, and per direction:

| Siting | Taps | Init int, frac | P0 taps 0..3 | P1 taps 0..3 |
|---|---|---|---|---|
| co-sited | 4 | 3, 0 | 0x00, 0x40, 0x00, 0x00 | 0xFC, 0x24, 0x24, 0xFC |
| co-sited | 2 | 2, 0 | 0x40, 0x00, 0x00, 0x00 | 0x20, 0x20, 0x00, 0x00 |
| interstitial | 4 | 2, 1 | 0xFB, 0x2F, 0x19, 0xFD | 0xFD, 0x19, 0x2F, 0xFB |
| interstitial | 2 | 1, 1 | 0x28, 0x18, 0x00, 0x00 | 0x18, 0x28, 0x00, 0x00 |

Vertical uses the co-sited row for top-left siting, horizontal for left or top-left siting; everything else is
interstitial. The DCN 6.0 DPP function table has no `dpp_program_upsp` entry in 7.4, so the sequencer step that would
write these registers does nothing on DCN 6.0 (section 18).

## 11. MPC, MCM and RMCM

### 11.1 MPC

DCN 3/3.2/4.0.1/4.2 functions plus:

- **Insert plane**: as on DCN 1.0 but without the stereo split-mode setup: `MPCC_BOT_SEL` = the MPCC below (or 0xF),
  `MPCC_CONTROL.MPCC_MODE` = top-bottom blending or top only, `MPCC_TOP_SEL` = DPP, `MPCC_OPP_ID` and
  `MPCC_UPDATE_LOCK_SEL` = the tree's OPP, `MPC_OUT_MUX` when the new MPCC becomes the head; the MPCC above is
  re-linked and switched to top-bottom blending. Blending (DCN 4.2) follows.
- **MCM 3D LUT** (one per MPCC): `MPCC_MCM_3DLUT_MODE.MPCC_MCM_3DLUT_MODE` = 1, `MPCC_MCM_3DLUT_SIZE` 0 = 17³, 1 = 9³
  (no 33³). `MPCC_MCM_3DLUT_READ_WRITE_CONTROL`: RAM select mask 0xF, `MPCC_MCM_3DLUT_30BIT_EN` = 1 for 10-bit
  entries, 0 for 12-bit. Disable: mode 0 (and power down when MPC memory low power is enabled).
- **MCM shaper**: `MPCC_MCM_SHAPER_CONTROL.MPCC_MCM_SHAPER_LUT_MODE` 1 = RAM A, 2 = RAM B, 0 = off.
- **MCM 1D LUT** (post-blend): `MPCC_MCM_1DLUT_CONTROL.MPCC_MCM_1DLUT_MODE` = 2 on, 0 off; `MPCC_MCM_1DLUT_SELECT` 0 =
  RAM A, 1 = RAM B.
- **Movable CM location** and 3D-LUT fast-load select/status as DCN 4.0.1.

### 11.2 RMCM (two instances)

RMCM is a second colour-management block shared between pipes (two instances, segment 3, stride 0x5A), attached to
one MPCC at a time through `MPC_RMCM_CNTL` (4-bit MPCC ID). `dcn60_set_rmcm_luts`:

1. Shaper: program its mode and populate its LUT.
2. 3D LUT: only the HUBP fast-load (DMA) path is supported. Program `MPC_RMCM_3DLUT_MODE` (mode, size: 0 = 17³, 1 = 9³,
   2 = 33³), the bias and scale, the read/write control, and `MPC_RMCM_3DLUT_FAST_LOAD_SELECT.MPC_RMCM_3DLUT_FL_SEL`
   = the HUBP instance; then on that HUBP the 3D-LUT fast-load configuration, crossbar, address and enable. A host
   (register) load request is an error.
3. To disable: fast-load select = none, the HUBP fast-load configuration zeroed and fast load disabled.
4. Release the RMCM from its previous MPCC, then connect it: `MPC_RMCM_CNTL` = MPCC ID.

## 12. OPTC

DCN 4.0.1's OTG functions, DCN 4.2's CRC, with one DCN 6.0 function:

**VTG parameters**: apply the front-porch minimum (1 line, 2 for interlaced). With v_bp = v_total − v_front_porch −
v_border_bottom − v_addressable − v_border_top:

- If VSTARTUP_START ≥ v_bp (VSTARTUP before VSYNC): `VTG0_FP2` = VSTARTUP_START − v_bp, `VTG0_VCOUNT_INIT` =
  v_total − FP2 − 1.
- Otherwise `VTG0_FP2` = 0 and `VTG0_VCOUNT_INIT` = v_total − 1.
- Interlaced: VCOUNT_INIT halves; FP2 halves if 2 × floor(VSTARTUP_START / 2) > v_bp.
- `VTGn_CONTROL` gets both fields, or only VCOUNT_INIT when FP2 is not to be programmed.

Timing limits: maximum H_TOTAL and V_TOTAL = field mask + 1, minimum horizontal blank 32, minimum vertical blank 3
(5 interlaced), minimum HSYNC width 4, minimum VSYNC width 1. There is no GSL source select.

## 13. DSC

DCN 4.0.1's DSC with DCN 6.0 limits:

| Item | Value |
|---|---|
| DSC version | 1.2 (`0x21` in the capability word) |
| Slices per line | 1, 2, 3, 4, 8 |
| Line buffer depth | 13 bits |
| Block prediction | yes |
| Colour formats | RGB, YCbCr 4:4:4, simple 4:2:2, native 4:2:2, native 4:2:0 |
| Bit depths | 8, 10, 12 |
| Throughput | max DSCCLK kHz × 3 / 1000 Mpixel/s |
| Maximum slice width, maximum image width | 5760 pixels |
| Bits-per-pixel increment | 1/16 |

Defaults written when the stream does not specify: minor version 2, line buffer depth 9, 8 bpc, `INITIAL_XMIT_DELAY`
170, `INITIAL_OFFSET` 6144, flatness min/max QP 3/12, `RC_MODEL_SIZE` 8192, `RC_EDGE_FACTOR` 6, quant increment
limits 11/11, `RC_TGT_OFFSET` high/low 3/3.

Validation: version 1.1 needs a line buffer depth of 8..13, version 1.2 8..15 or 0; bits per pixel × 16 must be
96..0x3FF; the slice height must divide the picture height; slice width = ceil((width + padding) / horizontal slices).

Programming: `DSC_DEBUG_CONTROL`; `DSCC_CONFIG0` (`ICH_RESET_AT_END_OF_LINE` = 0xF when ODM-combined or with more than
one slice, else 0; `NUMBER_OF_SLICES_PER_LINE` = horizontal slices − 1; `NUMBER_OF_SLICES_IN_VERTICAL_DIRECTION` =
vertical slices − 1; alternate ICH encoding 1 for version 1.2); slice height = picture height / vertical slices;
`DSCC_CONFIG1.DSCC_RATE_CONTROL_BUFFER_MODEL_SIZE`; `DSCC_INTERRUPT_CONTROL0` overflow interrupts off; then the PPS
registers. `BITS_PER_PIXEL` = bpp × 16 (× 32 for native 4:2:0 and 4:2:2), RC buffer thresholds >> 6.

## 14. DIO, HDMI and HPO FRL

### 14.1 Link encoder

Transmitter control goes through the VBIOS (DIG transmitter command table). HDMI FRL equalisation
(`dpcs60_program_eq_setting`):

1. Maximum FFE level: 7 for FRL rates above 12 Gb/s, else 3 (the `limit_ffe` debug value is 7).
2. Level selection: a requested level at or below the maximum becomes the current level; the special request 0xEE
   steps the current level by one and wraps to 0 past the maximum (used by link training to try the next level); any
   other value keeps the current level. A debug `select_ffe` value overrides the request.
3. Preset byte (sent as the lane settings, lane select 0, lane count = FRL lanes): bits [4:0] level, bit 5 "no
   pre-shoot" (set for de-emphasis only), bit 6 "no de-emphasis" (set for pre-shoot only); "no FFE" sets both bits 5
   and 6. Bit 7 ("method 2") is defined but never set by the 7.4 driver.
4. Send transmitter control `SET_VOLTAGE_AND_PREEMPHASIS` with the preset and pixel_clock = FRL character clock / 10:

| FRL rate | pixel_clock field (10 kHz units) |
|---|---|
| 3 Gb/s | 16666 |
| 6 Gb/s | 33333 |
| 8 Gb/s | 44444 |
| 10 Gb/s | 55555 |
| 12 Gb/s | 66666 |
| 16 Gb/s | 88888 |
| 20 Gb/s | 111111 |

### 14.2 DIG stream encoder (TMDS HDMI)

1. Encoder setup through VBIOS `DIG_ENCODER_CONTROL`, or, when VBIOS execution is avoided,
   `DIG_CLOCK_PATTERN` = 0x1F directly.
2. `HDMI_CONTROL` deep colour: 8 bpc depth 0; 10 bpc depth 1 with `HDMI_DEEP_COLOR_ENABLE` = 0 for 4:2:2 and 1
   otherwise; 12 bpc depth 2; 16 bpc depth 3 with enable 1.
3. Scrambling at TMDS clock ≥ 340 MHz: `HDMI_SCRAMBLER_EN` = 1, `HDMI_CLOCK_CHANNEL_RATE` = 1; below 340 MHz with
   LTE_340MCSC scrambling: enable 1, rate 0.
4. `HDMI_GC_CONT` = 1, `HDMI_GC_SEND` = 1, `HDMI_NULL_SEND` = 1, `HDMI_ACP_SEND` = 0, `HDMI_AUDIO_INFO_SEND` = 1 on
   line 2, `HDMI_GC_AVMUTE` = 0.
5. Infoframe slots: AVI 0, vendor 1, gamut 2, SPD 3, HDR static metadata 4, HF-VSIF 5, VTEM 6; `HDMI_DB_DISABLE` = 1.
6. DP audio: N = 0x8000, timestamp mode automatic. ODM combine needs no encoder change.

### 14.3 HPO HDMI FRL

Link enable: VBIOS transmitter control `ENABLE` with signal `HDMI_FRL`, pixel clock = FRL character clock in kHz, lane
count 3 for 3 and 6 Gb/s, 4 above. Stream audio: `HDMI_TB_ENC_ACR_PACKET_CONTROL` automatic send 1, source 0 (hardware
CTS), priority 0; `HDMI_STREAM_ENC_AUDIO_CONTROL` input mux = audio source, `APG_CLOCK_EN` = 1. N and CTS by FRL
character clock (the same table as DCN 4.0.1; it stops at 12 Gb/s, see DisplayCore.md section 19):

| Character clock (kHz) | N 32 kHz | CTS 32 kHz | N 44.1 kHz | CTS 44.1 kHz | N 48 kHz | CTS 48 kHz |
|---|---|---|---|---|---|---|
| 166666 / 166667 | 4224 | 171875 | 5292 | 156250 | 5760 | 156250 |
| 333333 / 333334 | 4032 | 328125 | 5292 | 312500 | 6048 | 328125 |
| 444444 / 444445 | 4032 | 437500 | 3969 | 312500 | 6048 | 437500 |
| 555555 / 555556 | 3456 | 468750 | 3969 | 390625 | 5184 | 468750 |
| 666666 / 666667 | 3072 | 500000 | 3969 | 468750 | 4752 | 515625 |
| 888888 / 888889 | 4032 | 875000 | 3969 | 625000 | 6048 | 875000 |
| 1111110 / 1111111 | 3456 | 937500 | 3969 | 781250 | 5184 | 937500 |
| 1333332 / 1333333 | 3072 | 1000000 | 3969 | 937500 | 4752 | 1031250 |

### 14.4 Audio DTO

DCCG60 has no audio DTBCLK DTO, so DCN 6.0 always uses the wall-clock DTO: the HDMI settings when an HDMI stream
carries audio, otherwise the DP settings (DisplayCore.md section 13).

## 15. Interrupts and GPIO

Interrupt sources (DCN 1.0 source IDs from `irqsrcs_dcn_1_0.h`, context IDs for HPD):

| DC source | Count | IH source ID name | Enable / acknowledge |
|---|---|---|---|
| HPD | 4 | `DC_HPD1_INT` (context HPD1..HPD4) | `DC_HPD_INT_CONTROL.DC_HPD_INT_EN` / `DC_HPD_INT_ACK` |
| HPD RX | 4 | `DC_HPD1_INT` (context HPD1_RX..HPD4_RX) | `DC_HPD_RX_INT_EN` / `DC_HPD_RX_INT_ACK` |
| Page flip | 4 | `HUBPn_FLIP_INTERRUPT` | `DCSURF_SURFACE_FLIP_INTERRUPT.SURFACE_FLIP_INT_MASK` / `SURFACE_FLIP_CLEAR` |
| VBLANK (VSTARTUP) | 4 | `OTGn_IHC_VSTARTUP` | `OTG_GLOBAL_SYNC_STATUS.VSTARTUP_INT_EN` / `VSTARTUP_EVENT_CLEAR` |
| VUPDATE (no lock) | 4 | `OTGn_IHC_V_UPDATE_NO_LOCK` | `VUPDATE_NO_LOCK_INT_EN` / `_EVENT_CLEAR` |
| VLINE0, VLINE1, VLINE2 | 4 each | `OTGn_IHC_VERTICAL_INTERRUPTn` | `OTG_VERTICAL_INTERRUPTn_CONTROL.OTG_VERTICAL_INTERRUPTn_INT_ENABLE` / `_CLEAR` |
| DMCUB outbox | 1 | `DMCUB_OUTBOX_LOW_PRIORITY_READY_INT` | DMUB outbox interrupt control |

Entries for I2C, DP sink, GPIO pads and underflow are declared without registers. GPIO: 2 DDC lines (`DC_I2C_DDC1/2`
setup, with the I3C pad registers `DC_I3C0/1_DC_I3CPAD_CONTROL0/1` holding the pad fields: `DDCCLK_MASK`,
`DDCDATA_MASK`, `CLK_A`, `DATA_A`, `CLK_EN`, `DATA_EN`, `CLK_Y`, `DATA_Y`, `PD_EN`, `STR`, `RXSEL`), 4 HPD pins, 2
generic pins without registers; no GPIO pad, sync or GSL pins. The two hardware I2C engines use the DCN 3.0 register
list (with `DIO_MEM_PWR_CTRL`/`STATUS`) and the DCN 4.0.1 field list.

## 16. DMUB on DCN 6.0

Differences from the DCN 3.1+ procedures of DisplayCore.md section 7:

1. **Frame buffer location**: values supplied by the base driver (`soc_fb_info`) win if either is non-zero; otherwise
   FB base and offset from `DCN_VM_FB_LOCATION_BASE.FB_BASE` and `DCN_VM_FB_OFFSET.FB_OFFSET`
   (24 bits, × 16 MB). If those read 0, use MMHUB 5.0.1's `MMMC_VM_FB_LOCATION_BASE` and `MMMC_VM_FB_OFFSET`
   (section 2).
2. **Reset**: if DMCUB is enabled and not in reset: send GPINT `STOP_FW`, poll `DMCUB_SCRATCH7` for the response, then
   poll `DMCUB_CNTL.DMCUB_PWAIT_MODE_STATUS` (bit 0) = 1, then poll `DAGB0_WRCLI_OSD_PENDING` bit 4 = 0; the three polls
   share one 1 s budget at 1 µs steps. Then `DMCUB_CNTL2.DMCUB_SOFT_RESET` = 1, wait 1 µs, `DMCUB_CNTL.DMCUB_ENABLE`
   = 0. Disable cache windows 2..7; zero the inbox 1, outbox 1 and outbox 0 read/write pointers, `DMCUB_SCRATCH0` and
   the GPINT registers. Reset release as on DCN 3.1.
3. **Backdoor load**: CW0 and CW1 with `DMCUB_SEC_CNTL` `MEM_SEC_LVL` = 2 and `MEM_UNIT_ID` = 0x20; windows CW3..CW6;
   region 5 (shared state) through CW5; region 6. TMR AXI space 0x4 when the firmware lives in system memory, 0x3
   (frame buffer) by default.
4. **Boot options** in `DMCUB_SCRATCH14`: `z10_disable`, `skip_phy_access`, `skip_phy_init_panel_sequence`.
5. `is_supported` always 1; GPINT through `DMCUB_GPINT_DATAIN1`, `DMCUB_SCRATCH7` and `DMCUB_GPINT_DATAOUT` with the
   interrupt-handler acknowledge sequence.

## 17. Idle power and DMUB-assisted features

### 17.1 Cache-as-buffer (CAB) and idle optimisation

`apply_idle_power_optimizations(enable)`:

1. Enable: if any stream has planes and is not PSR or Replay capable, send the CAB command "DCN_SS_NOT_FIT_IN_CAB";
   otherwise "NO_DCN_REQ" (DCN makes no requests during idle). Disable: "NO_IDLE_OPTIMIZATION".
2. Then the clock manager's idle optimisation (section 5.6) with enable and-ed with "no active display".

### 17.2 Cursor offload

With `enable_cursor_offload`, cursor updates go to DMUB through a ring of payloads in the shared state (DCN 6.0
payload format v1). For each update: write index = (index + 1) mod payload count; fill the pipe entry with
`CURSOR_SURFACE_ADDRESS(_HIGH)`, `CURSOR_SIZE` (width, height), `CURSOR_POSITION` (X, Y), `CURSOR_HOT_SPOT` (X, Y),
`CURSOR_DST_OFFSET.CURSOR_DST_X_OFFSET`, `CURSOR_CONTROL` (enable, mode, 2×, pitch, lines per chunk), the DPP
`CM_CUR0_CONTROL` (enable, mode, expansion, ROM enable), `CM_CUR0_COLOR0` = 0x000000, `CM_CUR0_COLOR1` = 0xFFFFFF, the
cursor FP scale/bias for G/Y and R-B/Cr-Cb, and HUBPREQ `CURSOR_SETTINGS` (DST_Y_OFFSET, CHUNK_HDL_ADJUST,
FORCE_CURSOR_TO_DISP_PREF); set the pipe's bit in the payload's pipe mask. Setting cursor attributes also copies the
DLG's `force_cursor_to_disp_pref`.

## 18. Quirks observed in the 7.4 source

1. The VARIANT1 revision test expands to a macro name that `dal_asic_id.h` does not define
   (`ASICREV_IS_DCN_VARIANT0`, not `ASICREV_IS_DCN6_VARIANT0`); nothing uses it, so it builds, but there is no working
   VARIANT1 test, and VARIANT1's A0 value equals VARIANT0's.
2. The `dcc_plane_width_limit` of 7680 is applied under the DCN 4.0.1 revision test (`ASICREV_IS_GC_12_0_1_A0`), which
   no GC 13.0.1 revision can meet through that family path; in practice the limit is not set.
3. Boot snapshot: the bypass selection recorded as "DISPCLK bypass" is read from CLK0 (DCFCLK), "DPPCLK" from CLK1,
   "DPREFCLK" from CLK2 and "DCFCLK" from CLK3 (one-off); the deep-sleep divider is stored as the raw `CLK0_DS_CNTL`
   value divided by 10, and the deep-sleep allow flag is set to 1 without reading `ALLOW_DS`.
4. The UTM QoS "temporary override" is unconditionally on: the PMFW model is discarded and an all-zero version-3 model
   is sent back to PMFW.
5. DML writes the deprecated `*_Kbps` bandwidth fields while the clock manager reads `*_KBps`, so UpdateUtmQosParams
   carries zero bandwidth unless the override path (capped at the alternate-p-state highest SOP's nominal bandwidth)
   sets it; the latency SOP index sent is always 0.
6. `soc_and_ip_translator/dcn60` returns an all-zero SoC bounding box and all-zero IP capabilities; DML2.1 then
   overwrites the DCN 6 core IP parameters (pipe and OTG counts, ROB and CRB sizes, flip limits, FAMS2 delays) with
   these zeros ([DisplayCore.Dml.md](DisplayCore.Dml.md) section 10). The DMUB bounding-box, clock manager, VBIOS and
   override values are applied on top.
7. The DMUB bounding-box path searches the minimum alternate-channel carve-out size starting from 0 and only replaces
   it with a smaller value, so the carve-out size is never set.
8. The UPSP registers exist and SPL computes values for them, but DCN 6.0's DPP function table does not install the
   programming function.
9. `alt_chan_fw_delay` is computed by comparing (vertical interrupt ack + DRR programming) with the allow programming
   delay but then adding the DRR delay alone ([DisplayCore.Dml.md](DisplayCore.Dml.md) section 10).

## 19. Open gaps (DCN 6.0)

Classes as in DisplayCore.md section 19.

- **Segment 3 base** (*needs a hardware test*). No DCN 6.0 source hard-codes it; the driver reads it from the IP
  discovery table, and no GC 13.0.1 discovery image or DCN 6.0 firmware is in linux-firmware. Every earlier DCN whose
  base is published (`navi10_ip_offset.h`, `beige_goby_ip_offset.h`, the DCN 3.1.4/3.1.5 DMUB and GPIO files) uses
  0x9000 for segment 3, and DCN 6.0 keeps segments 1 and 2 of those parts (0xC0, 0x34C0), so 0x9000 is likely but
  (unverified) for DCN 6.0. A driver that parses IP discovery, as Linux does, does not need the constant. Settle by
  reading `DCE_HWIP` instance 0 base 3 on a GC 13.0.1 system.
- **Units of the DALSMC Get*Freq / Set*Freq return values** (*needs a hardware test*): the interface header says MHz,
  the driver code treats them as kHz (section 5.1). Settle by sending GetDispclkFreq on hardware and comparing with
  the CLK8 counter measurement of section 5.4.
- **Real DCN 6.0 IP capabilities and SoC bounding box** (*no public source*). The 7.4 tree ships zeros (quirk 6); the
  values used on a real system come from DMUB, the PMFW `DalInitTable` and the VBIOS at run time, and the procedures
  for reading them are documented above (sections 5.2 and 5.4, [DisplayCore.Dml.md](DisplayCore.Dml.md) section 2.1).
- **UTM table contents on real parts and DALSMC behaviour inside PMFW** (*not needed by a driver*): the driver reads
  the table and sends the messages as described above; what PMFW does with them is firmware-internal.
- **No DCN 6.0 hardware run** (*needs a hardware test*): nothing in this document has run on DCN 6.0 hardware.
- **Field access types** (*needs a hardware test*): as for the other register companions (DisplayCore.md section 19).

## 20. Sources

Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/amd/`:

- `display/dc/resource/dcn60/dcn60_resource.c` (pool, caps, debug and config defaults, MCache assignment), `.h`.
- `display/dc/hwss/dcn60/dcn60_hwseq.c`, `dcn60_init.c` (init order, idle optimisation, RMCM, cursor offload, audio DTO).
- `display/dc/clk_mgr/dcn60/dcn60_clk_mgr.c`, `dcn60_clk_mgr_smu_msg.c`, `.h`, `dalsmc.h` (message IDs and argument
  layouts), `dcn60_smu_driver_if.h` (tables, clock indices, `DalInitTable`).
- `display/dc/dccg/dcn60/`, `hubbub/dcn60/`, `hubp/dcn60/`, `dpp/dcn60/` (`dcn60_dpp.c`, `_cm.c`, `_dscl.c`),
  `mpc/dcn60/`, `opp/dcn60/`, `optc/dcn60/`, `dsc/dcn60/`, `dio/dcn60/` (link encoder with the DPCS FRL EQ, stream
  encoder), `hpo/dcn60/` (HDMI FRL link and stream encoders), `irq/dcn60/irq_service_dcn60.c`,
  `gpio/dcn60/hw_factory_dcn60.c`, `hw_translate_dcn60.c`.
- `display/amdgpu_dm/amdgpu_dm.c`, `amdgpu_dm_dmub.c`, `amdgpu_dm_plane.c` (global alpha width),
  `amdgpu_dm_cursor.c` (native cursor mode).
- `display/dc/dccg/dcn401/`, `dcn42/` (shared DCCG functions), `hubp/dcn401/` (MCache registers),
  `optc/dcn401/`, `mpc/dcn401/`, `hubbub/dcn32/dcn32_hubbub.c` (request limit).
- `display/dc/sspl/dc_spl.c`, `dc_spl_types.h` (UPSP values).
- `display/dc/soc_and_ip_translator/dcn60/`, `dcn401/` (bounding-box sources).
- `display/dmub/src/dmub_dcn60.c`, `.h`; `display/dmub/inc/dmub_cmd.h` (CAB, cursor offload payload).
- `display/include/dal_asic_id.h` (variants), `display/amdgpu_dm/amdgpu_dm.c` (IP 6.0.0 handling).
- `include/asic_reg/dcn/dcn_6_0_0_offset.h`, `dcn_6_0_0_sh_mask.h`, `include/asic_reg/dpcs/dpcs_6_0_0_*.h`.
