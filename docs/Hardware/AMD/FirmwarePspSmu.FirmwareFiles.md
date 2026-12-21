# AMD firmware, PSP and SMU: firmware file list

Generated from the firmware-name declarations in `linux/drivers/gpu/drm/amd` (Linux 7.4-rc7) by a script; see
[FirmwarePspSmu.md](FirmwarePspSmu.md) section 8 for the file formats, naming rules and load procedures. All names are
relative to the firmware root (`/lib/firmware` on Linux). The "Kind" column is derived from the name suffix.

## `amdgpu/amdgpu_device.c`

| File | Kind |
|---|---|
| `amdgpu/vega10_gpu_info.bin` | GPU info table |
| `amdgpu/vega12_gpu_info.bin` | GPU info table |
| `amdgpu/raven_gpu_info.bin` | GPU info table |
| `amdgpu/picasso_gpu_info.bin` | GPU info table |
| `amdgpu/raven2_gpu_info.bin` | GPU info table |
| `amdgpu/arcturus_gpu_info.bin` | GPU info table |
| `amdgpu/navi12_gpu_info.bin` | GPU info table |
| `amdgpu/cyan_skillfish_gpu_info.bin` | GPU info table |

## `amdgpu/amdgpu_discovery.c`

| File | Kind |
|---|---|
| `amdgpu/ip_discovery.bin` |  |
| `amdgpu/vega10_ip_discovery.bin` | IP discovery blob |
| `amdgpu/vega12_ip_discovery.bin` | IP discovery blob |
| `amdgpu/vega20_ip_discovery.bin` | IP discovery blob |
| `amdgpu/raven_ip_discovery.bin` | IP discovery blob |
| `amdgpu/raven2_ip_discovery.bin` | IP discovery blob |
| `amdgpu/picasso_ip_discovery.bin` | IP discovery blob |
| `amdgpu/arcturus_ip_discovery.bin` | IP discovery blob |
| `amdgpu/aldebaran_ip_discovery.bin` | IP discovery blob |

## `amdgpu/amdgpu_umsch_mm.c`

| File | Kind |
|---|---|
| `amdgpu/umsch_mm_4_0_0.bin` |  |

## `amdgpu/amdgpu_uvd.c`

| File | Kind |
|---|---|
| `amdgpu/tahiti_uvd.bin` | UVD |
| `amdgpu/verde_uvd.bin` | UVD |
| `amdgpu/pitcairn_uvd.bin` | UVD |
| `amdgpu/oland_uvd.bin` | UVD |
| `amdgpu/bonaire_uvd.bin` | UVD |
| `amdgpu/kabini_uvd.bin` | UVD |
| `amdgpu/kaveri_uvd.bin` | UVD |
| `amdgpu/hawaii_uvd.bin` | UVD |
| `amdgpu/mullins_uvd.bin` | UVD |
| `amdgpu/tonga_uvd.bin` | UVD |
| `amdgpu/carrizo_uvd.bin` | UVD |
| `amdgpu/fiji_uvd.bin` | UVD |
| `amdgpu/stoney_uvd.bin` | UVD |
| `amdgpu/polaris10_uvd.bin` | UVD |
| `amdgpu/polaris11_uvd.bin` | UVD |
| `amdgpu/polaris12_uvd.bin` | UVD |
| `amdgpu/vegam_uvd.bin` | UVD |
| `amdgpu/vega10_uvd.bin` | UVD |
| `amdgpu/vega12_uvd.bin` | UVD |
| `amdgpu/vega20_uvd.bin` | UVD |

## `amdgpu/amdgpu_vce.c`

| File | Kind |
|---|---|
| `amdgpu/vce_1_0_0.bin` |  |
| `amdgpu/bonaire_vce.bin` | VCE |
| `amdgpu/kabini_vce.bin` | VCE |
| `amdgpu/kaveri_vce.bin` | VCE |
| `amdgpu/hawaii_vce.bin` | VCE |
| `amdgpu/mullins_vce.bin` | VCE |
| `amdgpu/tonga_vce.bin` | VCE |
| `amdgpu/carrizo_vce.bin` | VCE |
| `amdgpu/fiji_vce.bin` | VCE |
| `amdgpu/stoney_vce.bin` | VCE |
| `amdgpu/polaris10_vce.bin` | VCE |
| `amdgpu/polaris11_vce.bin` | VCE |
| `amdgpu/polaris12_vce.bin` | VCE |
| `amdgpu/vegam_vce.bin` | VCE |
| `amdgpu/vega10_vce.bin` | VCE |
| `amdgpu/vega12_vce.bin` | VCE |
| `amdgpu/vega20_vce.bin` | VCE |

## `amdgpu/amdgpu_vcn.c`

| File | Kind |
|---|---|
| `amdgpu/raven_vcn.bin` | VCN |
| `amdgpu/picasso_vcn.bin` | VCN |
| `amdgpu/raven2_vcn.bin` | VCN |
| `amdgpu/arcturus_vcn.bin` | VCN |
| `amdgpu/renoir_vcn.bin` | VCN |
| `amdgpu/green_sardine_vcn.bin` | VCN |
| `amdgpu/aldebaran_vcn.bin` | VCN |
| `amdgpu/navi10_vcn.bin` | VCN |
| `amdgpu/navi14_vcn.bin` | VCN |
| `amdgpu/navi12_vcn.bin` | VCN |
| `amdgpu/sienna_cichlid_vcn.bin` | VCN |
| `amdgpu/navy_flounder_vcn.bin` | VCN |
| `amdgpu/vangogh_vcn.bin` | VCN |
| `amdgpu/dimgrey_cavefish_vcn.bin` | VCN |
| `amdgpu/beige_goby_vcn.bin` | VCN |
| `amdgpu/yellow_carp_vcn.bin` | VCN |
| `amdgpu/vcn_3_1_2.bin` |  |
| `amdgpu/vcn_4_0_0.bin` |  |
| `amdgpu/vcn_4_0_2.bin` |  |
| `amdgpu/vcn_4_0_3.bin` |  |
| `amdgpu/vcn_4_0_4.bin` |  |
| `amdgpu/vcn_4_0_5.bin` |  |
| `amdgpu/vcn_4_0_6.bin` |  |
| `amdgpu/vcn_4_0_6_1.bin` |  |
| `amdgpu/vcn_5_0_0.bin` |  |
| `amdgpu/vcn_5_0_1.bin` |  |
| `amdgpu/vcn_5_0_2.bin` |  |
| `amdgpu/vcn_5_3_0.bin` |  |
| `amdgpu/vcn_5_3_0_l.bin` |  |
| `amdgpu/vcn_5_3_0_p.bin` |  |

## `amdgpu/cik_sdma.c`

