# AMD Display Core (DCE 6 to 12, DCN 1.0 to 4.x)

The display engine of every AMD GPU and APU from Southern Islands (2012) to RDNA 4 and the current APUs: the blocks that
read framebuffers from memory, scale and colour-convert them, blend planes, generate display timing, compress
(DSC), and drive DisplayPort, HDMI, DVI and eDP through the PHYs; plus the DMCUB microcontroller that newer parts use
for panel self refresh, backlight, low-power states and AUX.

Companions:

- [DisplayCore.RegistersDce.md](DisplayCore.RegistersDce.md): register tables of DCE 6.0, 8.0, 10.0, 11.0, 11.2, 12.0.
- [DisplayCore.RegistersDcn10Dcn20.md](DisplayCore.RegistersDcn10Dcn20.md): DCN 1.0, 2.0, 2.0.1, 2.1.
- [DisplayCore.RegistersDcn30.md](DisplayCore.RegistersDcn30.md): DCN 3.0, 3.0.1, 3.0.2, 3.0.3.
- [DisplayCore.RegistersDcn31.md](DisplayCore.RegistersDcn31.md): DCN 3.1.2/3.1.3, 3.1.4, 3.1.5, 3.1.6.
- [DisplayCore.RegistersDcn32Dcn35.md](DisplayCore.RegistersDcn32Dcn35.md): DCN 3.2, 3.2.1, 3.5, 3.5.1, 3.6.
- [DisplayCore.RegistersDcn4x.md](DisplayCore.RegistersDcn4x.md): DCN 4.0.1, 4.2, 4.2.1.
- [DisplayCore.RegistersDcn60.md](DisplayCore.RegistersDcn60.md): DCN 6.0.
- [DisplayCore.Dcn60.md](DisplayCore.Dcn60.md): DCN 6.0 (GC 13.0.1): resource pool, PMFW (DALSMC) clock interface,
  initialisation, HUBBUB, HUBP, DPP, MPC/RMCM, OPTC, DSC, HDMI FRL, interrupts and DMUB differences from DCN 4.x.
- [DisplayCore.Dml.md](DisplayCore.Dml.md): the bandwidth model's latency, watermark (display and writeback),
  latency-hiding and FAMS2 formulas, and their conversion to register and DMUB values.
- [DisplayCore.DmubInterface.md](DisplayCore.DmubInterface.md): every structure, union and enumeration of the DMUB
  command interface with byte offsets.
- [DisplayCore.Tables.md](DisplayCore.Tables.md): pipe counts per chip, scaler filter coefficients, interrupt source
  IDs, SMU display messages, video-optimised pixel rates, HDMI audio N/CTS.
- [DisplayCore.Sequences.md](DisplayCore.Sequences.md): step-by-step sequences for 128b/132b DP and HDMI FRL, display
  writeback, the DCN 3+ colour LUTs, PSR/Replay/IPS, FAMS/SubVP, USB4 DPIA and the DCE PLL divider search.

Related documents: [AtomBios.md](AtomBios.md) (the VBIOS command tables that DCE uses for PLLs, transmitters and CRTC
timing, and that DCN still uses for transmitters), [FirmwarePspSmu.md](FirmwarePspSmu.md) (SMU and PSP mailboxes, the
firmware loading path for DMCUB on PSP parts), [AmdgpuCore.md](AmdgpuCore.md) (MMIO BAR, IP discovery, IH ring, GART
and VM), [SouthernSeaIslands.md](SouthernSeaIslands.md), [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md),
[Vega.md](Vega.md), [Navi1x.md](Navi1x.md), [Navi2x.md](Navi2x.md), [Navi3x.md](Navi3x.md), [Navi4x.md](Navi4x.md)
(per-generation GPU documents), [RadeonKmsCore.md](RadeonKmsCore.md) (the older radeon DCE programming model).

## 1. Scope and identification

This document covers the display IP that the Linux `amdgpu` display driver ("DC", display core) programs:

| Generation | Display IP | GPUs and APUs |
|---|---|---|
| Southern Islands | DCE 6.0 (Tahiti, Pitcairn, Cape Verde), DCE 6.1 (other SI), DCE 6.4 (Oland) | HD 7000 |
| Sea Islands / Kaveri / Kabini | DCE 8.0 (CI dGPU), DCE 8.1 (Kaveri), DCE 8.3 (Kabini, Mullins: Kalindi, Bhavani, Godavari) | HD 8000, R7/R9 200 |
| Volcanic Islands | DCE 10.0 (Tonga, Fiji), DCE 11.0 (Carrizo, Stoney), DCE 11.2 (Polaris 10/11/12), DCE 11.22 (Vega M) | R9 285 to RX 500 |
| Vega | DCE 12.0 (Vega 10, Vega 12), DCE 12.1 (Vega 20) | RX Vega, Radeon VII |
| Raven | DCN 1.0 (Raven, Picasso), DCN 1.01 (Raven 2) | Ryzen 2000U/3000U APUs |
| Navi 1x | DCN 2.0 (Navi 10, 12, 14), DCN 2.0.1 (Cyan Skillfish) | RX 5000 |
| Renoir | DCN 2.1 (Renoir, Green Sardine) | Ryzen 4000/5000 APUs |
| Navi 2x | DCN 3.0 (Sienna Cichlid, Navy Flounder), 3.0.2 (Dimgrey Cavefish), 3.0.3 (Beige Goby); DCN 3.0.1 (Van Gogh APU) | RX 6000, Steam Deck |
| Rembrandt-class APUs | DCN 3.1.2 / 3.1.3 (Yellow Carp), 3.1.4 (GC 11.0.1), 3.1.5 (GC 10.3.6), 3.1.6 (GC 10.3.7) | Ryzen 6000/7000 APUs |
| Navi 3x | DCN 3.2 (Navi 31), DCN 3.2.1 (Navi 32, 33) | RX 7000 |
| Newer APUs | DCN 3.5 (GC 11.5.0), 3.5.1, 3.6 (GC 11.5.x, some revisions), DCN 4.2 (GC 11.5.4), DCN 4.2.1 ("4.2B") | Ryzen AI APUs |
| Navi 4x | DCN 4.0.1 (GC 12.0.x) | RX 9000 |

DCN 6.0 (GC 13.0.1) is described in [DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) (registers in
[DisplayCore.RegistersDcn60.md](DisplayCore.RegistersDcn60.md)).

### 1.1 Identifying the version