| File | Kind |
|---|---|
| `amdgpu/bonaire_sdma.bin` | SDMA |
| `amdgpu/bonaire_sdma1.bin` | SDMA1 |
| `amdgpu/hawaii_sdma.bin` | SDMA |
| `amdgpu/hawaii_sdma1.bin` | SDMA1 |
| `amdgpu/kaveri_sdma.bin` | SDMA |
| `amdgpu/kaveri_sdma1.bin` | SDMA1 |
| `amdgpu/kabini_sdma.bin` | SDMA |
| `amdgpu/kabini_sdma1.bin` | SDMA1 |
| `amdgpu/mullins_sdma.bin` | SDMA |
| `amdgpu/mullins_sdma1.bin` | SDMA1 |

## `amdgpu/gfx_v10_0.c`

| File | Kind |
|---|---|
| `amdgpu/navi10_ce.bin` | CP CE |
| `amdgpu/navi10_pfp.bin` | CP PFP |
| `amdgpu/navi10_me.bin` | CP ME |
| `amdgpu/navi10_mec.bin` | CP MEC |
| `amdgpu/navi10_mec2.bin` | CP MEC2 |
| `amdgpu/navi10_rlc.bin` | RLC |
| `amdgpu/navi14_ce_wks.bin` | CP CE (wks) |
| `amdgpu/navi14_pfp_wks.bin` | CP PFP (wks) |
| `amdgpu/navi14_me_wks.bin` | CP ME (wks) |
| `amdgpu/navi14_mec_wks.bin` | CP MEC (wks) |
| `amdgpu/navi14_mec2_wks.bin` | CP MEC2 (wks) |
| `amdgpu/navi14_ce.bin` | CP CE |
| `amdgpu/navi14_pfp.bin` | CP PFP |
| `amdgpu/navi14_me.bin` | CP ME |
| `amdgpu/navi14_mec.bin` | CP MEC |
| `amdgpu/navi14_mec2.bin` | CP MEC2 |
| `amdgpu/navi14_rlc.bin` | RLC |
| `amdgpu/navi12_ce.bin` | CP CE |
| `amdgpu/navi12_pfp.bin` | CP PFP |
| `amdgpu/navi12_me.bin` | CP ME |
| `amdgpu/navi12_mec.bin` | CP MEC |
| `amdgpu/navi12_mec2.bin` | CP MEC2 |
| `amdgpu/navi12_rlc.bin` | RLC |
| `amdgpu/sienna_cichlid_ce.bin` | CP CE |
| `amdgpu/sienna_cichlid_pfp.bin` | CP PFP |
| `amdgpu/sienna_cichlid_me.bin` | CP ME |
| `amdgpu/sienna_cichlid_mec.bin` | CP MEC |
| `amdgpu/sienna_cichlid_mec2.bin` | CP MEC2 |
| `amdgpu/sienna_cichlid_rlc.bin` | RLC |
| `amdgpu/navy_flounder_ce.bin` | CP CE |
| `amdgpu/navy_flounder_pfp.bin` | CP PFP |
| `amdgpu/navy_flounder_me.bin` | CP ME |
| `amdgpu/navy_flounder_mec.bin` | CP MEC |
| `amdgpu/navy_flounder_mec2.bin` | CP MEC2 |
| `amdgpu/navy_flounder_rlc.bin` | RLC |
| `amdgpu/vangogh_ce.bin` | CP CE |
| `amdgpu/vangogh_pfp.bin` | CP PFP |
| `amdgpu/vangogh_me.bin` | CP ME |
| `amdgpu/vangogh_mec.bin` | CP MEC |
| `amdgpu/vangogh_mec2.bin` | CP MEC2 |
| `amdgpu/vangogh_rlc.bin` | RLC |
| `amdgpu/dimgrey_cavefish_ce.bin` | CP CE |
| `amdgpu/dimgrey_cavefish_pfp.bin` | CP PFP |
| `amdgpu/dimgrey_cavefish_me.bin` | CP ME |
| `amdgpu/dimgrey_cavefish_mec.bin` | CP MEC |
| `amdgpu/dimgrey_cavefish_mec2.bin` | CP MEC2 |
| `amdgpu/dimgrey_cavefish_rlc.bin` | RLC |
| `amdgpu/beige_goby_ce.bin` | CP CE |
| `amdgpu/beige_goby_pfp.bin` | CP PFP |
| `amdgpu/beige_goby_me.bin` | CP ME |
| `amdgpu/beige_goby_mec.bin` | CP MEC |
| `amdgpu/beige_goby_mec2.bin` | CP MEC2 |
| `amdgpu/beige_goby_rlc.bin` | RLC |
| `amdgpu/yellow_carp_ce.bin` | CP CE |
| `amdgpu/yellow_carp_pfp.bin` | CP PFP |
| `amdgpu/yellow_carp_me.bin` | CP ME |
| `amdgpu/yellow_carp_mec.bin` | CP MEC |
| `amdgpu/yellow_carp_mec2.bin` | CP MEC2 |
| `amdgpu/yellow_carp_rlc.bin` | RLC |
| `amdgpu/cyan_skillfish2_ce.bin` | CP CE |
| `amdgpu/cyan_skillfish2_pfp.bin` | CP PFP |
| `amdgpu/cyan_skillfish2_me.bin` | CP ME |
| `amdgpu/cyan_skillfish2_mec.bin` | CP MEC |
| `amdgpu/cyan_skillfish2_mec2.bin` | CP MEC2 |
| `amdgpu/cyan_skillfish2_rlc.bin` | RLC |
| `amdgpu/gc_10_3_6_ce.bin` | CP CE |
| `amdgpu/gc_10_3_6_pfp.bin` | CP PFP |
| `amdgpu/gc_10_3_6_me.bin` | CP ME |
| `amdgpu/gc_10_3_6_mec.bin` | CP MEC |
| `amdgpu/gc_10_3_6_mec2.bin` | CP MEC2 |
| `amdgpu/gc_10_3_6_rlc.bin` | RLC |
| `amdgpu/gc_10_3_7_ce.bin` | CP CE |
| `amdgpu/gc_10_3_7_pfp.bin` | CP PFP |
| `amdgpu/gc_10_3_7_me.bin` | CP ME |
| `amdgpu/gc_10_3_7_mec.bin` | CP MEC |
| `amdgpu/gc_10_3_7_mec2.bin` | CP MEC2 |
| `amdgpu/gc_10_3_7_rlc.bin` | RLC |

## `amdgpu/gfx_v11_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_11_0_0_pfp.bin` | CP PFP |
| `amdgpu/gc_11_0_0_me.bin` | CP ME |
| `amdgpu/gc_11_0_0_mec.bin` | CP MEC |
| `amdgpu/gc_11_0_0_rlc.bin` | RLC |
| `amdgpu/gc_11_0_0_rlc_kicker.bin` | RLC (kicker) |
| `amdgpu/gc_11_0_0_rlc_1.bin` | RLC (1) |
| `amdgpu/gc_11_0_0_toc.bin` | PSP TOC |
| `amdgpu/gc_11_0_1_pfp.bin` | CP PFP |
| `amdgpu/gc_11_0_1_me.bin` | CP ME |
| `amdgpu/gc_11_0_1_mec.bin` | CP MEC |
| `amdgpu/gc_11_0_1_rlc.bin` | RLC |
| `amdgpu/gc_11_0_2_pfp.bin` | CP PFP |
| `amdgpu/gc_11_0_2_me.bin` | CP ME |
| `amdgpu/gc_11_0_2_mec.bin` | CP MEC |
| `amdgpu/gc_11_0_2_rlc.bin` | RLC |
| `amdgpu/gc_11_0_3_pfp.bin` | CP PFP |
| `amdgpu/gc_11_0_3_me.bin` | CP ME |
| `amdgpu/gc_11_0_3_mec.bin` | CP MEC |
| `amdgpu/gc_11_0_3_rlc.bin` | RLC |
| `amdgpu/gc_11_0_4_pfp.bin` | CP PFP |
| `amdgpu/gc_11_0_4_me.bin` | CP ME |
| `amdgpu/gc_11_0_4_mec.bin` | CP MEC |
| `amdgpu/gc_11_0_4_rlc.bin` | RLC |
| `amdgpu/gc_11_5_0_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_0_me.bin` | CP ME |
| `amdgpu/gc_11_5_0_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_0_rlc.bin` | RLC |
| `amdgpu/gc_11_5_1_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_1_me.bin` | CP ME |
| `amdgpu/gc_11_5_1_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_1_rlc.bin` | RLC |
| `amdgpu/gc_11_5_2_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_2_me.bin` | CP ME |
| `amdgpu/gc_11_5_2_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_2_rlc.bin` | RLC |
| `amdgpu/gc_11_5_3_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_3_me.bin` | CP ME |
| `amdgpu/gc_11_5_3_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_3_rlc.bin` | RLC |
| `amdgpu/gc_11_5_4_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_4_me.bin` | CP ME |
| `amdgpu/gc_11_5_4_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_4_rlc.bin` | RLC |
| `amdgpu/gc_11_5_6_pfp.bin` | CP PFP |
| `amdgpu/gc_11_5_6_me.bin` | CP ME |
| `amdgpu/gc_11_5_6_mec.bin` | CP MEC |
| `amdgpu/gc_11_5_6_rlc.bin` | RLC |
| `amdgpu/gc_11_7_0_pfp.bin` | CP PFP |
| `amdgpu/gc_11_7_0_pfp_l.bin` |  |
| `amdgpu/gc_11_7_0_pfp_p.bin` |  |
| `amdgpu/gc_11_7_0_me.bin` | CP ME |
| `amdgpu/gc_11_7_0_me_l.bin` |  |
| `amdgpu/gc_11_7_0_me_p.bin` |  |
| `amdgpu/gc_11_7_0_mec.bin` | CP MEC |
| `amdgpu/gc_11_7_0_mec_l.bin` |  |
| `amdgpu/gc_11_7_0_mec_p.bin` |  |
| `amdgpu/gc_11_7_0_rlc.bin` | RLC |
| `amdgpu/gc_11_7_0_rlc_l.bin` |  |
| `amdgpu/gc_11_7_0_rlc_p.bin` |  |
| `amdgpu/gc_11_7_1_pfp.bin` | CP PFP |
| `amdgpu/gc_11_7_1_pfp_l.bin` |  |
| `amdgpu/gc_11_7_1_pfp_p.bin` |  |
| `amdgpu/gc_11_7_1_me.bin` | CP ME |
| `amdgpu/gc_11_7_1_me_l.bin` |  |
| `amdgpu/gc_11_7_1_me_p.bin` |  |
| `amdgpu/gc_11_7_1_mec.bin` | CP MEC |
| `amdgpu/gc_11_7_1_mec_l.bin` |  |
| `amdgpu/gc_11_7_1_mec_p.bin` |  |
| `amdgpu/gc_11_7_1_rlc.bin` | RLC |
| `amdgpu/gc_11_7_1_rlc_l.bin` |  |
| `amdgpu/gc_11_7_1_rlc_p.bin` |  |

## `amdgpu/gfx_v12_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_12_0_0_pfp.bin` | CP PFP |
| `amdgpu/gc_12_0_0_me.bin` | CP ME |
| `amdgpu/gc_12_0_0_mec.bin` | CP MEC |
| `amdgpu/gc_12_0_0_rlc.bin` | RLC |
| `amdgpu/gc_12_0_0_toc.bin` | PSP TOC |
| `amdgpu/gc_12_0_1_pfp.bin` | CP PFP |
| `amdgpu/gc_12_0_1_me.bin` | CP ME |
| `amdgpu/gc_12_0_1_mec.bin` | CP MEC |
| `amdgpu/gc_12_0_1_rlc.bin` | RLC |
| `amdgpu/gc_12_0_1_rlc_kicker.bin` | RLC (kicker) |
| `amdgpu/gc_12_0_1_toc.bin` | PSP TOC |

## `amdgpu/gfx_v12_1.c`

| File | Kind |
|---|---|
| `amdgpu/gc_12_1_0_mec.bin` | CP MEC |
| `amdgpu/gc_12_1_0_rlc.bin` | RLC |
| `amdgpu/gc_12_1_0_mec_1.bin` | CP MEC (1) |
| `amdgpu/gc_12_1_0_rlc_1.bin` | RLC (1) |

## `amdgpu/gfx_v6_0.c`

| File | Kind |
|---|---|
| `amdgpu/tahiti_pfp.bin` | CP PFP |
| `amdgpu/tahiti_me.bin` | CP ME |
| `amdgpu/tahiti_ce.bin` | CP CE |
| `amdgpu/tahiti_rlc.bin` | RLC |
| `amdgpu/pitcairn_pfp.bin` | CP PFP |
| `amdgpu/pitcairn_me.bin` | CP ME |
| `amdgpu/pitcairn_ce.bin` | CP CE |
| `amdgpu/pitcairn_rlc.bin` | RLC |
| `amdgpu/verde_pfp.bin` | CP PFP |
| `amdgpu/verde_me.bin` | CP ME |
| `amdgpu/verde_ce.bin` | CP CE |
| `amdgpu/verde_rlc.bin` | RLC |
| `amdgpu/oland_pfp.bin` | CP PFP |
| `amdgpu/oland_me.bin` | CP ME |
| `amdgpu/oland_ce.bin` | CP CE |
| `amdgpu/oland_rlc.bin` | RLC |
| `amdgpu/hainan_pfp.bin` | CP PFP |
| `amdgpu/hainan_me.bin` | CP ME |
| `amdgpu/hainan_ce.bin` | CP CE |
| `amdgpu/hainan_rlc.bin` | RLC |

## `amdgpu/gfx_v7_0.c`