On SOC15 parts (Vega and later) the display IP version comes from the IP discovery table (`DCE_HWIP` block, instance
0: major.minor.revision, e.g. 3.1.4). Older parts and the driver's own fallback use the GPU family and the internal
revision ID (`external_rev_id` from the GPU's ASIC information). The mapping:

| Family (value) | Internal revision rule | Display version |
|---|---|---|
| SI (110) | Tahiti 0x01..0x13, Pitcairn 0x14..0x27, Cape Verde 0x28..0x3B | DCE 6.0 |
| SI (110) | Oland 0x3C..0x45 | DCE 6.4 |
| SI (110) | other (Hainan 0x46..) | DCE 6.1 |
| CI (120) | any | DCE 8.0 |
| KV (125) | Kabini/Kalindi 0x81.., Bhavani 0x85.., Mullins/Godavari 0xA1.. (any revision >= 0x81) | DCE 8.3 |
| KV (125) | below 0x81 (Kaveri: Spectre 0x01.., Spooky 0x41..) | DCE 8.1 |
| CZ (135) | Carrizo, Stoney (0x61) | DCE 11.0 |
| VI (130) | Tonga (20..39), Fiji (60..79) | DCE 10.0 |
| VI (130) | Polaris 10 (80..89), 11 (90..99), 12 (100..109) | DCE 11.2 |
| VI (130) | Vega M (110..) | DCE 11.22 |
| AI (141) | revision >= 40 (Vega 20) | DCE 12.1 |
| AI (141) | below 40 (Vega 10 1..19, Vega 12 20..39) | DCE 12.0 |
| RV (142) | Raven 2 (0x81..0x90) | DCN 1.01 |
| RV (142) | Renoir and Green Sardine (0x91..0xFE; Green Sardine from 0xA1) | DCN 2.1 |
| RV (142) | other (Raven 0x01.., Picasso 0x41..) | DCN 1.0 |
| NV (143) | PCI device IDs 0x13FE, 0x143F, 0x13F9..0x13FC, 0x13DB | DCN 2.0.1 |
| NV (143) | 40..59 (Sienna Cichlid, Navy Flounder) | DCN 3.0 |
| NV (143) | 60..69 (Dimgrey Cavefish) | DCN 3.0.2 |
| NV (143) | 70.. (Beige Goby) | DCN 3.0.3 |
| NV (143) | below 40 (Navi 10 0..9, Navi 12 10..19, Navi 14 20..39) | DCN 2.0 |
| VGH (144) | Van Gogh | DCN 3.0.1 |
| YELLOW_CARP (146) | any | DCN 3.1 (3.1.2/3.1.3 from IP discovery) |
| GC_10_3_6 (149) | any | DCN 3.1.5 |
| GC_10_3_7 (151) | any | DCN 3.1.6 |
| GC_11_0_0 (145) | revision 0x10..0x1F (GC 11.0.2) | DCN 3.2.1 |
| GC_11_0_0 (145) | other, including GC 11.0.3 (Navi 32, revision 0x20..) | DCN 3.2 |
| GC_11_0_1 (148) | any | DCN 3.1.4 |
| GC_11_5_0 (150) | revision 0xC0..0xCF (GC 11.0.4 rule) | DCN 3.5.1 |
| GC_11_5_0 (150) | revision 0x50..0xBF | DCN 3.6 |
| GC_11_5_0 (150) | revision 0xD0..0xDF | DCN 4.2 B (4.2.1) |
| GC_11_5_0 (150) | other | DCN 3.5 |
| GC_11_5_4 (154) | any | DCN 4.2 |
| GC_12_0_0 (152) | revision 0x40..0xFE (GC 12.0.1 from 0x40, GC 12.0.0 from 0x50) | DCN 4.0.1 |
| GC_13_0_1 (153) | any | DCN 6.0 |

GC 11.0.3 (Navi 32) runs the DCN 3.2 code paths: the DCN 3.2 resource constructor has GC 11.0.3 branches (SDP
interface request limit of 16 words per UMC when the VBIOS gives 0; MALL channel count 16, of which 8 are available),
as do the DCN 3.2 HUBBUB code and the DCN 3.2 clock manager (hard-minimum status is used from PMFW 0x503900 on GC
11.0.3, against 0x4E6A00 on GC 11.0.0 and 0x524E00 on GC 11.0.2). The version number that the IP discovery table
itself carries for the GC 11.0.3 display block is not in any source (the table is read from the chip; no GC 11.0.3
discovery binary is in linux-firmware). It can be narrowed: the IP discovery code adds the display block only for the
DCE_HWIP versions it lists, whose only 3.2 entries are 3.2.0 and 3.2.1, and the DMUB firmware is chosen by that
version alone (3.2.0 loads `dcn_3_2_0_dmcub.bin`, 3.2.1 loads `dcn_3_2_1_dmcub.bin`, and linux-firmware has no other
DCN 3.2 image), so a supported Navi 32 reports 3.2.0 or 3.2.1. Which of the two is section 19's hardware test.

The PCI IDs of every GPU are listed in [AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md).

### 1.2 Pipe counts

Every display IP is a set of identical pipes. The number of each block differs per chip; the full table is
[DisplayCore.Tables.md](DisplayCore.Tables.md) section 1. Typical values:

| Version (table) | OTG / CRTC | Pipes (HUBP+DPP or DCP) | Stream encoders | PLLs | DSC | HPO DP SE / LE | DWB |
|---|---|---|---|---|---|---|---|
| DCE 6.0 / 6.1 / 6.4 | 6 / 4 / 2 | = OTG | 6 / 6 / 2 | 3 | 0 | 0 | 0 |
| DCE 8.0 / 8.1 / 8.3 | 6 / 4 / 2 | = OTG | 6 / 7 / 6 | 3 / 3 / 2 | 0 | 0 | 0 |
| DCE 10.0 | 6 | = OTG | 6 | 3 | 0 | 0 | 0 |
| DCE 11.0 Carrizo / Stoney | 3 / 2 | = OTG | 3 | 2 | 0 | 0 | 0 |
| DCE 11.2 Polaris 10 / 11 | 6 / 5 | = OTG | 6 / 5 | 8 | 0 | 0 | 0 |
| DCE 12.0 | 6 | = OTG | 6 | 6 | 0 | 0 | 0 |
| DCN 1.0 / 1.01 | 4 / 3 | 4 / 3 | 4 / 3 | 4 / 3 | 0 | 0 | 0 |
| DCN 2.0 Navi 10 / Navi 14 | 6 / 5 | 6 / 5 | 6 / 5 | 6 / 5 | 6 / 5 | 0 | 1 |
| DCN 2.0.1 | 2 | 4 | 2 | 2 | 0 | 0 | 0 |
| DCN 2.1 | 4 | 4 | 5 | 5 | 3 | 0 | 1 |
| DCN 3.0 / 3.0.1 / 3.0.2 / 3.0.3 | 6 / 4 / 5 / 2 | 6 / 4 / 5 / 2 | 6 / 4 / 5 / 2 | 6 / 4 / - / - | 6 / 3 / 5 / 2 | 0 | 1 |
| DCN 3.1.x (3.1.4) | 4 | 4 | 5 | 5 | 3 (4) | 4 / 2 | 1 |
| DCN 3.2 / 3.2.1 | 4 | 4 | 5 | 5 | 4 | 4 / 2 | 1 |
| DCN 3.5 / 3.5.1 / 3.6 | 4 | 4 | 5 | 4 | 4 | 4 / 2 | 1 |
| DCN 4.0.1 | 4 | 4 | 4 | 4 | 4 | 4 / 4 | 1 |
| DCN 4.2 / 4.2.1 | 4 / 3 | 4 | 5 / 3 | 5 / 3 | 4 / 3 | 4 / 4, 3 / 2 | 1 |

"-" means the table does not set the count (the pool uses the per-version default). DCN 3.0 to 3.6 and 4.x also
declare MPC 3D LUT counts and DCN 4.2 USB4 DP tunnel (DPIA) counts; see the full table.

## 2. Sources

Everything here was taken from these trees (read-only):

- Linux 7.4-rc7, commit 21eda3ea, `drivers/gpu/drm/amd/`:
  - `display/dc/` (the display core): `core/dc_resource.c` (version detection, pipe and resource allocation),
    `resource/*/` (one directory per display version: pool sizes, register instance lists, capability tables),
    `hwss/*/` (hardware sequencer: init, power gating, enable and disable order), `optc/` (OTG/OPTC timing),
    `hubp/`, `hubbub/`, `dpp/`, `mpc/`, `opp/`, `dsc/`, `dwb/`, `mmhubbub/`, `dccg/`, `clk_mgr/` (DISPCLK,
    DPPCLK, DCFCLK, SMU display messages), `dce/` (DCE-era blocks still used by DCN: clock sources, AUX, I2C, audio,
    panel control, ABM, DMCU, scaler filter tables), `dio/` (DIG link and stream encoders), `hpo/` (128b/132b DP and
    HDMI FRL encoders), `link/` (detection, DP link training, eDP power sequencing, HDMI FRL, LTTPR, AUX retry
    policy), `irq/` (interrupt sources per version), `gpio/` (HPD and DDC pads), `dml/`, `dml2_0/` (bandwidth and
    watermark model), `bios/` (VBIOS command table and object table parsing), `basics/` (custom float, fixed
    point), `inc/hw/` (block interfaces, enums), `sspl/` (scaler line-buffer and initial-phase setup), `pg/` (power
    gating per version), `dcn201/` (DCN 2.0.1 resource and sequencing).
  - `display/dmub/` (DMCUB firmware interface): `inc/dmub_cmd.h` (command, GPINT, boot option and shared-state
    formats), `src/dmub_srv.c` (region layout, firmware load, ring), `src/dmub_dcn*.c` (DMCUB register procedures per
    version), `dmub_srv.h`.
  - `display/amdgpu_dm/` (glue: firmware names, DMUB bring-up, IRQ registration, atomic modeset order).
  - For the sequences companion: `dc/hpo/dcn30/`, `dcn31/`, `dcn401/`, `dc/link/protocols/link_hdmi_frl.c`,
    `link_dp_dpia*.c`, `link_dp_training_dpia.c`, `link_dp_panel_replay.c`, `link_edp_panel_control.c`,
    `dc/link/hwss/link_hwss_hpo_*.c`, `link_hwss_dpia.c`, `dc/dwb/`, `dc/mmhubbub/`, `dc/dcn30/dcn30_mmhubbub.c`,
    `dc/dcn30/dcn30_cm_common.c`, `dc/dce/dmub_psr.c`, `dmub_replay.c`, `dce_clock_source.c`, `dc/dc_dmub_srv.c`
    (file list per section in [DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 9).
  - For DCN 6.0: `dc/resource/dcn60/`, `dc/clk_mgr/dcn60/` (`dcn60_clk_mgr.c`, `dcn60_clk_mgr_smu_msg.c`,
    `dcn60_smu_driver_if.h`, `dalsmc.h`), `dc/*/dcn60/` (DCCG, DIO, DPP, DSC, HPO, HUBBUB, HUBP, MPC, OPP, OPTC, IRQ),
    `dc/hwss/dcn60/`, `dc/soc_and_ip_translator/dcn60/`, `dmub/src/dmub_dcn60.c`, `include/asic_reg/dcn/dcn_6_0_0_*.h`
    (file list in [DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 20).
  - For the bandwidth-model companion: `dc/dml/dcn2*/`, `dcn3*/` (DML1), `dc/dml2_0/display_mode_core.c` (DML2),
    `dc/dml2_0/dml21/` (DML2.1 core, PMO, bounding boxes), `dc/dml2_wrapper/` (with `dml21_wrapper/`),
    `dc/soc_and_ip_translator/`, `dc/mmhubbub/dcn401/` (file list in [DisplayCore.Dml.md](DisplayCore.Dml.md)
    section 13).
  - `include/asic_reg/dce/*.h`, `include/asic_reg/dcn/*.h` (register offsets and fields), `include/*_ip_offset.h`
    (segment bases), `include/ivsrcid/` (interrupt source IDs), `include/dal_asic_id.h`, `amdgpu/amdgpu_ucode.h`
    (firmware headers).
- Linux 7.4-rc7 `drivers/gpu/drm/radeon/nid.h` and `radeon_dp_auxch.c` (the AUX interrupt-control bit layout of the
  older radeon driver, used for section 14).
- AMD register reference guides published on x.org (`docs/AMD/old/`): RV630 Register Reference Guide (42589, rev
  1.01o), M76 Register Reference Guide (42590, rev 1.01o) and M56 Register Reference Guide (RRG-216M56-03oOEM), for the
  `D1CRTC_CONTROL.D1CRTC_DISABLE_POINT_CNTL` encoding (section 5.2) and the `DC_I2C_INTERRUPT_CONTROL` bit meanings
  (section 14). These describe R6xx-era display blocks; where they are applied to DCN fields the text says so.
- Mesa 27.0.0-devel, commit 3a97c266: `src/amd/common/ac_surface.c` (which DCC and tiling layouts the display engine
  can scan out). Mesa contains no display engine programming.

## 3. Hardware overview

### 3.1 DCE (6.0 to 12.1)

A DCE pipe is: `DCP` (display controller pipe: GRPH surface fetch, cursor, input gamma, colour matrices,
regamma, overlay on some versions) -> `LB` (line buffer) -> `SCL` (scaler) -> `CRTC` (timing generator) -> `FMT`
(bit depth reduction, clamping, 4:2:x subsampling) -> `DIG` front end (stream encoder: DP, HDMI, DVI framing and
infopackets) -> `DIG` back end and `UNIPHY` transmitter (link encoder and PHY), or the analog DAC. Clocks come from
`PPLL` pixel PLLs, the DP DTO and the display engine PLL (`DENTIST`/DFS for DISPCLK and DPREFCLK). Most mode setting
goes through VBIOS command tables (SetPixelClock, SetCRTC_UsingDTDTiming, EnableCRTC, DIGxEncoderControl,
UNIPHYTransmitterControl, EnableDispPowerGating, AdjustDisplayPll), see [AtomBios.md](AtomBios.md). The DMCU (a
small microcontroller with its own RAM, from DCE 11) runs PSR and ABM firmware loaded by the VBIOS.

### 3.2 DCN (1.0 to 4.x)

DCN splits the pipe at the memory interface and adds a mixer tree:

```
 memory --DCHUBBUB (arbiter, watermarks, DET/CRB buffers, VM)-->
   HUBP[n] (surface fetch, DCC decompress, cursor, VM TLB)
   -> DPP[n] (format convert, input CSC, degamma, gamut remap, scaler with line buffer, [DCN3: shaper, 3D LUT, blend gamma])
   -> MPC (MPCC blend tree, one MPCC per plane; per-output gamut remap and output gamma (DCN2+), output CSC)
   -> OPP[n] (FMT: dither/truncate/clamp/subsample, DPG test pattern generator, ODM/OPP buffer)
   -> OPTC/OTG[n] (timing generator, ODM combine of several OPPs, DSC input formatting)
   -> [DSC[n]] -> DIO: stream encoder (DIG FE) -> link encoder (DIG BE) -> PHY       (8b/10b DP, TMDS)
                   HPO: DP stream encoder -> DP link encoder -> PHY (DCN 3.1+)      (128b/132b DP 2.x)
                   HPO: HDMI FRL encoder (some versions)
   DWB (display writeback: scales an OPP or OTG output back into memory through MMHUBBUB/MCIF_WB)
 DCCG: DENTIST dividers, DPPCLK DTOs, per-OTG DP DTOs and pixel rate selection, DTBCLK, SYMCLK routing, DSCCLK
 DMCUB: microcontroller with ring-buffer mailbox (DCN 2.1+); DMCU on DCN 1.0 and some DCN 2.0 parts
 DIO: AUX channels, HPD pads, I2C (DDC) engines, audio (AZALIA) endpoints
```

A "pipe" in DCN is one HUBP + DPP + MPCC; one stream (one OTG) can be fed by several pipes (overlay planes, ODM
combine where 2 or 4 OPPs each produce a horizontal slice of the same line, MPC split where two pipes produce halves
of one plane). A pipe's HUBP, DPP and MPCC always have the same instance number; OPP and OTG numbers are chosen per
stream.

Memory reads go through DCHUBBUB to the data fabric; on DCN the display has its own GPU VM context (system aperture
plus a page table, programmed in HUBP/DCHUBBUB or by MMHUB, see section 9).

## 4. Bus resources

The display registers are in the GPU's MMIO register BAR (BAR 2 on Southern Islands, BAR 5 from Sea Islands (Bonaire) on; see
[AmdgpuCore.md](AmdgpuCore.md)). Access is 32-bit.

| Version | Address form | Byte address of a register |
|---|---|---|
| DCE 6.0 to 11.2 | absolute dword offset `mm<NAME>` | `offset * 4` |
| DCE 12, DCN 1.0 to 3.1.x | segment index + dword offset | `(SEG_BASE[seg] + offset) * 4` |
| DCN 3.2 and later | segment index + dword offset, bases from IP discovery | same formula |

Segment bases for the display IP on every listed SOC15 part: SEG0 = 0x00000012, SEG1 = 0x000000C0, SEG2 =
0x000034C0, SEG3 = 0x00009000 (0 on the DCE 12 parts: Vega 10, 12, 20), SEG4 = 0x02403C00 (0 on DCE 12 and Navi 10), SEG5 = 0. On
DCN 3.2 and later the driver reads them from the IP discovery table instead of a constant table; take them from IP
discovery (`DCE_HWIP`, instance 0) on any part that has one. Example: DCN 3.2 `OTG0_OTG_H_TOTAL` is SEG2 offset
0x1B2A: byte address (0x34C0 + 0x1B2A) * 4 = 0x13FA8. `DMCUB_CNTL` is SEG2 0x01F6: (0x34C0 + 0x01F6) * 4 = 0xDAD8.

No register that the Linux display driver uses lies in SEG4 (whose byte addresses, about 0x90F0000 and up, are far
beyond the register BAR). A generic rule of the amdgpu register helpers applies to any register whose byte address is
not below the length of the register BAR: it is read and written through the PCIE index/data pair instead of the BAR (see
[AmdgpuCore.md](AmdgpuCore.md)).

The SMU mailbox used for display clocks on APUs is the C2PMSG block in MP SEG0, base 0x16000 on every APU the
display driver handles (Raven, Renoir, Van Gogh, Yellow Carp and later; the driver names it through MP0 or MP1
headers, both with SEG0 = 0x16000), so `C2PMSG_67` (dword 0x283) is at byte (0x16000 + 0x283) × 4 = 0x58A0C. The dGPU
display mailbox uses absolute dword offsets (0x1628A etc.). See section 15.1.

Interrupts arrive through the IH ring (section 14). The display engine itself has no MSI of its own.

DMA: HUBP/DWB/DMCUB read and write memory through DCHUBBUB/MMHUB (GPU virtual or physical addresses, see section
9). DMCUB code and data live in a VRAM or GTT buffer whose GPU address is programmed into its windows (section 8).

## 5. Register reference

The register tables are in the `DisplayCore.Registers*.md` companions (one per family; offsets, instance strides and
every field with its bit range). This section names the blocks and the registers a driver needs, with meaning and
values. Instance numbering: HUBP/DPP/MPCC by pipe (0..5), OTG/OPTC (0..5), OPP (0..5), DIG (A..G = 0..6), AUX and
HPD (0..5), DSC (0..5).

### 5.1 Block list (DCN)

| Block (header address block) | Contents |
|---|---|
| `dccg_dccg`, `dccg_dccg_dfs` | DENTIST_DISPCLK_CNTL, DPPCLK DTOs, OTG pixel rate, DP DTO phase/modulo, DTBCLK DTO, SYMCLK/PHY clock routing, DSCCLK DTO, audio DTO, gating, timer dividers |
| `dmu_dc_pg` | power gating domains (DOMAINn_PG_CONFIG/STATUS) |
| `dmu_dmcub` | DMCUB control, windows, inbox/outbox pointers, GPINT, scratch registers |
| `dmu_dmcu`, `dmu_ihc`, `dmu_dmu_misc` | DMCU (older), interrupt destination and status, DC_IP_REQUEST_CNTL, DCFCLK control, CC_DC_PIPE_DIS |
| `dchubbub_hubbub*` | arbiter, watermark sets A..D, DET/CRB sizes, VM system aperture defaults, SDPIF framebuffer location |
| `dcbubp{n}_hubp`, `_hubpreq`, `_hubpret`, `_cursor{n}` | per-pipe surface, DLG/TTU timing, viewport, flip, VM, cursor |
| `dpp{n}_dpp_top`, `_cnvc_cfg`, `_cnvc_cur`, `_dscl`, `_cm` | per-pipe format conversion, cursor colour, scaler/line buffer, colour management |
| `mpc_mpcc{n}`, `mpc_mpc_ocsc`, `mpc_mpc_cfg`, `mpc_mpc_dwb_mux` | blend tree, output CSC and gamma, output mux |
| `opp_fmt{n}`, `opp_oppbuf{n}`, `opp_dpg{n}`, `opp_opp_pipe{n}`, `opp_opp_top` | per-OPP formatter, test pattern, pipe clock, ODM |
| `optc_odm{n}`, `optc_otg{n}`, `optc_misc` | timing generator, ODM segment routing, GSL |
| `dscl`... `dsc_top{n}`, `dscc{n}`, `dsccif{n}`, `dscrm{n}` | DSC encoder and its routing to an OPP |
| `dio_dig{n}`, `dio_dp{n}`, `dio_dio_misc`, `dio_dout_i2c`, `dio_dp_aux{n}`, `dio_hpd{n}`, `dio_afmt`, `dio_dme` | DIG front/back end, DP framing and MSA, HDMI, audio packets, AUX, HPD, I2C |
| `hpo_*` | 128b/132b DP stream/link encoders, HDMI FRL (DCN 3.1+) |
| `dcio`, `dcio_*`, `vga` | pad control, VGA, DCIO_SOFT_RESET |
| `mmhubbub_mcif_wb{n}`, `dwb*` | writeback |
| `hda_az*` | audio endpoints (indirect) |

### 5.2 Selected registers with values

Field positions below are those of DCN 3.2 unless stated; check the companion for the version at hand (most are
identical from DCN 2.0 to 4.x).

**OTG (timing generator)**, one per stream:

| Register | Fields and meaning |
|---|---|
| `OTG_H_TOTAL` | `OTG_H_TOTAL[14:0]` = horizontal total - 1 (pixels). |
| `OTG_H_BLANK_START_END` | `OTG_H_BLANK_START[14:0]` = h_total - h_front_porch (counted from the start of sync), `OTG_H_BLANK_END[30:16]` = H_BLANK_START - right border - h_active - left border. |
| `OTG_H_SYNC_A` | `OTG_H_SYNC_A_START` = 0, `OTG_H_SYNC_A_END` = hsync width. |
| `OTG_H_SYNC_A_CNTL` | `OTG_H_SYNC_A_POL` = 1 for negative polarity. |
| `OTG_V_TOTAL`, `_MIN`, `_MAX`, `_MID` | vertical total - 1 (lines, per field when interlaced); MIN/MAX bound DRR, MID for the mid-frame step. |
| `OTG_V_BLANK_START_END`, `OTG_V_SYNC_A`, `OTG_V_SYNC_A_CNTL` | as horizontal, in lines; `OTG_V_SYNC_MODE` = 1 for HDMI FRL with DSC (DCN 3.x). |
| `OTG_V_TOTAL_CONTROL` | `OTG_V_TOTAL_MIN_SEL`, `OTG_V_TOTAL_MAX_SEL` (1 = DRR active), `OTG_FORCE_LOCK_ON_EVENT`, `OTG_SET_V_TOTAL_MIN_MASK` (event mask that ends a stretched frame), `OTG_VTOTAL_MID_REPLACING_MAX_EN`, `OTG_VTOTAL_MID_FRAME_NUM`. |
| `OTG_CONTROL` | `OTG_MASTER_EN[0]`, `OTG_DISABLE_POINT_CNTL[9:8]` (where the OTG stops after `OTG_MASTER_EN` is cleared. The AMD RV630, M76 and M56 register guides define the same field of `D1CRTC_CONTROL` as 0 = at once, 1 = at the end of the current line (reset value), 2 = reserved, 3 = at the end of the first line of the vertical blank; the DCN driver writes 3 with the enable bit on DCN 1.0 to 3.0.x and 2 on DCN 3.1, 3.1.4, 3.2, 3.5 and 4.0.1. What 2 means on DCN 3.1+ is in no source; section 19 lists it as a hardware test), `OTG_START_POINT_CNTL[12]` (1 for DP/eDP), `OTG_FIELD_NUMBER_CNTL[13]`, `OTG_FIELD_NUMBER_POLARITY[14]`, `OTG_CURRENT_MASTER_EN_STATE[16]` (read), `OTG_OUT_MUX[21:20]`, `OTG_DISP_READ_REQUEST_DISABLE[24]` (DCN 2.0, 2.0.1 and 2.1 only). |
| `OTG_INTERLACE_CONTROL` | `OTG_INTERLACE_ENABLE`. |
| `OTG_BLANK_CONTROL` | `OTG_BLANK_DATA_EN` (output black), `OTG_BLANK_DE_MODE` = 0, `OTG_CURRENT_BLANK_STATE` (read). |
| `OTG_BLACK_COLOR` | `OTG_BLACK_COLOR_B_CB`, `_G_Y`, `_R_CR` (10-bit, the colour shown while blanked). |
| `OTG_VSTARTUP_PARAM`, `OTG_VUPDATE_PARAM`, `OTG_VREADY_PARAM` | `VSTARTUP_START` (lines before active where HUBP starts fetching), `VUPDATE_OFFSET`, `VUPDATE_WIDTH` (where double-buffered registers latch), `VREADY_OFFSET`. Computed by the bandwidth model (section 11). |
| `OTG_MASTER_UPDATE_LOCK` | `OTG_MASTER_UPDATE_LOCK[0]`, `UPDATE_LOCK_STATUS[8]` (read; the same position on every DCN). |
| `OTG_GLOBAL_CONTROL0..4` | `OTG_MASTER_UPDATE_LOCK_SEL` (which OTG's lock this OTG follows), `MASTER_UPDATE_LOCK_DB_EN/X/Y`, `GLOBAL_UPDATE_LOCK_EN`, `DIG_UPDATE_LOCATION`, `MANUAL_FLOW_CONTROL_SEL`. |
| `OTG_TRIGA_CNTL` | trigger A: `OTG_TRIGA_SOURCE_SELECT` (20 = the vsync of the OTG named in `OTG_TRIGA_SOURCE_PIPE_SELECT`, used to reset this OTG for synchronisation; 21 = manual flow control (DCN 2+); 22 = manual flow control (DCN 1)), edge select (`_RISING_EDGE_DETECT_CNTL`, `_FALLING_EDGE_DETECT_CNTL`: pick the edge that matches the source's vsync polarity), `_POLARITY_SELECT`, `_FREQUENCY_SELECT`, `_DELAY`, `_CLEAR`. |
| `OTG_FORCE_COUNT_NOW_CNTL` | `OTG_FORCE_COUNT_NOW_MODE` (2 = restart the counters at trigger A; 0 = off), `OTG_FORCE_COUNT_NOW_CLEAR`, `OTG_FORCE_COUNT_NOW_OCCURRED` (read). |
| `OTG_STATUS`, `OTG_STATUS_POSITION`, `OTG_STATUS_FRAME_COUNT`, `OTG_STATUS_VF_COUNT` | `OTG_V_BLANK`, `OTG_V_ACTIVE_DISP` status bits; current H/V position; frame counter. |
| `OTG_VERTICAL_INTERRUPT0/1/2_POSITION`, `_CONTROL` | line-position interrupts (`_INT_ENABLE`, `_CLEAR`, `_OUTPUT_POLARITY`). |
| `OTG_GLOBAL_SYNC_STATUS` | `VSTARTUP_INT_EN`, `VSTARTUP_EVENT_CLEAR`, `VUPDATE_NO_LOCK_INT_EN`, `VUPDATE_NO_LOCK_EVENT_CLEAR` and the matching status bits. |
| `OTG_STATIC_SCREEN_CONTROL` | `OTG_STATIC_SCREEN_EVENT_MASK` (events that end a static screen period; bit 8 must stay 0), `OTG_STATIC_SCREEN_FRAME_COUNT` (<= 0xFF). |
| `OTG_CLOCK_CONTROL` | `OTG_CLOCK_EN`, `OTG_CLOCK_GATE_DIS`, `OTG_CLOCK_ON` (read), `OTG_BUSY` (read, 1 while the OTG is still running after disable). |
| `OPTC_INPUT_CLOCK_CONTROL` | `OPTC_INPUT_CLK_EN`, `OPTC_INPUT_CLK_GATE_DIS`, `OPTC_INPUT_CLK_ON` (read). |
| `OPTC_DATA_SOURCE_SELECT` | `OPTC_NUM_OF_INPUT_SEGMENT` (0 = 1 OPP, 1 = 2, 3 = 4), `OPTC_SEG0_SRC_SEL`..`SEG3_SRC_SEL` (OPP instance per slice, 0xF = none). |
| `OPTC_MEMORY_CONFIG` | `OPTC_MEM_SEL` (ODM memory mask, see section 12.3). |
| `OPTC_DATA_FORMAT_CONTROL` | `OPTC_DATA_FORMAT` (0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0), `OPTC_DSC_MODE` (0 off, 1 4:4:4/simple 4:2:2, 2 native 4:2:x). |
| `OPTC_BYTES_PER_PIXEL` | `OPTC_DSC_BYTES_PER_PIXEL` (U3.28 fixed point, compressed bytes per pixel). |
| `OPTC_WIDTH_CONTROL` | `OPTC_DSC_SLICE_WIDTH`, `OPTC_SEGMENT_WIDTH` (pixels per ODM slice). |
| `OTG_H_TIMING_CNTL` | `OTG_H_TIMING_DIV_BY2` (DCN 1/2) or `OTG_H_TIMING_DIV_MODE` (0 none, 1 by 2, 3 by 4; DCN 3+). Set to by-2 when the OTG carries two pixels per clock (4:2:0 or 4:2:2 over HDMI/DP in two-pixel mode, ODM 2:1) and by-4 for ODM 3:1 and 4:1. |
| `OTG_GSL_CONTROL`, `OTG_GSL_WINDOW_X/Y`, `OTG_GSL_VSYNC_GAP` | global swap lock between OTGs (flip lock across displays). |
| `OTG_DRR_CONTROL` (DCN 3+) | `OTG_V_TOTAL_LAST_USED_BY_DRR`. |
| `OTG_DOUBLE_BUFFER_CONTROL` | `OTG_UPDATE_PENDING`, `OTG_RANGE_TIMING_DBUF_UPDATE_MODE` (2 = DRR registers latch at VUPDATE). |

**HUBP** (one per pipe): `DCHUBP_CNTL` (`HUBP_BLANK_EN`, `HUBP_TTU_DISABLE`, `HUBP_NO_OUTSTANDING_REQ` (read), `HUBP_DISABLE`,
`HUBP_UNDERFLOW_STATUS`/`_CLEAR`, `HUBP_VTG_SEL` = OTG instance, `HUBP_IN_BLANK` (read)), `HUBP_CLK_CNTL.HUBP_CLOCK_ENABLE`,
`DCSURF_SURFACE_CONFIG` (`SURFACE_PIXEL_FORMAT`, `ROTATION_ANGLE` 0..3 = 0/90/ 180/270, `H_MIRROR_EN`, `ALPHA_PLANE_EN`),
`DCSURF_ADDR_CONFIG` and `DCSURF_TILING_CONFIG` (tiling, section 9.3), `DCSURF_SURFACE_PITCH(_C)` (pitch - 1 in pixels, meta pitch - 1),
`DCSURF_PRIMARY_SURFACE_ADDRESS(_HIGH)(_C)`, `DCSURF_PRIMARY_META_SURFACE_ADDRESS(_HIGH)(_C)`, `DCSURF_SECONDARY_*` (stereo right eye),
`DCSURF_FLIP_CONTROL` (`SURFACE_FLIP_TYPE` 1 = immediate (horizontal retrace) 0 = at VSYNC, `SURFACE_FLIP_PENDING` (read),
`SURFACE_UPDATE_LOCK`, stereo selection), `DCSURF_SURFACE_CONTROL` (`PRIMARY_SURFACE_DCC_EN`, `PRIMARY_SURFACE_DCC_IND_64B_BLK` (DCN 1/2: 1
= independent 64-byte blocks) or `_IND_BLK` and `_IND_BLK_C` (DCN 3+: 0 unconstrained, 1 independent 64 B, 2 independent 128 B, 3
independent 64 B with no 128 B compressed lines), the same for `SECONDARY_*`, and `_TMZ` bits for protected surfaces),
`DCSURF_SURFACE_EARLIEST_INUSE(_HIGH)` (address of the surface the hardware is reading), `DCSURF_SURFACE_FLIP_INTERRUPT`
(`SURFACE_FLIP_INT_MASK`, `SURFACE_FLIP_CLEAR`), `HUBPRET_CONTROL` (`CROSSBAR_SRC_CB_B` = 2 and `CROSSBAR_SRC_CR_R` = 3 for ARGB channel
order; 3 and 2 for the ABGR orders (8888, 2101010, 2101010 XR bias, 16161616 and 16161616 float), `DET_BUF_PLANE1_BASE_ADDRESS`),
`HUBP_VMID_SETTINGS_0.VMID` (DCN 2+), the viewport registers `DCSURF_PRI_VIEWPORT_START/DIMENSION(_C)` and `DCSURF_SEC_VIEWPORT_*`, and the
DLG/TTU timing registers listed in section 11.

`SURFACE_PIXEL_FORMAT` values (the same on every DCN; the DPP's `CNVC_SURFACE_PIXEL_FORMAT` uses the same codes):
1 ARGB1555, 3 RGB565, 8 ARGB8888 and ABGR8888 (the crossbar gives the order), 9 RGBA8888, 10 ARGB2101010,
ABGR2101010 and the XR-bias variant, 12 AYCrCb8888, 24 16161616 float (both orders), 26 16161616 UNORM (both orders),
64 4:2:0 8-bit Y + CrCb (NV21), 65 4:2:0 8-bit Y + CbCr (NV12), 66 4:2:0 10-bit Y + CrCb, 67 4:2:0 10-bit Y + CbCr
(P010), 112 RGB111110 fixed, 113 BGR101111 fixed, 114 ACrYCb2101010, 116 RGBE shared exponent (`ALPHA_PLANE_EN` = 1
for RGBE with a separate alpha plane), 118 RGB111110 float, 119 BGR101111 float.

**HUBP cursor** (`CURSOR0_*`): `CURSOR0_CONTROL` (`CURSOR_ENABLE`, `CURSOR_MODE` 0 monochrome, 1 colour 1-bit AND, 2 pre-multiplied alpha, 3
un-pre-multiplied alpha, 4 FP64 pre-multiplied, 5 FP64 un-pre-multiplied; `CURSOR_PITCH` 0/1/2 = 64/128/256 pixels; `CURSOR_LINES_PER_CHUNK`
(0 = 1 line (DCN 2+), 1 = 2, 2 = 4, 3 = 8, 4 = 16): 16 lines for a monochrome cursor or one up to 32 pixels wide, 8 up to 64, 4 up to 128,
otherwise 2; `CURSOR_2X_MAGNIFY` ...), `CURSOR0_SURFACE_ADDRESS(_HIGH)`, `CURSOR0_SIZE` (width, height), `CURSOR0_POSITION`,
`CURSOR0_HOT_SPOT`, `CURSOR0_DST_OFFSET.CURSOR_DST_X_OFFSET`, `CURSOR_SETTINGS` (`CURSOR0_DST_Y_OFFSET` = 0, `CURSOR0_CHUNK_HDL_ADJUST` = 3:
shifts the request deadline of the cursor chunks earlier; the sources give only the value, not its unit, so program 3 as the reference
driver does). The DPP has its own copy of the enable and colour/mode registers (`CURSOR0_CONTROL` in `dpp_cnvc_cur`, `CURSOR0_COLOR0/1`,
`CUR0_MATRIX_*` on DCN 3+).

**DPP**: `DPP_CONTROL.DPP_CLOCK_ENABLE`; `FORMAT_CONTROL` (`CNVC_BYPASS`, `FORMAT_EXPANSION_MODE` (0 = dynamic,
1 = zero-fill), `OUTPUT_FP`, `ALPHA_EN`, `FORMAT_CNV16`, `CNVC_BYPASS_MSB_ALIGN`); `CNVC_SURFACE_PIXEL_FORMAT`
(same codes as HUBP); `CM_ICSC_CONTROL.CM_ICSC_MODE` (0 bypass, 1 coefficient set A, 2 set B), `CM_ICSC_C11_C12`..
`CM_ICSC_C33_C34` (S2.13 matrix, two coefficients per register, C11 in the low half); `CM_DGAM_CONTROL.CM_DGAM_LUT_MODE`
(0 bypass, 1 sRGB, 2 xvYCC, 3 RAM A, 4 RAM B); `CM_GAMUT_REMAP_CONTROL` and `CM_GAMUT_REMAP_C11_C12`..; scaler
`DSCL_*`, `SCL_*`, `LB_*` (section 11.3).

**MPC**: per MPCC `MPCC_TOP_SEL` (DPP instance feeding this MPCC, 0xF = none), `MPCC_BOT_SEL` (next MPCC down the
tree, 0xF = none), `MPCC_OPP_ID` (OPP this tree outputs to, 0xF = none), `MPCC_UPDATE_LOCK_SEL` (OTG whose lock
applies, 0xF = none), `MPCC_CONTROL` (`MPCC_MODE`: 0 bypass, 1 top layer pass-through, 2 top layer only, 3 top/bottom
blend; `MPCC_ALPHA_BLND_MODE`: 0 per-pixel alpha, 1 per-pixel alpha times global gain, 2 global alpha only;
`MPCC_ALPHA_MULTIPLIED_MODE` (1 = pre-multiplied), `MPCC_BLND_ACTIVE_OVERLAP_ONLY`, `MPCC_GLOBAL_ALPHA[23:16]`,
`MPCC_GLOBAL_GAIN[31:24]`, `MPCC_BG_BPC` (DCN 2+), `MPCC_BOT_GAIN_MODE`), `MPCC_TOP_GAIN`,
`MPCC_BOT_GAIN_INSIDE/OUTSIDE`, `MPCC_BG_R_CR/G_Y/B_CB` (12-bit background colour of the bottom-most MPCC),
`MPCC_SM_CONTROL` (stereo mixing), `MPCC_STATUS.MPCC_IDLE`; per OPP `MUX.MPC_OUT_MUX` (top MPCC of the tree, 0xF =
none), `CUR{n}_..`/`MPC_OUT_RATE_CONTROL`, `DENORM_CONTROL` (`MPC_OUT_DENORM_MODE` 1 = 6, 2 = 8, 3 = 9, 4 = 10, 5 = 11,
6 = 12 bits; clamp limits), `CSC_MODE.MPC_OCSC_MODE` and `CSC_C11_C12_A` .. (output CSC), MPC output gamma (DCN 2+:
`MPCC_OGAM_*`, per MPCC on DCN 3).

**OPP**: `OPP_PIPE_CONTROL.OPP_PIPE_CLOCK_EN`; `FMT_BIT_DEPTH_CONTROL` (`FMT_TRUNCATE_EN`, `FMT_TRUNCATE_DEPTH`
0 = 6 bit, 1 = 8, 2 = 10, `FMT_TRUNCATE_MODE` 1 = round, `FMT_SPATIAL_DITHER_EN`, `_MODE`, `_DEPTH` (0 = 6, 1 = 8, 2 =
10 bit), `FMT_FRAME_RANDOM_ENABLE`, `FMT_RGB_RANDOM_ENABLE`, `FMT_HIGHPASS_RANDOM_ENABLE`, `FMT_TEMPORAL_DITHER_EN`
...), `FMT_CONTROL` (`FMT_PIXEL_ENCODING` 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0; `FMT_SUBSAMPLING_MODE` (2 = 3-tap, 0 =
1-tap); `FMT_CBCR_BIT_REDUCTION_BYPASS` (1 for 4:2:0); `FMT_SPATIAL_DITHER_FRAME_COUNTER_MAX`,
`_BIT_SWAP`; `FMT_STEREOSYNC_OVERRIDE`), `FMT_DITHER_RAND_R/G/B_SEED`, `FMT_CLAMP_CNTL` (`FMT_CLAMP_DATA_EN`,
`FMT_CLAMP_COLOR_FORMAT` 0 full, 1 limited 8 bit, 2 limited 10 bit, 3 limited 12 bit, 7 programmable with
`FMT_CLAMP_COMPONENT_R/G/B`), `FMT_DYNAMIC_EXP_CNTL` (`FMT_DYNAMIC_EXP_EN`, `FMT_DYNAMIC_EXP_MODE` 0 = 10 to 12
bit, 1 = 8 to 12 bit), `FMT_MAP420_MEMORY_CONTROL.FMT_MAP420MEM_PWR_FORCE` (0 = powered for 4:2:0), `OPPBUF_CONTROL`
(`OPPBUF_ACTIVE_WIDTH`, `OPPBUF_PIXEL_REPETITION`), `OPPBUF_3D_PARAMETERS_0/1`, `DPG_CONTROL` and friends (section 12.5),
`OPP_PIPE_CRC_CONTROL` and `OPP_PIPE_CRC_RESULT*` (output CRC for testing).

**DCCG**, **DIO**, **HPO**, **DSC**, **DMCUB**, **HUBBUB**: in the sections that use them.

### 5.3 DCE registers

DCE blocks use the radeon-era names (`GRPH_*`, `CRTC_*`, `LB_*`, `SCL_*`, `FMT_*`, `DIG_*`, `DP_*`, `AFMT_*`,
`HDMI_*`, `DC_HPD*`, `DP_AUX*`, `DMCU_*`) with one register set per instance at a fixed stride; the offsets are in
[DisplayCore.RegistersDce.md](DisplayCore.RegistersDce.md). The programming model is the one documented for radeon
in [RadeonKmsCore.md](RadeonKmsCore.md), [SouthernSeaIslands.md](SouthernSeaIslands.md) and
[VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md); this document adds the DC specifics (sections 7.1, 12).

## 6. Access patterns

- **Double buffering.** Almost every pipe register (OTG timing, HUBP surface and DLG, DPP, MPC, OPP, DSC) is double buffered and latches at
  the OTG's VUPDATE (a line in the vertical blank set by `OTG_VUPDATE_PARAM`). To change several registers atomically, take the OTG lock:
  write `OTG_GLOBAL_CONTROL0.OTG_MASTER_UPDATE_LOCK_SEL` = this OTG, set `OTG_MASTER_UPDATE_LOCK.OTG_MASTER_UPDATE_LOCK` = 1, poll
  `UPDATE_LOCK_STATUS` = 1 (every 1 µs, up to 10 tries; the reference driver carries on if it does not appear), write, then clear the lock;
  the new values take effect at the next VUPDATE. Several OTGs can follow one lock (`MASTER_UPDATE_LOCK_SEL`), used for synchronised
  multi-display updates. DCN 2+ can defer the unlock to a chosen line (`MASTER_UPDATE_LOCK_DB_EN` with `MASTER_UPDATE_LOCK_DB_X/Y`).
- **Surface address writes.** Write the `_HIGH` register first, then the low register: the low write arms the
  update (DCE `GRPH_PRIMARY_SURFACE_ADDRESS` takes address bits 31:8; DCN `PRIMARY_SURFACE_ADDRESS` takes bits 31:0
  of a 256-byte aligned address and `_HIGH` bits 47:32). A flip is pending until the hardware latches it:
  `SURFACE_FLIP_PENDING` (DCN), `GRPH_SURFACE_UPDATE_PENDING` (DCE). An immediate flip (`SURFACE_FLIP_TYPE` = 1,
  `GRPH_SURFACE_UPDATE_H_RETRACE_EN` = 1 on DCE) takes effect at the next horizontal retrace instead of VSYNC.
  On DCE bracket the address writes with `GRPH_UPDATE.GRPH_UPDATE_LOCK` = 1 then 0.
- **Polling.** Status waits in this document give the interval and limit the reference driver uses (for example
  `OTG_BUSY` = 0: every 1 µs up to 100 000 µs). Treat a timeout as a hardware failure for that pipe.
- **Lookup-table RAM writes.** Colour LUT and scaler coefficient RAMs are written through an index register with
  auto-increment and a data register; before writing, power the RAM on (`*_MEM_PWR_FORCE` = 0, wait for
  `*_MEM_PWR_STATE` = 0) and select the bank that is not in use (section 11.4).
- **Instances that may be harvested.** `CC_DC_PIPE_DIS` (DMU) has one bit per pipe fused off on this part; skip those
  pipes. Its `DC_DMCUB_ENABLE` bit says whether DMCUB is present.
- **Indirect registers.** Azalia endpoint registers are reached with `AZALIA_F0_CODEC_ENDPOINT_INDEX` (index) and
  `AZALIA_F0_CODEC_ENDPOINT_DATA` (data) of the endpoint instance.
- **Who owns a register.** When DMCUB firmware is running (DCN 2.1+) it may program OTG, DIG, PHY and panel registers
  itself (PSR, Replay, ABM, IPS, FAMS, cursor offload). Changes that touch the same pipe must take the DMCUB hardware
  lock first (section 10.4).

## 7. Initialization

### 7.1 DCE (6.0 to 12.1)

DCE parts are brought up mostly through VBIOS command tables (see [AtomBios.md](AtomBios.md) for their calling
convention). Order:

1. Read the firmware information table of the VBIOS: crystal (reference) clock, default DISPCLK, DP reference clock,
   the PLL limits (input and VCO range), spread-spectrum tables, the display object table (connectors, encoders, HPD
   and DDC lines, transmitters). Without this table nothing can be programmed.
2. For every pipe *n*: reset the scaler state, then call `EnableDispPowerGating` with action INIT for controller 1
   (only once, for pipe 0) and action DISABLE for controller *n* + 1. The command table leaves
   `CRTC_MASTER_UPDATE_MODE` at 2; write 0 to `CRTC_MASTER_UPDATE_MODE` of that CRTC afterwards. When the action is not
   ENABLE, initialise the pre-fetch unit (DCE 11.x): `UNP_DVMM_PTE_CONTROL` with `DVMM_USE_SINGLE_PTE` = 0,
   `DVMM_PTE_BUFFER_MODE0` = 1, `DVMM_PTE_BUFFER_MODE1` = 1; and in `DVMM_PTE_REQ`, unless both
   `HFLIP_PTEREQ_PER_CHUNK_INT` and `HFLIP_PTEREQ_PER_CHUNK_MULTIPLIER` already read 4, write `MAX_PTEREQ_TO_ISSUE` =
   255 and both of those fields = 4.
3. Power up memories: disable SRAM shut-down and enable the underlay clock (DCE 11.0).
4. Initialise every link encoder (DIG back end and transmitter: VBIOS `UNIPHYTransmitterControl`/
   `DIG1TransmitterControl` action INIT, section 12.8).
5. For every CRTC: disable VGA (`D<n>VGA_CONTROL`: `D1VGA_MODE_ENABLE`, `D1VGA_TIMING_SELECT`,
   `D1VGA_SYNC_POLARITY_SELECT`, `D1VGA_OVERSCAN_COLOR_EN` = 0), blank it (write `CRTC_DOUBLE_BUFFER_CONTROL` with
   `CRTC_BLANK_DATA_DOUBLE_BUFFER_EN` = 1, then `CRTC_BLANK_CONTROL` with `CRTC_BLANK_DATA_EN` = 1) and wait until
   `CRTC_BLANK_CONTROL.CRTC_CURRENT_BLANK_STATE` = 1 (only meaningful when the CRTC is running).
6. Initialise every audio endpoint (section 12.11).
7. Initialise panel control and backlight of each eDP/LVDS link (section 12.10), then ABM (section 12.10.3).
8. If a DMCU is present, check it (section 8.3).
9. Program display clocks (`SetDCEClock`/`SetDisplayEngineClock` through the VBIOS) and watermarks per mode set.

### 7.2 DCN (1.0 to 4.x)

The ordered bring-up. Steps marked (VBIOS) use command tables; on DCN 2.1 and later DMUB must be running before step
5 when the chip has it (section 8.1).

1. **Clocks.** Read the current DISPCLK/DPPCLK from the clock manager (section 15.1): on APUs through the SMU mailbox
   (`GetDprefclk`, `GetFclk`...), on dGPUs from DENTIST and the SMU tables. DCN 2.0 and 2.1 program the DCCG timer
   dividers (section 15.2: `MICROSECOND_TIME_BASE_DIV`, `MILLISECOND_TIME_BASE_DIV`, `DISPCLK_FREQ_CHANGE_CNTL`,
   `REFCLK_CNTL` = 0); DCN 3.1 and later initialise the DCCG (symclk32 sources to refclk, DPSTREAMCLK off).
2. **VGA.** If the VBIOS is not in accelerated mode (the VBIOS scratch flag; see [AtomBios.md](AtomBios.md)), and any
   `D<n>VGA_CONTROL.D<n>VGA_MODE_ENABLE` (n = 1..4) is set: write 0 to `D1VGA_CONTROL`..`D4VGA_CONTROL`, then set
   `VGA_TEST_CONTROL.VGA_TEST_ENABLE` = 1 and `VGA_TEST_CONTROL.VGA_TEST_RENDER_START` = 1 (this lets the VGA engine
   finish and release the memory interface).
3. **Golden init (VBIOS).** Unless DMUB reports that it already did an optimised init: call `EnableDispPowerGating`
   with action INIT for controller 1, then action DISABLE for every pipe (controller 1 + *n*). On DCN 2.1 at S0i3
   resume, first check the S0i3 workaround (section 16). If self-refresh was disabled before this step, keep it
   disabled (the command table may enable it: re-write `DCHUBBUB_ARB_DRAM_STATE_CNTL`, section 15.4).
4. **Reference clocks.** The DCCG reference is the crystal frequency from the VBIOS firmware information table
   (`REFCLK_CNTL.REFCLK_CLOCK_EN` must read 0: other sources were never validated). The DCHUB reference is the DCCG
   reference divided by 2 when `DCHUBBUB_GLOBAL_TIMER_CNTL.DCHUBBUB_GLOBAL_TIMER_REFDIV` = 2, else equal to it; the
   global timer (`DCHUBBUB_GLOBAL_TIMER_ENABLE`) must already be enabled and the result must be 20 to 50 MHz.
   Watermark and DLG values are in units of this DCHUB reference clock.
5. **Link encoders.** Initialise each DIG (VBIOS transmitter INIT, section 12.8). Note which DIGs are already enabled
   (`DIG_BE_EN_CNTL.DIG_ENABLE`), and whether FEC is active, so a display lit by the firmware can be kept.
6. **Blank DP displays.** For each DP/eDP link with an enabled stream: blank the stream encoder (section 12.9.2).
7. **Allow power gating.** Clear `DOMAIN<n>_POWER_FORCEON` in every `DOMAIN<n>_PG_CONFIG` (n = 0..7 on DCN 1.0; plus
   8..11 where present and 16..21 on DCN 2.x and 3.0). On DCN 2.x, set `DC_IP_REQUEST_CNTL.IP_REQUEST_EN` = 1 around
   the writes if it was 0, and restore it after.
8. **Pipes** (unless keeping the firmware's display, "seamless boot"):
   1. For each OTG whose `OTG_CONTROL.OTG_MASTER_EN` = 1: on DCN 1.0, lock it (section 6) and blank it
      (`OTG_BLANK_CONTROL.OTG_BLANK_DATA_EN` = 1, `OTG_BLANK_DE_MODE` = 0, and `OTG_DOUBLE_BUFFER_CONTROL.
      OTG_BLANK_DATA_DOUBLE_BUFFER_EN` = 0), then wait for `OTG_BLANK_CONTROL.OTG_CURRENT_BLANK_STATE` = 1. On DCN 2.0
      and later, read the OTG's OPP sources (`OPTC_DATA_SOURCE_SELECT`) and active size, program each source OPP's DPG to
      a solid black (section 12.5: `DPG_COLOUR*` = black, `DPG_EN` = 1, `DPG_MODE` = 4), wait until `DPG_STATUS.
      DPG_DOUBLE_BUFFER_PENDING` = 0 (every 100 µs, up to 1000 times), then lock the OTG.
   2. DCN 3.1 and later: set the DET size of every pipe to 0 (section 9.4).
   3. Initialise every MPCC: `MPCC_TOP_SEL`, `MPCC_BOT_SEL`, `MPCC_OPP_ID`, `MPCC_UPDATE_LOCK_SEL` = 0xF, and every
      `MUX[opp].MPC_OUT_MUX` = 0xF.
   4. For each pipe: disconnect its MPCC from any tree (section 12.3), blank its HUBP (DCN 1.0: `DCHUBP_CNTL.HUBP_BLANK_EN` = 1
      and `HUBP_TTU_DISABLE` = 1, then, if the register reads non-zero (a gated HUBP reads 0), wait
      `HUBP_NO_OUTSTANDING_REQ` = 1 every 1 µs up to 200 times; DCN 2.0 and later: if `DCHUBP_CNTL` reads non-zero,
      first wait `HUBP_NO_OUTSTANDING_REQ` = 1 every 1 µs up to 100000 times, then write `HUBP_BLANK_EN` = 1 with
      `HUBP_TTU_DISABLE` = 0), unlock its OTG, wait for the MPCC to become idle (`MPCC_STATUS.MPCC_IDLE` = 1), turn off
      `HUBP_CLK_CNTL.HUBP_CLOCK_ENABLE` and `DPP_CONTROL.DPP_CLOCK_ENABLE`, turn off the OPP pipe clock if no plane uses
      that OPP (`OPP_PIPE_CONTROL.OPP_PIPE_CLOCK_EN` = 0), and power-gate the pipe (section 15.3).
   5. For each OTG that is running: if ODM is not enabled, clear the ODM routing; then `OTG_DOUBLE_BUFFER_CONTROL.
      OTG_BLANK_DATA_DOUBLE_BUFFER_EN` = 1 (DCN 1/2), `OTG_RANGE_TIMING_DBUF_UPDATE_MODE` = 2 (DCN 1/2) or
      `OTG_DRR_TIMING_DBUF_UPDATE_MODE` = 2 (DCN 3+), and `OPTC_INPUT_GLOBAL_CONTROL.OPTC_UNDERFLOW_CLEAR` = 1.
   6. Power-gate every DSC that is not feeding a running OTG (one that has `DSC_TOP_CONTROL.DSC_CLOCK_EN` and
      `DSCRM_DSC_FORWARD_CONFIG.DSCRM_DSC_FORWARD_EN` set and whose OPP source is the OTG's input is left on).
   7. Allow self-refresh (`DCHUBBUB_ARB_DRAM_STATE_CNTL`, section 15.4) unless stutter is disabled.
9. **Audio**: initialise each endpoint (section 12.11).
10. **Panel and backlight**: per eDP link (section 12.10); ABM init when a DMCU or DMUB is present.
11. **DMCU** (DCN 1.0, Navi 12): if it is not loaded by the PSP automatically, check it and send `MCP_INIT_DMCU`
    (section 8.3).
12. **DIO memories**: power them down when unused (`DIO_MEM_PWR_CTRL`, DCN 3.0+ where present).
13. **Clock gating**: write 0 to `DCCG_GATE_DISABLE_CNTL` and `DCCG_GATE_DISABLE_CNTL2` (and higher numbered ones
    where present), and clear `DCFCLK_CNTL.DCFCLK_GATE_DIS`.
14. **Watermark ranges** (dGPU and APU): send the clock-to-watermark-set table to the SMU (section 15.1).
15. **Interrupts**: enable the HPD interrupts (section 14) and, on DMUB parts, the outbox interrupt.

Later generations add, in the same slot: DCN 3.0+ programs `DCHUBBUB_ARB_SAT_LEVEL` and the compressed buffer
(section 9.4); DCN 3.2+ initialise MALL/SubVP state and send `DMUB_CMD__FW_ASSISTED_MCLK_SWITCH` configuration; DCN
3.5+ hand idle power states to DMUB (section 15.5).

### 7.3 Lighting a display (one stream, DCN)

Per stream, after the mode, pipes, clocks and watermarks are chosen (section 11.6):

1. Raise clocks to the new requirement (section 15.1): first raise DISPCLK/DPPCLK/DCFCLK, keep the lowering for after
   the update.
2. Program the pipe's pixel rate divider (DCN 3.2+ `OTG_PIXEL_RATE_DIV`, section 15.2).
3. If ODM is used, route 2, 3 or 4 OPPs into the OTG (section 12.2.4).
4. Enable the OPTC and OTG clocks: `OPTC_INPUT_CLOCK_CONTROL` {`OPTC_INPUT_CLK_EN` = 1, `OPTC_INPUT_CLK_GATE_DIS` = 1},
   wait `OPTC_INPUT_CLK_ON` = 1 (1 µs × 1000); `OTG_CLOCK_CONTROL` {`OTG_CLOCK_EN` = 1, `OTG_CLOCK_GATE_DIS` = 1}, wait
   `OTG_CLOCK_ON` = 1 (1 µs × 1000).
5. Program the pixel clock (section 12.7): DP DTO for DP, the PHY PLL through the VBIOS `SetPixelClock` for HDMI
   TMDS and DVI on every version, the DTBCLK DTO for 128b/132b DP and HDMI FRL.
6. Program the OTG timing (section 12.2.1), global sync (VSTARTUP/VUPDATE/VREADY), and the VTG parameters.
7. DCN 2.0.1 and DCN 3+: MPC output rate control: DCN 2.0.1 writes `MUX[opp]` {`MPC_OUT_RATE_CONTROL_DISABLE` = 0,
   `MPC_OUT_RATE_CONTROL` = 1 if two pixels per clock (interlaced, 4:2:0, ODM), `MPC_OUT_FLOW_CONTROL_MODE` = 0,
   `MPC_OUT_FLOW_CONTROL_COUNT0` = 0x80, `MPC_OUT_FLOW_CONTROL_COUNT1` = horizontal blank (h_total - active - borders),
   halved for two pixels per clock or ODM, halved again for 4:1 ODM}. DCN 3.0 and later always write
   `MPC_OUT_RATE_CONTROL_DISABLE` = 1, `MPC_OUT_RATE_CONTROL` = 0.
8. For each OPP: `OPP_PIPE_CONTROL.OPP_PIPE_CLOCK_EN` = 1 and `FMT_422_CONTROL.FMT_LEFT_EDGE_EXTRA_PIXEL_COUNT` = 1
   for a 4:2:2 or 4:2:0 output on any OPP but the first of an ODM group (0 otherwise).
9. Blank the output with the DPG (solid black, section 12.5) on every OPP of the stream.
10. Enable the OTG (section 12.2.2), then wait one frame (v_total × h_total / pixel clock).
11. Program DRR (section 12.2.3) and the static-screen event mask (0x80 when DRR is active, plus other events).
12. Enable the link (section 12.8, 12.12), program the stream encoder (12.9), and DSC if used (12.6).
13. Connect the planes: HUBP, DPP, MPC (sections 12.3, 12.4), unlock.
14. Unblank: DPG to video mode (all DPG registers 0) and the stream encoder unblank (section 12.9.2).
15. Lower clocks that are no longer needed (after the frame has latched).

## 8. Firmware

### 8.1 DMCUB (DMUB): DCN 2.1 and later

| Display IP | File |
|---|---|
| DCN 2.1 Renoir / Green Sardine | `amdgpu/renoir_dmcub.bin`, `amdgpu/green_sardine_dmcub.bin` |
| DCN 3.0 Sienna Cichlid / Navy Flounder | `amdgpu/sienna_cichlid_dmcub.bin`, `amdgpu/navy_flounder_dmcub.bin` |
| DCN 3.0.1 Van Gogh | `amdgpu/vangogh_dmcub.bin` |
| DCN 3.0.2 Dimgrey Cavefish | `amdgpu/dimgrey_cavefish_dmcub.bin` |
| DCN 3.0.3 Beige Goby | `amdgpu/beige_goby_dmcub.bin` |
| DCN 3.1.2 / 3.1.3 Yellow Carp | `amdgpu/yellow_carp_dmcub.bin` |
| DCN 3.1.4 / 3.1.5 / 3.1.6 | `amdgpu/dcn_3_1_4_dmcub.bin`, `amdgpu/dcn_3_1_5_dmcub.bin`, `amdgpu/dcn_3_1_6_dmcub.bin` |
| DCN 3.2 / 3.2.1 | `amdgpu/dcn_3_2_0_dmcub.bin`, `amdgpu/dcn_3_2_1_dmcub.bin` |
| DCN 3.5 / 3.5.1 / 3.6 | `amdgpu/dcn_3_5_dmcub.bin`, `amdgpu/dcn_3_5_1_dmcub.bin`, `amdgpu/dcn_3_6_dmcub.bin` |
| DCN 4.0.1 | `amdgpu/dcn_4_0_1_dmcub.bin` |
| DCN 4.2 / 4.2.1 | `amdgpu/dcn_4_2_dmcub.bin`, `amdgpu/dcn_4_2_1_dmcub.bin` |
| DCN 6.0 | `amdgpu/dcn_6_0_0_dmcub.bin` |

Older parts use the DMCU instead: `amdgpu/raven_dmcu.bin` (DCN 1.0) and `amdgpu/navi12_dmcu.bin` (Navi 12), both
loaded by the PSP (section 8.3). DCE 11/12 DMCU firmware comes with the VBIOS.

DCN 3.1.2/3.1.3 revision B0 (`external_rev_id` = Yellow Carp B0) is a separate DMUB variant ("DCN31B"): it sets boot
option `sel_mux_phy_c_d_phy_f_g` = 1.

**Container.** The file starts with the common amdgpu firmware header (see [FirmwarePspSmu.md](FirmwarePspSmu.md)): `ucode_version` (the
DMUB firmware version: major in [31:24], minor in [23:16], revision in [15:8]; the driver compares the whole word against values built that
way, so 4.0.59 is 0x04003B00; the low byte is not named in the sources), and `ucode_array_offset_bytes`, followed by the DMCUB v1.0
extension: `inst_const_bytes` (u32) and `bss_data_bytes` (u32). At `ucode_array_offset_bytes` the image holds:

| Offset from `ucode_array_offset_bytes` | Size | Content |
|---|---|---|
| 0 | 256 | PSP header (signed-image header used by the PSP) |
| 256 | `inst_const_bytes` - 256 - footer | instruction and constant data ("inst_const") |
| ... | footer (256 bytes, or 512) | PSP footer (signature) |
| `inst_const_bytes` | `bss_data_bytes` | initialised data ("bss_data"), may be 0 bytes |

**Metadata.** A 64-byte `union dmub_fw_meta` (layout in [DisplayCore.DmubInterface.md](DisplayCore.DmubInterface.md))
with `magic_value` = 0x444D5542 ("DMUB" read as a big-endian word) gives the firmware's region size, trace buffer
size, version, shared-state size and feature bits. Find it:

1. If `bss_data_bytes` > 0 (older layout), the metadata ends 0x24 bytes before the end of the bss_data blob: it
   occupies bytes [size - 0x24 - 64, size - 0x24).
2. Otherwise it sits at the end of inst_const (after removing the 256-byte PSP header and the PSP footer), at an end
   offset of 0 to 15 bytes from the end (aligned to 16): try each offset 0..15 until the magic matches.

The footer size is not recorded in the file: try a footer of 256 bytes, then 512, then 1932 (0x78C), and keep the
first for which the metadata is found (with a bss_data blob, the first, 256, always wins). If none matches, assume
256. The inst_const window size is then `inst_const_bytes` - 256 - footer.

If no metadata is found use the defaults: firmware state region 64 KiB, trace buffer 64 KiB, shared state the size of
the header's shared-state structure.

**Memory regions.** Allocate one buffer (VRAM, kernel-owned; the Linux driver allows it to fall back to GTT) and place
these windows in it, each window aligned to 256 bytes and its size rounded up to 64 bytes, in this order; the whole
buffer size is rounded to 4 KiB:

| Window | Size | DMCUB address (base) |
|---|---|---|
| 0 inst_const | inst_const size (without the 256-byte PSP header and the footer) | CW0 = 0x60000000 |
| 1 stack | 128 KiB stack + 512 KiB context = 640 KiB | CW1 = 0x61000000 |
| 2 bss_data | `bss_data_bytes` | CW2 = right after CW0 (0x60000000 + inst size) |
| 3 VBIOS | the VBIOS image size | CW3 = 0x63000000 |
| 4 mailbox | 2 × 8 KiB: inbox1 ring then outbox1 ring | CW4 = 0x64000000 |
| 5 trace buffer | metadata `trace_buffer_size` (default 64 KiB) | CW5 = 0x65000000; also REGION5 at 0xA0000000 |
| 6 firmware state | metadata `fw_region_size` (default 64 KiB) | CW6 = 0x66000000 |
| 7 scratch memory | 1 KiB | not mapped into DMCUB |
| IB memory | size of the FAMS2 v2 configuration structure | not mapped |
| shared state | max(header shared-state size, metadata `shared_state_size`) | REGION6 (DCN 3.5+) |
| LSDMA buffer | 64 KiB | |
| cursor offload | size of the cursor offload v1 structure | |

Before starting the firmware, copy inst_const (when the driver loads it, not the PSP), bss_data and the whole VBIOS
image into their windows, and zero the mailbox, trace buffer, firmware-state and shared-state windows.

**Load and start (DCN 3.1; other versions differ in register names only, see `dmub_dcn*.c` in Sources):**

1. Check support: `CC_DC_PIPE_DIS.DC_DMCUB_ENABLE` must be 1.
2. Reset (if `DMCUB_CNTL2.DMCUB_SOFT_RESET` = 0, the firmware may be running: send GPINT `STOP_FW` (command 2, param
   0, section 10.3), wait up to 100 ms for the acknowledgement, then for `DMCUB_SCRATCH7` = 0xDEADDEAD (the stop
   response), then for `DMCUB_CNTL.DMCUB_PWAIT_MODE_STATUS` bit 0 = 1, each polled every 1 µs). If
   `DMCUB_CNTL.DMCUB_ENABLE` = 1: set `DMCUB_CNTL2.DMCUB_SOFT_RESET` = 1, `MMHUBBUB_SOFT_RESET.DMUIF_SOFT_RESET` = 1,
   `DMCUB_CNTL.DMCUB_ENABLE` = 0. Then write 0 to `DMCUB_INBOX1_RPTR`, `DMCUB_INBOX1_WPTR`, `DMCUB_OUTBOX1_RPTR`,
   `DMCUB_OUTBOX1_WPTR`, `DMCUB_OUTBOX0_RPTR`, `DMCUB_OUTBOX0_WPTR`, `DMCUB_SCRATCH0`, and 0 to `DMCUB_GPINT_DATAIN1`.
3. Backdoor load (when the PSP did not load the firmware): set `DMCUB_SEC_CNTL.DMCUB_SEC_RESET` = 1; program window 0
   and 1 (below); then `DMCUB_SEC_CNTL` {`DMCUB_SEC_RESET` = 0, `DMCUB_MEM_UNIT_ID` = 0x20}.
   A window *k* is programmed as: `DMCUB_REGION3_CW<k>_OFFSET` = low 32 bits of the window's memory address,
   `DMCUB_REGION3_CW<k>_OFFSET_HIGH` = high bits, `DMCUB_REGION3_CW<k>_BASE_ADDRESS` = DMCUB base, `DMCUB_REGION3_
   CW<k>_TOP_ADDRESS` {`_TOP_ADDRESS` = base + size - 1, `_ENABLE` = 1}. For CW0 and CW1 the memory address is
   translated from the GPU (MC) address to a framebuffer offset: address - FB base + FB offset (FB base from
   `DCN_VM_FB_LOCATION_BASE.FB_BASE`/the GMC, FB offset from `DCN_VM_FB_OFFSET`/the VM manager).
4. Program windows CW3, CW4, CW5, CW6 the same way with their GPU addresses (the top of CW3..CW6 is base + size,
   without the -1). Program REGION5: `DMCUB_REGION5_OFFSET`/`_OFFSET_HIGH` = trace-buffer address,
   `DMCUB_REGION5_TOP_ADDRESS` {top = size - 1, `DMCUB_REGION5_ENABLE` = 1}. DCN 3.5 and later also program REGION6
   for the shared state the same way: `DMCUB_REGION6_OFFSET`/`_OFFSET_HIGH` = shared-state address,
   `DMCUB_REGION6_TOP_ADDRESS` {top = size - 1, `DMCUB_REGION6_ENABLE` = 1}. REGION5 and REGION6 have no base-address
   register: `_OFFSET` [31:8] (so the buffer is 256-byte aligned) and `_OFFSET_HIGH` [15:0] give the memory address and
   `_TOP_ADDRESS` [28:0] the size - 1, so the address at which the firmware sees the region does not enter any write.
   The driver keeps the constants 0xA0000000 (REGION5) and 0xC0000000 (REGION6) only for its own bookkeeping; the
   firmware's view of REGION6 is not needed to program it.
5. Mailboxes: `DMCUB_INBOX1_BASE_ADDRESS` = 0x64000000, `DMCUB_INBOX1_SIZE` = 8192; `DMCUB_OUTBOX1_BASE_ADDRESS` =
   0x64002000, `DMCUB_OUTBOX1_SIZE` = 8192; `DMCUB_OUTBOX0_BASE_ADDRESS` = 0xA0000010 (REGION5 + 16),
   `DMCUB_OUTBOX0_SIZE` = trace size - 16.
6. Boot options: write `DMCUB_SCRATCH14` with the `dmub_fw_boot_options` bits (layout in the companion): z10
   disable, DPIA supported/enabled, USB4 CM version, power optimisation, lower HBR3 PHY SSC (DCN 3.5/3.6/4.2), HBR3
   PLL VCO override, PHY mux selection (DCN31B), DPIA bandwidth allocation, skip PHY init panel sequence.
7. Release: `MMHUBBUB_SOFT_RESET.DMUIF_SOFT_RESET` = 0; `DMCUB_SCRATCH15` = PSP version & 0x001100FF;
   `DMCUB_CNTL` {`DMCUB_ENABLE` = 1, `DMCUB_TRACEPORT_EN` = 1}; `DMCUB_CNTL2.DMCUB_SOFT_RESET` = 0.
8. Wait for the firmware (every 100 µs, up to 100 ms): `DMCUB_SCRATCH0` (`dmub_fw_boot_status`) bits `dal_fw` and
   `mailbox_rdy` set (and, on DCN 3.5+, the hardware powered up). Bit `detection_required` asks the driver to re-detect
   displays.

On PSP-loaded systems (the normal case on every dGPU and most APUs), the PSP copies and authenticates inst_const
itself (ucode ID DMCUB, size = `inst_const_bytes` rounded up to a page, see [FirmwarePspSmu.md](FirmwarePspSmu.md));
the driver still places bss_data, the VBIOS, the mailbox and the other windows and performs steps 2 and 4 to 8.

**Bounding box (DCN 4.0.1, 4.2, 4.2.1, 6.0).** The display bandwidth parameters ("SoC bounding box") come from the
firmware. Allocate a GTT buffer the size of the bounding-box structure, then send four GPINTs
`SET_BB_ADDR_WORD0` (command 100), `WORD1` (99), `WORD2` (98) and `WORD3` (97), carrying bits 15:0, 31:16, 47:32
and 63:48 of the buffer's GPU address, each acknowledged within 30 ms, then GPINT `BB_COPY` (command 96) with param 1, acknowledged within
200 ms; the firmware has then written the bounding box into the buffer. These
GPINTs are written directly to `DMCUB_GPINT_DATAIN1` at dword 0x34C0 + 0x01F8 (byte 0xDAE0), before the DMUB service
is initialised.

**Firmware-version quirks.** On DCN 3.1.2/3.1.3 with DMUB firmware 4.0.0 to 4.0.58, and DCN 3.1.4 with 4.0.0 to
8.0.15, the driver enables extra sanity checks (p-state change verification). PSR selective update needs DMUB
firmware 4.0.59 or later on DCN 3.1.

### 8.2 Protocol overview

DMCUB talks to the driver through (details in section 10):

- **Inbox1**: a 128-entry ring of 64-byte commands in the mailbox window; the driver advances `DMCUB_INBOX1_WPTR`.
- **Reg inbox0** (DCN 3.5+): a register-based single command path used while the ring is not available (IPS).
- **Outbox1**: a ring of 64-byte notifications from the firmware (AUX replies, HPD, DPIA, fused I/O results).
- **Outbox0**: the trace buffer (16-byte entries at REGION5 + 16).
- **GPINT**: `DMCUB_GPINT_DATAIN1` {param [15:0], command [27:16], status [31:28]}, with `DMCUB_SCRATCH7` and
  `DMCUB_GPINT_DATAOUT` as response registers.
- **Scratch registers**: `DMCUB_SCRATCH0` boot status, `DMCUB_SCRATCH14` boot options, `DMCUB_SCRATCH15` PSP version.
- **Shared state** (DCN 3.5+): a memory structure in REGION6 that the firmware and driver both read (IPS state,
  feature flags).

### 8.3 DMCU (DCE 11 to DCN 2.0)

The DMCU runs PSR and ABM. Its firmware is in the VBIOS (DCE) or loaded by the PSP (`raven_dmcu.bin`,
`navi12_dmcu.bin`); `DC_DMCU_SCRATCH` reports its state: 0 unloaded, 1 loaded and not initialised, 2 running.

- **Init.** If the state is 1: wait `MASTER_COMM_CNTL_REG.MASTER_COMM_INTERRUPT` = 0 (every 100 µs, up to 800 times);
  `MASTER_COMM_DATA_REG1` = 0xFFFF, `MASTER_COMM_DATA_REG2` = 0x0060 (ABM gain step size), `MASTER_COMM_DATA_REG3` =
  a bitmask of UNIPHY transmitters (A..F = bits 0..5) used for USB-C DP; `MASTER_COMM_CMD_REG.MASTER_COMM_CMD_REG_BYTE0`
  = 0x88 (`MCP_INIT_DMCU`); set `MASTER_COMM_INTERRUPT` = 1; wait for it to read 0 again; the state must now read 2.
  Then read the versions and enable fractional PWM (command 0x6A with the enable flag).
- **Command protocol.** Every command: wait `MASTER_COMM_INTERRUPT` = 0; write the data registers; write the
  command byte (and byte 1 or 2 for parameters); set `MASTER_COMM_INTERRUPT` = 1; optionally wait for 0.
- **Commands.** 0x20 PSR enable, 0x21 PSR exit, 0x23 PSR set (configuration in data registers 1..3), 0x31 PSR set
  wait loop, 0x65 ABM level set (level in byte 2), 0x66 ABM pipe set (controller id = OTG instance + 1 in byte 1, data
  reg 1 = 0xFFFF ramping boundary; 255 = disable ABM immediately), 0x67 backlight set (data reg 1 = frame ramp),
  0x6A fractional PWM, 0x88 init DMCU, 0x89 init IRAM, 0x90/0x91 PHY sync lock/unlock, 0x92 CRC window notify, 0x93 CRC
  stop update.
- **PSR set data.** `MASTER_COMM_DATA_REG1`: [7:0] hysteresis frames, [14:8] hysteresis lines, [15] RFB update auto
  enable, [18:16] DP port (PHY) number, [21:19] DCP select, [22] PHY type, [23] frame capture indication, [26:24] AUX
  channel, [30:27] AUX repeat count, [31] allow SMU optimisations. `MASTER_COMM_DATA_REG2`: [2:0] DIG front end,
  [5:3] DIG back end, [6] skip wait for PLL lock, [23:16] frame delay, [27:24] SMU PHY id, [31:28] number of
  controllers. `MASTER_COMM_DATA_REG3`: [15:0] PSR level, [19:16] link rate.
- **IRAM access.** `DMCU_RAM_ACCESS_CTRL` {`IRAM_HOST_ACCESS_EN` = 1, `IRAM_WR_ADDR_AUTO_INC` = 1}, wait `DMCU_IRAM_MEM_PWR_STATE` = 0 (2 µs
  × 10; the field is in `DCI_MEM_PWR_STATUS` on DCE and in `DMU_MEM_PWR_CNTL` on DCN), write the start offset to `DMCU_IRAM_WR_CTRL` and the
  bytes one per write to `DMCU_IRAM_WR_DATA`; clear the access bits; then send command 0x89 (`MCP_INIT_IRAM`). The ABM parameter tables are
  loaded this way. Reads: `DMCU_IRAM_RD_CTRL` = offset, then read `DMCU_IRAM_RD_DATA` repeatedly (auto-increment). IRAM offset 0xF0 holds
  the PSR state (0 = PSR inactive); offset 0xF1 starts the version block: interface version, ABM version, PSR version, then the build
  version as two bytes, high first.
- **PSR enable/exit wait.** After the command, poll the PSR state (IRAM offset 0xF0, read as above) until it is
  non-zero (enable) or zero (exit): on DCN 1.0/2.0 every 500 µs, up to about 1000 times (500 ms: leaving PSR can take
  1-2 frames to power the panel path up), and busy-waiting, since the call can come from interrupt context; on DCE
  every 10 µs up to about 100 times.

## 9. Memory management

### 9.1 Address spaces

- **DCE**: surfaces are given as GPU (MC) addresses in `GRPH_PRIMARY_SURFACE_ADDRESS(_HIGH)` (address bits 31:8 in the
  low register, bits 39:32 or more in the high register). DCE 11.x can read through the GPU VM with the
  `DVMM_*`/`UNP_DVMM_*` page-table walker (section 7.1 step 2).
- **DCN**: the display has a system aperture and, from DCN 2.0, its own GPU VM context (VMID), programmed in DCHUBBUB/HUBP
  (`DCN_VM_FB_LOCATION_BASE`/`_TOP`, `DCN_VM_FB_OFFSET`, `DCN_VM_AGP_BASE`/`_BOT`/`_TOP`, `DCN_VM_SYSTEM_APERTURE_LOW_ADDR`/`HIGH_ADDR`,
  `DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB`/`LSB`, and per HUBP `HUBP_VMID_SETTINGS_0.VMID`). DCN 1.0 instead programs a per-HUBP (HUBPREQ)
  copy of the VM state: the system aperture (`DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB` {`MC_VM_SYSTEM_APERTURE_DEFAULT_SYSTEM` = 1 for
  system memory, address MSB}, `_DEFAULT_ADDR_LSB`, `_LOW_ADDR_MSB`/`_LSB`, `_HIGH_ADDR_MSB`/`_LSB`, all in 4 KiB pages, address >> 12) and
  context 0 (`DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_MSB`/`_LSB`, `_START_ADDR_MSB`/`_LSB`, `_END_ADDR_MSB`/`_LSB`,
  `DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_MSB` {address MSB, `..._DEFAULT_SYSTEM`} and `_LSB`), then `DCN_VM_MX_L1_TLB_CNTL`
  {`ENABLE_L1_TLB` = 1, `SYSTEM_ACCESS_MODE` = 3}. The values are copied from the MMHUB's own context-0 and aperture registers. The address
  formats and page table layout are those of the GPU's MMHUB ([AmdgpuCore.md](AmdgpuCore.md), [Vega.md](Vega.md)).
- **DMCUB**: windows map firmware addresses to framebuffer offsets (section 8.1).

### 9.2 Surface placement

- Scan-out surfaces must be 256-byte aligned (the low 8 address bits are not stored on DCE and must be 0 on DCN);
  the DCC metadata surface likewise.
- Cursor surfaces: 64/128/256-pixel pitch (`CURSOR_PITCH`), up to 256 × 256 pixels on DCN (width and height in
  `CURSOR_SIZE`), in ARGB8888 or the 64-bit FP formats.
- Protected (TMZ) surfaces set the `*_TMZ` bits in `DCSURF_SURFACE_CONTROL` (DCN 2.1+).

### 9.3 Tiling and compression

- **DCE 6 to 11** (GFX6 to GFX8 tiling): `GRPH_CONTROL` takes `GRPH_ARRAY_MODE`, `GRPH_NUM_BANKS`,
  `GRPH_BANK_WIDTH`, `GRPH_BANK_HEIGHT`, `GRPH_MACRO_TILE_ASPECT`, `GRPH_TILE_SPLIT`, `GRPH_PIPE_CONFIG`,
  `GRPH_MICRO_TILE_MODE` (DCE 8+), `GRPH_COLOR_EXPANSION_MODE` = 1 and `GRPH_Z` = 0; the values are the tiling
  parameters of the surface as the GFX block defines them ([SouthernSeaIslands.md](SouthernSeaIslands.md),
  [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md)). `GRPH_CONTROL.GRPH_DEPTH`/`GRPH_FORMAT`: 0/0 8-bit
  palette, 1/0 ARGB1555, 1/1 RGB565, 2/0 32-bit 8888, 2/1 2101010, 3/0 64-bit 16161616. `GRPH_SWAP_CNTL` crossbars:
  `GRPH_RED_CROSSBAR` = 2 and `GRPH_BLUE_CROSSBAR` = 2 for ABGR orders; all four = 3 for RGBA8888.
  `PRESCALE_GRPH_CONTROL`: `GRPH_PRESCALE_SELECT` = 1 and the three sign bits = 1 for ABGR16161616 float.
- **DCE 12** (GFX9 swizzle): `GRPH_CONTROL` {`GRPH_SW_MODE` = swizzle mode, `GRPH_NUM_BANKS` = log2 banks,
  `GRPH_NUM_SHADER_ENGINES` = log2 SEs, `GRPH_NUM_PIPES` = log2 pipes, `GRPH_COLOR_EXPANSION_MODE` = 1,
  `GRPH_SE_ENABLE`}.
- **DCN 1.0 to 3.x** (GFX9/GFX10/GFX11 swizzle): `DCSURF_ADDR_CONFIG` {`NUM_PIPES`, `NUM_BANKS` (DCN 1), `PIPE_INTERLEAVE`,
  `NUM_SE` and `NUM_RB_PER_SE` (DCN 1/2), `MAX_COMPRESSED_FRAGS`, `NUM_PKRS` (DCN 3: GFX10.3+ packers)}, all as log2,
  and `DCSURF_TILING_CONFIG` {`SW_MODE` (the GFX swizzle mode number), `META_LINEAR`, `RB_ALIGNED` (DCN 1/2),
  `PIPE_ALIGNED`}. DCN 3 removes the RB alignment fields.
- **DCN 4.x** (GFX12 swizzle): only `DCSURF_TILING_CONFIG.SW_MODE` is programmed; `DCSURF_ADDR_CONFIG` exists but is
  ignored, and the dimension type is always 2D (the reset value).
- **DCC**: `DCSURF_SURFACE_CONTROL.PRIMARY_SURFACE_DCC_EN` with the independent-block setting (section 5.2), the meta
  surface address and pitch. The scan-out DCC rules Mesa follows (from `ac_surface.c`): GFX9 (DCN 1) needs independent
  64-byte blocks and a 64-byte maximum compressed block; GFX10 and later need independent 64-byte blocks and a 64-byte
  maximum compressed block when the surface is wider or taller than 2560 pixels; Navi 1x (DCN 2.0) also needs
  independent 128-byte blocks off; displayable DCC is only offered for 32-bit-per-pixel formats. Surfaces that do not
  meet these rules need a separate displayable DCC copy ("retile"), which the GFX block produces.
- GFX9+ format modifiers (`AMD_FMT_MOD`) encode these parameters for user space; see
  [AmdgpuCore.md](AmdgpuCore.md) and the per-generation swizzle documents ([Navi3x.Swizzle.md](Navi3x.Swizzle.md),
  [Navi4x.Swizzle.md](Navi4x.Swizzle.md)).

### 9.4 Display buffers in DCHUBBUB

- **DET** (display engine tiles): each HUBP has a share of the return buffer. DCN 3.1 and later size it in 64 KiB
  segments: `DCHUBBUB_DET<n>_CTRL.DET<n>_SIZE` = segments; after writing, wait until `DET<n>_SIZE_CURRENT` equals it.
  The rest of the buffer is the compressed buffer: `DCHUBBUB_COMPBUF_CTRL.COMPBUF_SIZE` (segments), wait
  `COMPBUF_SIZE_CURRENT`. Grow the compressed buffer only after the DET sizes have shrunk. DCN 3.2+ program
  `DCHUBBUB_COMPBUF_RESERVED_SPACE` {`COMPBUF_RESERVED_SPACE_64B` = reserved bytes / 32, `COMPBUF_RESERVED_SPACE_ZS` =
  bytes / 128} and `DCHUBBUB_DEBUG_CTRL_0.DET_DEPTH` = 0x47F (DCN 3.2).
- **MALL** (DCN 3.2+): the infinity cache can hold scan-out surfaces, per pipe through `DCHUBP_MALL_CONFIG`
  {`USE_MALL_SEL`, `USE_MALL_FOR_CURSOR`}. The reference policy: a SubVP phantom pipe gets `USE_MALL_SEL` = 1 (sub-
  viewport buffering) and no cursor caching; a normal pipe gets `USE_MALL_SEL` = 2 (static-screen caching) when the
  ways the whole state needs fit in the cache (`cache_num_ways`), the link has no PSR, the surface is not stereo and
  not TMZ-protected, else 0. The cursor is cached (`USE_MALL_FOR_CURSOR` = 1) when its size exceeds 16 KiB (pitch ×
  height, halved for monochrome, × 4 for 32-bit, × 8 for 64-bit cursors). For SubVP, `DCHUBP_VMPG_CONFIG.
  FORCE_ONE_ROW_FOR_FRAME` = 1 and `CURSOR_CONTROL.CURSOR_REQ_MODE` = 1 (fetch the cursor at the start of prefetch,
  so the firmware's sub-viewport never overlaps cursor fetches); the cursor flag is ignored in SubVP mode.

## 10. Command submission (DMUB)

The display engine itself takes no command streams; registers are written directly. The DMCUB firmware takes
commands as follows.

### 10.1 Inbox1 ring

- 128 entries of 64 bytes (8192 bytes) at the start of the mailbox window; `DMCUB_INBOX1_RPTR` and `_WPTR` are byte
  offsets into it. Empty: rptr = wptr. Full: (wptr - rptr) mod 8192 = 8192 - 64.
- **Submit.** Write the 64-byte command at wptr, advance wptr by 64 (wrapping to 0 at 8192); repeat for more commands;
  then read back every 64-bit word of the newly written entries (this flushes write-combining buffers), and finally
  write the new wptr to `DMCUB_INBOX1_WPTR`.
- **Completion.** The firmware advances `DMCUB_INBOX1_RPTR` as it consumes commands. Wait until rptr = wptr (poll
  every 1 µs). A command that returns data has its reply written by the firmware into the same 64-byte slot; read it
  from rptr - 64 (or from the last slot if rptr is 0) after the wait. If rptr ever reads greater than 8192, the
  firmware has hung.
- **Command header** (first 4 bytes of every command): `type` [7:0], `sub_type` [15:8], `ret_status` [16] (set by the
  firmware on reply), `multi_cmd_pending` [17] (more commands of a group follow), `is_reg_based` [18], reserved [23:19],
  `payload_bytes` [29:24] (bytes after the header, up to 60), reserved [31:30]. The command types and sub-types are
  enumerated in [DisplayCore.DmubInterface.md](DisplayCore.DmubInterface.md) (`dmub_cmd_type`): 0 NULL, 5 PLAT_54186_WA,
  6 QUERY_FEATURE_CAPS, 8 GET_VISUAL_CONFIRM_COLOR, 64 PSR, 65 MALL, 66 ABM, 67 UPDATE_DIRTY_RECT, 68
  UPDATE_CURSOR_INFO, 69 HW_LOCK, 70 DP_AUX_ACCESS, 71 OUTBOX1_ENABLE, 72 IDLE_OPT, 73 CLK_MGR, 74 PANEL_CNTL, 75
  CAB_FOR_SS, 76 FW_ASSISTED_MCLK_SWITCH, 77 DPIA, 81 GET_USBC_CABLE_ID, 82 QUERY_HPD_STATE, 83 REPLAY, 85 SECURE_DISPLAY, 86
  DPIA_HPD_INT_ENABLE, 87 CACP, 88 PSP, 89 FUSED_IO, 90 LSDMA, 91 IPS, 92 CURSOR_OFFLOAD, 93 SMART_POWER_OLED, 94 PR,
  95 IHC, 96 BOOT_TIME_CRC, 97 PANEL_POLARITY, 98 DC_BLS, 99 NBIF_AZ_PME_RESTORE, 128 VBIOS (sub-types 0
  DIGX_ENCODER_CONTROL, 1 DIG1_TRANSMITTER_CONTROL, 2 SET_PIXEL_CLOCK, 3 ENABLE_DISP_POWER_GATING, 15 LVTMA_CONTROL,
  28 DOMAIN_CONTROL, and others in the companion).

### 10.2 Outbox1 (notifications)

The firmware writes 64-byte entries into the outbox1 ring (8 KiB after the inbox1 ring) and advances
`DMCUB_OUTBOX1_WPTR`; it raises the DMCUB outbox interrupt (section 14). Read entries from your rptr up to the
hardware wptr, then write the new rptr to `DMCUB_OUTBOX1_RPTR`. Types (`dmub_out_cmd_type`): AUX reply, DP HPD
notify, SET_CONFIG reply, DPIA notification, HPD sense, fused I/O, and others (companion). An AUX reply carries
`command` (the AUX reply code), `length` and up to 16 data bytes, with `instance` and `result`.

### 10.3 GPINT

1. Write `DMCUB_GPINT_DATAIN1` = status (1) << 28 | command << 16 | param.
2. Poll every 1 µs until the register reads back the same value with the status field cleared (the firmware clears
   status to acknowledge).
3. If the command returns data, read `DMCUB_SCRATCH7` (32-bit response) or `DMCUB_GPINT_DATAOUT` (then clear it:
   `DMCUB_INTERRUPT_ENABLE.DMCUB_GPINT_IH_INT_EN` = 0, write 0 to `DMCUB_GPINT_DATAOUT`, pulse
   `DMCUB_INTERRUPT_ACK.DMCUB_GPINT_IH_INT_ACK` 1 then 0, re-enable the interrupt).

GPINT commands (`dmub_gpint_command`, full list in the companion) include STOP_FW (response 0xDEADDEAD in
`DMCUB_SCRATCH7`), trace and version queries, PSR/Replay state queries, IPS residency and the bounding-box copy.

### 10.4 Hardware lock

Before the driver programs OTG, HUBP, DPP or MPC registers of a pipe that the firmware may touch (PSR, Replay, FAMS,
SubVP, cursor offload, IPS), it sends a `DMUB_CMD__HW_LOCK` command naming the pipes/OTGs and the lock owner, and
releases it after. Layout in the companion (`dmub_rb_cmd_lock_hw`); the driver sends it with client = driver, the
lock flags (for example `lock_cursor` with the OPP instance, or the OTG/pipe locks), and `should_release` = 1 on unlock,
and waits for the command to finish. The reference driver's rule for when a link needs the firmware lock:

- the link uses PSR-SU (PSR version SU_1); or
- Replay is enabled on an embedded (eDP) link; or
- the link uses PSR1 and the system has exactly one eDP panel.

A link that needs it takes the OTG update lock and the cursor lock through the ring command (inbox 1) instead of
writing `OTG_MASTER_UPDATE_LOCK` or the MPC cursor lock itself, on DMUB parts before DCN 4.0.1 whose firmware does not
advertise the inbox-0 lock (metadata feature bit `inbox0_lock_support`). Firmware with `inbox0_lock_split` takes the
lock through the inbox-0 register path instead around cursor updates: write 0 to `DMCUB_SCRATCH17` (the ack), write
the lock word to `DMCUB_INBOX0_WPTR`, poll `DMCUB_SCRATCH17` until non-zero every 1 µs for up to 500 ms (DCN 3.2,
3.5, 4.0.1 and later provide this path, all with `DMCUB_SCRATCH17` as the ack). DCN 3.5 and later skip some power optimisations while any
  stream of the state needs the lock.

### 10.5 Typical commands

| Purpose | Command type | Notes |
|---|---|---|
| AUX transfer through firmware | DP_AUX_ACCESS | used for DPIA (USB4 tunnels) and when DMUB owns AUX; reply via outbox1 |
| PSR | PSR (sub-types COPY_SETTINGS, ENABLE, DISABLE, SET_LEVEL, SET_VERSION, ...) | panel self refresh |
| Replay | REPLAY | DCN 3.1.4+ panel replay |
| ABM | ABM (SET_LEVEL, SET_PIPE, SET_BACKLIGHT, INIT_CONFIG, ...) | backlight modulation (DCN 2.1+) |
| Panel control | PANEL_CNTL, LVTMA, EDP power | eDP power sequencing |
| Idle | IDLE_OPT (DCN 3.5+), FAMS, FAMS2 | idle and memory clock switching |
| VBIOS | VBIOS commands (TRANSMITTER_CONTROL, DIG_ENCODER_CONTROL...) | the firmware runs VBIOS-equivalent sequences |
| Cursor | CURSOR_UPDATE / cursor offload | |
| Query | QUERY_FEATURE_CAPS, GET_VISUAL_CONFIRM_COLOR | |

## 11. Rendering and compute state (the pixel pipeline)

The display engine has no shaders. This section is the per-plane and per-stream state the hardware consumes.

### 11.1 Format conversion (DPP CNVC)

`FORMAT_CONTROL` {`FORMAT_EXPANSION_MODE` (0 dynamic: replicate MSBs into LSBs, 1 zero fill), `CNVC_BYPASS`,
`OUTPUT_FP` (float output for FP16 surfaces), `ALPHA_EN`, `FORMAT_CNV16`}; `CNVC_SURFACE_PIXEL_FORMAT` (codes in
section 5.2). The cursor colour and mode are mirrored into the DPP (`CURSOR0_CONTROL`, `CURSOR0_COLOR0/1`), and on
DCN 3+ the cursor has its own colour matrix (`CUR0_MATRIX_*`).

### 11.2 Colour management (DPP CM and MPC)

DCN 1.0 and 2.x DPP: input CSC (`CM_ICSC_*`), bias and scale, degamma (`CM_DGAM_*`: built-in sRGB/xvYCC or a RAM
curve), gamut remap (`CM_GAMUT_REMAP_*`, 3×4 S2.13), regamma (`CM_RGAM_*` RAM A/B), output CSC (`CM_OCSC_*`, DCN 1.0),
and denormalisation. DCN 2.0 adds the MPC output gamma and output CSC. DCN 3.0 and later move regamma to the MPC (per
MPCC "blend gamma" and output gamma), and add in the DPP a shaper LUT and a 3D LUT (17³ or 9³ entries, 10 or 12 bit)
(the DPP blend gamma, shaper and 3D LUT, the DCN 3.2+ MPC "MCM" copies of them, and the DCN 4.0.1 3D LUT fast load
from memory are given register by register in [DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 4).

**Curve programming (PWL).** A transfer curve is programmed as a piecewise-linear table with exponentially spaced
regions:

- PQ or gamma 2.2 output curves use 32 regions of 8 points each, covering 2^-25 to 2^7. Other curves use 12 regions of
  16 points (2^-12 to 2^0) plus one region of 2 points. At most 34 regions; the hardware table has up to 1025 points.
- Each region *r* is described by `CM_*_RAMx_REGION_<r>` registers: `_LUT_OFFSET` (first point index) and
  `_NUM_SEGMENTS` (log2 points); the curve's start and end are given by `CM_*_RAMx_START_CNTL_*` (start x, start
  segment), `CM_*_RAMx_SLOPE_CNTL_*` (start slope = y/x at the first point), `CM_*_RAMx_END_CNTL1/2_*` (end x, end y,
  end slope 0; for PQ the end slope is (1 - y) / (125 - x)).
- Point values are written as base value and delta to the next point, in a custom float (for the RAM-based curves) or
  in fixed point (the DCN 3 shaper: value u0.14, delta 10 bits). Custom float: exponent bias 2^(exp_bits-1) - 1,
  mantissa = fraction × 2^mantissa_bits, sign above the exponent; the field widths per register are those in the
  companion's field ranges.
- Two RAM banks (A/B) exist per LUT; write the bank not in use, then switch the mode field to it at the next update.
  Power the LUT memory first (`*_MEM_PWR_FORCE` = 0, wait for the state = 0).

### 11.3 Scaler and line buffer (DSCL)

- **Mode** (`DSCL_CONTROL.SCL_MODE`): 0 bypass (4:4:4), 1 RGB scaling, 2 YCbCr 4:4:4 scaling, 3 4:2:0 both planes
  scaled, 4 4:2:0 luma bypass (only chroma scaled), 5 4:2:0 chroma bypass, 6 DSCL fully bypassed (FP16 on parts that
  process fixed point). Bypass when all four ratios are 1.0.
- **Ratios**: `SCL_HORZ_FILTER_SCALE_RATIO.SCL_H_SCALE_RATIO` (and `_VERT_`, `_C` for chroma) = ratio
  (source/destination) as unsigned 3.19 fixed point, shifted left by 5 (so the register holds 3.24).
- **Initial phase**: init = (ratio + taps + 1) / 2, plus the fractional viewport offset for ODM/MPC slices, truncated
  to 19 fraction bits. `SCL_*_FILTER_INIT` {`_INIT_FRAC` = fraction (19 bits) << 5, `_INIT_INT` = integer part}; the
  bottom field of interlaced output uses init + ratio (`SCL_V_INIT_*_BOT`).
- **Taps** (`SCL_TAP_CONTROL`): number of taps - 1 per direction and plane. Coefficients come from the tables in
  [DisplayCore.Tables.md](DisplayCore.Tables.md) section 2 (selection by ratio and tap count); 2-tap scaling may use
  the built-in coefficients (`SCL_2TAP_HARDCODE_COEF_EN`).
- **Coefficient RAM**: `SCL_COEF_RAM_TAP_SELECT` {`SCL_COEF_RAM_TAP_PAIR_IDX` = 0, `SCL_COEF_RAM_PHASE` = 0,
  `SCL_COEF_RAM_FILTER_TYPE` = 0 luma vertical, 1 luma horizontal, 2 chroma vertical, 3 chroma horizontal}, then for
  each of the P/2 + 1 phases and each tap pair write `SCL_COEF_RAM_TAP_DATA` (format in the Tables companion). Load
  luma H, luma V, then (only when `SCL_CHROMA_COEF_MODE` = 1, i.e. two-plane video formats) chroma H, chroma V; skip a
  direction whose 2-tap hard-coded coefficients are enabled. Finally read `SCL_MODE`, and write it back with
  `SCL_COEF_RAM_SELECT` = NOT `SCL_COEF_RAM_SELECT_CURRENT` and `SCL_CHROMA_COEF_MODE`, so the freshly loaded bank
  becomes active (the coefficient RAM is double-buffered). Reload only when the chosen tables changed. The type list
  also names 4 and 5 (alpha vertical, horizontal; DCN 4.0.1 reuses them for its blur filters); the field is 2 bits
  ([17:16]) on DCN 1.0 to 3.x and 3 bits ([18:16]) on DCN 4.0.1, so 4 and 5 exist only there.
  `SCL_COEF_RAM_SELECT_CURRENT`/`SCL_C_RAM_*` choose the active bank.
- **Line buffer** (`LB_MEMORY_CTRL` {`MEMORY_CONFIG`, `LB_MAX_PARTITIONS` = 63 (31 on parts with 31 partitions, DCN 3.2+)}, `LB_DATA_FORMAT`
  {`PIXEL_DEPTH` 0 = 30 bpp, 1 = 24, 2 = 18, 3 = 36; `PIXEL_EXPAN_MODE`; `PIXEL_REDUCE_MODE` = 1 (round); `DYNAMIC_PIXEL_DEPTH`; `DITHER_EN`
  = 0; `INTERLEAVE_EN`; `ALPHA_EN`}; on parts that process in float only `INTERLEAVE_EN` and `ALPHA_EN` are written). Choosing
  `MEMORY_CONFIG` (DCN 1.x/2.x/3.0 sizes, in units of 72-bit words):
  1. line size = min(viewport width, destination width) (at least 1); per-line words: luma and chroma
     ceil(line × lb bpc / 72), alpha ceil(line / 6), with lb bpc 10 for 30 bpp, 8, 6, 12.
  2. Memory per config: config 1: luma 816, chroma 816, alpha 984; config 2: 1088, 1088, 1312; config 3 (4:2:0 only):
     luma 816+1088+848×3, chroma 816+1088, alpha 984+1312+456; config 0: 816+1088+848 for luma and chroma, alpha
     984+1312+456.
  3. partitions = memory / per-line words (luma limited by alpha partitions when alpha is enabled), capped at 64.
  4. A config fits when vtaps <= partitions (ratio <= 2), or vtaps <= partitions - ceil(ratio) + 2 (ratio > 2), for
     both luma and chroma. Try config 1, then 2, then 3 (4:2:0 only), then use 0.
- Power the scaler memories before use: `DSCL_MEM_PWR_CTRL.LUT_MEM_PWR_FORCE` = 0, wait
  `DSCL_MEM_PWR_STATUS.LUT_MEM_PWR_STATE` = 0 (1 µs × 5); write 3 to power them down.
- Viewport and output rectangle: `SCL_VIEWPORT_START/SIZE(_C)`, `RECOUT_START`, `RECOUT_SIZE`, `MPC_SIZE` (the
  size of the pipe's area in the MPC), `OTG_H_BLANK`... (field ranges in the companions).

### 11.4 Blending (MPC)

See section 12.3 for the tree. Per plane: per-pixel alpha (pre-multiplied or not), global alpha, global gain, and
"active overlap only" (blend only where both layers exist). The bottom-most MPCC carries the background colour.

### 11.5 Output formatting (OPP)

FMT stage (section 5.2): truncation or dithering to the link bit depth, clamping to limited range, 4:2:2/4:2:0
subsampling, dynamic expansion for HDMI/DP. Default dithering per output depth: 6 bpc: truncate to 10 bits with
rounding then spatial dither to 6 (depth 0); 8 bpc: spatial dither to 8 (depth 1); 10 bpc: spatial dither to 10;
`FMT_HIGHPASS_RANDOM_ENABLE` = 1, `FMT_RGB_RANDOM_ENABLE` = 1 for RGB output. The spatial dither frame counter:
`FMT_SPATIAL_DITHER_FRAME_COUNTER_MAX` 15 and `_BIT_SWAP` 2 for depth 0 or 1, 3 and 1 for depth 2. DCE 6 does not
dither at 10 bpc or more.

### 11.6 Bandwidth and watermarks (DML)

The driver runs a display mode library ("DML") to decide whether a configuration fits and to compute every timing
register. It models DRAM/fabric bandwidth, latencies and clocks from a per-SoC "bounding box" and per-IP parameters.
Outputs that are programmed into hardware:

- Required DISPCLK, DPPCLK per pipe, DCFCLK, DCFCLK deep sleep, SOCCLK, FCLK, DRAM clock, DTBCLK, and whether memory
  clock switching is possible in vblank, with FAMS/SubVP, or not at all.
- Per-OTG global sync: `VSTARTUP_START`, `VUPDATE_OFFSET`, `VUPDATE_WIDTH`, `VREADY_OFFSET`, p-state keep-out.
- Per-pipe DLG/TTU registers (HUBP): `BLANK_OFFSET_0` (`REFCYC_H_BLANK_END`, `DLG_V_BLANK_END`), `BLANK_OFFSET_1`
  (`MIN_DST_Y_NEXT_START`), `DST_DIMENSIONS` (`REFCYC_PER_HTOTAL`), `DST_AFTER_SCALER` (`REFCYC_X_AFTER_SCALER`,
  `DST_Y_AFTER_SCALER`), `PREFETCH_SETTINGS` (`DST_Y_PREFETCH`, `VRATIO_PREFETCH`), `VBLANK_PARAMETERS_0..4`,
  `NOM_PARAMETERS_0..7` (PTE and meta row timing per luma/chroma), `PER_LINE_DELIVERY(_PRE)`, `REF_FREQ_TO_PIX_FREQ`,
  `FLIP_PARAMETERS_*`, `DCN_TTU_QOS_WM` (QoS level fixed/low watermarks), `DCN_GLOBAL_TTU_CNTL`
  (`MIN_TTU_VBLANK`, `QoS_LEVEL_FLIP`), `DCN_SURF0/1_TTU_CNTL0/1` (`REFCYC_PER_REQ_DELIVERY(_PRE)`, `QoS_LEVEL_FIXED`,
  `QoS_RAMP_DISABLE`), `DCN_CUR0/1_TTU_CNTL0/1`, and the request sizes `DCHUBP_REQ_SIZE_CONFIG(_C)` (chunk, min
  chunk, meta chunk, DPTE group, MPTE group, swath height, PTE row height) and `DCHUBP_CNTL` swath/request settings.
  Time values are in DCHUB reference clock cycles; line values in lines with 2 fraction bits.
- HUBBUB watermarks (four sets A..D, one per clock state): urgent (`DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_x`), PTE/meta
  urgent, self-refresh enter and exit (`DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_x`/`_EXIT_`), DRAM clock change
  (`DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_x`), FCLK change, USR retraining (DCN 3.2+). Each register value =
  nanoseconds × DCHUB ref clock in MHz / 1000, limited to 0x1FFFFF (21 bits; 0x3FFF for 14-bit fields on some
  versions). Program all, then request the change: `DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL.
  DCHUBBUB_ARB_WATERMARK_CHANGE_REQUEST` written 0 then 1 (it is edge-triggered) (DCN 1.x; later versions double-buffer
  with `DCHUBBUB_ARB_WATERMARK_CHANGE_DONE_INTERRUPT_DISABLE` = 1 set once). `DCHUBBUB_ARB_SAT_LEVEL` = 60 × ref clock
  MHz; `DCHUBBUB_ARB_DF_REQ_OUTSTAND.DCHUBBUB_ARB_MIN_REQ_OUTSTAND` = 180 (DCN 2.0), 68 (DCN 2.0.1), 0x1FF (DCN 3.0+).
- DET and compressed buffer sizes (section 9.4).

Versions: DCN 1.0 uses the "dcn_calcs" model, DCN 2.0 to 3.1 DML1 ("display_mode_lib" with per-version files), DCN
3.2 to 3.6 DML1 (DCN 3.2 variant) or DML2, DCN 4.x and 6.0 DML2.1 with the bounding box from firmware. The latency,
watermark, latency-hiding and FAMS2 formulas and their register conversion are in
[DisplayCore.Dml.md](DisplayCore.Dml.md); the rest of the model (prefetch, DET and swath sizing, clock selection) is
not reproduced there. An implementation can start with conservative fixed values for one display (large DET,
watermarks at their maximum, VSTARTUP near the vertical blank size) and refine.

## 12. Display

### 12.1 Resource model

A **stream** is one timing generator driving one link (or one MST stream). A **plane** is a surface fetched by one
HUBP and processed by one DPP; planes of a stream are blended by an MPCC tree into an OPP. Rules:

- One OTG per stream. One OPP per OTG, or 2/3/4 OPPs with ODM combine (DCN 2+: 2:1 and 4:1; DCN 4.0.1: also 3:1).
  ODM is needed when the pixel rate exceeds what one pipe's DISPCLK/DPPCLK can process (for example 8K at 60 Hz), and
  the OPPs then each process a horizontal slice.
- One HUBP+DPP per plane, or two for MPC split (one plane split into left/right halves across two pipes) when the
  plane is too wide or the DPPCLK too low. The maximum surface width per pipe on DCN is 5760 pixels (Mesa uses this
  limit).
- DSC: one DSC per OPP (per ODM slice); slices must divide evenly among the DSCs.
- Stream encoders (DIG FE) and link encoders (DIG BE): on DCN 1.x/2.x/3.0 each DIG FE is fixed to the same-numbered
  DIG BE/PHY unless reassigned through `DIG_FE_SOURCE_SELECT` (the BE's bitmask of front ends); On DCN 3.1+ parts with
  USB4 DisplayPort tunnelling (DPIA endpoints), DIG link encoders are assigned per mode set: (a) every physical
  connector keeps its fixed DIG; (b) a DPIA stream that existed before keeps its previous DIG if it is still free;
  (c) the remaining DPIA streams get the DIG already used by their link (MST streams share one), else the DPIA's
  preferred DIG if set and free, else the first free DIG. Only DPIA endpoints are mappable; physical PHYs never move.
- 128b/132b DP uses an HPO DP stream encoder and HPO DP link encoder instead of the DIG (DCN 3.1+).

### 12.2 Timing generator (OTG/OPTC)

#### 12.2.1 Program a timing

Given h_total, h_addressable (active), h_front_porch, h_sync_width, left/right borders, and the same vertically, plus
sync polarities, interlace and pixel encoding:

1. Apply the front-porch minimum: v_front_porch at least 1 (2 when interlaced).
2. `OTG_H_TOTAL` = h_total - 1. `OTG_H_SYNC_A` {START = 0, END = h_sync_width}.
3. h_blank_start = h_total - h_front_porch; h_blank_end = h_blank_start - right border - h_active - left border.
   `OTG_H_BLANK_START_END` {START, END}. (The counter starts at the leading edge of sync.)
4. `OTG_H_SYNC_A_CNTL.OTG_H_SYNC_A_POL` = 0 for positive, 1 for negative.
5. `OTG_V_TOTAL` = v_total - 1; `OTG_V_TOTAL_MIN` = `OTG_V_TOTAL_MAX` = v_total - 1. `OTG_V_SYNC_A` {START = 0,
   END = v_sync_width}. v_blank_start = v_total - v_front_porch; v_blank_end = v_blank_start - bottom border -
   v_active - top border; `OTG_V_BLANK_START_END`. `OTG_V_SYNC_A_CNTL.OTG_V_SYNC_A_POL` as for H.
6. `OTG_INTERLACE_CONTROL.OTG_INTERLACE_ENABLE` = interlace.
7. `CONTROL.VTG0_ENABLE` = 0 (the VTG of this OTG). `OTG_CONTROL` {`OTG_START_POINT_CNTL` = 1 for DP/eDP (else 0),
   `OTG_FIELD_NUMBER_CNTL` = 1 for interlaced DP (else 0)}.
8. Global sync: `OTG_VSTARTUP_PARAM.VSTARTUP_START`, `OTG_VUPDATE_PARAM` {`VUPDATE_OFFSET`, `VUPDATE_WIDTH`},
   `OTG_VREADY_PARAM.VREADY_OFFSET` (from the bandwidth model; VSTARTUP must not be 0).
9. VTG: v_init = v_total - v_front_porch; v_blank_end as above; line_start = v_blank_end - VSTARTUP + 1; if
   line_start < 0, v_fp2 = -line_start else 0; for interlaced, v_init /= 2 and, if 2 × floor(VSTARTUP / 2) >
   v_blank_end, v_fp2 /= 2. `CONTROL` {`VTG0_FP2` = v_fp2, `VTG0_VCOUNT_INIT` = v_init}.
10. Horizontal divide: by 2 when the OTG carries two pixels per clock (4:2:0 always; 4:2:2 on HDMI/DP depending on
    version) or with ODM 2:1; by 4 with ODM 4:1 (and 3:1 on DCN 4.0.1): `OTG_H_TIMING_CNTL` (section 5.2).
11. `OPTC_DATA_FORMAT_CONTROL.OPTC_DATA_FORMAT` = 1 for 4:2:2, 2 for 4:2:0, else 0.

#### 12.2.2 Enable and disable

- Enable: `OPTC_DATA_SOURCE_SELECT.OPTC_SEG0_SRC_SEL` (DCN 2.0+; `OPTC_SRC_SEL` on DCN 1.x) = this OTG's OPP when no
  ODM; `CONTROL.VTG0_ENABLE` = 1 first (a hardware workaround: the VTG must be on before the OTG); then `OTG_CONTROL`
  {`OTG_DISABLE_POINT_CNTL` = 3 (DCN 1.0 to 3.0.x) or 2 (DCN 3.1+), `OTG_MASTER_EN` = 1}.
- Immediate disable (DCN 3.1+, used to stop an OTG without resetting ODM, and for SubVP phantom OTGs):
  `OTG_CONTROL` {`OTG_DISABLE_POINT_CNTL` = 0, `OTG_MASTER_EN` = 0}, `VTG0_ENABLE` = 0, wait `OTG_BUSY` = 0
  (1 µs × 100000), clear underflow.
- Disable (DCN 1.x to 3.0): `OTG_CONTROL` {`OTG_DISABLE_POINT_CNTL` = 3, `OTG_MASTER_EN` = 0}; `CONTROL.VTG0_ENABLE` =
  0; wait `OTG_CLOCK_CONTROL.OTG_BUSY` = 0 (1 µs × 100000).
- Disable (DCN 3.1+): `OPTC_DATA_SOURCE_SELECT` {SEG0..3 = 0xF, `OPTC_NUM_OF_INPUT_SEGMENT` = 0},
  `OPTC_MEMORY_CONFIG.OPTC_MEM_SEL` = 0, `OTG_MASTER_EN` = 0, `VTG0_ENABLE` = 0, wait `OTG_BUSY` = 0 (1 µs × 100000;
  150000 on DCN 3.2); DCN 3.1 also clears the underflow and `OTG_VERT_SYNC_CONTROL.OTG_AUTO_FORCE_VSYNC_MODE` = 0.
- Blank: `OTG_BLANK_CONTROL` {`OTG_BLANK_DATA_EN` = 1, `OTG_BLANK_DE_MODE` = 0} and
  `OTG_DOUBLE_BUFFER_CONTROL.OTG_BLANK_DATA_DOUBLE_BUFFER_EN` = 0 (apply at once). Unblank: both 0, and clear underflow
  (`OPTC_INPUT_GLOBAL_CONTROL.OPTC_UNDERFLOW_CLEAR` = 1). DCN 2.0+ blank through the DPG instead (section 12.5),
  which keeps the timing running and lets ODM slices blank independently.
- Disable the clocks after disabling: `OTG_CLOCK_CONTROL` {`OTG_CLOCK_GATE_DIS` = 0, `OTG_CLOCK_EN` = 0},
  `OPTC_INPUT_CLOCK_CONTROL` {`OPTC_INPUT_CLK_GATE_DIS` = 0, `OPTC_INPUT_CLK_EN` = 0} (clear any underflow first).

#### 12.2.3 Variable refresh (DRR) and manual trigger

- Set `OTG_V_TOTAL_MIN` = minimum v_total - 1, `OTG_V_TOTAL_MAX` = maximum v_total - 1; optionally `OTG_V_TOTAL_MID` =
  mid - 1 with `OTG_V_TOTAL_CONTROL` {`OTG_VTOTAL_MID_REPLACING_MAX_EN` = 1, `OTG_VTOTAL_MID_FRAME_NUM` = frames};
  then `OTG_V_TOTAL_CONTROL` {`OTG_V_TOTAL_MIN_SEL` = 1, `OTG_V_TOTAL_MAX_SEL` = 1, `OTG_FORCE_LOCK_ON_EVENT` = 0,
  `OTG_SET_V_TOTAL_MIN_MASK_EN` = 0, `OTG_SET_V_TOTAL_MIN_MASK` = 0}. The frame stretches up to the maximum until an
  event (a flip) ends it.
- Manual trigger (lets a flip end the stretched frame at once): DCN 1.x: `OTG_GLOBAL_CONTROL2.MANUAL_FLOW_CONTROL_SEL`
  = this OTG; `OTG_TRIGA_CNTL` {SOURCE_SELECT = 22, PIPE_SELECT = this OTG, RISING_EDGE = 1, FALLING_EDGE = 0, POLARITY
  0, FREQUENCY 0, DELAY 0, CLEAR 1}. DCN 2.0+: if `OTG_V_TOTAL_MAX` is 0, set min = max = current v_total; then
  `OTG_V_TOTAL_CONTROL` {MIN_SEL = 1, MAX_SEL = 1, FORCE_LOCK_ON_EVENT = 0, `OTG_SET_V_TOTAL_MIN_MASK` = 2 (trigger A)};
  `OTG_TRIGA_CNTL` with SOURCE_SELECT = 21 and the other fields as above. Firing: DCN 2+ write
  `OTG_TRIGA_MANUAL_TRIG.OTG_TRIGA_MANUAL_TRIG` = 1 (self-clearing pulse); DCN 1 write
  `OTG_MANUAL_FLOW_CONTROL.MANUAL_FLOW_CONTROL` = 1 and then 0.
- Static screen: `OTG_STATIC_SCREEN_CONTROL` {`OTG_STATIC_SCREEN_EVENT_MASK` (never set the "range timing double
  buffer update" event bit 8), `OTG_STATIC_SCREEN_FRAME_COUNT` <= 255}.

#### 12.2.4 ODM combine

- DCN 2.0: `OPTC_MEMORY_CONFIG.OPTC_MEM_SEL` = 0x3 << (2 × opp0) | 0x3 << (2 × opp1); `OPTC_DATA_SOURCE_SELECT`
  {`OPTC_NUM_OF_INPUT_SEGMENT` = 1, SEG0 = opp0, SEG1 = opp1}; `OPTC_WIDTH_CONTROL.OPTC_SEGMENT_WIDTH` = slice width;
  `OTG_H_TIMING_CNTL.OTG_H_TIMING_DIV_BY2` = 1.
- DCN 3.0: 2:1 as DCN 2.0; 4:1: `OPTC_MEM_SEL` = 0x1 << (2 × oppN) for each of the four, `NUM_OF_INPUT_SEGMENT` = 3,
  SEG0..3 = the four OPPs; `OTG_H_TIMING_DIV_MODE` = 3.
- DCN 3.2/3.5: memory count = ceil(h_active / 2048); 4:1: `OPTC_MEM_SEL` = 0x3 (<= 2 memories), 0xF (<= 4), 0x3F
  (more); 2:1: 0x1 << (2 × opp) for each (<= 2), 0x3 << (2 × opp) (<= 4), else 0x77; `OTG_H_TIMING_DIV_MODE` = OPP
  count - 1.
- DCN 4.0.1: required memories = ceil(h_active / 4096) × 2; give each used OPP its first memory (bit 2 × opp), then
  its second (bit 2 × opp + 1), then second memories of unused OPPs, until the count is met. 3:1 uses
  `OPTC_WIDTH_CONTROL2.OPTC_SEGMENT_WIDTH_LAST` for the last slice; DIV_MODE = 3 for 3:1 and 4:1.
- DSC with ODM: `OPTC_DATA_FORMAT_CONTROL.OPTC_DSC_MODE`, `OPTC_BYTES_PER_PIXEL.OPTC_DSC_BYTES_PER_PIXEL`,
  `OPTC_WIDTH_CONTROL.OPTC_DSC_SLICE_WIDTH`.

#### 12.2.5 Synchronising OTGs

To start several OTGs in phase: on each slave, `OTG_TRIGA_CNTL` {SOURCE_SELECT = 20, PIPE_SELECT = master OTG,
FALLING_EDGE_DETECT_CNTL = 1 if the master's vsync polarity is negative (`OTG_V_SYNC_A_POL` = 1), else
RISING_EDGE_DETECT_CNTL = 1} and `OTG_FORCE_COUNT_NOW_CNTL.OTG_FORCE_COUNT_NOW_MODE` = 2; wait for the reset to occur
(`OTG_FORCE_COUNT_NOW_OCCURRED`), then clear (`OTG_TRIGA_CLEAR`, `OTG_FORCE_COUNT_NOW_CLEAR`) and set the mode to 0.
Flip lock across displays uses the global swap lock (`OTG_GSL_CONTROL`, three GSL groups).

#### 12.2.6 DCE CRTC

DCE timing goes through the VBIOS: `SetCRTC_UsingDTDTiming` with h_total, h_addressable, v_total, v_addressable,
h_sync_start = h_active + right border + h_front_porch, h_sync_width, v_sync_start likewise, overscan (borders),
polarity, interlace and "horizontal count by two" flags (after the same front-porch minimum), then the driver
programs `CRTC_HORZ_COUNT_BY2_EN` itself; `EnableCRTC` enables or disables it. Before enabling, write
`CRTC_MASTER_UPDATE_MODE` = 0 and `CRTC_MASTER_UPDATE_LOCK` = 0. Surface flips: `GRPH_UPDATE.GRPH_UPDATE_LOCK` = 1;
`GRPH_FLIP_CONTROL.GRPH_SURFACE_UPDATE_H_RETRACE_EN` = 1 for immediate flips; write
`GRPH_PRIMARY_SURFACE_ADDRESS_HIGH` then `GRPH_PRIMARY_SURFACE_ADDRESS` (bits 31:8), and the secondary for stereo;
`GRPH_UPDATE_LOCK` = 0. The flip is pending while `GRPH_UPDATE.GRPH_SURFACE_UPDATE_PENDING` = 1. Surface setup:
`GRPH_ENABLE.GRPH_ENABLE` = 1, tiling (section 9.3), `GRPH_X_START`, `GRPH_Y_START`, `GRPH_X_END` = width,
`GRPH_Y_END` = height (swapped for 90°/270°), `GRPH_PITCH` = pitch in pixels, `HW_ROTATION.GRPH_ROTATION_ANGLE` 0..3.

### 12.3 MPC (blend tree)

- Initialise: all MPCC selectors and output muxes to 0xF (section 7.2).
- Insert plane *p* (DPP *d*, MPCC *m*) into the tree of OPP *o* above MPCC *below* (or at the bottom):
  1. `MPCC_BOT_SEL[m]` = below (0xF at the bottom); `MPCC_CONTROL[m].MPCC_MODE` = 3 if there is a layer below, else 1.
  2. `MPCC_TOP_SEL[m]` = d; `MPCC_OPP_ID[m]` = o; `MPCC_UPDATE_LOCK_SEL[m]` = OTG instance.
  3. If *m* is the new top of the tree: `MUX[o].MPC_OUT_MUX` = m; otherwise set the `MPCC_BOT_SEL` of the MPCC above
     to m (and make that one's mode 3).
  4. Blend settings: `MPCC_CONTROL` {`MPCC_ALPHA_BLND_MODE`, `MPCC_ALPHA_MULTIPLIED_MODE`,
     `MPCC_BLND_ACTIVE_OVERLAP_ONLY`, `MPCC_GLOBAL_ALPHA`, `MPCC_GLOBAL_GAIN`, `MPCC_BG_BPC`, `MPCC_BOT_GAIN_MODE`},
     `MPCC_TOP_GAIN`, `MPCC_BOT_GAIN_INSIDE`, `MPCC_BOT_GAIN_OUTSIDE` (DCN 2+).
- Remove MPCC *m*: point the MPCC above (or the mux) to `MPCC_BOT_SEL[m]`; if the one above is now the bottom, its
  mode becomes 1; then `MPCC_TOP_SEL[m]`, `MPCC_BOT_SEL[m]`, `MPCC_OPP_ID[m]`, `MPCC_UPDATE_LOCK_SEL[m]` = 0xF. The
  change takes effect at the OTG's update; before powering the pipe off, wait `MPCC_STATUS[m].MPCC_IDLE` = 1 (and on
  DCN 2+ `MPCC_DISABLED` where present) (1 µs × 100000).
- Background colour: on the bottom-most MPCC, `MPCC_BG_R_CR`, `MPCC_BG_G_Y`, `MPCC_BG_B_CB` = 10-bit colour << 2
  (12-bit fields).
- Stereo: `MPCC_SM_CONTROL` (side-by-side, top-bottom, frame alternate mixing).
- Output: `DENORM_CONTROL.MPC_OUT_DENORM_MODE` (section 5.2) and clamp ranges (`DENORM_CLAMP_*`), output CSC
  (`CSC_MODE.MPC_OCSC_MODE` 0 bypass, 1 set A, 2 set B; `CSC_C11_C12_A`.. S2.13), output gamma (DCN 2+).

### 12.4 HUBP programming (DCN)

Per plane:

1. Power the pipe on (section 15.3), `HUBP_CLK_CNTL.HUBP_CLOCK_ENABLE` = 1, `DPP_CONTROL.DPP_CLOCK_ENABLE` = 1 (with
   `DPPCLK_RATE_CONTROL` = 1 when DPPCLK is half of DISPCLK, DCN 1.x), and set the DPP DTO (section 15.2).
2. `DCHUBP_CNTL.HUBP_VTG_SEL` = OTG instance.
3. Surface: pixel format and crossbar, tiling, DCC, pitch, rotation and mirror (`DCSURF_SURFACE_CONFIG`
   {`ROTATION_ANGLE`, `H_MIRROR_EN`}), viewport (`DCSURF_PRI_VIEWPORT_START`, `_DIMENSION`, and `_C` for chroma).
4. DLG/TTU and request registers (section 11.6). VM: `HUBP_VMID_SETTINGS_0.VMID`, system aperture.
5. Address: write `DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(_C)`, `..._META_SURFACE_ADDRESS(_C)`, then
   `DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(_C)`, `DCSURF_PRIMARY_SURFACE_ADDRESS(_C)` (the low luma address last); flip
   type `DCSURF_FLIP_CONTROL.SURFACE_FLIP_TYPE` (0 at vsync, 1 immediate). Watch
   `DCSURF_FLIP_CONTROL.SURFACE_FLIP_PENDING` or the flip interrupt.
6. Unblank: `DCHUBP_CNTL` {`HUBP_BLANK_EN` = 0, `HUBP_TTU_DISABLE` = 0}.

Disable: blank (as in section 7.2 step 8.4), disconnect the MPCC, wait idle, clocks off, power gate.

Underflow: `DCHUBP_CNTL.HUBP_UNDERFLOW_STATUS` (clear with `HUBP_UNDERFLOW_CLEAR`) and `OPTC_INPUT_GLOBAL_CONTROL.
OPTC_UNDERFLOW_OCCURRED_STATUS` report that a pipe could not fetch in time (a bandwidth or watermark error).

### 12.5 Display pattern generator (OPP DPG, DCN 2.0+)

- `DPG_DIMENSIONS` {`DPG_ACTIVE_WIDTH`, `DPG_ACTIVE_HEIGHT`} = the OPP's slice size; `DPG_OFFSET_SEGMENT`
  {`DPG_X_OFFSET` = slice x offset, `DPG_SEGMENT_WIDTH` = 0}.
- `DPG_CONTROL` {`DPG_EN`, `DPG_MODE` (0 colour squares RGB, 1 squares YCbCr 601, 2 squares YCbCr 709, 3 vertical
  bars, 4 horizontal bars, 5 single ramp, 6 dual ramp, 7 XR bias), `DPG_DYNAMIC_RANGE` (0 VESA, 1 CEA),
  `DPG_BIT_DEPTH` (0 6 bpc, 1 8, 2 10, 3 12), `DPG_VRES`, `DPG_HRES`}.
- Solid colour (used for blanking): `DPG_COLOUR_B_CB`, `DPG_COLOUR_G_Y`, `DPG_COLOUR_R_CR` with COLOUR1 and COLOUR0 both =
  the 10-bit component << 6 (16-bit MSB-aligned, low 4 bits read as 0); `DPG_EN` = 1, `DPG_MODE` = 4 (horizontal bars
  of one colour). Black per colour space (R/Cr, G/Y, B/Cb, 10-bit): RGB full range 0, 0, 0; RGB limited 0x40, 0x40,
  0x40; YCbCr (all YCbCr spaces) 0x1F4, 0x40, 0x1F4.
- Colour squares: VRES = 6, HRES = 6. Bars: COLOUR1 = white, COLOUR0 = black; VRES/HRES = 0.
- Ramps: 6 bpc: `DPG_RAMP_CONTROL` increment 16 - bpc, VRES 6, HRES 6; 8 bpc: VRES 6, HRES 8; 10 bpc: ramp offset
  384 << inc, second increment inc + 2, VRES 5, HRES 8; 12 bpc: offset 1920 << inc, second increment inc + 4.
- Video (pattern off): write 0 to every DPG register.
- Wait for an update: while `DPG_EN` = 1 and `DPG_STATUS.DPG_DOUBLE_BUFFER_PENDING` = 1, poll every 100 µs up to 1000
  times. Blanked = `DPG_EN` = 1 and not pending.
- With test patterns at 12 bpc, the driver turns `FMT_DYNAMIC_EXP_CNTL.FMT_DYNAMIC_EXP_EN` off (optional).

### 12.6 DSC (DCN 2.0+)

- Capabilities: DSC 1.1 and 1.2; 1, 2, 3, 4 slices per DSC instance, 8 when one DSC can take a whole line (with ODM
  the total doubles or quadruples, so up to 12/16 slices for 4:1); line buffer depth 13 bits; block prediction; RGB,
  4:4:4, simple 4:2:2, native 4:2:2 and native 4:2:0; 8, 10, 12 bpc; maximum slice width 5184; bits-per-pixel step
  1/16.
- Parameters are those of the DSC 1.2 PPS (the VESA standard); the driver computes rc parameters with the standard
  tables. Checks: slices horizontally and vertically non-zero; DSC minor version 1 or 2; line-buffer depth 8..13
  (1.1) or 8..15 or 0 (1.2); bits per pixel × 16 between 96 and 0x3FF. Slice width = ceil((width + padding) /
  slices_h); slice height = height / slices_v and must divide exactly. Native 4:2:x use bpp × 32 (bpp_x16 << 1).
  `ICH_RESET_AT_END_OF_LINE` = 0xF when ODM is used or slices_h > 1. Alternate ICH encoding = 1 for DSC 1.2. Defaults:
  initial transmit delay 170, initial offset 6144, flatness min/max 3/12, rc model size 8192, rc edge factor 6, quant
  increment limits 11/11, target offsets hi/lo 3/3; the rc buffer thresholds are written right-shifted by 6.
- Registers: `DSCC_CONFIG0` {`NUMBER_OF_SLICES_PER_LINE` - 1, ...}, `DSCC_CONFIG1` (rc buffer model size),
  `DSCC_PPS_CONFIG0`..`22` (the PPS fields, field map in the companions), `DSCCIF_CONFIG0/1` (input format: bpc,
  4:2:x, picture size), `DSC_TOP_CONTROL.DSC_CLOCK_EN`, `DSCRM_DSC_FORWARD_CONFIG` {`DSCRM_DSC_FORWARD_EN`,
  `DSCRM_DSC_OPP_PIPE_SOURCE` = OPP}.
- Enable: power the DSC on (section 15.3), program the config, `DSC_TOP_CONTROL.DSC_CLOCK_EN` = 1,
  `DSCRM_DSC_FORWARD_CONFIG` {FORWARD_EN = 1, OPP_PIPE_SOURCE = opp}. Also program the OTG DSC fields (12.2.4) and
  the stream encoder's DSC/PPS packet (DP 8b/10b: PPS SDP through `DP_SEC_*`; DP 128b/132b: GSP slots 11 to 14; HDMI
  FRL: a six-packet CVTEM extended metadata packet in HDMI generic slots 5 to 10, byte layout in
  [DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 2.6). Disable:
  FORWARD_EN = 0, then CLOCK_EN = 0. The forward-enable change is double buffered: wait
  `DSCRM_DSC_DOUBLE_BUFFER_REG_UPDATE_PENDING` = 0 (2 µs × 50000).
- The sink is configured through DPCD (DP: 0x160 DSC enable, 0x60..0x6F capabilities) or SCDC/EDID (HDMI FRL).

### 12.7 Clock sources (pixel clocks)

**DCE PLLs and DCN PHY PLLs (programmed through the VBIOS `SetPixelClock`/`AdjustDisplayPll`).**

1. Adjust the target: HDMI deep colour multiplies the TMDS clock by 1.25 (10 bpc), 1.5 (12 bpc) or 2 (16 bpc), except
   for 4:2:2; 4:2:0 halves the pixel clock; DP uses the link symbol clock (link rate × 27 MHz / 10 per lane symbol).
   `AdjustDisplayPll` (VBIOS) may return an adjusted clock and fixed reference/post dividers.
2. Search dividers (fractional feedback): feedback = target × ref_div × post_div × 10 × 10^6 / (crystal × 10), with 6
   decimal digits of fraction; try post dividers from max to min and reference dividers from min to max (range
   crystal / max_input .. crystal / min_input, clamped to 1 .. the `PLL_REF_DIV` mask; HDMI input range crystal/2 ..
   crystal), keep the VCO within its min/max, and accept the first result within tolerance max(1, adjusted clock ×
   error / 100000).
3. Spread spectrum (DCE delta-sigma; full arithmetic and the divider search in
   [DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 8): computed from the VBIOS percentage and modulation: fb amount, fraction ×65536,
   step size ×65536 × 10; modulation time divided by 4 for centre spread, 2 for down spread. On DCE <= 11.0 disable
   spread spectrum before programming a non-DP PLL.
4. Pixel clock resync for deep colour: `PIXCLK<n>_RESYNC_CNTL.DCCG_DEEP_COLOR_CNTL` (DCE) or
   `PHYPLL<x>_PIXCLK_RESYNC_CNTL` {`PHYPLLA_DCCG_DEEP_COLOR_CNTL` 0 = 8 bpc, 1 = 10, 2 = 12, 3 = 16,
   `PHYPLLA_PIXCLK_DOUBLE_RATE_ENABLE` = 1 for 4:2:0}.

**DP DTO and pixel clock source.** From DCE 11.2 on, the pixel clock of a DP stream comes from DPREFCLK through a per-OTG DTO:
`DP_DTO<inst>_PHASE` = pixel clock in Hz (pixel clock in 100 Hz × 100), `DP_DTO<inst>_MODULO` = DPREFCLK in Hz (kHz × 1000); then
`OTG<inst>_PIXEL_RATE_CNTL.DP_DTO<inst>_ENABLE` = 1. On DCN 3.0 to 3.6, where the driver writes the DTO itself, a requested rate inside one
of the video ranges (1000/1001 variants) in [DisplayCore.Tables.md](DisplayCore.Tables.md) section 5 is programmed exactly instead: phase =
target kHz × mult, modulo = DPREFCLK kHz × div. On older parts the VBIOS `SetPixelClock` programs the DP DTO. Which clock each signal uses:

| Version | DP 8b/10b, eDP | DP 128b/132b | HDMI FRL | HDMI TMDS, DVI |
|---|---|---|---|---|
| DCE 6 to DCN 2.x | VBIOS `SetPixelClock`; the DP clock source is the DP DTO on DCE 11.2, 12 and DCN, and the external (DCPLL) clock source on DCE 6 to 11.0 | - | - | PHY/pixel PLL via VBIOS `SetPixelClock`, then deep-colour resync |
| DCN 3.0, 3.0.x | DP DTO, `PIPE<n>_DTO_SRC_SEL` = 1 | - | DP DTO, SRC_SEL 1 | VBIOS `SetPixelClock` (target adjusted for deep colour: × 5/4, × 6/4, × 2) |
| DCN 3.1.x to 3.6 | DP DTO, SRC_SEL 1; when the clock manager has a spread DPREFCLK (`dp_dto_source_clock_in_khz`) use it as the modulo | DP DTO enabled, SRC_SEL 2 (plus the DTBCLK DTO below) | DP DTO disabled, SRC_SEL 2 | SRC_SEL 0, then VBIOS `SetPixelClock` (through DMUB on DMUB parts; HDMI passes the colour depth 24/30/36/48) |
| DCN 4.0.1 | DCCG DP DTO with integer part (below) | same, reference DTBCLK_P source | same, reference DTBCLK | VBIOS |

On DCN 2.0, when vblank synchronisation between displays is enabled, the modulo is reset to DPREFCLK Hz after the
VBIOS call. On DCE 11.0 and older, spread spectrum on a non-DP PLL is turned off before `SetPixelClock`.

**DTBCLK DTO (128b/132b DP through the HPO stream encoder, and HDMI FRL; DCN 3.1+).** Per OTG *n*:

- DCN 3.1.2/3.1.3, 3.1.5, 3.1.6: choose the DTO rate and `DTBCLK_DTO_DIV`: ODM 4:1 → rate = pixel rate / 4, DIV = 2; ODM 2:1, 4:2:0, or
  DSC with native (not simple) 4:2:2 → rate = pixel rate / 2, DIV = 4; otherwise rate = pixel rate, DIV = 8.
  Sequence: `OTG<n>_PIXEL_RATE_CNTL.DTBCLK_DTO<n>_DIV` = DIV; `DTBCLK_DTO<n>_MODULO` = DTBCLK reference kHz × 1000;
  `DTBCLK_DTO<n>_PHASE` = rate in kHz × 1000 (the reference driver computes ceil(modulo × rate / reference), which is
  the same value); `DTBCLK_DTO<n>_ENABLE` = 1; poll `DTBCLKDTO<n>_ENABLE_STATUS` = 1 every 1 µs up to 100 times; only
  then `PIPE<n>_DTO_SRC_SEL` = 1 (the source select must follow the enable). Disable: `DTBCLK_DTO_ENABLE` = 0,
  `PIPE_DTO_SRC_SEL` = 0, DIV as computed; MODULO = PHASE = 0.
- DCN 3.1.4, 3.2, 3.5, 3.6: the DTO always runs at pixel rate / 4: MODULO = reference kHz × 1000, PHASE = (pixel kHz / 4) ×
  1000; ENABLE = 1; poll `DTBCLKDTO_ENABLE_STATUS` (1 µs × 100); `OTG_PIXEL_RATE_DIV` {DIVK1, DIVK2} = divide by 1;
  then `PIPE<n>_DTO_SRC_SEL` = 2. DCN 3.5/3.6 also route DTBCLK_P<n> to DTBCLK0 before this. Disable: ENABLE = 0,
  `PIPE_DTO_SRC_SEL` = 0 for HDMI or 1 otherwise (DCN 3.1.4: always 1), MODULO = PHASE = 0. For HDMI FRL (DCN 3.1.4, 3.2, 3.5, 3.6) the same
  DTO is programmed at pixel rate / 4 after FRL link training, before FRL packets are enabled.
- DCN 4.0.1 uses the DP DTO for every non-TMDS signal instead: integer = pixel Hz / reference Hz, phase = pixel Hz -
  integer × reference Hz, modulo = reference Hz (about 100 MHz). Before writing, keep the gating of `DTBCLK_P<n>` and
  of the SYMCLK32 SE/LE clocks of this pipe off (`DCCG_GATE_DISABLE_CNTL5.DTBCLK_P<n>_GATE_DISABLE` = 1,
  `DCCG_GATE_DISABLE_CNTL3.SYMCLK32_SE<n>_GATE_DISABLE`, `SYMCLK32_ROOT_SE<n>_`, `SYMCLK32_LE<n>_`,
  `SYMCLK32_ROOT_LE<n>_GATE_DISABLE` = 1), select the DTBCLK_P source, then write `DP_DTO<n>_PHASE`,
  `DP_DTO<n>_MODULO`, `OTG_PIXEL_RATE_DIV.DPDTO<n>_INT` = integer, and finally `OTG_PIXEL_RATE_CNTL<n>`
  {`DP_DTO<n>_ENABLE` = 1, `PIPE<n>_DTO_SRC_SEL` = 1}. For TMDS both are written 0.

### 12.8 Link encoder (DIG back end, PHY)

- PHY control goes through the VBIOS `DIG1TransmitterControl`/`UNIPHYTransmitterControl` (or the DMUB VBIOS
  command on DCN 3.1+): actions INIT, ENABLE (with the PHY clock = link rate × 27000 kHz for DP or the TMDS clock,
  lane count (8 for dual-link DVI), connector, HPD id), DISABLE, SET_VOLTAGE_AND_PREEMPHASIS (per lane voltage swing,
  pre-emphasis; post-cursor 2 only at HBR2), and on DCN USB-C ports the DPIA path through DMUB.
- `DIG_BE_CNTL` {`DIG_MODE[18:16]` (0 DP SST, 1 LVDS, 2 TMDS DVI, 3 TMDS HDMI, 5 DP MST; the same codes as the
  VBIOS encoder modes and the radeon NI register definitions), `DIG_HPD_SELECT` = HPD line, `DIG_FE_SOURCE_SELECT` =
  bitmask of front ends feeding this back end}; `DIG_BE_EN_CNTL.DIG_ENABLE`. When reading `DIG_MODE` back (to adopt a
  display lit by the firmware), decode it with the same codes: the DCN readback helper of the reference driver maps 1
  to DP and 0 to nothing, which contradicts its own write path and the radeon definitions.
- DP training pattern, in this order: write the whole `DP_DPHY_TRAINING_PATTERN_SEL` register = pattern index (0 TPS1,
  1 TPS2, 2 TPS3, 3 TPS4); `DP_LINK_CNTL.DP_LINK_TRAINING_COMPLETE` = 0; `DP_DPHY_CNTL.DPHY_BYPASS` = 0;
  `DP_DPHY_PRBS_CNTL.DPHY_PRBS_EN` = 0. After training, `DP_LINK_TRAINING_COMPLETE` = 1. Compliance
  patterns: D10.2 = symbols 0x2AA in `DP_DPHY_SYM0..2` with `DPHY_ATEST_SEL_LANE*` set; PRBS7 (`DPHY_PRBS_SEL` = 0),
  PRBS23/symbol error (`DPHY_PRBS_SEL` = 1), with `DPHY_BYPASS` = 1.
- `DP_DPHY_INTERNAL_CTRL` = 0x1 for eDP, 0x11 for special panels, 0 otherwise; `DP_CONFIG.DP_UDI_LANES` = lanes - 1;
  `DP_DPHY_SCRAM_CNTL.DPHY_SCRAMBLER_ADVANCE` = 1.
- MST time slots: `DP_MSE_SAT0/1/2` {`DP_MSE_SAT_SRC<k>` = stream encoder, `DP_MSE_SAT_SLOT_COUNT<k>` = slots} for up
  to 4 streams; then `DP_MSE_SAT_UPDATE.DP_MSE_SAT_UPDATE` = 1 and poll every 10 µs until `DP_MSE_SAT_UPDATE` = 0 and
  `DP_MSE_16_MTP_KEEPOUT` = 0.
- TMDS clock pattern workaround: `DIG_CLOCK_PATTERN` = 0x1F (the TMDS clock lane pattern).
- PSR support: `DP_DPHY_FAST_TRAINING.DPHY_RX_FAST_TRAINING_CAPABLE`; `DP_DPHY_BS_SR_SWAP_CNTL.DPHY_LOAD_BS_COUNT` = 5;
  `DP_SEC_CNTL1` GSP0 line number and priority.
- FEC (DP 1.4, DCN 2.0+; required with DSC): `DP_DPHY_CNTL` {`DPHY_FEC_EN[4]`, `DPHY_FEC_READY_SHADOW[5]`,
  `DPHY_FEC_ACTIVE_STATUS[6]` (read)}. Before link training, when the sink supports FEC: write DPCD 0x120
  (FEC_CONFIGURATION) = 1, then `DPHY_FEC_READY_SHADOW` = 1. After training completes, wait at least 7 µs (1000
  link-layer symbols at 1-lane RBR take 6.2 µs), then `DPHY_FEC_EN` = 1; `DPHY_FEC_ACTIVE_STATUS` confirms it. To turn
  it off: `DPHY_FEC_EN` = 0; then DPCD 0x120 = 0 (if a sink is connected) and `DPHY_FEC_READY_SHADOW` = 0.

### 12.9 Stream encoder (DIG front end)

#### 12.9.1 DP attributes

- `DP_PIXEL_FORMAT` {`DP_PIXEL_ENCODING` 0 RGB 4:4:4, 1 YCbCr 4:2:2, 2 YCbCr 4:4:4, 3 RGB wide gamut, 4 Y-only, 5 YCbCr 4:2:0;
  `DP_COMPONENT_DEPTH` 0 6 bpc, 1 8, 2 10, 3 12, 4 16}.
- MSA: MISC0 = colour depth code (6:0, 8:1, 10:2, 12:3) << 5, | bit 3 for limited-range/YCbCr, bit 4 for BT.709, bit 1
  for 4:2:2, bit 2 for 4:4:4 YCbCr; MISC1 bit 6 = 1 when colorimetry is in the VSC SDP; bit 7 = 0.
  `DP_MSA_TIMING_PARAM1` = {h_total, v_total}, `PARAM2` = {h_start = sync width + back porch, v_start},
  `PARAM3` = {h_sync width, h polarity (1 = negative), v_sync width, v polarity}, `PARAM4` = {h_active, v_active}
  (vertical values halved for interlace).
- Video M/N: N = 0x8000, M = N × pixel clock kHz / (link rate × 27000). `DP_VID_TIMING.DP_VID_M_N_GEN_EN` = 0;
  `DP_VID_N` = N; `DP_VID_M` = M; then `DP_VID_M_N_GEN_EN` = 1 with `DP_VID_N_MUL` = 1 for 4:2:0 (0 otherwise).
- MST stream rate: `DP_MSE_RATE_CNTL` {`DP_MSE_RATE_X` = integer part, `DP_MSE_RATE_Y` = ceil(fraction × 2^26)}; wait
  `DP_MSE_RATE_UPDATE_PENDING` = 0.

#### 12.9.2 DP blank and unblank

- Unblank (DCN 1.0):
  1. Program M/N as in 12.9.1 (only when the link rate is known).
  2. `DIG_FE_CNTL.DIG_START` = 1 (resynchronises the FIFO; DCN 1.0 leaves it at 1).
  3. `DP_STEER_FIFO.DP_STEER_FIFO_RESET` = 0 (take pixels from the OTG); wait 100 µs for the DIG/DP logic to fill.
  4. `DP_VID_STREAM_CNTL.DP_VID_STREAM_ENABLE` = 1. The hardware always starts the stream at the next frame
     (`DP_VID_STREAM_DIS_DEFER` has no effect on enabling).
- Unblank (DCN 2.0 and later): M/N as above with `DP_VID_N_MUL` = 1 also for ODM (more than one OPP) and for any
  two-pixels-per-container timing; DCN 3.1.4 and 3.2+ additionally set `DP_PIXEL_FORMAT.DP_PIXEL_PER_CYCLE_PROCESSING_MODE` = 1
  in those cases (or when the stream runs at two pixels per cycle). Then: `DP_VID_STREAM_ENABLE` = 0 and poll every
  10 µs until `DP_VID_STREAM_STATUS` = 0 (up to 5000 times); DCN 2.0, 2.1, 3.0.x, 3.1.2/3.1.3, 3.1.5 and 3.1.6 only
  (the field is gone from DCN 3.1.4 and 3.2 on): `DIG_START` = 1, wait 1 µs, `DIG_START` = 0; then `DP_STEER_FIFO_RESET` = 1, wait 10 µs,
  `DP_STEER_FIFO_RESET` = 0; wait 100 µs; `DP_VID_STREAM_ENABLE` = 1. With ODM on DCN 2.0+ also set
  `DP_PIXEL_FORMAT.DP_PIXEL_COMBINE` = 1.
- Blank: if `DP_VID_STREAM_ENABLE` = 0 there is nothing to do. Otherwise set `DP_VID_STREAM_DIS_DEFER` = 2 (stop at the
  start of the next vertical blank), `DP_VID_STREAM_ENABLE` = 0, poll every 10 µs until `DP_VID_STREAM_STATUS` = 0 (up
  to 10020 polls, about 100 ms, which covers one frame of a 10 Hz mode), and only then `DP_STEER_FIFO_RESET` = 1
  (setting it earlier leaves `DP_VID_STREAM_STATUS` stuck at 1).
- TMDS (HDMI/DVI) stream setup with the DCN 3.0 stream encoder (DCN 3.0.x, 3.1.2/3.1.3, 3.1.5, 3.1.6) also pulses `DIG_START` (1, wait 1 µs,
  0, wait 1 µs) after `DIG_CLOCK_PATTERN` = 0x1F; DCN 3.1.4 and 3.2+ have no `DIG_START`.

#### 12.9.3 HDMI/DVI attributes

- Encoder setup through the VBIOS `DIGxEncoderControl` (SETUP: mode HDMI/DVI, lanes, pixel clock, colour depth).
- `DIG_FE_CNTL` {`TMDS_PIXEL_ENCODING` = 1 for 4:2:2, else 0; `TMDS_COLOR_FORMAT` = 0}.
- `HDMI_CONTROL` {`HDMI_PACKET_GEN_VERSION` = 1, `HDMI_KEEPOUT_MODE` = 1, `HDMI_NO_EXTRA_NULL_PACKET_FILLED` = 1,
  `HDMI_DEEP_COLOR_ENABLE` (unless 4:2:2), `HDMI_DEEP_COLOR_DEPTH` 0 24 bpp, 1 30, 2 36, 3 48;
  for TMDS character rates above 340 MHz `HDMI_DATA_SCRAMBLE_EN` = 1 and `HDMI_CLOCK_CHANNEL_RATE` = 1 (clock = 1/4)}.
- `HDMI_VBI_PACKET_CONTROL` {`HDMI_GC_CONT` = 1, `HDMI_GC_SEND` = 1, `HDMI_NULL_SEND` = 1, `HDMI_ACP_SEND` = 0};
  `HDMI_INFOFRAME_CONTROL0/1` audio infoframe send on line 2; `HDMI_GC.HDMI_GC_AVMUTE` for AV mute.
- Above 340 MHz (or when the sink requests scrambling below), write SCDC at I2C address 0x54: read offset 0x01 (sink
  version); if 1, write 1 to offset 0x02 (source version); write offset 0x20 (TMDS configuration) = 3 above 340 MHz
  (scrambling + clock ratio 1/40), 1 for scrambling only, 0 otherwise.

#### 12.9.4 Infopackets

- AFMT generic packets (DCN 1.x): set `AFMT_CNTL.AFMT_AUDIO_CLOCK_EN` = 1; wait `AFMT_VBI_PACKET_CONTROL.
  AFMT_GENERIC_CONFLICT` = 0; set `AFMT_GENERIC_CONFLICT_CLR`; `AFMT_VBI_PACKET_CONTROL.AFMT_GENERIC_INDEX` = slot;
  `AFMT_GENERIC_HDR` = HB0..HB3; `AFMT_GENERIC_0..7` = the 32 payload bytes (little-endian dwords); then
  `AFMT_VBI_PACKET_CONTROL1.AFMT_GENERIC<slot>_IMMEDIATE_UPDATE` = 1 (or the frame-update bit). DCN 3+ use the
  per-encoder `DIG_FE` generic packet registers / `DME` memory (field names in the companions).
- HDMI slots: DCN 1.x/2.x: 0 AVI, 1 HF-VSIF, 2 gamut metadata, 3 vendor-specific (H14b VSIF), 4 SPD, 5 HDR static metadata. DCN 3.0 and
  later (VPG generic packets): 0 AVI, 1 vendor-specific, 2 gamut, 3 SPD, 4 HDR static metadata, 5 HF-VSIF, 6 VTEM (video timing extended
  metadata). `HDMI_GENERIC_PACKET_CONTROL0..3` {`HDMI_GENERIC<n>_CONT` = 1, `_SEND` = 1, `_LINE` = 2}; `HDMI_DB_CONTROL. HDMI_DB_DISABLE` =
  1.
- DP SDP slots (every DCN): 0 VSC, 1 a second copy of the VSC SDP that the DMCUB firmware uses for PSR (the firmware,
  not the driver, enables GSP1), 2 SPD, 3 HDR static metadata (skipped when the firmware owns the HDR packet), 4
  reserved for immediate (one-shot) SDPs, 5 adaptive-sync SDP. Enable with `DP_SEC_CNTL` {`DP_SEC_GSP0_ENABLE` = VSC
  valid, `GSP2` = SPD, `GSP3` = HDR, `GSP5` = adaptive sync}; packets start at the next frame. Then, if any bit of
  `DP_SEC_CNTL` is set, set the master `DP_SEC_STREAM_ENABLE` = 1 (the register is shared with audio).
- DSC PPS over DP (DCN 3.0+): `DP_SEC_CNTL2.DP_SEC_GSP11_PPS` = 1 (128-byte packet); `AFMT_CNTL.AFMT_AUDIO_CLOCK_EN`
  = 1; load the 128-byte PPS into generic slots 11, 12, 13, 14 (32 bytes each) with header HB0 = 0, HB1 = 0x10 (PPS
  SDP type), HB2 = 127, HB3 = 0; `DP_GSP11_CNTL.DP_SEC_GSP11_LINE_NUM` = 2; `DP_MSA_VBID_MISC` {`DP_VBID6_LINE_REFERENCE`
  = 0, `DP_VBID6_LINE_NUM` = 3} (VB-ID bit 6 must update on a later line than the PPS); `DP_SEC_GSP11_ENABLE` = 1
  (sent every frame) and `DP_SEC_STREAM_ENABLE` = 1. Disable: `DP_SEC_GSP11_ENABLE` = 0, `DP_SEC_GSP11_PPS` = 0.

### 12.10 eDP panel, backlight and ABM

#### 12.10.1 Panel power sequencing

- Power on/off through the VBIOS `LVTMAEncoderControl`/panel power command (or the DMUB `LVTMA`/`EDP_POWER` command).
- After power-on, poll HPD every 10 ms up to 300 ms for the panel to assert HPD; after power-off, up to 500 ms for it
  to drop. Keep the panel off at least 500 ms (eDP T12) before powering it again. OLED panels need 100 ms after T7 and
  150 ms before T11.
- Backlight on/off: `PWRSEQ_CNTL.LVTMA_BLON` (when `LVTMA_BLON_OVRD` is set) else `LVTMA_PWRSEQ_TARGET_STATE`; panel
  powered when `PWRSEQ_STATE.LVTMA_PWRSEQ_TARGET_STATE_R` = 1, or `LVTMA_DIGON` with `LVTMA_DIGON_OVRD`.

#### 12.10.2 PWM backlight

- Init (also on resume): if a copy of the PWM registers was saved by an earlier init, write it back (`BL_PWM_CNTL`,
  `BL_PWM_CNTL2`, `BL_PWM_PERIOD_CNTL`, `PWRSEQ_REF_DIV.BL_PWM_REF_DIV`), because the VBIOS can reset the period to 0.
  Otherwise, if `BL_PWM_CNTL.BL_ACTIVE_INT_FRAC_CNT` is neither 0 nor 1 (the VBIOS programmed the PWM), save those
  four values. Otherwise (VBIOS left the PWM unset) write `BL_PWM_CNTL` = 0x8000FA00 (DCE and the DCE-style panel
  control) or 0xC000FA00 (DCN 3.0.1 panel control) and `BL_PWM_PERIOD_CNTL` = 0x000C0FA0.
- Take control from the VBIOS: `BIOS_SCRATCH_2` |= 0x20000000 (`ATOM_S2_VRI_BRIGHT_ENABLE`); `BL_PWM_CNTL.BL_PWM_EN` =
  1; `BL_PWM_GRP1_REG_LOCK.BL_PWM_GRP1_REG_LOCK` = 0.
- Set level (16.16 fraction of full): period = `BL_PWM_PERIOD_CNTL.BL_PWM_PERIOD`, bits = `BL_PWM_PERIOD_BITCNT`
  (0 means 16); duty = round(level × period >> bits); lock (`BL_PWM_GRP1_REG_LOCK` {`BL_PWM_GRP1_IGNORE_MASTER_LOCK_EN`
  = 1, `BL_PWM_GRP1_REG_LOCK` = 1}); `BL_PWM_CNTL.BL_ACTIVE_INT_FRAC_CNT` = duty; unlock; wait
  `BL_PWM_GRP1_REG_UPDATE_PENDING` = 0 (1 µs × 10000).
- `PWRSEQ_REF_DIV.BL_PWM_REF_DIV` gives the PWM reference divider.

#### 12.10.3 ABM (adaptive backlight)

- DCE/DMCU init: `DC_ABM1_HG_SAMPLE_RATE` = 0x103 then 0x101; `DC_ABM1_LS_SAMPLE_RATE` = 0x103 then 0x101;
  `BL1_PWM_BL_UPDATE_SAMPLE_RATE` = 0x101; `DC_ABM1_HG_MISC_CTRL` {`ABM1_HG_NUM_OF_BINS_SEL` = 0, `ABM1_HG_VMAX_SEL`
  = 1, `ABM1_HG_BIN_BITWIDTH_SIZE_SEL` = 0}; `DC_ABM1_IPCSC_COEFF_SEL` {R 2, G 4, B 2}; `BL1_PWM_CURRENT_ABM_LEVEL` =
  `BL1_PWM_TARGET_ABM_LEVEL` = current backlight; `BL1_PWM_USER_LEVEL` = user level;
  `DC_ABM1_LS_MIN_MAX_PIXEL_VALUE_THRES` {min 0, max 1000}; `DC_ABM1_HGLS_REG_READ_PROGRESS` with the three
  missed-frame clear bits = 1.
- Level and pipe through DMCU commands 0x65/0x66 (section 8.3); backlight with 0x67 after writing
  `BL1_PWM_USER_LEVEL` = 16.16 level, `MASTER_COMM_DATA_REG1` = frame ramp; also store the 8-bit level in
  `BIOS_SCRATCH_2` bits for the VBIOS (the 8-bit value is the 16.16 level >> 8, or 0xFF at full scale).
- DCN 2.1+: the same through DMUB ABM commands (companion).

### 12.11 Audio (Azalia endpoints)

The HD-audio controller sees one codec with one pin/converter per endpoint. Per stream: route the endpoint to the
stream encoder (`AFMT_AUDIO_SRC_CONTROL.AFMT_AUDIO_SRC_SELECT` = endpoint), write the sink's ELD into the endpoint's
`AZALIA_F0_CODEC_PIN_CONTROL_*` indirect registers (index/data, section 6), program the audio DTO
(`DCCG_AUDIO_DTO_SOURCE` {`DCCG_AUDIO_DTO0_SOURCE_SEL` = OTG, `DCCG_AUDIO_DTO_SEL` = 0 for HDMI (DTO0) or 1 for DP
(DTO1); DCN 3.1+ 4 = DTBCLK DTO, 3 = none}, `DCCG_AUDIO_DTO0_MODULE`, `DCCG_AUDIO_DTO0_PHASE`), and for HDMI the
N/CTS values (`HDMI_ACR_32_0/1`, `_44_`, `_48_`) from the tables in [DisplayCore.Tables.md](DisplayCore.Tables.md)
section 6. The endpoint's `AZALIA_F0_CODEC_FUNCTION_PARAMETER_STREAM_FORMATS` and supported rates are written from
the sink's capabilities.

### 12.12 DP link training (8b/10b and 128b/132b)

**8b/10b** (RBR 1.62, HBR 2.7, HBR2 5.4, HBR3 8.1 Gbit/s):

1. Write the link configuration to DPCD: 0x100 link rate, 0x101 lane count with enhanced framing, 0x107 downspread
   (0.5% at 30 kHz unless disabled), 0x108 8b/10b channel coding. With LTTPRs in non-transparent mode, train each
   repeater from the source side outwards first (DPCD 0xF0000.. per repeater).
2. **Clock recovery**: program TPS1 in the source (section 12.8) and DPCD 0x102 = TPS1 with scrambling disabled; on the first pass write
   0x102..0x106 (pattern and lane settings) in one 5-byte burst, later passes only 0x103..0x106. Wait the CR interval, chosen once per
   training: start from 100 µs; take the byte at DPCD 0x0E when the DPCD revision is 1.2 or later, or assume 0x04 when it is older but an
   LTTPR is present (repeaters must report 16 ms); if that byte is non-zero, use 400 µs unless the repeaters are in non-transparent mode,
   and if its interval field (bits [6:0]) is non-zero use field × 4 ms instead. The same wait applies when training a repeater. Read
   0x202..0x207: if every lane has CR_DONE, go to EQ. Otherwise apply the requested voltage swing and pre-emphasis. Stop with failure when
   the maximum voltage swing is reached, the same voltage swing was requested 5 times, or after 100 tries.
3. **Channel equalisation**: TPS4 when both support it (always for repeaters), else TPS3, else TPS2; scrambling on for TPS4. Up to 6 tries;
   wait the EQ interval (DPCD 0x0E bits [6:0], read under the same revision/LTTPR rule as for CR, or for a repeater its own
   `TRAINING_AUX_RD_INTERVAL_PHY_REPEATER` byte with bit 7 masked: 0 → 400 µs, 1 → 4 ms, 2 → 8 ms, 3 → 12 ms, 4 → 16 ms, 5 → 32 ms, 6 → 64
   ms, other → 400 µs); read status; done when CR, channel EQ and symbol lock are set on all lanes and INTERLANE_ALIGN_DONE is set; if CR is
   lost on some lanes, fail as "EQ fail, CR partial", on all lanes "EQ fail CR". Apply new drive settings between tries.
4. Write 0x102 = 0 (training off) and set `DP_LINK_TRAINING_COMPLETE` = 1 in the source.
5. Post-training adjust (when the sink requests it): up to 6 adjustments, 200 ms timeout.
6. On failure, wait and retry: 4 attempts when a stream is enabled. Each failure either falls back to a lower link
   setting (when fallback is allowed) or, without fallback, after an abort, at the lowest setting (RBR × 1 lane) or
   when the trained bandwidth is too low for the stream, restarts at the requested setting and counts an attempt.
   The delay between attempts starts at 50 ms and grows by 50 ms at each counted attempt; the loop also ends after
   40 failures in total (10 × attempts), so a long fallback chain cannot run for ever.

**128b/132b** (UHBR10, UHBR13.5, UHBR20): send 128b/132b TPS1 and set DPCD 0x102 = 1; read the sink's interval
(DPCD 0x2216: (value + 1) × unit, unit bit set = 1 ms, clear = 2 ms, at most 256 ms), read the requested TX FFE
presets, apply them, send TPS2 and write 0x102 = 2 together with the presets in one AUX write. Channel EQ loop: wait
the interval, read status and new presets (and re-read the interval); done when every lane has EQ done; fail after
20 loops or when the sink reports `LT_FAILED`; otherwise apply the presets and loop. Then poll for
`EQ_INTERLANE_ALIGN_DONE` every 2.5 ms, with all waits since the start of EQ limited to 400 ms. Then CDS (clock data
switch, TPS2_CDS) polled every 2.5 ms, limit (repeaters + 1) × 20 ms. Uses the HPO encoders (section 12.13).

**Fallback order** (link rate × lanes): 4×UHBR20, 4×UHBR13.5, 2×UHBR20, 4×UHBR10, 2×UHBR13.5, 4×HBR3, 1×UHBR20, 2×UHBR10,
4×HBR2, 1×UHBR13.5, 2×HBR3, 1×UHBR10, 2×HBR2, 4×HBR, 1×HBR3, 4×RBR, 1×HBR2, 2×HBR, 2×RBR, 1×HBR, 1×RBR. A CR failure
lowers the rate first, then the lane count (to the number of lanes that achieved CR); an EQ failure lowers the lane
count first, then the rate (with the maximum lane count).

### 12.13 HPO (HDMI FRL from DCN 3.0, 128b/132b DP from DCN 3.1)

Which parts have which HPO engine: one HPO FRL stream and link encoder on DCN 3.0, 3.0.2, 3.0.3, 3.1.x, 3.2, 3.2.1,
3.5, 3.5.1, 3.6, 4.0.1, 4.2 and 6.0, none on DCN 3.0.1 (Van Gogh); HPO DP engines from DCN 3.1 (counts in section 1.2).
`OTG_CONTROL.OTG_OUT_MUX` routes the OTG: 0 = DIO, 1 = HPO FRL, 2 = HPO DP (DCN 4.0.1: 1 is reserved and 2 selects
the HPO for both).

The HPO DP stream encoder (`DP_STREAM_ENC*`, `DP_SYM32_ENC*`) maps a stream into 128b/132b symbols; the HPO DP link
encoder (`DP_LINK_ENC*`, `DP_DPHY_SYM32_*`) drives the PHY with 32-bit symbols and handles the time-slot allocation
for MST (`DP_DPHY_SYM32_SAT_*`). Their clocks: SYMCLK32 per stream encoder (`SYMCLK32_SE_CNTL` {`SYMCLK32_SE<n>_SRC_SEL`,
`SYMCLK32_SE<n>_EN`}) and per link encoder (`SYMCLK32_LE_CNTL`), and DPSTREAMCLK (`DPSTREAMCLK_CNTL.DPSTREAMCLK_PIPE<n>_EN`)
from the DTBCLK DTO. HDMI FRL (HDMI 2.1 fixed rate link) uses the HPO FRL link encoder (`HDMI_LINK_ENC*`,
`HDMI_FRL_ENC_CONFIG*`) and stream encoder (`HDMI_STREAM_ENC*`, `HDMI_TB_ENC*`); FRL link training is driven over
SCDC. The register sets are in the companions; the full sequences are in
[DisplayCore.Sequences.md](DisplayCore.Sequences.md): section 1 (128b/132b DP: link and stream encoder enable,
MSA, SDPs, PPS, audio, VC payload and ACT, DCCG clocks) and section 2 (HDMI FRL: SCDC registers, rate table, training
loop, fallback, encoder enable, info packets, CVTEM PPS, audio N/CTS).

### 12.14 AUX channel

**Acquire** (when the DMCU/DMUB may also use AUX): if `AUX_CONTROL.AUX_EN` = 0, set it (and on parts with
`AUX_RESET`, pulse it: set `AUX_RESET` = 1, wait `AUX_RESET_DONE` = 1 (within 11 µs), clear it, wait `AUX_RESET_DONE` =
0); set `AUX_ARB_CONTROL.AUX_SW_USE_AUX_REG_REQ` = 1; the engine is ours when `AUX_ARB_CONTROL.AUX_REG_RW_CNTL_STATUS`
= 1 (2 = DMCU owns it). **Release**: `AUX_SW_DONE_USING_AUX_REG` = 1, `AUX_SW_USE_AUX_REG_REQ` = 0.

**Init** (done as part of link-encoder init):

1. DCN 2.0, 3.0, 3.2, 4.0.1 (not DCN 3.1.x/3.5.x, whose DMUB reads these from the VBIOS itself): if the VBIOS has a
   display golden table (`dc_golden_table_ver` > 0; DCN 2.0 only), write its `AUX_DPHY_RX_CONTROL0`,
   `AUX_DPHY_TX_CONTROL` and `AUX_DPHY_RX_CONTROL1` values; otherwise `AUX_DPHY_RX_CONTROL0` = 0x103D1110 (start window
   1, receive window 1, half-symbol detect length 1, transition filter on, allow-below-threshold start and stop on,
   phase detect length 3, detection threshold 1) and `AUX_DPHY_TX_CONTROL` = 0x00021C7A. All DCN 2.0+ then set
   `TMDS_CTL_BITS.TMDS_CTL0` = 1.
2. `AUX_CONTROL` {`AUX_HPD_SEL` = HPD line, `AUX_LS_READ_EN` = 0}.
3. `AUX_DPHY_RX_CONTROL0.AUX_RX_RECEIVE_WINDOW`: the DCN code writes 0, the DCE code writes 1, and both describe the
   value as the 1/4 window, the largest allowed (the encodings may differ between DCE and DCN; each value is the one the
   reference driver uses for that family).

Timeout `AUX_DPHY_RX_CONTROL1` {`AUX_RX_TIMEOUT_LEN` <= 127, `AUX_RX_TIMEOUT_LEN_MUL` 0..3 = ×8/16/32/64 µs}: pick the multiplier by range
(<= 1016 µs: 0, <= 2032: 1, <= 4064: 2, else 3), length = timeout / unit. Default length 69 with multiplier 0 (552 µs); 3200 µs with LTTPRs.

**Transaction:**

1. Acknowledge PHY calibration errors: pulse `AUXN_IMPCAL`/`AUXP_IMPCAL` `..._CALOUT_ERROR_AK` (where present).
2. `AUX_INTERRUPT_CONTROL.AUX_SW_DONE_ACK` = 1; wait `AUX_SW_STATUS.AUX_SW_DONE` = 0.
3. `AUX_SW_CONTROL` {`AUX_SW_START_DELAY` (0), `AUX_SW_WR_BYTES` = 4 header bytes if length > 0, else 3, plus the data
   bytes for a write}.
4. Header through `AUX_SW_DATA`: first write {`AUX_SW_INDEX` = 0, `AUX_SW_DATA_RW` = 0, `AUX_SW_AUTOINCREMENT_DISABLE`
   = 1, `AUX_SW_DATA` = command << 4 | address[19:16]}, then with auto-increment: address[15:8], address[7:0],
   length - 1 (only if length > 0), then the data bytes. Command codes: native write 0x8, read 0x9 (byte = code << 4:
   0x80/0x90); I2C over AUX write 0x0, read 0x1, write-status request 0x2, with MOT (middle of transaction) set:
   0x4/0x5/0x6.
5. `AUX_SW_CONTROL.AUX_SW_GO` = 1.
6. Wait for `AUX_SW_DONE` (or the SW_DONE interrupt, source 0x10), timeout 6 × the RX timeout. Check
   `AUX_SW_STATUS`: `AUX_SW_HPD_DISCON` → sink gone; `AUX_SW_RX_TIMEOUT_STATE`/`AUX_SW_RX_TIMEOUT` → timeout;
   `AUX_SW_RX_INVALID_STOP`, `_RECV_NO_DET`, `_RECV_INVALID_H`, `_RECV_INVALID_L` → invalid reply.
   `AUX_SW_REPLY_BYTE_COUNT` = reply bytes including the reply code.
7. Read back: write {`AUX_SW_INDEX` = 0, `AUX_SW_AUTOINCREMENT_DISABLE` = 1, `AUX_SW_DATA_RW` = 1}, then each read of
   `AUX_SW_DATA` returns the next byte in `AUX_SW_DATA`: first the reply code (byte >> 4: AUX ACK 0, AUX NACK 1, AUX
   DEFER 2, I2C NACK 4, I2C DEFER 8), then the data.

**Retries**: up to 7 attempts in total; AUX DEFER retried at least 7 times and until a 50 ms defer budget is used;
I2C DEFER 7 times; invalid replies 2 times (with 400 µs waits); timeouts 3 times; a write-status poll after an I2C
write waits 300 µs between polls; DPIA (USB4) defers wait 4 ms.

### 12.15 Hot plug

- Per HPD pin: `DC_HPD_CONTROL.DC_HPD_EN` = 1; debounce `DC_HPD_TOGGLE_FILT_CNTL` {`DC_HPD_CONNECT_INT_DELAY`,
  `DC_HPD_DISCONNECT_INT_DELAY`} in units of 10 ms (the same programming on DCE and every DCN). Values per connector:
  DVI, HDMI and HDMI FRL 500 ms connect / 100 ms disconnect (fields 50 / 10); DP and DP MST 80 ms / 0 (fields 8 / 0:
  shorter values let passive DP-to-HDMI dongles bounce, 500 ms hides a 100 ms MST/SST switch pulse); eDP and LVDS: leave
  the filter unprogrammed.
- State: `DC_HPD_INT_STATUS.DC_HPD_SENSE_DELAYED` (bit 4) = debounced connected; `DC_HPD_SENSE` (bit 1) raw.
- Interrupt: `DC_HPD_INT_CONTROL` {`DC_HPD_INT_ACK` bit 0, `DC_HPD_INT_POLARITY` bit 8, `DC_HPD_INT_EN` bit 16,
  `DC_HPD_RX_INT_ACK` bit 20, `DC_HPD_RX_INT_EN` bit 24}. After a connect/disconnect interrupt: write the ack, then set
  the polarity to the opposite of the current sense (`DC_HPD_INT_POLARITY` = !`DC_HPD_SENSE_DELAYED`) so the next
  change interrupts. HPD RX (short pulse, DP sink IRQ) uses the RX bits.
- On a DP short pulse, read DPCD 0x200..0x205 and 0x2002..0x2005 (ESI) for link status, MST sideband and CP IRQs.
- On connect: read EDID over DDC (I2C address 0x50, segment pointer 0x30) or AUX I2C; for DP read the DPCD receiver
  capabilities (0x000..0x00F, extended at 0x2200), LTTPR capabilities (0xF0000..), then train.

## 13. Video and other engines

### 13.1 Display writeback (DWB, DCN 2.0+)

DWB takes the output of an OPP (`MPC_DWB0_MUX.MPC_DWB0_MUX` selects the MPC tree or OTG) and writes it to memory
through MMHUBBUB/MCIF_WB: `DWB_ENABLE_CLK_CTRL`, `DWB_SOURCE_SELECT` (OTG), `CNV_*` (source size, format, window), the
writeback scaler `WBSCL_*` (coefficient RAM like the DSCL), output gamma (`DWB_OGAM_*`, DCN 3), and in MCIF_WB the
buffer addresses (`MCIF_WB_BUF_<n>_ADDR_Y/C`, pitch, `MCIF_WB_BUFMGR_*`, arbitration and watermarks). Up to 4 buffers
rotate. Register tables are in the companions; the enable, update and disable order, the DCN 2.0 and DCN 3.0 DWB
programming, the MCIF_WB buffer and arbitration values, and the DCN 3.0 cache warm-up are in
[DisplayCore.Sequences.md](DisplayCore.Sequences.md) section 3.

### 13.2 VGA

The legacy VGA engine shares the display; it is disabled at init (section 7.2 step 2).

## 14. Interrupts

All display interrupts arrive through the GPU's IH ring ([AmdgpuCore.md](AmdgpuCore.md)).

- **DCE 6 to 11**: IH client 0 (legacy), source ids from the VISLANDS30 table (DCE 8 to 11): D1..D6 vertical update
  7, 9, 11, 13, 15, 17 (`*_V_UPDATE_INT`); page flip 8, 10, ..., 18 (`*_GRPH_PFLIP`); vertical interrupt 0 of each
  CRTC 19..24, used as vblank on DCE 8 and later (the table lists ext id 7, but the source id alone identifies the
  CRTC); hot plug 42 with ext id 0..5 = HPD1..6 and ext id 6..11 = HPD RX 1..6 (the ext id is needed here). DCE 6
  uses the D1..D6 VBLANK sources 1..6 (source = 1 + CRTC) for vblank instead of the vertical interrupt. DCE 12
  (Vega) uses the same source ids on IH client `SOC15_IH_CLIENTID_DCE`. Full list:
  [DisplayCore.Tables.md](DisplayCore.Tables.md) section 3.2.
- **DCN**: IH client `SOC15_IH_CLIENTID_DCE` (0x04), source ids from the DCN 1.0 table (same for later versions): VUPDATE_NO_LOCK of OTG n =
  0x57 + n; OTG VSTARTUP D1..D6 = 0x3C..0x41; OTG vertical interrupt 0 of OTG1..6 = 0x1E, 0x1F, ... (context id 6); HUBP n flip = 0x4F + n;
  HPD 0x09 (context 0..5 = HPD1..6, 6..11 = HPD RX 1..6); AUX SW done 0x10; DMCUB outbox (low priority) 0x68 (context 8); DMCU 5, ABM 6.
  Full list: Tables section 3.1.
- **Which ones to use (DCN)**: the reference driver of this version takes vblank and flip completion from the single
  VUPDATE_NO_LOCK interrupt per OTG (it fires where double-buffered registers latch, so a flip is complete when it
  fires and `SURFACE_FLIP_PENDING` reads 0); it does not use VSTARTUP or the HUBP flip interrupt. It also registers
  HPD/HPD RX, the DMCUB outbox and (for secure display only) the OTG vertical interrupt 0.
- **Enable and acknowledge** (DCN):

| Interrupt | Enable | Acknowledge |
|---|---|---|
| vblank (VSTARTUP) | `OTG_GLOBAL_SYNC_STATUS.VSTARTUP_INT_EN` | `OTG_GLOBAL_SYNC_STATUS.VSTARTUP_EVENT_CLEAR` = 1 |
| VUPDATE (no lock) | `OTG_GLOBAL_SYNC_STATUS.VUPDATE_NO_LOCK_INT_EN` | `VUPDATE_NO_LOCK_EVENT_CLEAR` = 1 |
| vertical line 0 | `OTG_VERTICAL_INTERRUPT0_CONTROL.OTG_VERTICAL_INTERRUPT0_INT_ENABLE` | `..._CLEAR` = 1 |
| flip | `DCSURF_SURFACE_FLIP_INTERRUPT.SURFACE_FLIP_INT_MASK` | `SURFACE_FLIP_CLEAR` = 1 |
| HPD | `DC_HPD_INT_CONTROL.DC_HPD_INT_EN` | `DC_HPD_INT_ACK` = 1 (then flip polarity) |
| HPD RX | `DC_HPD_RX_INT_EN` | `DC_HPD_RX_INT_ACK` = 1 |
| AUX done | `AUX_INTERRUPT_CONTROL` {`AUX_SW_DONE_INT[0]` status, `AUX_SW_DONE_ACK[1]`, `AUX_SW_DONE_MASK[2]`}; the reference driver never enables it and polls `AUX_SW_STATUS.AUX_SW_DONE` instead (radeon does the same with the identical layout, bits 0/1/2). The AMD RV630 register guide documents the same three-bit layout for `DC_I2C_INTERRUPT_CONTROL` with the mask bit meaning 1 = interrupt enabled; the AUX mask is taken to follow it (section 19 lists it as a hardware test) | `AUX_SW_DONE_ACK` = 1 (written before every transaction) |
| DMCUB outbox | `DMCUB_INTERRUPT_ENABLE.DMCUB_OUTBOX1_READY_INT_EN` (DCN 3.1+ interrupt table) | `DMCUB_INTERRUPT_ACK.DMCUB_OUTBOX1_READY_INT_ACK` = 1 |

- **Enable and acknowledge** (DCE): flip `GRPH_INTERRUPT_CONTROL.GRPH_PFLIP_INT_MASK` / `GRPH_INTERRUPT_STATUS.
  GRPH_PFLIP_INT_CLEAR`; vertical update `CRTC_INTERRUPT_CONTROL.CRTC_V_UPDATE_INT_MSK` / `CRTC_V_UPDATE_INT_STATUS.
  CRTC_V_UPDATE_INT_CLEAR`; line interrupt `CRTC_VERTICAL_INTERRUPT0_CONTROL`; HPD as above.
- **Order**: on the vblank/VUPDATE interrupt, read the frame counter and complete flips whose `SURFACE_FLIP_PENDING`
  is now 0 (with variable refresh active on DCE, vblank handling is deferred to VUPDATE, after the front porch, so the
  timestamp is valid); on HPD schedule detection after acking; on outbox read all notifications.

## 15. Power, clocks, thermal, reset

### 15.1 Display clocks

| Clock | Meaning |
|---|---|
| DISPCLK | display core clock; OTG and DSC logic; from DENTIST |
| DPPCLK | per-pipe DPP clock; DENTIST plus per-pipe DTO (DCN 2+) |
| DCFCLK | display controller fabric clock (HUBBUB/HUBP side); set by the SMU |
| DCFCLK deep sleep | minimum DCFCLK when idle |
| DPREFCLK | DP reference for DTOs |
| DTBCLK | reference for 128b/132b DP and FRL DTOs (DCN 3.1+) |
| SOCCLK, FCLK, UCLK (memory) | fabric and memory clocks; display requests minimums |
| PHYCLK, SYMCLK | per-PHY link clocks |

- **DENTIST** (DCN): a divider ID (DID) selects a divider counted in quarter steps (q = 4 × divider): 0x08 <= DID <
  0x40: q = DID (dividers 2.00 to 15.75 in steps of 0.25); 0x40 <= DID < 0x60: q = 64 + 2 × (DID - 0x40) (16.0 to
  31.5, steps of 0.5); 0x60 <= DID < 0x7E: q = 128 + 4 × (DID - 0x60) (32 to 61); 0x7E, 0x7F: q = 248 + 264 × (DID -
  0x7E) (62, 128). Clock = 4 × VCO / q. To pick a DID, take q = floor(4 × VCO / target) and the DID at or below it
  (so the clock is at least the target), capped at 0x7F. DID range 0x08..0x7F. VCO from the VBIOS (default 3.6 GHz).
  DCN 2.x program DISPCLK: write `DENTIST_DISPCLK_CNTL.DENTIST_DISPCLK_WDIVIDER` = DID, wait
  `DENTIST_DISPCLK_CHG_DONE` = 1 (50 µs × 2000); DPPCLK the same with `DENTIST_DPPCLK_WDIVIDER` and
  `DENTIST_DPPCLK_CHG_DONE` (5 µs × 100); DISPCLK is always written before DPPCLK.
  Moving DISPCLK to or from DID 127 (the slowest divider) needs a FIFO correction in every active stream (each OTG
  that drives a DIG stream encoder), or the output is corrupted. Read the current DID from
  `DENTIST_DISPCLK_CNTL.DENTIST_DISPCLK_WDIVIDER`, then:
  1. Leaving 127: for each such OTG, N = `DIG_FIFO_STATUS.DIG_FIFO_CAL_AVERAGE_LEVEL` (of its stream encoder) / 4
     (integer); set `DISPCLK_FREQ_CHANGE_CNTL.DCCG_FIFO_ERRDET_OVR_EN` = 1; N - 4 times drop a pixel; set
     `DCCG_FIFO_ERRDET_OVR_EN` = 0.
  2. Entering 127: first write DID 126 and wait `DENTIST_DISPCLK_CHG_DONE` = 1 (50 µs × 2000); then for each such OTG,
     with N as above and `DCCG_FIFO_ERRDET_OVR_EN` = 1, add a pixel 12 - N times, then clear `DCCG_FIFO_ERRDET_OVR_EN`.
  3. Write the target DID and wait as usual.
  Dropping (adding) one pixel: write `OTG<n>_PIXEL_RATE_CNTL` with `OTG<n>_ADD_PIXEL` = 0 and `OTG<n>_DROP_PIXEL` =
  0, then set `OTG<n>_DROP_PIXEL` (`OTG<n>_ADD_PIXEL`) = 1. DCN 3.2 runs the same steps, but there the SMU owns
  DENTIST: step 2 asks the SMU for the DID-126 clock (`SetHardMinByFreq` with PPCLK_DISPCLK and 4 × VCO / q(126),
  in MHz rounded down) instead of writing the divider; only a debug override writes DID 126 directly (if it does
  not already read 126). `DENTIST_DISPCLK_CNTL.DENTIST_DISPCLK_CHG_MODE` = 2
  selects ramping changes (DCN 3.2+).
- **APU (SMU mailbox)**: MP1 `C2PMSG_67` (dword 0x283 within MP1 segment 0) = message, `C2PMSG_83` (0x293) = argument,
  `C2PMSG_91` (0x29B) = response. Send: wait until the response register is non-zero (previous message done; give up
  if it stays 0), write 0 to the response, write the argument, write the message id, poll the response every 10 µs up
  to 200000 times (2 s). A returned value, if any, is read back from `C2PMSG_83`. After a 0xFF (failed) response
  write 1 (OK) to the response register so that the next message does not wait on it.
  Responses: 1 OK, 0xFF failed, 0xFE unknown command, 0xFD rejected (prerequisite), 0xFC rejected (busy). Message ids
  per APU in [DisplayCore.Tables.md](DisplayCore.Tables.md) section 4 (for example DCN 3.1: 0x4 SetDispclkFreq (MHz),
  0x6 SetDppclkFreq, 0x7 SetHardMinDcfclkByFreq, 0x8 SetMinDeepSleepDcfclk, 0xB SetDisplayCount, 0x12
  SetDisplayIdleOptimizations, 0x15/0x16 Allow/Disallow Z-states, 0x17 SetDtbClk; 0xE/0xF and 0x10/0x11 transfer the
  watermark table).
- **dGPU (DCN 3.0+, SMU mailbox)**: message register dword 0x1628A, argument 0x16273, response 0x16274 (absolute,
  DCN 3.0, 3.2, 4.0.1; DCN 6.0 uses its own DALSMC mailbox: message 0x162A2, response 0x162A3, four arguments
  0x162A4..0x162A7, with its own message set, in [DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 5.1), the same
  sequence (wait for a non-zero response, 10 µs × 200000; write 0 to the response, the argument, then the message id;
  wait again) and result codes; a returned value is read back from the argument register, and the dGPU path does not
  rewrite the response after a failure. `SetHardMinByFreq` / `SetHardMaxByFreq` argument = clock id << 16 | MHz;
  `GetDpmFreqByIndex` = clock id << 16 | level; `GetDcModeMaxDpmFreq` = clock id << 16. Clock ids (PPCLK): DCN 3.0:
  0 GFXCLK, 1 SOCCLK, 2 UCLK, 3 FCLK, 4 DCLK0, 5 VCLK0, 6 DCLK1, 7 VCLK1, 8 DCEFCLK, 9 DISPCLK, 10 PIXCLK, 11 PHYCLK,
  12 DTBCLK; DCN 3.2: 0 GFXCLK, 1 SOCCLK, 2 UCLK, 3 FCLK, 4 DCLK0, 5 VCLK0, 6 DCLK1, 7 VCLK1, 8 DISPCLK, 9 DPPCLK, 10
  DPREFCLK, 11 DCFCLK, 12 DTBCLK; DCN 4.0.1: 0 GFXCLK, 1 SOCCLK, 2 UCLK, 3 FCLK, 4 DCLK0, 5 VCLK0, 6 DISPCLK, 7 DPPCLK,
  8 DPREFCLK, 9 DCFCLK, 10 DTBCLK. `SetDisplayRefreshFromMall` (DCN 3.0) argument = cache timer scale << 7 | delay << 1
  | enable. Message ids: Tables section 4.
- **DCN 2.0 (Navi 1x)**: display clock requests go through the SMU driver (SMU 11 messages, see
  [FirmwarePspSmu.md](FirmwarePspSmu.md)), not a display mailbox.
- **DCE**: DISPCLK and DPREFCLK through the VBIOS `SetDCEClock` (or `SetDisplayEngineClock`); minimum memory and
  engine clocks through the power-play SMU interface.
- **Order**: raise clocks before a mode/plane change that needs more, lower them after the change has latched.

### 15.2 DCCG

- DPP DTO (DCN 2+): `DPPCLK_DTO_PARAM[n]` {`DPPCLK<n>_DTO_PHASE` = ceil(255 × requested / DPPCLK reference),
  `DPPCLK<n>_DTO_MODULO` = 0xFF}, phase capped at 0xFF; `DPPCLK_DTO_CTRL.DPPCLK<n>_DTO_ENABLE` = 1. When the pipe
  requests no DPPCLK (pipe off), only clear `DPPCLK<n>_DTO_ENABLE`.
- Timer dividers (DCN 2.0, values for a 100 MHz reference): `MICROSECOND_TIME_BASE_DIV` = 0x00120264,
  `MILLISECOND_TIME_BASE_DIV` = 0x001186A0, `DISPCLK_FREQ_CHANGE_CNTL` = 0x0E01003C, `REFCLK_CNTL` = 0 (where it exists).
  Fields: `MICROSECOND_TIME_BASE_DIV[6:0]` = reference MHz (0x64 = 100), `XTAL_REF_DIV[14:8]`, `XTAL_REF_SEL[16]`,
  `XTAL_REF_CLOCK_SOURCE_SEL[17]`, `MICROSECOND_TIME_BASE_CLOCK_SOURCE_SEL[20]`; `MILLISECOND_TIME_BASE_DIV[16:0]` =
  reference kHz (0x186A0 = 100000), `MILLISECOND_TIME_BASE_CLOCK_SOURCE_SEL[20]`. DCN 2.1 (48 MHz
  reference): 0x00120230 and 0x0010BB80 (0x30 = 48, 0xBB80 = 48000), with the DCN 2.0 `DISPCLK_FREQ_CHANGE_CNTL`, and
  skipped entirely when the S0i3 marker is present (section 16).
- Clock gating: `DCCG_GATE_DISABLE_CNTL`, `DCCG_GATE_DISABLE_CNTL2` (and 3..6 where present) = 0 allows gating; all
  ones forces clocks on. `DC_MEM_GLOBAL_PWR_REQ_CNTL.DC_MEM_GLOBAL_PWR_REQ_DIS`.
- Pixel rate: `OTG<n>_PIXEL_RATE_CNTL` {`OTG<n>_PIXEL_RATE_SRC` (DCE), `DP_DTO<n>_ENABLE`, `PIPE<n>_DTO_SRC_SEL`,
  `OTG_ADD_PIXEL`, `OTG_DROP_PIXEL`}; DCN 3.2+ `OTG_PIXEL_RATE_DIV` {`OTG<n>_PIXEL_RATE_DIVK1`, `_DIVK2`} for
  two/four pixels per clock.
- Symbol clocks (DCN 3.1+): `PHY<x>SYMCLK_CLOCK_CNTL` {`PHY<x>SYMCLK_FORCE_EN`, `_FORCE_SRC_SEL`}; `SYMCLK32_SE_CNTL`,
  `SYMCLK32_LE_CNTL`; `DPSTREAMCLK_CNTL`; `HDMISTREAMCLK_CNTL` {`HDMISTREAMCLK0_SRC_SEL` 0 refclk / 1 DTBCLK,
  `HDMISTREAMCLK0_DTO_FORCE_DIS` = 1}; `HDMICHARCLK_CLOCK_CNTL` {EN, SRC_SEL}. DCN 3.1 init: route every symclk32
  stream-encoder clock to refclk and disable it.
- `DCCG_AUDIO_DTO_SOURCE` (section 12.11).

### 15.3 Power gating

| Version | Domain → block |
|---|---|
| DCN 1.0 | DOMAIN0/2/4/6 = HUBP0..3, DOMAIN1/3/5/7 = DPP0..3 |
| DCN 2.0 to 3.0.x | DOMAIN 2n = HUBP n, 2n + 1 = DPP n (n = 0..5); DOMAIN16..21 = DSC0..5 |
| DCN 3.5/3.6 | DOMAIN0..3 = HUBP+DPP 0..3 together; DOMAIN16..19 = DSC0..3; DOMAIN22 = IO clocks; DOMAIN23 = display memories (the driver only reads its status; DWB has no domain of its own and is only tracked); DOMAIN24 = planes/OTG (MPCC, OPP, OPTC); DOMAIN25 = HPO |

Gate: `DC_IP_REQUEST_CNTL.IP_REQUEST_EN` = 1 (restore after); `DOMAIN<n>_PG_CONFIG.DOMAIN<n>_POWER_GATE` = 1 (off) or 0 (on); wait
`DOMAIN<n>_PG_STATUS.DOMAIN<n>_PGFSM_PWR_STATUS` = 2 (off) or 0 (on): every 1 µs up to 1000 (DCN 2.x/3.x; DCN 3.5 HPO, IO-clock and
plane/OTG domains) or 10000 (DCN 3.5 HUBP/DPP and DSC). Skip if `DOMAIN<n>_POWER_FORCEON` = 1 (DCN 3.5). On DCN 3.5+ the IO-clock, plane/OTG
and HPO domains are also controlled by DMUB in idle states. DCE: through the VBIOS `EnableDispPowerGating`.

### 15.4 Stutter and self-refresh

`DCHUBBUB_ARB_DRAM_STATE_CNTL` {`DCHUBBUB_ARB_ALLOW_SELF_REFRESH_FORCE_VALUE`, `..._FORCE_ENABLE`,
`DCHUBBUB_ARB_ALLOW_PSTATE_CHANGE_FORCE_VALUE`, `..._FORCE_ENABLE`}: forcing "allow self refresh" off disables stutter;
clearing the force bits lets the watermarks decide. Stutter efficiency also depends on the DET size and compressed
buffer.

### 15.5 Idle power (IPS, Z-states, PSR, Replay)

- APUs from DCN 2.1 allow Z-states (Z9/Z10: display powered down while PSR keeps the panel image) through SMU
  messages `AllowZstatesEntry`/`DisallowZstatesEntry` and DMUB.
- DCN 3.5+ "IPS" (idle power states): the driver tells DMUB when the display is idle; DMUB powers down DCN (IPS1/IPS2)
  and restores it. Default policy: DCN 3.5/3.5.1/3.6: RCG in active, IPS2 when off; earlier versions: disabled. The
  driver must exit IPS (command or reg inbox0) before touching registers.
- PSR/PSR-SU/Replay: the panel keeps the last frame; the source turns off the link and pipes (section 10.5 commands,
  DPCD 0x170 PSR configuration, 0x2008 status).
- The PSR, Replay and IPS sequences (DPCD set-up, the content of the copy-settings commands, state codes, the IPS
  shared-state signal bits and the exit handshake with the SMU) are in [DisplayCore.Sequences.md](DisplayCore.Sequences.md)
  section 5; FAMS, SubVP and FAMS2 command content in section 6.

### 15.6 Suspend, resume and reset

- Suspend: disable streams (blank, disable OTG, PHY off, panel power off), power-gate pipes, stop DMUB (GPINT
  STOP_FW, then reset as in section 8.1) or put it in D3 (DMUB power state).
- Resume: repeat section 7 (DMUB reload and start), detect displays, restore the state.
- GPU reset: the display block is reset with the GPU; DMUB must be re-initialised afterwards (`DMCUB_SCRATCH0` is 0
  after reset). Hang detection: an OTG that does not move (`OTG_STATUS_POSITION` unchanged over a frame) or a DMUB
  inbox whose rptr stops moving.

### 15.7 Thermal

The display engine has no thermal sensor of its own; see the GPU documents.

## 16. Quirks and workarounds

| Condition | Workaround |
|---|---|
| Any OTG timing | Vertical front porch at least 1 line (2 when interlaced). |
| DCE command tables `EnableDispPowerGating` | Leave `CRTC_MASTER_UPDATE_MODE` at 2; write 0 afterwards. |
| DCE <= 11.0, non-DP PLL | Disable spread spectrum before programming the PLL. |
| DCN 2.1 DMCU | Renoir has both a DMCU and the DMCUB. The reference driver uses the DMCU (PSR/ABM through section 8.3) only when the DMCUB firmware version is 0 (development), 0x1 or 0x01000000 (the first public firmware builds); with any later DMCUB firmware the DMCU is not used and PSR/ABM go through DMUB commands. |
| Display IP 2.0.3 | The DMCU is never used (the driver forces it off); the part has 2 CRTCs, 2 HPD lines and 2 DIGs, and scatter-gather display is off unless explicitly requested. |
| DCN 2.1 S0i3 | The system BIOS writes `MICROSECOND_TIME_BASE_DIV` = 0x00120464 on S0i3 resume as a marker. (a) DCCG init: if the register reads 0x00120464, skip the DCCG timer init (so the marker survives); otherwise write the DCN 2.1 values (0x00120230, 0x0010BB80, 0x0E01003C for a 48 MHz reference). (b) Golden init (section 7.2 step 3): the reference driver runs the VBIOS golden init only when the marker reads 0x00120464 and skips it otherwise (its comments describe the marker as "golden init already done", which is the opposite; the code behaviour is what is stated here). |
| DCN 2.x/3.x DISPCLK DID 127 | Step through DID 126 and add or drop pixels (section 15.1). |
| DCE 6 | No dithering for 10 bpc or more. |
| DCN 3.0+ | Never enable MPC output rate control: write `MUX[opp]` {`MPC_OUT_RATE_CONTROL_DISABLE` = 1, `MPC_OUT_RATE_CONTROL` = 0} whenever a stream is enabled, ignoring the requested rate and flow-control settings (DCN 1.x/2.x MPCs have no such control in the reference driver). |
| DCN 3.1 Yellow Carp B0 | DMUB variant DCN31B, PHY mux C/D to F/G boot option. |
| DCN 3.1.x DMUB versions 4.0.0..4.0.58, 3.1.4 4.0.0..8.0.15 | Enable p-state sanity checks. |
| DCN 3.5/3.5.1/3.6/4.2/4.2.1 | DMUB boot options: `lower_hbr3_phy_ssc` = 1 (HBR3 spread spectrum lowered to 0.125%); `ips_sequential_ono` = 1 when `external_rev_id` > 0x10. The driver itself powers pipes on and off sequentially (`sequential_ono`) on DCN 3.5/3.6 parts whose internal revision is 0x40 or higher. |
| DIG_MODE readback | Decode `DIG_MODE` with the write codes (0 DP SST, 1 LVDS, 2 DVI, 3 HDMI, 5 DP MST). The DCN readback helper in the reference driver (1 = DP) is wrong; the write path, the VBIOS encoder modes and radeon's `ni_reg.h` agree on 0 = DP SST. |
| eDP | Keep the panel off 500 ms minimum (T12). |
| Static screen | Never set event bit 8 (range timing double-buffer update) in `OTG_STATIC_SCREEN_EVENT_MASK`. |
| DCN 2.0 DCC | Independent 128-byte blocks must be off for scan-out DCC (Navi 1x). |
| AUX | An LTTPR adds latency: use 3.2 ms AUX timeout once LTTPRs are present. |
| DCN 3.0 SubVP/MALL, FAMS | Firmware-assisted memory clock switching needs DMUB and the HW lock (section 10.4). |

## 17. Kernel-to-user interface

The Linux driver exposes the display through DRM KMS (atomic): CRTCs = OTGs, planes = HUBP/DPP pipes (primary,
overlay, cursor), connectors and encoders per link. Standard properties used: rotation, alpha, blend mode, zpos,
colour encoding/range, max bpc, colorspace, HDR output metadata, content type, content protection (HDCP), VRR
capable, broadcast RGB, colour format, scaling mode, panel type, DP subconnector, CRTC degamma/CTM/gamma LUTs and the
plane colour pipeline. AMD-specific properties: "underscan", "underscan hborder", "underscan vborder", "dither",
"audio", "adaptive backlight modulation", "coherent", "load detection", and per-plane `AMD_PLANE_DEGAMMA_LUT`,
`AMD_PLANE_HDR_MULT`, `AMD_PLANE_CTM`, `AMD_PLANE_SHAPER_LUT`, `AMD_PLANE_BLEND_LUT` (with `_SIZE` companions). Surfaces
are described by DRM format modifiers (AMD modifiers encode the GFX swizzle mode, DCC layout and pipe/bank parameters,
section 9.3). Debug interfaces (debugfs: link settings, PSR state, DMUB trace, CRC) are not part of a stable ABI.

## 18. Implementation checklist

1. Identify the display version (section 1.1) and read the VBIOS display object table and firmware info.
2. Map the register BAR; build the segment base table; verify a known register (for example `DMCUB_CNTL` or a DCE
   `CRTC_STATUS`) reads plausibly.
3. DCN 2.1+: load and start DMUB (section 8.1); check `DMCUB_SCRATCH0` and send a GPINT (version query) to prove the
   GPINT path; then a NULL ring command to prove inbox1.
4. Run init (section 7); confirm no OTG runs (or keep the firmware's) and every pipe is power gated.
5. HPD and AUX/DDC: detect a monitor, read EDID and DPCD.
6. Light one display at its preferred mode with one plane (section 7.3): fixed watermarks, large DET. Verify with the
   OPP CRC registers and a test pattern (DPG colour squares) before trying a framebuffer.
7. Page flips with the flip interrupt and vblank (VSTARTUP) interrupt.
8. Cursor.
9. DP link training at all rates and lane counts; fallback; HDMI with scrambling above 340 MHz; audio.
10. Multiple displays; MST; bandwidth model; clock changes.
11. Scaling and overlay planes, colour management.
12. DSC, ODM; 128b/132b; DRR; PSR/Replay; IPS; ABM; suspend/resume.

## 19. Open gaps

Unknown, with what was searched and how to settle it. Each item carries its class: *needs a hardware test*
(documented behaviour recorded, only a run can confirm), *no public source*, *not needed by a driver* (hardware or
firmware internals a driver works without), or *not attempted* (a documentation task on sources that exist).

- **Field access types** (needs a hardware test). The register headers give offsets and masks only; read/write/read-only is inferred from
  field names in the companions. Searched: the Linux register headers, mesa, the radeon headers, and the AMD register
  guides on x.org (which give access types, but only for R5xx/R6xx-era blocks, not DCE 6+ or DCN). Settle per field by
  writing the complement of the read value and reading back (skipping fields with side effects such as `*_ACK`,
  `*_RESET`, `*_GO`, `*_UPDATE_LOCK`).
- **Firmware-internal behaviour** (not needed by a driver). What DMUB does inside each PSR, Replay, IPS, FAMS and SubVP state (which registers
  it writes, its timing) is in the firmware, not in any source tree; the driver side (what is sent, in what order,
  what is polled) is in [DisplayCore.Sequences.md](DisplayCore.Sequences.md) sections 5 and 6. Observing it needs a
  register trace on hardware while the feature runs. A driver does not need it: it only sends the commands and
  polls the states described there; the behaviour inside is the firmware image's.
- **HDMI FRL audio N values above 12 Gb/s** (no public source). The driver's N/CTS table stops at the 12 Gb/s
  character clock (sequences companion section 2.5); the recommended N for 16, 20 and 24 Gb/s is in the HDMI 2.1
  specification, which is licensed, not public. CTS follows from N by the ACR relation given there, so a driver can
  choose N itself; whether a particular sink accepts the choice needs a hardware run.
- **Driver-behaviour items** (no public source) whose hardware reason no source gives: the DCN 2.1 S0i3 marker decision (section 16),
  `CURSOR0_CHUNK_HDL_ADJUST` = 3 (no unit given), and the DMCUB firmware-version cut-off for using the DMCU on DCN 2.1
  (a policy about early firmware builds). The Linux tree is a shallow checkout, so the commit history that might
  explain them was not available.
- **DCN 6.0 and the bandwidth model**: their own gaps are listed, with the same classes, in
  [DisplayCore.Dcn60.md](DisplayCore.Dcn60.md) section 19 (segment 3 base and DALSMC return units: needs a hardware
  test; static bounding box and IP capabilities: no public source; PMFW internals: not needed by a driver) and
  [DisplayCore.Dml.md](DisplayCore.Dml.md) section 12 (prefetch, DET, swath, ODM/MPC and clock-selection formulas:
  not attempted; `otg_vline_time_ticks`: not needed by a driver).
- The companion register tables were machine-checked against the register headers (offsets, segments, instance
  counts and field masks of 53805 register instances, including the diff sections) and the DMUB companion against
  `dmub_cmd.h` (enums, constants, and the sizes and offsets of 304 structures, by compiling them). The DCN 6.0
  register companion was checked the same way against `dcn_6_0_0_*.h` and `dpcs_6_0_0_*.h` (1621 rows, 4669
  register instances, 5333 field ranges).

### Needs a hardware test

Each item is class *needs a hardware test*. Documented by a source (or an analogous source) but only hardware can confirm:

1. **GC 11.0.3 display IP version.** The driver runs Navi 32 as DCN 3.2 (section 1.1), and the value must be 3.2.0 or
   3.2.1. Read the IP discovery table's DCE_HWIP entry on a Navi 32 board (RX 7700/7800) to learn which.
2. **`OTG_DISABLE_POINT_CNTL` = 2 on DCN 3.1+.** The R6xx guides call 2 reserved; DCN 3.1+ writes it. Clear
   `OTG_MASTER_EN` with the field at 1, 2 and 3 in turn and sample `OTG_STATUS_POSITION` and
   `OTG_CURRENT_MASTER_EN_STATE` until the OTG stops, to see where 2 stops it.
3. **`AUX_SW_DONE_MASK` polarity.** Taken from the RV630 `DC_I2C_INTERRUPT_CONTROL` (1 = enabled). Set the mask to 1,
   run one AUX transaction and check that the AUX-done IH source arrives (and does not with 0).
4. **3D LUT index order.** The driver passes the DRM cube (red fastest) to the hardware unchanged (sequences companion
   section 4.4). Load a LUT that maps only the red axis and check the output (OPP CRC or a capture) to confirm the
   hardware interprets the order the same way.
5. Everything else: nothing in this document or its companions has been tested on hardware, including the HDMI FRL,
   128b/132b, DWB, DPIA and IPS sequences.