| File | Kind |
|---|---|
| `amdgpu/bonaire_pfp.bin` | CP PFP |
| `amdgpu/bonaire_me.bin` | CP ME |
| `amdgpu/bonaire_ce.bin` | CP CE |
| `amdgpu/bonaire_rlc.bin` | RLC |
| `amdgpu/bonaire_mec.bin` | CP MEC |
| `amdgpu/hawaii_pfp.bin` | CP PFP |
| `amdgpu/hawaii_me.bin` | CP ME |
| `amdgpu/hawaii_ce.bin` | CP CE |
| `amdgpu/hawaii_rlc.bin` | RLC |
| `amdgpu/hawaii_mec.bin` | CP MEC |
| `amdgpu/kaveri_pfp.bin` | CP PFP |
| `amdgpu/kaveri_me.bin` | CP ME |
| `amdgpu/kaveri_ce.bin` | CP CE |
| `amdgpu/kaveri_rlc.bin` | RLC |
| `amdgpu/kaveri_mec.bin` | CP MEC |
| `amdgpu/kaveri_mec2.bin` | CP MEC2 |
| `amdgpu/kabini_pfp.bin` | CP PFP |
| `amdgpu/kabini_me.bin` | CP ME |
| `amdgpu/kabini_ce.bin` | CP CE |
| `amdgpu/kabini_rlc.bin` | RLC |
| `amdgpu/kabini_mec.bin` | CP MEC |
| `amdgpu/mullins_pfp.bin` | CP PFP |
| `amdgpu/mullins_me.bin` | CP ME |
| `amdgpu/mullins_ce.bin` | CP CE |
| `amdgpu/mullins_rlc.bin` | RLC |
| `amdgpu/mullins_mec.bin` | CP MEC |

## `amdgpu/gfx_v8_0.c`

| File | Kind |
|---|---|
| `amdgpu/carrizo_ce.bin` | CP CE |
| `amdgpu/carrizo_pfp.bin` | CP PFP |
| `amdgpu/carrizo_me.bin` | CP ME |
| `amdgpu/carrizo_mec.bin` | CP MEC |
| `amdgpu/carrizo_mec2.bin` | CP MEC2 |
| `amdgpu/carrizo_rlc.bin` | RLC |
| `amdgpu/stoney_ce.bin` | CP CE |
| `amdgpu/stoney_pfp.bin` | CP PFP |
| `amdgpu/stoney_me.bin` | CP ME |
| `amdgpu/stoney_mec.bin` | CP MEC |
| `amdgpu/stoney_rlc.bin` | RLC |
| `amdgpu/tonga_ce.bin` | CP CE |
| `amdgpu/tonga_pfp.bin` | CP PFP |
| `amdgpu/tonga_me.bin` | CP ME |
| `amdgpu/tonga_mec.bin` | CP MEC |
| `amdgpu/tonga_mec2.bin` | CP MEC2 |
| `amdgpu/tonga_rlc.bin` | RLC |
| `amdgpu/topaz_ce.bin` | CP CE |
| `amdgpu/topaz_pfp.bin` | CP PFP |
| `amdgpu/topaz_me.bin` | CP ME |
| `amdgpu/topaz_mec.bin` | CP MEC |
| `amdgpu/topaz_rlc.bin` | RLC |
| `amdgpu/fiji_ce.bin` | CP CE |
| `amdgpu/fiji_pfp.bin` | CP PFP |
| `amdgpu/fiji_me.bin` | CP ME |
| `amdgpu/fiji_mec.bin` | CP MEC |
| `amdgpu/fiji_mec2.bin` | CP MEC2 |
| `amdgpu/fiji_rlc.bin` | RLC |
| `amdgpu/polaris10_ce.bin` | CP CE |
| `amdgpu/polaris10_ce_2.bin` |  |
| `amdgpu/polaris10_pfp.bin` | CP PFP |
| `amdgpu/polaris10_pfp_2.bin` |  |
| `amdgpu/polaris10_me.bin` | CP ME |
| `amdgpu/polaris10_me_2.bin` |  |
| `amdgpu/polaris10_mec.bin` | CP MEC |
| `amdgpu/polaris10_mec_2.bin` |  |
| `amdgpu/polaris10_mec2.bin` | CP MEC2 |
| `amdgpu/polaris10_mec2_2.bin` |  |
| `amdgpu/polaris10_rlc.bin` | RLC |
| `amdgpu/polaris11_ce.bin` | CP CE |
| `amdgpu/polaris11_ce_2.bin` |  |
| `amdgpu/polaris11_pfp.bin` | CP PFP |
| `amdgpu/polaris11_pfp_2.bin` |  |
| `amdgpu/polaris11_me.bin` | CP ME |
| `amdgpu/polaris11_me_2.bin` |  |
| `amdgpu/polaris11_mec.bin` | CP MEC |
| `amdgpu/polaris11_mec_2.bin` |  |
| `amdgpu/polaris11_mec2.bin` | CP MEC2 |
| `amdgpu/polaris11_mec2_2.bin` |  |
| `amdgpu/polaris11_rlc.bin` | RLC |
| `amdgpu/polaris12_ce.bin` | CP CE |
| `amdgpu/polaris12_ce_2.bin` |  |
| `amdgpu/polaris12_pfp.bin` | CP PFP |
| `amdgpu/polaris12_pfp_2.bin` |  |
| `amdgpu/polaris12_me.bin` | CP ME |
| `amdgpu/polaris12_me_2.bin` |  |
| `amdgpu/polaris12_mec.bin` | CP MEC |
| `amdgpu/polaris12_mec_2.bin` |  |
| `amdgpu/polaris12_mec2.bin` | CP MEC2 |
| `amdgpu/polaris12_mec2_2.bin` |  |
| `amdgpu/polaris12_rlc.bin` | RLC |
| `amdgpu/vegam_ce.bin` | CP CE |
| `amdgpu/vegam_pfp.bin` | CP PFP |
| `amdgpu/vegam_me.bin` | CP ME |
| `amdgpu/vegam_mec.bin` | CP MEC |
| `amdgpu/vegam_mec2.bin` | CP MEC2 |
| `amdgpu/vegam_rlc.bin` | RLC |

## `amdgpu/gfx_v9_0.c`

| File | Kind |
|---|---|
| `amdgpu/vega10_ce.bin` | CP CE |
| `amdgpu/vega10_pfp.bin` | CP PFP |
| `amdgpu/vega10_me.bin` | CP ME |
| `amdgpu/vega10_mec.bin` | CP MEC |
| `amdgpu/vega10_mec2.bin` | CP MEC2 |
| `amdgpu/vega10_rlc.bin` | RLC |
| `amdgpu/vega12_ce.bin` | CP CE |
| `amdgpu/vega12_pfp.bin` | CP PFP |
| `amdgpu/vega12_me.bin` | CP ME |
| `amdgpu/vega12_mec.bin` | CP MEC |
| `amdgpu/vega12_mec2.bin` | CP MEC2 |
| `amdgpu/vega12_rlc.bin` | RLC |
| `amdgpu/vega20_ce.bin` | CP CE |
| `amdgpu/vega20_pfp.bin` | CP PFP |
| `amdgpu/vega20_me.bin` | CP ME |
| `amdgpu/vega20_mec.bin` | CP MEC |
| `amdgpu/vega20_mec2.bin` | CP MEC2 |
| `amdgpu/vega20_rlc.bin` | RLC |
| `amdgpu/raven_ce.bin` | CP CE |
| `amdgpu/raven_pfp.bin` | CP PFP |
| `amdgpu/raven_me.bin` | CP ME |
| `amdgpu/raven_mec.bin` | CP MEC |
| `amdgpu/raven_mec2.bin` | CP MEC2 |
| `amdgpu/raven_rlc.bin` | RLC |
| `amdgpu/picasso_ce.bin` | CP CE |
| `amdgpu/picasso_pfp.bin` | CP PFP |
| `amdgpu/picasso_me.bin` | CP ME |
| `amdgpu/picasso_mec.bin` | CP MEC |
| `amdgpu/picasso_mec2.bin` | CP MEC2 |
| `amdgpu/picasso_rlc.bin` | RLC |
| `amdgpu/picasso_rlc_am4.bin` |  |
| `amdgpu/raven2_ce.bin` | CP CE |
| `amdgpu/raven2_pfp.bin` | CP PFP |
| `amdgpu/raven2_me.bin` | CP ME |
| `amdgpu/raven2_mec.bin` | CP MEC |
| `amdgpu/raven2_mec2.bin` | CP MEC2 |
| `amdgpu/raven2_rlc.bin` | RLC |
| `amdgpu/raven_kicker_rlc.bin` | RLC |
| `amdgpu/arcturus_mec.bin` | CP MEC |
| `amdgpu/arcturus_rlc.bin` | RLC |
| `amdgpu/renoir_ce.bin` | CP CE |
| `amdgpu/renoir_pfp.bin` | CP PFP |
| `amdgpu/renoir_me.bin` | CP ME |
| `amdgpu/renoir_mec.bin` | CP MEC |
| `amdgpu/renoir_rlc.bin` | RLC |
| `amdgpu/green_sardine_ce.bin` | CP CE |
| `amdgpu/green_sardine_pfp.bin` | CP PFP |
| `amdgpu/green_sardine_me.bin` | CP ME |
| `amdgpu/green_sardine_mec.bin` | CP MEC |
| `amdgpu/green_sardine_mec2.bin` | CP MEC2 |
| `amdgpu/green_sardine_rlc.bin` | RLC |
| `amdgpu/aldebaran_mec.bin` | CP MEC |
| `amdgpu/aldebaran_mec2.bin` | CP MEC2 |
| `amdgpu/aldebaran_rlc.bin` | RLC |
| `amdgpu/aldebaran_sjt_mec.bin` | CP MEC |
| `amdgpu/aldebaran_sjt_mec2.bin` | CP MEC2 |

## `amdgpu/gfx_v9_4_3.c`

| File | Kind |
|---|---|
| `amdgpu/gc_9_4_3_mec.bin` | CP MEC |
| `amdgpu/gc_9_4_4_mec.bin` | CP MEC |
| `amdgpu/gc_9_5_0_mec.bin` | CP MEC |
| `amdgpu/gc_9_4_3_rlc.bin` | RLC |
| `amdgpu/gc_9_4_4_rlc.bin` | RLC |
| `amdgpu/gc_9_5_0_rlc.bin` | RLC |
| `amdgpu/gc_9_4_3_sjt_mec.bin` | CP MEC |
| `amdgpu/gc_9_4_4_sjt_mec.bin` | CP MEC |

## `amdgpu/gmc_v6_0.c`

| File | Kind |
|---|---|
| `amdgpu/tahiti_mc.bin` | MC |
| `amdgpu/pitcairn_mc.bin` | MC |
| `amdgpu/verde_mc.bin` | MC |
| `amdgpu/oland_mc.bin` | MC |
| `amdgpu/hainan_mc.bin` | MC |
| `amdgpu/si58_mc.bin` | MC |

## `amdgpu/gmc_v7_0.c`

| File | Kind |
|---|---|
| `amdgpu/bonaire_mc.bin` | MC |
| `amdgpu/hawaii_mc.bin` | MC |
| `amdgpu/topaz_mc.bin` | MC |

## `amdgpu/gmc_v8_0.c`

| File | Kind |
|---|---|
| `amdgpu/tonga_mc.bin` | MC |
| `amdgpu/polaris11_mc.bin` | MC |
| `amdgpu/polaris10_mc.bin` | MC |
| `amdgpu/polaris12_mc.bin` | MC |
| `amdgpu/polaris12_32_mc.bin` | MC |
| `amdgpu/polaris11_k_mc.bin` | MC |
| `amdgpu/polaris10_k_mc.bin` | MC |
| `amdgpu/polaris12_k_mc.bin` | MC |

## `amdgpu/imu_v11_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_11_0_0_imu.bin` | IMU |
| `amdgpu/gc_11_0_0_imu_kicker.bin` | IMU (kicker) |
| `amdgpu/gc_11_0_1_imu.bin` | IMU |
| `amdgpu/gc_11_0_2_imu.bin` | IMU |
| `amdgpu/gc_11_0_3_imu.bin` | IMU |
| `amdgpu/gc_11_0_4_imu.bin` | IMU |
| `amdgpu/gc_11_5_0_imu.bin` | IMU |
| `amdgpu/gc_11_5_1_imu.bin` | IMU |
| `amdgpu/gc_11_5_2_imu.bin` | IMU |
| `amdgpu/gc_11_5_3_imu.bin` | IMU |
| `amdgpu/gc_11_5_4_imu.bin` | IMU |
| `amdgpu/gc_11_5_6_imu.bin` | IMU |
| `amdgpu/gc_11_7_0_imu.bin` | IMU |
| `amdgpu/gc_11_7_0_imu_l.bin` |  |
| `amdgpu/gc_11_7_0_imu_p.bin` |  |
| `amdgpu/gc_11_7_1_imu.bin` | IMU |
| `amdgpu/gc_11_7_1_imu_l.bin` |  |
| `amdgpu/gc_11_7_1_imu_p.bin` |  |

## `amdgpu/imu_v12_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_12_0_0_imu.bin` | IMU |
| `amdgpu/gc_12_0_1_imu.bin` | IMU |
| `amdgpu/gc_12_0_1_imu_kicker.bin` | IMU (kicker) |

## `amdgpu/isp_v4_1_1.c`

| File | Kind |
|---|---|
| `amdgpu/isp_4_1_1.bin` |  |

## `amdgpu/mes_v11_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_11_0_0_mes.bin` | MES |
| `amdgpu/gc_11_0_0_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_0_0_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_0_1_mes.bin` | MES |
| `amdgpu/gc_11_0_1_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_0_1_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_0_2_mes.bin` | MES |
| `amdgpu/gc_11_0_2_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_0_2_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_0_3_mes.bin` | MES |
| `amdgpu/gc_11_0_3_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_0_3_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_0_4_mes.bin` | MES |
| `amdgpu/gc_11_0_4_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_0_4_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_0_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_0_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_1_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_1_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_2_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_2_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_3_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_3_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_4_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_4_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_5_6_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_5_6_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_7_0_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_7_0_mes_2_l.bin` |  |
| `amdgpu/gc_11_7_0_mes_2_p.bin` |  |
| `amdgpu/gc_11_7_0_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_7_0_mes1_l.bin` |  |
| `amdgpu/gc_11_7_0_mes1_p.bin` |  |
| `amdgpu/gc_11_7_1_mes_2.bin` | MES (v2 name) |
| `amdgpu/gc_11_7_1_mes_2_l.bin` |  |
| `amdgpu/gc_11_7_1_mes_2_p.bin` |  |
| `amdgpu/gc_11_7_1_mes1.bin` | MES KIQ |
| `amdgpu/gc_11_7_1_mes1_l.bin` |  |
| `amdgpu/gc_11_7_1_mes1_p.bin` |  |

## `amdgpu/mes_v12_0.c`

| File | Kind |
|---|---|
| `amdgpu/gc_12_0_0_mes.bin` | MES |
| `amdgpu/gc_12_0_0_mes1.bin` | MES KIQ |
| `amdgpu/gc_12_0_0_uni_mes.bin` | MES |
| `amdgpu/gc_12_0_1_mes.bin` | MES |
| `amdgpu/gc_12_0_1_mes1.bin` | MES KIQ |
| `amdgpu/gc_12_0_1_uni_mes.bin` | MES |

## `amdgpu/mes_v12_1.c`

| File | Kind |
|---|---|
| `amdgpu/gc_12_1_0_uni_mes.bin` | MES |

## `amdgpu/psp_v10_0.c`

| File | Kind |
|---|---|
| `amdgpu/raven_asd.bin` | PSP ASD |
| `amdgpu/picasso_asd.bin` | PSP ASD |
| `amdgpu/raven2_asd.bin` | PSP ASD |
| `amdgpu/picasso_ta.bin` | PSP TA bundle |
| `amdgpu/raven2_ta.bin` | PSP TA bundle |
| `amdgpu/raven_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v11_0.c`

| File | Kind |
|---|---|
| `amdgpu/vega20_sos.bin` | PSP sOS bundle |
| `amdgpu/vega20_asd.bin` | PSP ASD |
| `amdgpu/vega20_ta.bin` | PSP TA bundle |
| `amdgpu/navi10_sos.bin` | PSP sOS bundle |
| `amdgpu/navi10_asd.bin` | PSP ASD |
| `amdgpu/navi10_ta.bin` | PSP TA bundle |
| `amdgpu/navi14_sos.bin` | PSP sOS bundle |
| `amdgpu/navi14_asd.bin` | PSP ASD |
| `amdgpu/navi14_ta.bin` | PSP TA bundle |
| `amdgpu/navi12_sos.bin` | PSP sOS bundle |
| `amdgpu/navi12_asd.bin` | PSP ASD |
| `amdgpu/navi12_ta.bin` | PSP TA bundle |
| `amdgpu/navi12_cap.bin` | PSP CAP |
| `amdgpu/arcturus_sos.bin` | PSP sOS bundle |
| `amdgpu/arcturus_asd.bin` | PSP ASD |
| `amdgpu/arcturus_ta.bin` | PSP TA bundle |
| `amdgpu/sienna_cichlid_sos.bin` | PSP sOS bundle |
| `amdgpu/sienna_cichlid_ta.bin` | PSP TA bundle |
| `amdgpu/sienna_cichlid_cap.bin` | PSP CAP |
| `amdgpu/navy_flounder_sos.bin` | PSP sOS bundle |
| `amdgpu/navy_flounder_ta.bin` | PSP TA bundle |
| `amdgpu/vangogh_asd.bin` | PSP ASD |
| `amdgpu/vangogh_toc.bin` | PSP TOC |
| `amdgpu/dimgrey_cavefish_sos.bin` | PSP sOS bundle |
| `amdgpu/dimgrey_cavefish_ta.bin` | PSP TA bundle |
| `amdgpu/beige_goby_sos.bin` | PSP sOS bundle |
| `amdgpu/beige_goby_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v12_0.c`

| File | Kind |
|---|---|
| `amdgpu/renoir_asd.bin` | PSP ASD |
| `amdgpu/renoir_ta.bin` | PSP TA bundle |
| `amdgpu/green_sardine_asd.bin` | PSP ASD |
| `amdgpu/green_sardine_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v13_0.c`

| File | Kind |
|---|---|
| `amdgpu/aldebaran_sos.bin` | PSP sOS bundle |
| `amdgpu/aldebaran_ta.bin` | PSP TA bundle |
| `amdgpu/aldebaran_cap.bin` | PSP CAP |
| `amdgpu/yellow_carp_toc.bin` | PSP TOC |
| `amdgpu/yellow_carp_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_5_toc.bin` | PSP TOC |
| `amdgpu/psp_13_0_5_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_8_toc.bin` | PSP TOC |
| `amdgpu/psp_13_0_8_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_0_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_0_sos_kicker.bin` | PSP sOS (kicker) |
| `amdgpu/psp_13_0_0_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_0_ta_kicker.bin` | PSP TA bundle (kicker) |
| `amdgpu/psp_13_0_7_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_7_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_10_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_10_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_11_toc.bin` | PSP TOC |
| `amdgpu/psp_13_0_11_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_6_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_6_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_12_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_12_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_14_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_14_ta.bin` | PSP TA bundle |
| `amdgpu/psp_13_0_15_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_13_0_15_ta.bin` | PSP TA bundle |
| `amdgpu/psp_14_0_0_toc.bin` | PSP TOC |
| `amdgpu/psp_14_0_0_ta.bin` | PSP TA bundle |
| `amdgpu/psp_14_0_1_toc.bin` | PSP TOC |
| `amdgpu/psp_14_0_1_ta.bin` | PSP TA bundle |
| `amdgpu/psp_14_0_4_toc.bin` | PSP TOC |
| `amdgpu/psp_14_0_4_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v13_0_4.c`

| File | Kind |
|---|---|
| `amdgpu/psp_13_0_4_toc.bin` | PSP TOC |
| `amdgpu/psp_13_0_4_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v14_0.c`

| File | Kind |
|---|---|
| `amdgpu/psp_14_0_2_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_14_0_2_ta.bin` | PSP TA bundle |
| `amdgpu/psp_14_0_3_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_14_0_3_sos_kicker.bin` | PSP sOS (kicker) |
| `amdgpu/psp_14_0_3_ta.bin` | PSP TA bundle |
| `amdgpu/psp_14_0_3_ta_kicker.bin` | PSP TA bundle (kicker) |
| `amdgpu/psp_14_0_5_toc.bin` | PSP TOC |
| `amdgpu/psp_14_0_5_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v15_0.c`

| File | Kind |
|---|---|
| `amdgpu/psp_15_0_0_toc.bin` | PSP TOC |
| `amdgpu/psp_15_0_0_toc_l.bin` |  |
| `amdgpu/psp_15_0_0_toc_p.bin` |  |
| `amdgpu/psp_15_0_0_ta.bin` | PSP TA bundle |
| `amdgpu/psp_15_0_0_ta_l.bin` |  |
| `amdgpu/psp_15_0_0_ta_p.bin` |  |
| `amdgpu/psp_15_0_5_toc.bin` | PSP TOC |
| `amdgpu/psp_15_0_5_ta.bin` | PSP TA bundle |
| `amdgpu/psp_15_0_9_toc.bin` | PSP TOC |
| `amdgpu/psp_15_0_9_toc_l.bin` |  |
| `amdgpu/psp_15_0_9_toc_p.bin` |  |
| `amdgpu/psp_15_0_9_ta.bin` | PSP TA bundle |
| `amdgpu/psp_15_0_9_ta_l.bin` |  |
| `amdgpu/psp_15_0_9_ta_p.bin` |  |

## `amdgpu/psp_v15_0_3.c`

| File | Kind |
|---|---|
| `amdgpu/psp_15_0_3_sos.bin` | PSP sOS bundle |
| `amdgpu/psp_15_0_3_sos_sriov.bin` |  |
| `amdgpu/psp_15_0_3_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v15_0_8.c`

| File | Kind |
|---|---|
| `amdgpu/psp_15_0_8_toc.bin` | PSP TOC |
| `amdgpu/psp_15_0_8_toc_1.bin` | PSP TOC (1) |
| `amdgpu/psp_15_0_8_rl.bin` | PSP RL |
| `amdgpu/psp_15_0_8_ta.bin` | PSP TA bundle |

## `amdgpu/psp_v3_1.c`

| File | Kind |
|---|---|
| `amdgpu/vega10_sos.bin` | PSP sOS bundle |
| `amdgpu/vega10_asd.bin` | PSP ASD |
| `amdgpu/vega10_cap.bin` | PSP CAP |
| `amdgpu/vega12_sos.bin` | PSP sOS bundle |
| `amdgpu/vega12_asd.bin` | PSP ASD |

## `amdgpu/sdma_v2_4.c`

| File | Kind |
|---|---|
| `amdgpu/topaz_sdma.bin` | SDMA |
| `amdgpu/topaz_sdma1.bin` | SDMA1 |

## `amdgpu/sdma_v3_0.c`

| File | Kind |
|---|---|
| `amdgpu/tonga_sdma.bin` | SDMA |
| `amdgpu/tonga_sdma1.bin` | SDMA1 |
| `amdgpu/carrizo_sdma.bin` | SDMA |
| `amdgpu/carrizo_sdma1.bin` | SDMA1 |
| `amdgpu/fiji_sdma.bin` | SDMA |
| `amdgpu/fiji_sdma1.bin` | SDMA1 |
| `amdgpu/stoney_sdma.bin` | SDMA |
| `amdgpu/polaris10_sdma.bin` | SDMA |
| `amdgpu/polaris10_sdma1.bin` | SDMA1 |
| `amdgpu/polaris11_sdma.bin` | SDMA |
| `amdgpu/polaris11_sdma1.bin` | SDMA1 |
| `amdgpu/polaris12_sdma.bin` | SDMA |
| `amdgpu/polaris12_sdma1.bin` | SDMA1 |
| `amdgpu/vegam_sdma.bin` | SDMA |
| `amdgpu/vegam_sdma1.bin` | SDMA1 |

## `amdgpu/sdma_v4_0.c`

| File | Kind |
|---|---|
| `amdgpu/vega10_sdma.bin` | SDMA |
| `amdgpu/vega10_sdma1.bin` | SDMA1 |
| `amdgpu/vega12_sdma.bin` | SDMA |
| `amdgpu/vega12_sdma1.bin` | SDMA1 |
| `amdgpu/vega20_sdma.bin` | SDMA |
| `amdgpu/vega20_sdma1.bin` | SDMA1 |
| `amdgpu/raven_sdma.bin` | SDMA |
| `amdgpu/picasso_sdma.bin` | SDMA |
| `amdgpu/raven2_sdma.bin` | SDMA |
| `amdgpu/arcturus_sdma.bin` | SDMA |
| `amdgpu/renoir_sdma.bin` | SDMA |
| `amdgpu/green_sardine_sdma.bin` | SDMA |
| `amdgpu/aldebaran_sdma.bin` | SDMA |

## `amdgpu/sdma_v4_4_2.c`

| File | Kind |
|---|---|
| `amdgpu/sdma_4_4_2.bin` |  |
| `amdgpu/sdma_4_4_4.bin` |  |
| `amdgpu/sdma_4_4_5.bin` |  |

## `amdgpu/sdma_v5_0.c`

| File | Kind |
|---|---|
| `amdgpu/navi10_sdma.bin` | SDMA |
| `amdgpu/navi10_sdma1.bin` | SDMA1 |
| `amdgpu/navi14_sdma.bin` | SDMA |
| `amdgpu/navi14_sdma1.bin` | SDMA1 |
| `amdgpu/navi12_sdma.bin` | SDMA |
| `amdgpu/navi12_sdma1.bin` | SDMA1 |
| `amdgpu/cyan_skillfish2_sdma.bin` | SDMA |
| `amdgpu/cyan_skillfish2_sdma1.bin` | SDMA1 |

## `amdgpu/sdma_v5_2.c`

| File | Kind |
|---|---|
| `amdgpu/sienna_cichlid_sdma.bin` | SDMA |
| `amdgpu/navy_flounder_sdma.bin` | SDMA |
| `amdgpu/dimgrey_cavefish_sdma.bin` | SDMA |
| `amdgpu/beige_goby_sdma.bin` | SDMA |
| `amdgpu/vangogh_sdma.bin` | SDMA |
| `amdgpu/yellow_carp_sdma.bin` | SDMA |
| `amdgpu/sdma_5_2_6.bin` |  |
| `amdgpu/sdma_5_2_7.bin` |  |

## `amdgpu/sdma_v6_0.c`

| File | Kind |
|---|---|
| `amdgpu/sdma_6_0_0.bin` |  |
| `amdgpu/sdma_6_0_1.bin` |  |
| `amdgpu/sdma_6_0_2.bin` |  |
| `amdgpu/sdma_6_0_3.bin` |  |
| `amdgpu/sdma_6_1_0.bin` |  |
| `amdgpu/sdma_6_1_1.bin` |  |
| `amdgpu/sdma_6_1_2.bin` |  |
| `amdgpu/sdma_6_1_3.bin` |  |
| `amdgpu/sdma_6_1_4.bin` |  |
| `amdgpu/sdma_6_1_4_l.bin` |  |
| `amdgpu/sdma_6_1_4_p.bin` |  |
| `amdgpu/sdma_6_4_0.bin` |  |

## `amdgpu/sdma_v7_0.c`

| File | Kind |
|---|---|
| `amdgpu/sdma_7_0_0.bin` |  |
| `amdgpu/sdma_7_0_1.bin` |  |

## `amdgpu/sdma_v7_1.c`

| File | Kind |
|---|---|
| `amdgpu/sdma_7_1_0.bin` |  |

## `amdgpu/vpe_v2_0.c`

| File | Kind |
|---|---|
| `amdgpu/vpe_2_0_0.bin` |  |
| `amdgpu/vpe_2_0_0_l.bin` |  |
| `amdgpu/vpe_2_0_0_p.bin` |  |
| `amdgpu/vpe_2_2_0.bin` |  |

## `amdgpu/vpe_v3_0.c`

| File | Kind |
|---|---|
| `amdgpu/vpe_3_0_0.bin` |  |
| `amdgpu/vpe_3_0_1.bin` |  |

## `amdgpu/vpe_v6_1.c`

| File | Kind |
|---|---|
| `amdgpu/vpe_6_1_0.bin` |  |
| `amdgpu/vpe_6_1_1.bin` |  |
| `amdgpu/vpe_6_1_3.bin` |  |

## `display/amdgpu_dm/amdgpu_dm.c`

| File | Kind |
|---|---|
| `(FIRMWARE_RAVEN_DMCU)` |  |
| `(FIRMWARE_NAVI12_DMCU)` |  |

## `display/amdgpu_dm/amdgpu_dm_dmub.c`

| File | Kind |
|---|---|
| `(FIRMWARE_RENOIR_DMUB)` |  |
| `(FIRMWARE_SIENNA_CICHLID_DMUB)` |  |
| `(FIRMWARE_NAVY_FLOUNDER_DMUB)` |  |
| `(FIRMWARE_GREEN_SARDINE_DMUB)` |  |
| `(FIRMWARE_VANGOGH_DMUB)` |  |
| `(FIRMWARE_DIMGREY_CAVEFISH_DMUB)` |  |
| `(FIRMWARE_BEIGE_GOBY_DMUB)` |  |
| `(FIRMWARE_YELLOW_CARP_DMUB)` |  |
| `(FIRMWARE_DCN_314_DMUB)` |  |
| `(FIRMWARE_DCN_315_DMUB)` |  |
| `(FIRMWARE_DCN316_DMUB)` |  |
| `(FIRMWARE_DCN_V3_2_0_DMCUB)` |  |
| `(FIRMWARE_DCN_V3_2_1_DMCUB)` |  |
| `(FIRMWARE_DCN_35_DMUB)` |  |
| `(FIRMWARE_DCN_351_DMUB)` |  |
| `(FIRMWARE_DCN_36_DMUB)` |  |
| `(FIRMWARE_DCN_401_DMUB)` |  |
| `(FIRMWARE_DCN_42_DMUB)` |  |
| `(FIRMWARE_DCN_42_DMUB_ALT)` |  |
| `(FIRMWARE_DCN_42_DMUB_PREPROD)` |  |
| `(FIRMWARE_DCN_42B_DMUB)` |  |
| `(FIRMWARE_DCN_60_DMUB)` |  |

## `pm/legacy-dpm/si_dpm.c`

| File | Kind |
|---|---|
| `amdgpu/tahiti_smc.bin` | SMC / PMFW |
| `amdgpu/pitcairn_smc.bin` | SMC / PMFW |
| `amdgpu/pitcairn_k_smc.bin` | SMC (kicker) |
| `amdgpu/verde_smc.bin` | SMC / PMFW |
| `amdgpu/verde_k_smc.bin` | SMC (kicker) |
| `amdgpu/oland_smc.bin` | SMC / PMFW |
| `amdgpu/oland_k_smc.bin` | SMC (kicker) |
| `amdgpu/hainan_smc.bin` | SMC / PMFW |
| `amdgpu/hainan_k_smc.bin` | SMC (kicker) |
| `amdgpu/banks_k_2_smc.bin` | SMC / PMFW |

## `pm/powerplay/smumgr/smumgr.c`

| File | Kind |
|---|---|
| `amdgpu/bonaire_smc.bin` | SMC / PMFW |
| `amdgpu/bonaire_k_smc.bin` | SMC (kicker) |
| `amdgpu/hawaii_smc.bin` | SMC / PMFW |
| `amdgpu/hawaii_k_smc.bin` | SMC (kicker) |
| `amdgpu/topaz_smc.bin` | SMC / PMFW |
| `amdgpu/topaz_k_smc.bin` | SMC (kicker) |
| `amdgpu/tonga_smc.bin` | SMC / PMFW |
| `amdgpu/tonga_k_smc.bin` | SMC (kicker) |
| `amdgpu/fiji_smc.bin` | SMC / PMFW |
| `amdgpu/polaris10_smc.bin` | SMC / PMFW |
| `amdgpu/polaris10_smc_sk.bin` | SMC (security-key variant) |
| `amdgpu/polaris10_k_smc.bin` | SMC (kicker) |
| `amdgpu/polaris10_k2_smc.bin` | SMC (kicker 2) |
| `amdgpu/polaris11_smc.bin` | SMC / PMFW |
| `amdgpu/polaris11_smc_sk.bin` | SMC (security-key variant) |
| `amdgpu/polaris11_k_smc.bin` | SMC (kicker) |
| `amdgpu/polaris11_k2_smc.bin` | SMC (kicker 2) |
| `amdgpu/polaris12_smc.bin` | SMC / PMFW |
| `amdgpu/polaris12_k_smc.bin` | SMC (kicker) |
| `amdgpu/vegam_smc.bin` | SMC / PMFW |
| `amdgpu/vega10_smc.bin` | SMC / PMFW |
| `amdgpu/vega10_acg_smc.bin` | SMC / PMFW |
| `amdgpu/vega12_smc.bin` | SMC / PMFW |
| `amdgpu/vega20_smc.bin` | SMC / PMFW |

## `pm/swsmu/smu11/smu_v11_0.c`

| File | Kind |
|---|---|
| `amdgpu/arcturus_smc.bin` | SMC / PMFW |
| `amdgpu/navi10_smc.bin` | SMC / PMFW |
| `amdgpu/navi14_smc.bin` | SMC / PMFW |
| `amdgpu/navi12_smc.bin` | SMC / PMFW |
| `amdgpu/sienna_cichlid_smc.bin` | SMC / PMFW |
| `amdgpu/navy_flounder_smc.bin` | SMC / PMFW |
| `amdgpu/dimgrey_cavefish_smc.bin` | SMC / PMFW |
| `amdgpu/beige_goby_smc.bin` | SMC / PMFW |

## `pm/swsmu/smu13/smu_v13_0.c`

| File | Kind |
|---|---|
| `amdgpu/aldebaran_smc.bin` | SMC / PMFW |
| `amdgpu/smu_13_0_0.bin` |  |
| `amdgpu/smu_13_0_0_kicker.bin` |  |
| `amdgpu/smu_13_0_7.bin` |  |
| `amdgpu/smu_13_0_10.bin` |  |

## `pm/swsmu/smu13/smu_v13_0_6_ppt.c`

| File | Kind |
|---|---|
| `amdgpu/smu_13_0_6.bin` |  |
| `amdgpu/smu_13_0_14.bin` |  |

## `pm/swsmu/smu14/smu_v14_0.c`

| File | Kind |
|---|---|
| `amdgpu/smu_14_0_2.bin` |  |
| `amdgpu/smu_14_0_3.bin` |  |
| `amdgpu/smu_14_0_3_kicker.bin` |  |

