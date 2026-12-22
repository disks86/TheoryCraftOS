# AMD GFX10.3 / RDNA2: Navi 21, 22, 23, 24, Van Gogh, Rembrandt, Raphael and Mendocino

This document describes the second RDNA generation of AMD graphics processors (graphics core "GC 10.3", called GFX10.3 or GFX103 in
user-mode drivers): the discrete Navi 21, 22, 23 and 24 chips and the APUs Van Gogh, Rembrandt (Yellow Carp), the Raphael graphics core
(GC 10.3.6) and Mendocino (GC 10.3.7). It covers what is specific to this generation: identification, the register map and segment
bases, the bring-up of the graphics core with its GFX10.3 changes (two graphics pipes, shader-array harvesting, power brake, the
cleaner shader), SDMA 5.2 with up to four instances and the last-level-cache ("Infinity Cache", MALL) policy bits, GFXHUB 2.1 and
MMHUB 2.1/2.3, the render state that changed from GFX10, and the two new graphics features: hardware ray intersection and
variable-rate shading (VRS).

GFX10.3 is an evolution of GFX10 (Navi1x). Where a sequence is unchanged this document gives it in short form and names the place in
[Navi1x.md](Navi1x.md) where it is written out step by step; every difference is stated here. The parts shared with other amdgpu-era
chips are in their own documents:

- [AmdgpuCore.md](AmdgpuCore.md): device model, IP discovery table, memory manager, command submission interface, scheduler.
- [FirmwarePspSmu.md](FirmwarePspSmu.md): firmware container formats, the PSP boot and load protocol, the SMU message interface.
- [AtomBios.md](AtomBios.md): the video BIOS tables and command interpreter.
- [DisplayCore.md](DisplayCore.md): the DCN display block (DCN 3.0 and 3.1 on these chips).
- [VideoCodecs.md](VideoCodecs.md): VCN and JPEG engines (VCN 3.0 and 3.1 on these chips).
- [GcnShaderIsa.md](GcnShaderIsa.md): the shader instruction set.
- [Navi1x.md](Navi1x.md) (GFX10, the predecessor), [Navi3x.md](Navi3x.md) (GFX11, the successor) and [Vega.md](Vega.md) (GFX9) for
  comparison.

Long lists are in six companion files generated from the reference headers and data tables:

- [Navi2x.Registers.md](Navi2x.Registers.md): the GFX10.3 pipeline registers that user-mode drivers know (config, SH, context and
  user-config ranges, plus the system registers listed in the database), every bit field and enumerated value.
- [Navi2x.KernelRegisters.md](Navi2x.KernelRegisters.md): every register the kernel-side bring-up touches, per IP block (GC 10.3 with
  GRBM, CP, RLC and clock gating; GFXHUB 2.1; MMHUB 2.1; MMHUB 2.3; SDMA 5.2; OSSSYS (IH); HDP 5.0; ATHUB 2.1; SMUIO; NBIO 2.3), with
  segment, dword index, MMIO byte offset and fields.
- [Navi2x.GoldenRegisters.md](Navi2x.GoldenRegisters.md): the per-chip golden register tables of the graphics core.
- [Navi2x.ClearState.md](Navi2x.ClearState.md): the clear-state context register defaults and the machine code of the cleaner shader.
- [Navi2x.Packets.md](Navi2x.Packets.md): the PM4 type-3 opcodes, every SDMA 5.x packet word by word, and the queue descriptors (MQD)
  and preemption metadata.
- [Navi2x.ProductNames.md](Navi2x.ProductNames.md): product names per PCI device and revision ID (from libdrm's `amdgpu.ids`).

## 1. Scope and identification

### 1.1 Chips covered

All devices have PCI vendor ID `0x1002`.

| Chip (code name) | PCI device IDs | Products (typical) | Kind | GC version |
|---|---|---|---|---|
| Navi 21 (Sienna Cichlid) | `0x73A0`, `0x73A1`, `0x73A2`, `0x73A3`, `0x73A5`, `0x73A8`, `0x73A9`, `0x73AB`, `0x73AC`, `0x73AD`, `0x73AE`, `0x73AF`, `0x73BF` | Radeon RX 6800/6900/6950, Pro W6800 | discrete | 10.3.0 |
| Navi 22 (Navy Flounder) | `0x73C0`, `0x73C1`, `0x73C3`, `0x73DA`, `0x73DB`, `0x73DC`, `0x73DD`, `0x73DE`, `0x73DF` | Radeon RX 6700/6750, mobile 6800M | discrete | 10.3.2 |
| Navi 23 (Dimgrey Cavefish) | `0x73E0`, `0x73E1`, `0x73E2`, `0x73E3`, `0x73E8`, `0x73E9`, `0x73EA`, `0x73EB`, `0x73EC`, `0x73ED`, `0x73EF`, `0x73FF` | Radeon RX 6600/6650, Pro W6600 | discrete | 10.3.4 |
| Navi 24 (Beige Goby) | `0x7420`, `0x7421`, `0x7422`, `0x7423`, `0x7424`, `0x743F` | Radeon RX 6400/6500, Pro W6400 | discrete | 10.3.5 |
| Van Gogh | matched through the display class and the IP discovery table (no fixed list); `0x163F` seen in practice | Steam Deck APU | APU | 10.3.1 |
| Rembrandt (Yellow Carp) | `0x164D`, `0x1681` | Ryzen 6000 mobile (Radeon 660M/680M) | APU | 10.3.3 |
| Raphael graphics | matched through discovery; `0x164E` seen in practice | Ryzen 7000 desktop integrated graphics (Radeon 610M) | APU | 10.3.6 |
| Mendocino | matched through discovery; `0x1506` (AMD PAL `amdgpu_asic.h`; libdrm names it Radeon 610M) | Ryzen 7020 mobile (Radeon 610M) | APU | 10.3.7 |

The product column summarises the per-revision names that libdrm's `amdgpu.ids` table gives, with the product families of the
kernel's hardware list (`Documentation/gpu/amdgpu/apu-asic-info-table.csv`: Steam Deck, Ryzen 6000, Ryzen 7000, Ryzen 7x20); the full (device, revision, product)
list is in [Navi2x.ProductNames.md](Navi2x.ProductNames.md). Names are for display only. A driver identifies the generation from the
GC version in the IP discovery table ([AmdgpuCore.md](AmdgpuCore.md)); the PCI ID list matters only to decide whether to bind at all.
The Linux driver binds any AMD device of the display class whose discovery table it can read, which is how the APUs without a fixed
list are found.

Values read from real chips (Mesa `src/amd/common/amdgpu_devices.c`, device-information captures used by Mesa's offline tools):

| Chip | Device / PCI rev | `chip_rev` / external rev | `GB_ADDR_CONFIG` | SE × SA, CUs per SA | RBs (mask) | TCCs | MALL |
|---|---|---|---|---|---|---|---|
| Navi 21 (RX 6800) | `0x73BF` / `0xC3` | `0x01` / `0x29` | `0x00000444` | 4 × 2, 10 (60 CUs active: one SE fully harvested) | 16 (`0xFF0F`) | 16 | 128 MiB |
| Van Gogh | `0x163F` / `0xAE` | `0x00` / `0x01` | `0x00000142` | 1 × 1, 8 | 2 (`0x3`) | 4 | none |
| Rembrandt | `0x1681` / `0xC3` | `0x02` / `0x20` | `0x00000242` | 1 × 2, 6 | 4 (`0xF`) | 4 | none |
| Raphael (GC 10.3.6) | `0x164E` / `0xC1` | `0x01` / `0x02` | `0x00000042` | 1 × 1, 2 | 1 (`0x1`) | 2 | none |

The Navi 21 capture shows a whole SE harvested (SE 1 has no active CU), the case that the binner workaround of section 7.8 covers.
The external revisions agree with section 1.2 (`0x01 + 0x28 = 0x29`; Rembrandt `0x1681` reports `0x20`). All four report 8 hardware
contexts, a 100 MHz GPU counter (`gpu_counter_freq` 100000 kHz) and the kernel value `num_shader_visible_vgprs` = 1024.

The kernel family numbers reported to user mode are: `NV` (143, `0x8F`) for the four discrete chips, `VGH` (144) for Van Gogh, `YC`
(146) for Rembrandt, `GC_10_3_6` (149) and `GC_10_3_7` (151). The APU flag is set for GC 10.3.1, 10.3.3, 10.3.6 and 10.3.7.

### 1.2 Revision identification

The silicon revision is the field `STRAP_ATI_REV_ID_DEV0_F0` [27:24] of NBIO `RCC_DEV0_EPF0_STRAP0` (MMIO `0x034C4`, discrete chips).
The "external revision" that the address library uses to tell the chips apart is derived from it:

| Chip | External revision | Range recognised by user mode |
|---|---|---|
| Navi 21 | revision + `0x28` | `0x28 <= x < 0x32` (family NV) |
| Navi 22 | revision + `0x32` | `0x32 <= x < 0x3C` (family NV) |
| Navi 23 | revision + `0x3C` | `0x3C <= x < 0x46` (family NV) |
| Navi 24 | revision + `0x46` | `0x46 <= x < 0x50` (family NV) |
| Van Gogh | revision + `0x01` | own family (VGH) |
| Rembrandt | revision + `0x01`; device `0x1681` always reports `0x20` | own family (YC) |
| GC 10.3.6, GC 10.3.7 | revision + `0x01` | own families |

The PCI revision ID (configuration space offset 8) matters in one place: on Navi 22 boards whose PCI revision is `0xC1`, `0xC2`, `0xC3`,
`0xC5`, `0xC7`, `0xCF` or `0xDF` and whose discovery table reports VCN instance 1 as version 3.0.1, the table's harvest information is
wrong: treat VCN instance 1 as harvested (absent).

### 1.3 IP block versions

| Block | Navi 21 | Navi 22 | Navi 23 | Navi 24 | Van Gogh | Rembrandt | GC 10.3.6 | GC 10.3.7 |
|---|---|---|---|---|---|---|---|---|
| GC | 10.3.0 | 10.3.2 | 10.3.4 | 10.3.5 | 10.3.1 | 10.3.3 | 10.3.6 | 10.3.7 |
| SDMA | 5.2.0 | 5.2.2 | 5.2.4 | 5.2.5 | 5.2.1 | 5.2.3 | 5.2.6 | 5.2.7 |
| SDMA instances | 4 | 2 | 2 | 1 | 1 | 1 | 1 | 1 |
| MMHUB | 2.1.0 | 2.1.0 or 2.1.1 | 2.1.0 or 2.1.1 | 2.1.2 | 2.3.0 | 2.3.0 or 2.4.x | 2.4.x | 2.4.x |
| MP0 (PSP) / MP1 (SMU) | 11.0.7 | 11.0.11 | 11.0.12 | 11.0.13 | 11.5.0 | 13.0.1 or 13.0.3 | 13.0.5 | 13.0.8 |
| OSSSYS (IH) | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x |
| HDP | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x | 5.2.x |
| NBIO | 3.3.x | 3.3.x | 3.3.x | 3.3.x | 7.2.0 | 7.2.1 or 7.3.0 | 7.5.0 or 7.5.1 | 7.5.0 or 7.5.1 |
| SMUIO | 11.0.x | 11.0.x | 11.0.x | 11.0.x | 11.5.0 | 13.0.1 | 13.0.3 or 13.0.x | 13.0.x |
| UMC | 8.7.0 | 8.7.x | 8.7.x | 8.7.x | 8.x | 8.x | none | none |
| VCN | 3.0.0 (+3.0.x) | 3.0.0 (+3.0.1) | 3.0.16 | 3.0.33 (no JPEG) | 3.0.2 | 3.1.1 | 3.1.2 | 3.1.2 or 3.1.1 (unverified) |
| DCN | 3.0.0 | 3.0.0 | 3.0.2 | 3.0.3 | 3.0.1 | 3.1.2 or 3.1.3 | 3.1.5 | 3.1.6 |

The SDMA instance counts are those the Linux driver hard-coded before it read them from the discovery table (Linux v5.15,
`drivers/gpu/drm/amd/amdgpu/sdma_v5_2.c`, `sdma_v5_2_early_init`: Sienna Cichlid 4; Navy Flounder and Dimgrey Cavefish 2; Van Gogh,
Beige Goby and Yellow Carp 1). The per-chip base headers are no evidence either way (`sienna_cichlid_ip_offset.h` defines SDMA0
and SDMA1 bases, `beige_goby_ip_offset.h` and `yellow_carp_offset.h` SDMA0 only, `dimgrey_cavefish_ip_offset.h` and
`vangogh_ip_offset.h` none), so the counts rest on the v5.15 driver; the current driver reads them from the discovery table. In the same v5.15 driver the MMHUB fault decoder used one client table for Sienna Cichlid,
Navy Flounder and Dimgrey Cavefish and another for Beige Goby; in v5.16 these became the cases 2.1.0/2.1.1 and 2.1.2, so Navi 22 and
23 report 2.1.0 or 2.1.1 (which one each reports is not recorded in any source used here). The NBIO column follows the v5.15
`nbio_v7_2.c`, whose only chip-specific branches select the alternative registers for Yellow Carp (now the 7.2.1 and 7.3.0 cases),
so Van Gogh takes the plain 7.2.0 path; 7.5.0 and 7.5.1 are the two later APUs, in an order no source here states.

Entries with "x" or "or" were not read out of a discovery dump; the code paths that consume them accept every listed
variant with the same behaviour (IH 5.2.0 and 5.2.1 are both handled as OSSSYS 5.x; HDP 5.2.0 uses the HDP 5.0 sequences and 5.2.1 the
HDP 5.2 ones; NBIO 2.3.x and 3.3.0-3.3.3 use the NBIO 2.3 sequences, NBIO 7.2.0, 7.2.1, 7.3.0, 7.5.0 and 7.5.1 the NBIO 7.2 sequences;
SMUIO 11.0.6, 11.5.0 and 13.0.1 the SMUIO 11.0.6 set and 13.0.3 its own; MMHUB 2.3.0, 2.4.0 and 2.4.1 the MMHUB 2.3 sequences and
everything else the MMHUB 2.0/2.1 sequences). The DCN column is confirmed by the display firmware selection (section 8): DCN 3.0.0
with GC 10.3.0 is Navi 21 and with any other GC is Navi 22; 3.0.1 is Van Gogh, 3.0.2 Navi 23, 3.0.3 Navi 24, 3.1.2/3.1.3 Yellow Carp,
3.1.5 the GC 10.3.6 APU and 3.1.6 the GC 10.3.7 APU: the display clock manager of DCN 3.1.5 talks to the SMU through the MP 13.0.5
register header and that of DCN 3.1.6 through the MP 13.0.8 header (`display/dc/clk_mgr/dcn315/dcn315_smu.c`,
`dcn316/dcn316_smu.c`), and MP 13.0.5 / 13.0.8 are the GC 10.3.6 / 10.3.7 PSP and SMU versions. The kernel's own hardware list
(Linux `Documentation/gpu/amdgpu/apu-asic-info-table.csv` and `dgpu-asic-info-table.csv`) states the pairings directly: Raphael (also
Granite Ridge and Dragon Range) = DCN 3.1.5, GC 10.3.6, SDMA 5.2.6, MP0/MP1 13.0.5; Mendocino = DCN 3.1.6, GC 10.3.7, SDMA 5.2.7,
MP0/MP1 13.0.8; Rembrandt = DCN 3.1.2, GC 10.3.3, SDMA 5.2.3, MP 13.0.3; Van Gogh = DCN 3.0.1, GC 10.3.1, SDMA 5.2.1, MP 11.5.0; and
for the four discrete chips the DCN, GC, VCN, SDMA and MP versions of the table above. That list disagrees with the table above on
two VCN versions: it gives VCN 3.1.0 for Van Gogh and VCN 3.1.1 for Mendocino. The driver code supports 3.0.2 for Van Gogh (the Steam
Deck firmware quirk of section 13 is keyed on VCN 3.0.2, and the driver has no VCN 3.1.0 case at all), so the list is wrong there;
for Mendocino the driver accepts both 3.1.1 (firmware `yellow_carp_vcn.bin`) and 3.1.2 (`vcn_3_1_2.bin`) with the same code, and
which one Mendocino reports is not settled by any source (the 3.1.2 in the table is unverified; section 19). Navi 24 has no JPEG
engine. GC 10.3.6
and 10.3.7 have no UMC block in the driver: the memory controller is not programmed or queried by it (no ECC reporting), so a driver
needs none.

## 2. Sources

Linux kernel, `drivers/gpu/drm/amd/` (commit 21eda3ea):

- `amdgpu/amdgpu_drv.c` (PCI ID table), `amdgpu/amdgpu_discovery.c` (IP versions to sequence mapping, the Navy Flounder VCN quirk,
  family numbers), `amdgpu/nv.c` (external revision, reset method, clock- and power-gating flags, video capabilities),
  `include/uapi/drm/amdgpu_drm.h` (family numbers).
- `amdgpu/gfx_v10_0.c` (graphics core, including every GFX10.3 branch), `amdgpu/gfx_v10_0_cleaner_shader.h`,
  `amdgpu/clearstate_gfx10.h`, `amdgpu/nvd.h`, `include/v10_structs.h`.
- `amdgpu/sdma_v5_2.c`, `amdgpu/navi10_sdma_pkt_open.h`, `include/ivsrcid/sdma0/irqsrcs_sdma0_5_0.h`, `include/soc15_ih_clientid.h`.
- `amdgpu/gmc_v10_0.c`, `amdgpu/gfxhub_v2_1.c`, `amdgpu/mmhub_v2_0.c`, `amdgpu/mmhub_v2_3.c`, `amdgpu/athub_v2_1.c`,
  `amdgpu/hdp_v5_0.c`, `amdgpu/umc_v8_7.c`.
- `amdgpu/navi10_ih.c`, `amdgpu/nbio_v2_3.c`, `amdgpu/nbio_v7_2.c`, `amdgpu/smuio_v11_0_6.c`, `amdgpu/psp_v11_0.c`,
  `amdgpu/psp_v13_0.c`, `amdgpu/amdgpu_ucode.c`, `amdgpu/amdgpu_vcn.c`, `pm/swsmu/smu11/smu_v11_0.c`, `pm/swsmu/smu13/smu_v13_0.c`.
- `display/amdgpu_dm/amdgpu_dm.c`, `display/amdgpu_dm/amdgpu_dm_dmub.c` and `.h` (display engine counts, display firmware names).
- Register headers `include/asic_reg/gc/gc_10_3_0_{offset,sh_mask}.h`, `mmhub/mmhub_2_0_0_*`, `mmhub/mmhub_2_3_0_*`,
  `oss/osssys_5_0_0_*`, `nbio/nbio_2_3_*`, `athub/athub_2_1_0_*`, `hdp/hdp_5_0_0_*`, `smuio/smuio_11_0_6_*`, and the per-chip
  `include/sienna_cichlid_ip_offset.h`, `dimgrey_cavefish_ip_offset.h`, `beige_goby_ip_offset.h`, `vangogh_ip_offset.h`,
  `yellow_carp_offset.h` (segment bases); `include/asic_reg/nbio/nbio_7_2_0_{offset,sh_mask}.h` (NBIO 7.x, section 7.2.1);
  `include/asic_reg/umc/umc_8_7_0_{offset,sh_mask}.h` and `amdgpu/umc_v8_7.h` (section 9.7).
- `amdgpu/amdgpu_device.c`, `amdgpu/amdgpu_drv.c`, `amdgpu/amdgpu_fence.c`, `amdgpu/amdgpu_gfx.c`, `pm/swsmu/amdgpu_smu.c`,
  `pm/swsmu/smu11/vangogh_ppt.c`, `pm/swsmu/smu11/sienna_cichlid_ppt.c` (S0ix, section 15.7; the SMU ECC table, section 9.7).
- `display/dc/clk_mgr/dcn315/dcn315_smu.c`, `display/dc/clk_mgr/dcn316/dcn316_smu.c` (DCN-to-MP pairing, section 1.3).
- `amdgpu/amdgpu_reg_access.c` (register reads beyond the BAR go through the SMN index/data pair).

Linux kernel v5.15 (tag `v5.15`, fetched from the public kernel repository; older than the commit above, used where the current
driver reads a value from the discovery table that the older one hard-coded per chip): `amdgpu/sdma_v5_2.c` (SDMA instance count per
chip), `amdgpu/nv.c` (Navy Flounder using the Sienna Cichlid base table, external revisions, reset method per chip),
`amdgpu/mmhub_v2_0.c` (client table per chip), `amdgpu/nbio_v7_2.c` (the Yellow Carp-only register paths). Mainline agrees with every
value taken from it; mainline only moved the selection to the IP version.

libdrm, `data/amdgpu.ids` (product names; [Navi2x.ProductNames.md](Navi2x.ProductNames.md)). Mainline Linux and Mesa carry no
product names.

AMD, "RDNA 2" Instruction Set Architecture Reference Guide (30 November 2020 edition, from GPUOpen): section 8.2.10 "Ray Tracing"
(Tables 48 VGPR contents, 49 resource contents, 50 return modes; instruction restrictions), section 12.16 (MIMG opcodes 230 and 231),
section 8.2 image resource table (`LLC_NOALLOC` values, `BIG_PAGE`). Mesa agrees with every field it uses; it does not use the A16
forms, return mode 0, box growing or `big_page`, which come from the guide only.

LLVM AMDGPU backend, assembler test `llvm/test/MC/AMDGPU/gfx1030_new.s` (`image_bvh_intersect_ray` and
`image_bvh64_intersect_ray` with and without `a16`: 11/12 address VGPRs, 8/9 with A16, opcodes 230/231 in the encodings; agrees with
the ISA guide).

AMD Platform Abstraction Library (PAL, AMD's own user-mode driver core, read-only tree `pal/src`):
`core/hw/amdgpu_asic.h` (family numbers and external-revision ranges, device `0x1506` = Mendocino),
`core/hw/gfxip/gfx9/gfx9SettingsLoader.cpp` (per-chip workarounds), `gfx9PerfExperiment.cpp` (counter start/stop, thread-trace
stop), `gfx9UniversalCmdBuffer.cpp` (VRS rate encoding and `PA_CL_VRS_CNTL`), `gfx9MaskRam.cpp`, `rpm/gfx9/gfx9RsrcProcMgr.cpp` and
`settings_gfx9.json` (VRS HTILE encodings), `gfx9Device.cpp` (BVH and buffer descriptors, `CalcLlcNoalloc`, BIG_PAGE rules),
`chip/gfx10_sq_ko_reg.h` (BVH descriptor layout). Where PAL and Mesa differ, both are given; Mesa is the driver this document
otherwise follows.

Linux `Documentation/gpu/amdgpu/apu-asic-info-table.csv` and `dgpu-asic-info-table.csv` (the kernel's per-product IP version list,
section 1.3).

Chips and Cheese, "AMD's RDNA 2: Shooting For the Top" (intersection-test rate per clock in the texture path; section 3 only).

Mesa, `src/amd/` (commit 3a97c266):

- `common/amd_family.h`, `common/ac_gpu_info.c` (limits, cache sizes, hardware bug flags), `addrlib/src/amdgpu_asic_addr.h`.
- `registers/gfx103.json`, `registers/gfx10-rsrc.json` (the GFX10.3 descriptor variants), `registers/registers-manually-defined.json`
  (`GE_VRS_RATE`), `registers/pkt3.json`, `common/sid.h`.
- `common/ac_cmdbuf.c` (state preamble), `common/ac_descriptors.c`, `common/ac_shader_util.c`, `common/ac_cmdbuf_sdma.c` and
  `common/sid.h` (SDMA 5.2 cache policy), `common/nir/ac_nir_lower_ngg*.c`.
- Ray tracing: `vulkan/bvh/bvh_defines.h`, `vulkan/bvh/encode.h` and `encode.comp` (node layouts),
  `vulkan/nir/radv_nir_rt_common.c` (BVH descriptor and result handling), `compiler/aco_opcodes.py` and
  `compiler/instruction_selection/aco_select_nir_intrinsics.cpp` (intersection instruction operands); the software emulation of the
  instruction in `radv_nir_rt_common.c` was used as a reference for the result format.
- Variable-rate shading: `vulkan/radv_cmd_buffer.c`, `vulkan/radv_pipeline_graphics.c`, `vulkan/radv_shader.c`, `vulkan/radv_device.c`
  and the NIR passes that export and import the rate (`common/nir/ac_nir_lower_*`, `vulkan/nir/radv_nir_lower_*`); the multiply
  combiner from `vulkan/radv_physical_device.c` (strict multiply property) and the combiner-mode enum of `registers/gfx103.json`.
- `common/amdgpu_devices.c` (device information captured from real Navi 21, Van Gogh, Rembrandt and Raphael systems, section 1.1).
- RB+: `common/ac_formats.c` (`ac_set_sx_downconvert_state_for_mrt`), `src/gallium/drivers/radeonsi/si_state.c` (blend optimisation,
  `DISABLE_DUAL_QUAD`).
- L2 coherency: `common/ac_gpu_info.c` (`tcc_rb_non_coherent`), `common/ac_surface.c` (pipe misalignment),
  `src/gallium/drivers/radeonsi/si_barrier.c`, `si_pipe.h`, `vulkan/radv_cmd_buffer.c`.
- Thread trace and counters: `common/ac_sqtt.c`, `common/ac_gpu_info.c` (`has_sqtt_rb_harvest_bug`, `never_stop_sq_perf_counters`),
  `src/gallium/drivers/radeonsi/si_perfcounter.c`.
- `common/ac_cmdbuf_sdma.c` (SDMA constant-fill limit), `vulkan/radv_physical_device.c` (NGG use on GFX10.3).

## 3. Hardware overview

A Navi2x chip contains the same blocks as a Navi1x chip ([Navi1x.md](Navi1x.md) section 3) with these changes:

- **Graphics core (GC 10.3).** Shader engines (SE) are divided into shader arrays (SA); whole SAs can be fused off (new on GFX10.3),
  as well as individual WGPs and render backends. The texture path executes the new BVH intersection instructions (section
  11.10): one instruction tests a ray against the four children of a box node or against one triangle (AMD "RDNA 2" ISA reference
  guide, section 8.2.10). The intersection hardware sits in each compute unit's texture path and tests four ray/box pairs or one
  ray/triangle pair per clock (Chips and Cheese, "AMD's RDNA 2: Shooting For the Top"; the article does not count units per CU, and
  AMD's marketing name for the unit, "ray accelerator", one per CU, is not stated by any source used here; a throughput figure only,
  not needed to program the hardware). The rasteriser
  supports variable-rate shading (section 11.11). The GE has two graphics pipes, each
  with two queues; the kernel drives one ring on each pipe.
- **MALL / Infinity Cache.** The discrete chips have a memory-attached last-level cache behind the data fabric: 128 MiB on Navi 21,
  96 MiB on Navi 22, 32 MiB on Navi 23 and 16 MiB on Navi 24 (none on the APUs). It is transparent; every client can mark accesses as
  "do not allocate" (`LLC_NOALLOC`) through page-table entries, descriptors, SDMA packets and cache-policy registers.
- **SDMA 5.2.** Up to four instances on Navi 21, fewer on the others. Instances 2 and 3 live at a third GC segment.
- **GFXHUB 2.1** (inside GC) and **MMHUB 2.1** (discrete) or **MMHUB 2.3** (APUs). The GFXHUB register block moved relative to GFX10.1
  (section 5.3).
- **IH (OSSSYS 5.2), HDP 5.x, ATHUB 2.1, NBIO 2.3 (discrete) or 7.2 (APUs).**
- **PSP and SMU.** MP 11.0.x on the discrete chips and Van Gogh (11.5), MP 13.0.x on Rembrandt, Raphael and Mendocino.
- **VCN 3.0 / 3.1, JPEG 3.0** and **DCN 3.0 / 3.1.**

Hardware limits that a driver needs:

| Property | Navi 21 | Navi 22 | Navi 23 | Navi 24 | APUs |
|---|---|---|---|---|---|
| Parameter-cache lines (`pc_lines`) | 1024 | 1024 | 1024 | 512 | 256 |
| Binning max allocation count (`pc_lines / 3`) | 341 | 341 | 341 | 170 | 85 |
| L2 (GL2) per channel (TCC) | 256 KiB | 256 KiB | 256 KiB | 256 KiB | 256 KiB (Rembrandt 512 KiB; Raphael, Mendocino 128 KiB) |
| MALL ("L3") | 128 MiB | 96 MiB | 32 MiB | 16 MiB | none |
| Hardware contexts | 8 | 8 | 8 | 8 | 8 |
| Waves per SIMD (max) | 16 | 16 | 16 | 16 | 16 |
| Physical wave64 VGPRs per SIMD | 512 | 512 | 512 | 512 | 512 |
| Scalar registers per wave | 108 (incl. VCC) | 108 | 108 | 108 | 108 |
| VGPR allocation granularity, wave64 / wave32 | 8 / 16 | 8 / 16 | 8 / 16 | 8 / 16 | 8 / 16 |
| GL2 cache line | 128 bytes | 128 bytes | 128 bytes | 128 bytes | 128 bytes |

The waves-per-SIMD limit dropped from 20 (GFX10) to 16. The user-mode driver derives the "L3" size it reports as `num_tcc ×` 8 MiB on
Navi 21 and 22 and `num_tcc ×` 4 MiB on the others when the kernel does not report the MALL size; the kernel reports the sizes above.
The number of shader engines, shader arrays, render backends and packers is read from `GB_ADDR_CONFIG` and the disable registers
(section 7.5).

## 4. Bus resources

The PCI resources are those of Navi1x ([Navi1x.md](Navi1x.md) section 4): BAR 0 frame-buffer aperture (resizable), BAR 2 doorbells,
BAR 5 registers (MMIO), one MSI/MSI-X vector. DMA addressing is 44 bits wide. The video-memory size in megabytes is in NBIO
`RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` (MMIO `0x0378C`) on the discrete chips. On an APU the "video memory" is a carve-out of system
memory; the CPU reaches it through its physical address, which is the hub's frame-buffer offset (section 9.1), rather than through
BAR 0.

### 4.1 Doorbells

Doorbell assignments are those of Navi1x ([Navi1x.md](Navi1x.md) section 4.1), given as 64-bit doorbell numbers (slot index = number ×
2, BAR 2 byte offset = number × 8):

| 64-bit doorbell | Owner |
|---|---|
| `0x000` | KIQ |
| `0x003`-`0x00A` | Kernel compute rings 0-7 |
| `0x00B`, `0x00C` | MES rings (not used on GC 10.3) |
| `0x08B`, `0x08C` | Graphics rings 0 (pipe 0) and 1 (pipe 1) |
| `0x100`, `0x10A`, `0x114`, `0x11E` | SDMA instances 0-3 |
| `0x178` | IH ring read pointer |
| `0x188`-`0x18B` | VCN |

GFX10.3 uses both graphics doorbells: the second graphics ring is on pipe 1. The graphics doorbell range register
`CP_RB_DOORBELL_RANGE_LOWER` (MMIO `0x0C168`) keeps the range in bits [11:2] on GFX10.3 (the field is listed twice in the companion
with the same position).

### 4.2 Segment bases per chip

Registers are named by a dword index made of a segment base plus an offset (see [Navi1x.md](Navi1x.md) section 5.1 for the scheme).
The bases come from the IP discovery table; these are the values in the reference headers (dword indices):

| Block | Navi 21 | Navi 23 | Navi 24 | Van Gogh | Rembrandt |
|---|---|---|---|---|---|
| GC (also SDMA, GFXHUB) | 0: `0x1260`, 1: `0xA000`, 2: `0x1C000` | same as Navi 21 | same as Navi 21 | 0: `0x1260`, 1: `0xA000` | 0: `0x1260`, 1: `0xA000` |
| HDP | 0: `0x0F20` | same | same | same | same |
| OSSSYS (IH) | 0: `0x10A0` | same | same | same | same |
| NBIO | 0: `0x0000`, 1: `0x0014`, 2: `0x0D20`, 3: `0x10400` | same | same | same | same |
| MP0 | 0: `0x16000` | same | same | same | same |
| MP1 | 0: `0x16000` | 0: `0x16200` | 0: `0x16000` | 0: `0x16000` | 0: `0x16000` |
| THM | 0: `0x16600` | same | same | same | same |
| SMUIO | 0: `0x16800`, 1: `0x16A00` | same | same | same | same |
| CLK | 0: `0x16C00` (and further segments) | same | same | same | same |
| FUSE | 0: `0x17400` | same | same | same | same |
| DF | 0: `0x7000` | same | same | same | same |
| UMC | 0: `0x14000` | same | same | 0: `0x14000` | 0: `0x14000`, 1: `0x54000` |
| DCN (DMU) | 0: `0x0012`, 1: `0x00C0`, 2: `0x34C0`, 3: `0x9000` | same | same | same | same |
| VCN | 0: `0x7800`, 1: `0x7E00` | same | same | same | same |
| ATHUB | 0: `0x0C00` | same | same | 0: `0x0C00`, 1: `0x13300` | 0: `0x0C00`, 1: `0x13300` |
| MMHUB | 0: `0x1A000` | same | same | 0: `0x13200`, 1: `0x1A000` | 0: `0x13200`, 1: `0x1A000` |
| MP2 | none | none | none | 0: `0x16400` | 0: `0x16000` (the same segment-0 base as MP0 and MP1 on this chip) |
| ISP | none | none | none | 0: `0x18000` | (not listed) |

The headers list further segments beyond those in the table, with dword indices past the register BAR (for example GC segment 3 at
`0x02402C00` on Navi 21, reached through the SMN index/data pair); a driver that uses only the register offsets of the companions
needs only the segments above. Rembrandt's MP0, MP1 and MP2 share all five
bases (`0x16000`, `0x0243FC00`, `0x00DC0000`, `0x00E00000`, `0x00E40000`).

**Navi 22** has no base header of its own because it uses the Navi 21 bases: the Linux driver's fallback for a board without a
readable discovery table called the Sienna Cichlid base-table initialiser for Navy Flounder (Linux v5.15, `amdgpu/nv.c`,
`nv_reg_base_init`). **GC 10.3.6 and GC 10.3.7** have no base header anywhere in the reference trees; take their bases from the
discovery table (section 19 says how to confirm them). Only Navi 21 has SDMA instances 2 and 3 in the third GC segment.
Where a companion table gives "Byte offset" it was computed with the bases above.

## 5. Register reference

### 5.1 Addressing

The scheme is that of GFX10 ([Navi1x.md](Navi1x.md) section 5.1): dword index = segment base + offset, MMIO byte = dword index × 4,
and for GC registers the user-mode byte address divided by 4 equals the dword index, so
[Navi2x.Registers.md](Navi2x.Registers.md) (byte addresses) and [Navi2x.KernelRegisters.md](Navi2x.KernelRegisters.md) (segment,
index, MMIO byte) describe the same space. The packet ranges are unchanged:

| Byte address range | Written with | Contents |
|---|---|---|
| below `0x8000` | direct MMIO | SDMA, IH, HDP, NBIO |
| `0x8000`-`0xAFFF` | `SET_CONFIG_REG` (base `0x2000`) | GRBM, CP, `GB_ADDR_CONFIG`, `SH_MEM_*`, GFXHUB |
| `0xB000`-`0xBFFF` | `SET_SH_REG` (base `0x2C00`) | per-stage shader registers |
| `0xC000`-`0xCFFF` | direct MMIO | CP queue state (HQD/MQD), interrupt control |
| `0x28000`-`0x29FFF` | `SET_CONTEXT_REG` (base `0xA000`) | render state |
| `0x30000`-`0x3FFFF` | `SET_UCONFIG_REG` (base `0xC000`) | GE, VGT rings, scratch, RLC, performance counters |

**Moved registers.** A number of GC registers sit at different offsets on GC 10.3 than on GC 10.1. The kernel tables mark them with a
suffix (`_Sienna_Cichlid`, `_Vangogh`, `_GC_10_3_6`); on GFX10.3 always use the suffixed location:

| Register | GC 10.3 MMIO | Note |
|---|---|---|
| `CP_MEC_CNTL` | `0x086D4` | `MEC_ME1_HALT` [30], `MEC_ME2_HALT` [28] as before |
| `RLC_SAFE_MODE` | `0x3B280` | same fields as GFX10 |
| `RLC_CP_SCHEDULERS` | `0x3B284` | same encoding as GFX10 |
| `RLC_SPARE_INT_0` | `0x3B294` | used by the RLC-guarded register path of virtual functions |
| `SPI_CONFIG_CNTL` | `0x09130` | target of the `SPI_CONFIG_CNTL_REMAP` CAM pair |
| `VGT_ESGS_RING_SIZE`, `VGT_GSVS_RING_SIZE` | `0x08884`, `0x08888` | CAM targets |
| `VGT_TF_RING_SIZE`, `VGT_HS_OFFCHIP_PARAM` | `0x0888C`, `0x08890` | CAM targets |
| `VGT_TF_MEMORY_BASE`, `VGT_TF_MEMORY_BASE_HI` | `0x08894`, `0x08898` | CAM targets |
| `GCR_GENERAL_CNTL` | `0x09F80` | GCR (cache-control) global settings |
| `GC_THROTTLE_CTRL` | `0x0CA40` | power brake (section 7.9) |
| `GCUTCL2_CGTT_CLK_CTRL`, `GCVM_L2_CGTT_CLK_CTRL` | segment 0 index `0x16F3`, `0x15DB` | clock gating |
| `GOLDEN_TSC_COUNT_UPPER/LOWER` | see section 15.2 | per-chip location in SMUIO |

The whole GFXHUB block moved as well (the companion's GFXHUB 2.1 section gives the new offsets; section 5.3 lists the main ones).

### 5.2 SDMA instances

SDMA 5.2 registers use the GC segment bases. Instance 0 is at its listed offset in segment 0; instance 1 at the same offset plus
`0x600` dwords. On Navi 21, instances 2 and 3 use the same register offsets relative to GC segment 2 (base `0x1C000`): instance 2 at
the offset, instance 3 at the offset plus `0x400` (the GC 10.3 header agrees: `SDMA2_GFX_RB_CNTL` is segment 2 index `0x80` and
`SDMA3_GFX_RB_CNTL` index `0x480`). The hypervisor-owned registers (segment 1 offsets `0x5880`-`0x5893`: microcode address and data and
related) are always in GC segment 1, at the instance-0 offset plus `0x20` × instance.

### 5.3 The registers that matter most

MMIO byte offsets on GC 10.3. Full field lists are in the companions.

| Register | MMIO | Fields and use |
|---|---|---|
| `GRBM_STATUS` | `0x08010` | Busy bits per block; `GDS_BUSY` [15], `GE_BUSY_NO_DMA` [16], `GUI_ACTIVE` [31] |
| `GRBM_STATUS2` | `0x08008` | `RLC_BUSY` moved to bit 26 on GC 10.3 (bit 24 on GC 10.1); also `EA_BUSY`, `EA_LINK_BUSY` (polled by the GFXHUB halt) |
| `GRBM_SOFT_RESET` | `0x08020` | `SOFT_RESET_CP` [0], `RLC` [2], `GFX` [16], `CPF` [17], `CPC` [18], `CPG` [19], `SDMA0`-`SDMA3` [23]-[26] |
| `GRBM_GFX_CNTL` | `0x08088` | `PIPEID` [1:0], `MEID` [3:2], `VMID` [7:4], `QUEUEID` [10:8]; `PIPEID` also selects graphics pipe 0 or 1 |
| `GRBM_GFX_INDEX` | `0x30800` | `INSTANCE_INDEX` [7:0], `SA_INDEX` [15:8], `SE_INDEX` [23:16], broadcast bits [29] SA, [30] instance, [31] SE |
| `GB_ADDR_CONFIG` | `0x098F8` | `NUM_PIPES` [2:0], `PIPE_INTERLEAVE_SIZE` [5:3], `MAX_COMPRESSED_FRAGS` [7:6], `NUM_PKRS` [10:8] (log2 packers, new), `NUM_SHADER_ENGINES` [20:19], `NUM_RB_PER_SE` [27:26] |
| `CC_GC_SA_UNIT_DISABLE`, `GC_USER_SA_UNIT_DISABLE` | `0x08924`, `0x08928` | `SA_DISABLE` [15:8]: fused-off and user-disabled shader arrays (new) |
| `CC_RB_BACKEND_DISABLE`, `GC_USER_RB_BACKEND_DISABLE` | `0x098F4`, `0x09B7C` | `BACKEND_DISABLE` [23:16] |
| `CC_GC_SHADER_ARRAY_CONFIG` | `0x089BC` | `INACTIVE_WGPS` [31:16] |
| `CGTS_TCC_DISABLE`, `CGTS_USER_TCC_DISABLE` | `0x3C018`, `0x3C01C` | `TCC_DISABLE` [31:16], `HI_TCC_DISABLE` [15:8]: disabled L2 channels |
| `CP_ME_CNTL` | `0x086D8` | `CE_HALT` [24], `PFP_HALT` [26], `ME_HALT` [28]; pipe resets [16]-[21] |
| `CP_MEC_CNTL` | `0x086D4` | `MEC_ME2_HALT` [28], `MEC_ME1_HALT` [30] |
| `CP_STAT` | `0x08680` | Zero when idle |
| `RLC_CNTL` | `0x3B000` | `RLC_ENABLE_F32` [0] |
| `RLC_SAFE_MODE` | `0x3B280` | `CMD` [0], `MESSAGE` [4:1] |
| `RLC_PG_CNTL` | `0x3B10C` | `GFX_POWER_GATING_ENABLE` [0]; bit 23 disables the RLC-SMU handshake |
| `RLC_PG_DELAY_3` | `0x3B1E0` | `CGCG_ACTIVE_BEFORE_CGPG`: the APUs' RLC firmware reads 16 bits [15:0] |
| `RLC_CGCG_CGLS_CTRL` | `0x3B124` | Coarse clock gating |
| `RLC_CP_SCHEDULERS` | `0x3B284` | KIQ selection, byte 0: queue [2:0], pipe [4:3], ME [6:5], valid [7] |
| `RLC_CSIB_ADDR_LO` / `_HI` / `RLC_CSIB_LENGTH` | `0x3B288`... | Clear-state buffer |
| `RLC_RLCS_BOOTLOAD_STATUS` | `0x3BA34` | `BOOTLOAD_COMPLETE` [31] |
| `CPG_PSP_DEBUG`, `CPC_PSP_DEBUG` | `0x3F040`, `0x3F044` | `GPA_OVERRIDE` [3] |
| `PA_SC_ENHANCE_3` | `0x08B94` | `FORCE_PBB_WORKLOAD_MODE_TO_ZERO` [3] (section 7.8) |
| `SCRATCH_REG0` | `0x30100` | Ring tests |
| `GCVM_L2_CNTL` .. `GCVM_L2_CNTL5` | `0x0A070`, `0x0A074`, `0x0A078`, `0x0A0D0`, `0x0A0F0` | GFXHUB L2 |
| `GCVM_L2_PROTECTION_FAULT_CNTL` / `_CNTL2` | `0x0A090` / `0x0A094` | Fault behaviour |
| `GCVM_L2_PROTECTION_FAULT_STATUS` | `0x0A0A0` | Fault details |
| `GCVM_L2_PROTECTION_FAULT_ADDR_LO32/HI32` | `0x0A0A4` / `0x0A0A8` | Faulting page |
| `GCVM_CONTEXT0_CNTL` | `0x0A170` | + 4 × VMID |
| `GCVM_INVALIDATE_ENG0_SEM` / `_REQ` / `_ACK` | `0x0A1B4` / `0x0A1FC` / `0x0A244` | + 4 × engine; engine 17 at `0x0A1F8` / `0x0A240` / `0x0A288` |
| `GCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32/HI32` | `0x0A28C` / `0x0A290` | + 8 × engine |
| `GCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` | `0x0A31C` / `0x0A320` | + 8 × VMID |
| `GCVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32/HI32` | `0x0A39C` / `0x0A3A0` | + 8 × VMID |
| `GCVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32/HI32` | `0x0A41C` / `0x0A420` | + 8 × VMID |
| `GCMC_VM_FB_OFFSET` | `0x0A51C` | Video memory offset in the physical space (APUs), << 24 |
| `GCUTCL2_HARVEST_BYPASS_GROUPS` | `0x0A560` | Van Gogh, Rembrandt: SA harvest for the UTCL2 (section 9.3); Yellow Carp location, the GC 10.3 header has `0x0A568` |
| `GCMC_VM_FB_LOCATION_BASE` / `_TOP` | `0x0A570` / `0x0A574` | `FB_BASE`/`FB_TOP` [23:0], << 24 |
| `GCMC_VM_AGP_TOP` / `_BOT` / `_BASE` | `0x0A578` / `0x0A57C` / `0x0A580` | System aperture |
| `GCMC_VM_SYSTEM_APERTURE_LOW_ADDR` / `_HIGH_ADDR` | `0x0A584` / `0x0A588` | << 18 |
| `GCMC_VM_MX_L1_TLB_CNTL` | `0x0A58C` | L1 TLB |
| `SDMA0_CNTL` | `0x049F0` | `TRAP_ENABLE` [0], `UTC_L1_ENABLE` [1], `MIDCMD_PREEMPT_ENABLE` [5], `AUTO_CTXSW_ENABLE` [18] |
| `SDMA0_POWER_CNTL`, `SDMA0_CLK_CTRL` | `0x049E8`, `0x049EC` | SDMA light sleep and clock gating |
| `SDMA0_F32_CNTL` | `0x04A28` | `HALT` [0] |
| `SDMA0_GFX_RB_CNTL` | `0x04B80` | `RB_ENABLE` [0], `RB_SIZE` [5:1], `RPTR_WRITEBACK_ENABLE` [12], `RPTR_WRITEBACK_TIMER` [20:16], `RB_PRIV` [23], `RB_VMID` [27:24] |
| `IH_RB_CNTL` | `0x04480` | Interrupt ring 0 control |
| `IH_RB_RPTR` / `IH_RB_WPTR` | `0x0448C` / `0x04490` | Byte offsets |
| `IH_CNTL2` | `0x04584` | Self-interrupt write-pointer update (section 14.2) |
| `IH_CHICKEN` (GC 10.3 location) | `0x048B4` | `MC_SPACE_GPA_ENABLE` [4] |
| `HDP_READ_CACHE_INVALIDATE` / `HDP_MISC_CNTL` | `0x03FC4` / `0x03FCC` | HDP |
| `ATHUB_MISC_CNTL` | `0x03024` | `CG_ENABLE` [6], `CG_MEM_LS_ENABLE` [7] |
| `BIF_BX_PF_GPU_HDP_FLUSH_REQ` / `_DONE` | `0x03898` / `0x0389C` | HDP flush handshake (NBIO 2.3), `CP0`-`CP9` [0..9], `SDMA0` [10], `SDMA1` [11] |
| `PCIE_INDEX2` / `PCIE_DATA2` | `0x00038` / `0x0003C` | SMN index/data |
| `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` | `0x0378C` | Video memory in MiB |
| `MP0_SMN_C2PMSG_81` | `0x58244` | PSP sign of life |

## 6. Access patterns

The access mechanisms are unchanged from GFX10 and are written out in [Navi1x.md](Navi1x.md) section 6:

- **Direct MMIO** (6.1) and **indirect SMN access** through `PCIE_INDEX2`/`PCIE_DATA2` (6.2).
- **Queue select** through `GRBM_GFX_CNTL` (6.3). On GFX10.3 `PIPEID` 0 or 1 with `MEID` 0 selects one of the two graphics pipes; the
  legacy ring registers `CP_RB0_*` belong to pipe 0 and `CP_RB1_*` to pipe 1, but both are reached through the selector.
- **Instance select** through `GRBM_GFX_INDEX` (6.4), restoring `0xE0000000` afterwards.
- **RLC safe mode** (6.5): write `RLC_SAFE_MODE` (MMIO `0x3B280` on GFX10.3) = 3, poll until `CMD` [0] reads 0 (1 µs steps, 100 ms),
  write the registers, write 1 to exit.
- **Register access through a ring** (6.6). The write-then-wait packet pair is always reliable on GFX10.3 firmware (the reference
  enables it for every GC 10.3 version without a firmware check).

### 6.1 Remapped user-mode registers (GRBM CAM)

Same mechanism as GFX10 ([Navi1x.md](Navi1x.md) section 6.7), with the GFX10.3 register locations: write `GRBM_CAM_INDEX` (MMIO
`0x3E810`) = 0, then for each pair `GRBM_CAM_DATA_UPPER` (MMIO `0x3E818`) = 0 and `GRBM_CAM_DATA` (MMIO `0x3E814`) =
`alias index | real index << 16` (low 16 bits of each dword index). The pairs, in order:

| Alias (user config) | Real register on GC 10.3 |
|---|---|
| `VGT_TF_RING_SIZE_UMD` | `VGT_TF_RING_SIZE` (MMIO `0x0888C`) |
| `VGT_TF_MEMORY_BASE_UMD` | `VGT_TF_MEMORY_BASE` (`0x08894`) |
| `VGT_TF_MEMORY_BASE_HI_UMD` | `VGT_TF_MEMORY_BASE_HI` (`0x08898`) |
| `VGT_HS_OFFCHIP_PARAM_UMD` | `VGT_HS_OFFCHIP_PARAM` (`0x08890`) |
| `VGT_ESGS_RING_SIZE_UMD` (`0x30900`) | `VGT_ESGS_RING_SIZE` (`0x08884`) |
| `VGT_GSVS_RING_SIZE_UMD` | `VGT_GSVS_RING_SIZE` (`0x08888`) |
| `SPI_CONFIG_CNTL_REMAP` (`0x31100`) | `SPI_CONFIG_CNTL` (`0x09130`) |

The "is it already programmed" probe (write `0xDEADBEEF` through the ESGS alias and read the real register) is done only on the discrete
chips (GC 10.3.0, 10.3.2, 10.3.4, 10.3.5); on the APUs the reference treats the CAM as already programmed by firmware and skips the
check entirely: the check reports "already programmed", so the reference never writes the pairs on Van Gogh, Rembrandt, GC 10.3.6
or GC 10.3.7. On the discrete chips the pairs are written only when the probe shows the CAM is not yet set. The probe itself, step
by step: save `VGT_ESGS_RING_SIZE` (real, `0x08884`); write 0 to it; write `0xDEADBEEF` to the alias `VGT_ESGS_RING_SIZE_UMD`
(`0x30900`); read the real register: if it reads `0xDEADBEEF` the CAM is programmed, so write the saved value back through the alias
and stop; otherwise write the saved value back to the real register and program the pairs. Follow the reference on the APUs and leave
the CAM alone (whether the probe or a rewrite is harmless there is listed under "Needs a hardware test" in section 19). A virtual
function does not touch the CAM.

## 7. Initialization

### 7.1 Overall order

1. Map BAR 5 and BAR 2; read the IP discovery table ([AmdgpuCore.md](AmdgpuCore.md)). Every GFX10.3 chip has one.
2. Decide whether a reset is needed (section 15.1).
3. Post the card through the video BIOS if it has not been posted ([AtomBios.md](AtomBios.md)); the APUs are posted by system
   firmware.
4. Bring up the blocks in this order: common (NBIO), memory controller (GMC: both hubs), interrupt handler, PSP (loads all firmware),
   SMU, display, graphics core, SDMA, VCN, JPEG.
5. Late: enable clock and power gating per section 15.3.

### 7.2 Common (NBIO) hardware init

As Navi1x ([Navi1x.md](Navi1x.md) section 7.2) except that the two PCIe workarounds (8 GT/s symbol-per-clock mode and L1 link-width
reconfiguration) apply only to Navi 10, 12 and 14 and are skipped on every GFX10.3 chip:

1. Program ASPM if it is to be used (NBIO 2.3: [Navi1x.md](Navi1x.md) section 15.5). The APUs' NBIO 7.2 sequences have no ASPM
   programming at all: the link belongs to the SoC and is set up by system firmware (section 7.2.1).
2. NBIO init registers (NBIO 2.3: `PCIE_CONFIG_CNTL` max-read-request bits as on Navi1x; NBIO 7.x: section 7.2.1).
3. Remap the HDP flush registers to MMIO `0x7F000` (memory flush) and `0x7F004` (register flush), except on a virtual function.
4. Enable the doorbell aperture (`RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN`).
5. Late: the doorbell self-ring aperture.

On NBIO 3.3.0 (a pass-through configuration), after leaving BACO the doorbell-interrupt status is cleared if the BIF ring is
disabled: when `BIF_RB_CNTL.RB_ENABLE` is 0 and `BIF_DOORBELL_INT_CNTL.DOORBELL_INTERRUPT_STATUS` is set, write
`DOORBELL_INTERRUPT_CLEAR` = 1.

### 7.2.1 NBIO 7.2 / 7.3 / 7.5 (APUs)

NBIO 7.2.0 (Van Gogh), 7.2.1 and 7.3.0 (Rembrandt), 7.5.0 and 7.5.1 (the two later APUs) share one set of sequences
(`amdgpu/nbio_v7_2.c`, `include/asic_reg/nbio/nbio_7_2_0_{offset,sh_mask}.h`; dword index = NBIO segment base + offset, segment bases
as in section 4.2: 0 `0x0000`, 1 `0x0014`, 2 `0x0D20`, 3 `0x10400`, 5 `0x4040000`). Two kinds of register:

- **Direct** registers, reached by MMIO at dword index × 4.
- **Port** registers (segments 3 and 5, the PCIe core), reached indirectly: write the byte address (dword index × 4) to
  `BIF_BX_PF0_RSMU_INDEX` (MMIO `0x00050`), read it back to post the write, then read or write `BIF_BX_PF0_RSMU_DATA` (MMIO
  `0x00054`; after a write, read it back). Hold one lock around the pair. (`PCIE_INDEX2`/`PCIE_DATA2` at `0x00038`/`0x0003C` remain the
  SMN index/data pair, as on NBIO 2.3.)

| Register | Segment, offset | Access, address | Fields used |
|---|---|---|---|
| `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0` | 2, `0x0011` | MMIO `0x034C4` | `STRAP_ATI_REV_ID_DEV0_F0` [27:24] (NBIO 7.2.0, 7.5.1) |
| `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0` ("YC" location) | 2, `0x0015` | MMIO `0x034D4` | same field (NBIO 7.2.1, 7.3.0, 7.5.0) |
| `BIF_BX0_BIF_FB_EN` | 2, `0x00FF` | MMIO `0x0387C` | `FB_READ_EN` [0], `FB_WRITE_EN` [1] (7.2.0, 7.5.1) |
| `BIF_BX0_BIF_FB_EN` ("YC" location) | 2, `0x0100` | MMIO `0x03880` | same (7.2.1, 7.3.0, 7.5.0) |
| `RCC_DEV0_EPF0_0_RCC_DOORBELL_APER_EN` | 2, `0x00C0` | MMIO `0x03780` | `BIF_DOORBELL_APER_EN` [0] |
| `RCC_DEV0_EPF0_0_RCC_CONFIG_MEMSIZE` | 2, `0x00C3` | MMIO `0x0378C` | carve-out size in MiB |
| `BIF_BX0_INTERRUPT_CNTL` | 2, `0x00F1` | MMIO `0x03844` | `IH_DUMMY_RD_OVERRIDE` [0], `IH_REQ_NONSNOOP_EN` [3] |
| `BIF_BX0_INTERRUPT_CNTL2` | 2, `0x00F2` | MMIO `0x03848` | dummy-read address >> 8 |
| `BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_BASE_HIGH` / `_LOW` / `_CNTL` | 2, `0x00F3` / `0x00F4` / `0x00F5` | MMIO `0x0384C` / `0x03850` / `0x03854` | CNTL: `EN` [0], `MODE` [1], `SIZE` [19:8] |
| `BIF_BX_PF0_HDP_MEM_COHERENCY_FLUSH_CNTL` | 2, `0x00F7` | MMIO `0x0385C` | HDP flush target when the remap page is not used |
| `BIF_BX_PF0_GPU_HDP_FLUSH_REQ` / `_DONE` | 2, `0x0106` / `0x0107` | MMIO `0x03898` / `0x0389C` | `CP0`-`CP9` [9:0], `SDMA0` [10], `SDMA1` [11] |
| `BIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL` / `_REG_FLUSH_CNTL` | 2, `0x012D` / `0x012E` | MMIO `0x03934` / `0x03938` | remap targets |
| `GDC0_BIF_SDMA0_DOORBELL_RANGE` | 3, `0x4F0AF0` | port, `0x01403BC0` | `OFFSET` [11:2], `SIZE` [20:16] |
| `GDC0_BIF_IH_DOORBELL_RANGE` | 3, `0x4F0AF2` | port, `0x01403BC8` | `OFFSET` [11:2], `SIZE` [20:16] |
| `GDC0_BIF_VCN0_DOORBELL_RANGE` | 3, `0x4F0AF3` | port, `0x01403BCC` | `OFFSET` [11:2], `SIZE` [20:16] |
| `PCIE_CONFIG_CNTL` | 5, `0x420011` | port, `0x11180044` | `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` [27], `_PRIV` [29:28] (7.2.0, 7.5.1) |
| `PCIE_CNTL2` | 5, `0x42001C` | port, `0x11180070` | `SLV_MEM_LS_EN` [16] (plus `MST_MEM_LS_EN`, `REPLAY_MEM_LS_EN` on 7.2.0/7.5.1) |
| `CPM_CONTROL` | 5, `0x420118` | port, `0x11180460` | gate enables: `LCLK_DYN` [0], `TXCLK_DYN` [1], `TXCLK_LCNT` [5], `TXCLK_REGS` [6], `TXCLK_PRBS` [7], `REFCLK_REGS` [8] |
| `BIF1_PCIE_TX_POWER_CTRL_1` | 5, `0x460187` | port, `0x1128061C` | `MST_MEM_LS_EN` [0], `REPLAY_MEM_LS_EN` [3] (7.2.1, 7.3.0, 7.5.0) |
| `BIF1_PCIE_MST_CTRL_3` | 5, `0x4601C6` | port, `0x11280718` | `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` [27], `_PRIV` [29:28] (7.2.1, 7.3.0, 7.5.0) |
| `RCC_DEV2_EPF0_STRAP2` | 5, `0xD802` | SMN `0x10136008` (beyond the register BAR, so through `PCIE_INDEX2`/`PCIE_DATA2`) | `STRAP_NO_SOFT_RESET_DEV2_F0` [7] (7.3.0, 7.5.1) |

Sequences:

1. **Revision:** read the strap register at the location for the NBIO version, field [27:24] (section 1.2).
2. **Init registers:** on 7.2.1, 7.3.0 and 7.5.0 set `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` = 1 and `_PRIV` = 1 in `BIF1_PCIE_MST_CTRL_3`;
   on the others the same two fields in `PCIE_CONFIG_CNTL` (port writes, only if the value changes). Then on 7.3.0 and 7.5.1 clear
   `STRAP_NO_SOFT_RESET_DEV2_F0` in `RCC_DEV2_EPF0_STRAP2` (read, clear bit 7, write).
3. **HDP remap:** write the remap page offsets (MMIO `0x7F000` memory flush, `0x7F004` register flush, i.e. the last 4 KiB page below
   `0x80000`) into `BIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL` and `_REG_FLUSH_CNTL`. A virtual function, or a host whose page size is above
   4 KiB, flushes through `BIF_BX_PF0_HDP_MEM_COHERENCY_FLUSH_CNTL` instead.
4. **Frame-buffer access:** `BIF_FB_EN` = `FB_READ_EN | FB_WRITE_EN` (3) to enable, 0 to disable, at the location for the version.
5. **Doorbells:** `RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN` = 1. Doorbell ranges are port registers with `OFFSET` [11:2] = the
   doorbell slot index and `SIZE` [20:16] = number of slots (SDMA: the instance's range size; IH: 2; VCN: 8); `SIZE` = 0 disables
   the range. Only one SDMA range register exists (the APUs have one SDMA instance). Self-ring aperture (late init): write the
   doorbell BAR physical address to `SELFRING_GPA_APER_BASE_LOW`/`_HIGH`, then `_CNTL` = `EN | MODE` with `SIZE` 0; write `_CNTL` = 0
   to disable.
6. **Interrupt control:** `BIF_BX0_INTERRUPT_CNTL2` = dummy page address >> 8; in `BIF_BX0_INTERRUPT_CNTL` clear `IH_DUMMY_RD_OVERRIDE`
   (dummy read off with MSI, on without) and `IH_REQ_NONSNOOP_EN` (ring in snooped memory).
7. **Clock gating (late):** medium grain: set the six `CPM_CONTROL` gate enables when BIF MGCG is enabled, clear them otherwise. Light
   sleep: on 7.2.1, 7.3.0 and 7.5.0 set `PCIE_CNTL2.SLV_MEM_LS_EN` and the two enables of `BIF1_PCIE_TX_POWER_CTRL_1`; on the others
   set `SLV_MEM_LS_EN`, `MST_MEM_LS_EN` and `REPLAY_MEM_LS_EN` of `PCIE_CNTL2`. Clear the same bits to disable.

There is no ASPM, link-speed or link-width programming and no BACO handling on these NBIO versions in the reference.

### 7.3 Graphics core bring-up

1. Apply the golden registers (section 7.4).
2. Write the cleaner-shader code into a GPU buffer if the firmware supports it (section 7.10).
3. With direct firmware loading only: wait for the SMU, then turn off GPA mode (`GPA_OVERRIDE` in `CPC_PSP_DEBUG` and `CPG_PSP_DEBUG`).
   With PSP loading (the normal case on every GFX10.3 chip) skip this step.
4. Program the GRBM CAM (section 6.1).
5. Program the constants (section 7.5).
6. Start the RLC (section 7.6).
7. Start the command processor and its queues (section 7.7). There is no texture-cache harvest fix-up on GFX10.3 (that was a GFX10.1
   workaround).
8. Navi 21 only: apply the binner workload workaround (section 7.8).
9. Enable the power brake (section 7.9) unless running as a virtual function.
10. Enable the privileged-register, privileged-instruction and bad-opcode interrupts (section 14.4).

On Van Gogh, when shutting the graphics block down, first un-gate power gating (section 15.4), then disable the queues; otherwise the
disable can hang.

### 7.4 Golden registers

The rule is the one of GFX10 ([Navi1x.md](Navi1x.md) section 7.4): (register, AND mask, OR value); write the value when the mask is
`0xFFFFFFFF`, otherwise read-modify-write with `(read & ~mask) | (value & mask)`. Apply once at the start of the graphics-block
initialisation and not on a virtual function. The tables, in [Navi2x.GoldenRegisters.md](Navi2x.GoldenRegisters.md):

| Chip | Table |
|---|---|
| Navi 21 | `gc_10_3` part 1, then part 2 |
| Navi 22 | `gc_10_3_2` |
| Navi 23 | `gc_10_3_4` |
| Navi 24 | `gc_10_3_5` |
| Van Gogh | `gc_10_3_1` (golden table "vangogh") |
| Rembrandt | `gc_10_3_3` |
| GC 10.3.6 | `gc_10_3_6` |
| GC 10.3.7 | `gc_10_3_7` |

There is no SDMA golden table on SDMA 5.2 and no SPM sample-delay table for GFX10.3 in the reference; GFX10.1 has a per-chip
sample-delay table, GFX10.3 does not, and no other source used here has one (section 19 lists how to check whether the reset values
suffice). The table rows were written against the GFX10.1 header, so some carry GFX10.1 names; the companion gives the GFX10.3 name of
each offset.

### 7.5 Constants

1. `GRBM_CNTL.READ_TIMEOUT` = `0xFF`.
2. Read `GB_ADDR_CONFIG` and decode it as on GFX10 ([Navi1x.md](Navi1x.md) section 7.5), plus packers =
   `1 << NUM_PKRS`. Fixed scan-converter FIFO sizes on every GFX10.3 chip: primitive FIFO front end `0x20`, back end `0x100`, HiZ tile
   FIFO 0, early-Z tile FIFO `0x4C0`; 8 hardware contexts.
3. **Shader-array mask.** Read `(CC_GC_SA_UNIT_DISABLE | GC_USER_SA_UNIT_DISABLE)`, take `SA_DISABLE` [15:8] and limit it to
   (shader engines × arrays per SE) bits; its complement is the active-SA bitmap. SA *i* belongs to SE *i* / arrays-per-SE.
4. **Render-backend map.** For every SE and SA: on GC 10.3.0, 10.3.3 and 10.3.6 skip an SA that the SA mask marks as disabled; select
   the SA with `GRBM_GFX_INDEX`; read `CC_RB_BACKEND_DISABLE | GC_USER_RB_BACKEND_DISABLE`, field `BACKEND_DISABLE` [23:16]; invert it
   within (backends per SE / arrays per SE) bits and gather the active backends into one bitmap. Restore broadcast. (The other
   GFX10.3 chips do not skip disabled SAs in the reference; what a read of a fused-off SA returns there is listed under "Needs a
   hardware test" in section 19.)
5. **WGP / CU map.** For every active SE and SA (skipping disabled SAs on GC 10.3.0, 10.3.3, 10.3.6 and 10.3.7), read
   `~(CC_GC_SHADER_ARRAY_CONFIG | GC_USER_SHADER_ARRAY_CONFIG)`, `INACTIVE_WGPS` [31:16]; each active WGP contributes two compute units.
6. **L2 channels.** Disabled TCCs: `(CGTS_TCC_DISABLE | CGTS_USER_TCC_DISABLE)`, fields `TCC_DISABLE` [31:16] and `HI_TCC_DISABLE`
   [15:8] (the latter covers channels 16-23).
7. `PA_SC_TILE_STEERING_OVERRIDE` in the clear state is 0 on GFX10.3 (the GFX10.1 computation does not apply).
8. `DB_RING_CONTROL.COUNTER_CONTROL` = 0: occlusion counters are split between the two graphics pipes (1 would send all of them to pipe
   0, 2 to pipe 1).
9. `SH_MEM_CONFIG` / `SH_MEM_BASES` per VMID, compute VMIDs 8-15 and clearing the GDS VMID registers exactly as GFX10
   ([Navi1x.md](Navi1x.md) section 7.5 steps 6-8).

### 7.6 RLC

The primitive operations and the PSP-loaded bring-up are those of GFX10 ([Navi1x.md](Navi1x.md) section 7.6): poll for `CP_STAT` = 0 and
`RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE` = 1 (1 µs steps, 100 ms), program the clear-state buffer pointer (`RLC_CSIB_ADDR_HI`,
`RLC_CSIB_ADDR_LO` with bits 1:0 clear, `RLC_CSIB_LENGTH` in bytes), set `RLC_SPM_MC_CNTL.RLC_SPM_VMID` = `0xF`, enable the
save/restore machine (`RLC_SRM_CNTL` |= `AUTO_INCR_ADDR | SRM_ENABLE`).

The clear-state buffer is the PM4 stream: `PREAMBLE_CNTL` begin (`0x20000000`), `CONTEXT_CONTROL` (`0x80000000`, `0x80000000`), one
`SET_CONTEXT_REG` per extent of the clear-state table ([Navi2x.ClearState.md](Navi2x.ClearState.md) section 1: 8 extents, register
operand = first register - `0xA000`), `SET_CONTEXT_REG` of `PA_SC_TILE_STEERING_OVERRIDE` = 0, `PREAMBLE_CNTL` end (`0x30000000`),
`CLEAR_STATE` (0).

When the RLC is started and graphics power-off (GFXOFF) is not going to be used, set bit 23 of `RLC_PG_CNTL` (disable the RLC-SMU
handshake) as on GFX10.

**Navi 21 RLC-guarded writes.** On GC 10.3.0 as a virtual function, writes to registers in the RLC-protected range go through the RLC
("RLCG") using `RLC_SPARE_INT_0` (`0x3B294`) as the doorbell register instead of the GFX10.1 location. A bare-metal driver does not use
this path.

### 7.7 Command processor

**Queue layout on GC 10.3.** One graphics micro engine with **two pipes of two queues each**; the kernel uses one queue on each pipe
(two kernel graphics rings, doorbells `0x8B` and `0x8C`). Two compute micro engines with 4 pipes of **4 queues** each (GFX10.1 had 8
queues per pipe); the kernel uses ME 1. Each compute queue needs a 2048-byte EOP buffer; kernel rings are 1024 dwords.

**Halting.** Graphics: `CP_ME_CNTL` with `ME_HALT`, `PFP_HALT`, `CE_HALT` (all set to halt, all clear to run; after releasing poll
`CP_STAT` = 0). Compute: `CP_MEC_CNTL` at its GFX10.3 location `0x086D4` = `MEC_ME1_HALT | MEC_ME2_HALT` (halt) or 0 (run), then wait
50 µs.

**Sequence** (firmware loaded by the PSP):

1. Halt compute and graphics. Choose the KIQ queue and write `RLC_CP_SCHEDULERS` (MMIO `0x3B284`) byte 0 =
   `ME << 5 | pipe << 3 | queue`, then the same value with bit 7 set.
2. Release compute. Initialise the KIQ MQD and commit it by register writes ([Navi1x.md](Navi1x.md) sections 10.2 and 10.3).
3. Release graphics. With MQD-based graphics queues (the default) map both graphics rings through the KIQ; with legacy rings, program
   pipe 0 (`CP_RB0_*`), then select pipe 1 with `GRBM_GFX_CNTL.PIPEID` = 1 and program `CP_RB1_*` in the same way
   ([Navi1x.md](Navi1x.md) section 7.9: `RB_BUFSZ`, `RB_BLKSZ`, write pointer 0, read-pointer address, 1 ms wait, base, doorbell,
   `CP_RB1_ACTIVE` = 1), then select pipe 0 again. Send the clear state (section 7.6 stream plus `SET_BASE` (3, `0x8000`, `0x8000`)) on
   ring 0 after writing `CP_MAX_CONTEXT` = 7 and `CP_DEVICE_ID` = 1.
4. Through the KIQ: `SET_RESOURCES` (with the cleaner-shader address, section 7.10), then `MAP_QUEUES` for every compute and graphics
   ring.
5. Test every ring (section 10.2).

The MQD contents, the KIQ register commit, the KIQ packets and the direct microcode-load procedure are unchanged from GFX10; MQD
layouts are in [Navi2x.Packets.md](Navi2x.Packets.md) section 3.

### 7.8 Binner workload workaround (Navi 21)

After the command processor is running on GC 10.3.0: if any shader engine has all of its shader arrays disabled (from the SA mask of
section 7.5), set `PA_SC_ENHANCE_3.FORCE_PBB_WORKLOAD_MODE_TO_ZERO` (MMIO `0x08B94`, bit 3) by read-modify-write. Without it, the
primitive binner distributes work to the empty engine.

### 7.9 Power brake

On every GC 10.3 chip (not on a virtual function), after the command processor is running:

1. Write `GRBM_GFX_INDEX` = `0xE0000000` (broadcast).
2. Write `GC_CAC_IND_INDEX` (MMIO `0x0CA70`) = 1 (the power-brake step register), then `GC_CAC_IND_DATA` (`0x0CA74`) = `0x00F9C801`:
   `STEP_INTERVAL` [9:0] = 1, `BEGIN_STEP` [14:10] = `0x12`, `END_STEP` [19:15] = `0x13`, `THROTTLE_PATTERN_BIT_NUMS` [23:20] = `0xF`.
3. `GC_THROTTLE_CTRL` (GFX10.3 location, MMIO `0x0CA40`) = `0x0000A024`: `PWRBRK_STALL_EN` [2] = 1, `PATTERN_MODE` [5] = 1,
   `RELEASE_STEP_INTERVAL` [22:13] = 5.
4. Write `DIDT_IND_INDEX` (`0x0CA00`) = `0x1A` (`DIDT_SQ_THROTTLE_CTRL`), then `DIDT_IND_DATA` (`0x0CA04`) = 4 (`PWRBRK_STALL_EN`).

The reference only enables the power brake (on every GC 10.3 chip, after the command processor starts, and again on resume); it has
no disable path, and no other source used here describes one. A driver should not turn it off. The obvious inverse (write
`GC_THROTTLE_CTRL.PWRBRK_STALL_EN` = 0 and `DIDT_SQ_THROTTLE_CTRL.PWRBRK_STALL_EN` = 0) is listed under "Needs a hardware test" in
section 19.

### 7.10 Cleaner shader

GFX10.3 microcode can run a "cleaner shader" between jobs of different processes to clear local memory (LDS, VGPRs, SGPRs) so that one
process cannot read another's leftovers. The machine code is in [Navi2x.ClearState.md](Navi2x.ClearState.md) section 2.

1. Check the firmware versions: GC 10.3.0-10.3.5 need ME >= 64, PFP >= 100 and MEC >= 122; GC 10.3.6 needs ME >= 14, PFP >= 17,
   MEC >= 24; GC 10.3.7 needs ME >= 4, PFP >= 9, MEC >= 12. With older firmware do not use it.
2. Copy the code into a 256-byte-aligned kernel buffer in video memory.
3. Pass its GPU address >> 8 in the cleaner-shader address dwords of `SET_RESOURCES` (low dword, high dword).
4. To run it, emit the PM4 packet `RUN_CLEANER_SHADER` (opcode `0xD2`, count 0, one reserved payload dword = 0) on a graphics or
   compute ring. The reference emits it, together with a fence, at the start of the first job of a new process on an isolated
   partition (when process isolation is enabled), and on request through a sysfs file.

## 8. Firmware

Container formats, signature handling and the PSP load commands are in [FirmwarePspSmu.md](FirmwarePspSmu.md). All file names are
under `amdgpu/`. The prefix per chip:

| Chip | Graphics prefix | SDMA | PSP | SMU | VCN | Display (DMCUB) |
|---|---|---|---|---|---|---|
| Navi 21 | `sienna_cichlid` | `sienna_cichlid_sdma.bin` | `sienna_cichlid_sos.bin`, `_ta.bin`, `_cap.bin` (SR-IOV) | `sienna_cichlid_smc.bin` | `sienna_cichlid_vcn.bin` | `sienna_cichlid_dmcub.bin` |
| Navi 22 | `navy_flounder` | `navy_flounder_sdma.bin` | `navy_flounder_sos.bin`, `_ta.bin` | `navy_flounder_smc.bin` | `navy_flounder_vcn.bin` | `navy_flounder_dmcub.bin` |
| Navi 23 | `dimgrey_cavefish` | `dimgrey_cavefish_sdma.bin` | `dimgrey_cavefish_sos.bin`, `_ta.bin` | `dimgrey_cavefish_smc.bin` | `dimgrey_cavefish_vcn.bin` | `dimgrey_cavefish_dmcub.bin` |
| Navi 24 | `beige_goby` | `beige_goby_sdma.bin` | `beige_goby_sos.bin`, `_ta.bin` | `beige_goby_smc.bin` | `beige_goby_vcn.bin` | `beige_goby_dmcub.bin` |
| Van Gogh | `vangogh` | `vangogh_sdma.bin` | `vangogh_asd.bin`, `vangogh_toc.bin` | (in the TOC) | `vangogh_vcn.bin` | `vangogh_dmcub.bin` |
| Rembrandt | `yellow_carp` | `yellow_carp_sdma.bin` | `yellow_carp_toc.bin`, `_ta.bin` | (in the TOC) | `yellow_carp_vcn.bin` | `yellow_carp_dmcub.bin` |
| GC 10.3.6 | `gc_10_3_6` | `sdma_5_2_6.bin` | `psp_13_0_5_toc.bin`, `_ta.bin` | (in the TOC) | `vcn_3_1_2.bin` | `dcn_3_1_5_dmcub.bin` |
| GC 10.3.7 | `gc_10_3_7` | `sdma_5_2_7.bin` | `psp_13_0_8_toc.bin`, `_ta.bin` | (in the TOC) | `vcn_3_1_2.bin` if VCN 3.1.2, `yellow_carp_vcn.bin` if 3.1.1 (section 1.3) | `dcn_3_1_6_dmcub.bin` |

The display firmware of the last two rows follows from the DCN-to-MP pairing of section 1.3 (DCN 3.1.5 with MP 13.0.5, DCN 3.1.6
with MP 13.0.8).

Graphics images per prefix: `<prefix>_pfp.bin`, `_me.bin`, `_ce.bin`, `_mec.bin`, `_mec2.bin`, `_rlc.bin`. The second MEC image is
the same engine type as the first; the PSP loads both. Display firmware is selected by DCN version: DCN 3.0.0 uses the Navi 21 image
with GC 10.3.0 and the Navi 22 image otherwise.

PSP 11 chips (the four discrete ones) receive a SOS (secure OS) image and TA (trusted applications); Van Gogh and the PSP 13 APUs
receive a TOC (table of contents) that lists the boot images, plus TA. The APUs' SMU firmware is part of the system firmware, so no
`_smc.bin` is loaded. The PSP loads, in its own order, the SDMA, graphics (RLC, then CP), VCN and DMCUB images.

Firmware-version dependent behaviour on these chips:

| Feature | Condition |
|---|---|
| Cleaner shader | section 7.10 |
| SDMA medium-grain clock gating | SDMA 5.2.1 firmware >= 70, 5.2.3 >= 47, 5.2.7 >= 9 (others: always allowed) |
| SDMA light sleep | SDMA 5.2.1 firmware >= 70 |
| 32-bit predication in user mode | ME feature version >= 32 (supported since 31) |

## 9. Memory management

### 9.1 Address spaces

As GFX10 ([Navi1x.md](Navi1x.md) section 9.1): 48-bit virtual addresses, 16 VMIDs per hub, 4-level page tables of 512 entries
(block size 9, depth 3), 64-bit entries, 4 KiB pages. VMID 0 is the kernel's (GART); the reference gives VMIDs 1-7 to graphics
processes and 8-15 to compute clients. Physical addresses are 48 bits (page-frame mask `0x0000FFFFFFFFF000`); DMA addressing is 44
bits.

GART size: 1 GiB on the APUs (GC 10.3.1, 10.3.3, 10.3.6, 10.3.7: display scan-out from system memory needs the room), 512 MiB on the
discrete chips. The shared ("LDS") aperture is at `0x2000000000000000` and the private (scratch) aperture at `0x1000000000000000` in
the flat address space, 4 GiB each. Video memory base = `GCMC_VM_FB_LOCATION_BASE.FB_BASE` << 24; on an APU the CPU-visible
physical address of the carve-out is `GCMC_VM_FB_OFFSET` << 24, which is also used as the CPU aperture base when the kernel maps
it directly.

The size of the pre-OS frame buffer that must be preserved until the display is taken over: if `D1VGA_CONTROL.D1VGA_MODE_ENABLE` is
set, the VGA allocation; otherwise viewport height × pitch × 4 bytes of the primary display pipe.

### 9.2 Page-table entry

The layout is that of GFX10 ([Navi1x.md](Navi1x.md) section 9.2): VALID [0], SYSTEM [1], SNOOPED [2], TMZ [3], EXECUTABLE [4],
READABLE [5], WRITEABLE [6], FRAG [11:7], address [47:12], MTYPE [50:48] (0 NC, 1 WC, 2 CC, 3 UC), PRT [51], PDE_PTE [54], LOG [55],
TF [56], **NOALLOC [58]**, BFS [63:59] in directory entries.

On GFX10.3 the NOALLOC bit is meaningful: it tells the MALL not to allocate lines for accesses through that page (use it for
buffers streamed once, such as scan-out or staging buffers). The reference sets MTYPE from the mapping request (NC by default, WC, CC
or UC), NOALLOC from the request, and for a sparse (PRT) page `PRT | SNOOPED | LOG | SYSTEM` without VALID. With "translate further"
PDB1 directory entries get BFS 9 and PDB0 leaves become TF entries, as on GFX10. A directory entry's address must have bits 63:48 and
5:0 clear.

### 9.3 Hub programming

**GFXHUB 2.1** is programmed with the same register sequence as GFXHUB 2.0 ([Navi1x.md](Navi1x.md) section 9.3: GART aperture in
context 0, system aperture, `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY`, L1 TLB `GCMC_VM_MX_L1_TLB_CNTL` with `SYSTEM_ACCESS_MODE` 3,
`ENABLE_ADVANCED_DRIVER_MODEL` 1 and MTYPE UC, the five L2 control registers, context 0, identity aperture off, contexts 1-15 with
depth 3 and every fault default, invalidation-engine address ranges `0xFFFFFFFF` / `0x1F`), using the GFX10.3 offsets of section 5.3.
Differences:

- `GCVM_L2_PROTECTION_FAULT_CNTL2.ENABLE_RETRY_FAULT_INTERRUPT` = 1 is set during setup (retry faults raise interrupts).
- On a virtual function the system-aperture, L2 and L1 registers are skipped (the host programs them), but `GCMC_VM_FB_LOCATION_BASE`
  and `_TOP` are written with video-memory start and end >> 24, because the function's copies are not posted by the BIOS.
- **UTCL2 harvest (Van Gogh and Rembrandt only).** Before the GART is enabled: take the disabled-SA bitmap
  `(CC_GC_SA_UNIT_DISABLE | GC_USER_SA_UNIT_DISABLE).SA_DISABLE`, limited to the number of SAs; for every disabled SA *i* set bits
  `2i` and `2i+1` in a mask; write the mask to `GCUTCL2_HARVEST_BYPASS_GROUPS`. The reference defines its own location for Yellow Carp
  (GC segment 0 index `0x16F8`, MMIO `0x0A560`) and uses it on Van Gogh too; the GC 10.3 header puts a register of that name at index
  `0x16FA` (MMIO `0x0A568`). The reference writes `0x0A560` on both chips; do the same. Whether Van Gogh decodes the register at
  that location is listed under "Needs a hardware test" in section 19. The step is skipped when resuming from S0ix.
- No SDMA invalidation workaround: unlike GFX10.1, a TLB flush issued from SDMA does not have to be repeated on a graphics ring.
- **Halt** (before a mode-2 reset or shutdown): disable the fault defaults; for contexts 1-15 set `PAGE_TABLE_START_ADDR_LO32/HI32` =
  `0xFFFFFFFF` and `PAGE_TABLE_END_ADDR_LO32/HI32` = 0 (an empty range); then poll `GRBM_STATUS2` until `EA_BUSY` and `EA_LINK_BUSY` are
  both clear (100 µs steps, at most 1000 tries).
- **Mode-2 save and restore** (APUs): the hub registers lose their contents in a mode-2 reset. Save `GCVM_L2_CNTL`, `_CNTL2`, the dummy
  page fault control and address, the protection-fault control registers (`_CNTL`, `_CNTL2`, `_MM_CNTL3`, `_MM_CNTL4`) and fault
  address, `GCVM_DEBUG`, `GCVM_L2_MM_GROUP_RT_CLASSES`, the two `BANK_SELECT_RESERVED_CID` registers, `GCVM_L2_CACHE_PARITY_CNTL`,
  `GCVM_L2_IH_LOG_CNTL`, and per VMID the context control and the page-table base, start and end pairs, plus `GCMC_VM_MX_L1_TLB_CNTL`;
  write them back afterwards in the same order, followed by `GCMC_VM_FB_LOCATION_BASE/TOP` and the L1 TLB control.

**MMHUB 2.1** (discrete chips) uses the MMHUB 2.0 sequence with `MMVM_`/`MMMC_` names at the MMHUB base `0x1A000`. Its clock gating
has no ATC L2 control on 2.1: medium-grain gating is done only through `DAGB0_CNTL_MISC2` (the MMHUB 2.1 location, segment 0 index
`0x0070`, MMIO `0x681C0`, named `DAGB0_CNTL_MISC2_Sienna_Cichlid` in the companion): clear the `DISABLE_WRREQ_CG`, `DISABLE_WRRET_CG`,
`DISABLE_RDREQ_CG`, `DISABLE_RDRET_CG`, `DISABLE_TLBWR_CG` and `DISABLE_TLBRD_CG` bits to gate, set them to un-gate. There is no
MMHUB light sleep on 2.1.

**MMHUB 2.3 and 2.4** (APUs; the reference drives 2.3.0, 2.4.0 and 2.4.1 with one implementation, `mmhub_v2_3.c`, which has no
version-dependent branch, so 2.4 is programmed exactly as 2.3) are programmed with the same sequence (AGP and system aperture, `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY`, L1 TLB,
the L2 control registers with the GFX10 values, contexts) at the APU bases (segment 0 `0x13200`, segment 1 `0x1A000`). Clock gating:

- Medium grain: clear `MM_ATC_L2_CGTT_CLK_CTRL.SOFT_OVERRIDE` [31:24] (`0x69B3C`) and the six `DISABLE_*_CG` bits of
  `DAGB0_CNTL_MISC2` (`0x68258`) to gate; set them to un-gate.
- Light sleep: clear `MM_ATC_L2_CGTT_CLK_CTRL.MGLS_OVERRIDE` [15] and, in both `DAGB0_WR_CGTT_CLK_CTRL` (`0x68194`) and
  `DAGB0_RD_CGTT_CLK_CTRL` (`0x68090`), the `LS_OVERRIDE`, `LS_OVERRIDE_WRITE`, `LS_OVERRIDE_READ`, `LS_OVERRIDE_RETURN` and
  `LS_OVERRIDE_REGISTER` bits to enable; set them to disable.

**Enable order** for the whole memory controller on GFX10.3: UTCL2 harvest (Van Gogh, Rembrandt), GFXHUB GART enable (skipped when
resuming from S0ix, where the hub kept its state; its fault defaults and its TLB flush are skipped then too), MMHUB GART enable, HDP init
(`HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE`), HDP flush, fault defaults on both hubs, flush the VMID 0 TLB on the MMHUB and then on the GFXHUB.
After the hubs, Navi 21 initialises its UMC (ECC) registers.

MMHUB clients that the fault status `CID` field identifies:

| Hub | CID | Client |
|---|---|---|
| GFXHUB 2.1 | 0 CB/DB, 2 GE1, 3 GE2, 4 CPF, 5 CPC, 6 CPG, 7 RLC, 8 TCP, 9 SQC (instruction), 10 SQC (data), 11 SQG, 13 SDMA0, 14 SDMA1, 15 GCR, 16 SDMA2, 17 SDMA3 | |
| MMHUB 2.1.0 and 2.1.1, reads | 3 DCEDMC, 4 DCEVGA, 5 MP0, 6 MP1, 8 VMC, 9 VCNU0, 10 JPEG, 12 VCNU1, 13 VCN1, 14 HDP, 15 OSS, 43 VCN0 | |
| MMHUB 2.1.0 and 2.1.1, writes | 0 DBGU0, 1 DBGU1, 2 DCEDWB, 3 DCEDMC, 4 DCEVGA, 5 MP0, 6 MP1, 7 XDP, 9 VCNU0, 10 JPEG, 11 VCN0, 12 VCNU1, 13 VCN1, 14 HDP, 15 OSS | |
| MMHUB 2.1.2 (Navi 24), reads | 3 DCEDMC, 4 DCEVGA, 5 MP0, 6 MP1, 8 VMC, 9 VCNU0, 11 VCN0, 14 HDP, 15 OSS | |
| MMHUB 2.1.2 (Navi 24), writes | 0 DBGU0, 1 DBGU1, 2 DCEDWB, 3 DCEDMC, 4 DCEVGA, 5 MP0, 6 MP1, 7 XDP, 9 VCNU0, 11 VCN0, 14 HDP, 15 OSS | |
| MMHUB 2.3, 2.4.0, 2.4.1 (all APUs), reads | 0 MP0, 1 MP1, 2 DCEDMC, 3 DCEVGA, 13 UTCL2, 26 OSS, 27 HDP, 28 VCN, 29 VCNU, 30 JPEG | |
| MMHUB 2.3, 2.4.0, 2.4.1 (all APUs), writes | as reads without 13 UTCL2, plus 4 DCEDWB, 5 XDP | |

Which list applies is chosen by the MMHUB version (`mmhub_v2_0.c` for 2.1.x, `mmhub_v2_3.c` for the APUs, which registers its one table
for every version it drives). A CID with no entry is reported as unknown.

### 9.4 HDP

As GFX10 ([Navi1x.md](Navi1x.md) section 9.4): flush by writing any value to the remapped register at MMIO `0x7F000` or by the
request/done handshake from a ring; invalidate the read cache with `HDP_READ_CACHE_INVALIDATE` = 1 and a read back.

A chip whose discovery table reports HDP 5.2.1 uses the HDP 5.2 sequences instead; HDP 5.2.0 uses the HDP 5.0 ones. Choose by the
reported version, never by chip: no source used here says which of the chips of section 1 report 5.2.1 (section 19). Registers (HDP
segment 0, base `0x0F20`):

| Register | Index | MMIO | Fields |
|---|---|---|---|
| `HDP_MEM_POWER_CTRL` | `0xD4` | `0x03FD0` | ATOMIC: `CTRL_EN` [0], `LS_EN` [1], `DS_EN` [2], `SD_EN` [3]; RC: `CTRL_EN` [16], `LS_EN` [17], `DS_EN` [18], `SD_EN` [19] |
| `HDP_CLK_CNTL` | `0xD8` | `0x03FE0` | soft overrides: `ATOMIC_MEM` [26], `RC_MEM` [27], `DBUS` [28], `DYN` [29], `XDP_REG` [30], `HDP_REG` [31] |

- **Flush (5.2):** write 0 to the remapped flush register (the first register of the remap page, MMIO `0x7F000`). To post the write,
  read the NBIO memory-size register, not the remapped register (reading it back misbehaves on some platforms); a virtual function,
  where the register is not remapped, reads the flush register itself. From a ring, emit a register write of 0 to the same address.
- **Memory power gating (5.2),** only when the chip has HDP LS, DS or SD: set the `ATOMIC_MEM` and `RC_MEM` clock soft overrides
  (forces the memory clocks on); clear all eight `HDP_MEM_POWER_CTRL` bits and write it; to enable, set exactly one mode for both
  ATOMIC and RC, preferring SD, then LS, then DS, plus both `CTRL_EN` bits, and write it; finally clear the two clock overrides.
- **Medium-grain gating (5.2),** when HDP MGCG is enabled: clear the six soft-override bits of `HDP_CLK_CNTL` to gate, set them to
  un-gate.

### 9.5 TLB invalidation and binding a page table

As GFX10 ([Navi1x.md](Navi1x.md) section 9.5) with the GFX10.3 offsets: kernel flushes use invalidation engine 17
(`GCVM_INVALIDATE_ENG17_REQ` `0x0A240`, `_ACK` `0x0A288`); request value `0x00F80000 | (1 << vmid)` for a legacy flush; only the
MMHUB uses the engine semaphore. On GC 10.3 the GFX10.1 dummy read of the request register after writing it is **not** needed.
PASID mapping through `IH_VMID_0_LUT`/`IH_VMID_0_LUT_MM` and the ATHUB copy is unchanged.

### 9.6 Page faults

As GFX10 ([Navi1x.md](Navi1x.md) section 9.6): address = `src_data[0] << 12 | (src_data[1] & 0xF) << 44`, retry flag bit 7 of
`src_data[1]`. On GC 10.3 the fault status register returns current data on the first read (GFX10.1 needed a second read). Decode
`GCVM_L2_PROTECTION_FAULT_STATUS` (`0x0A0A0`): `MORE_FAULTS` [0], `WALKER_ERROR` [3:1], `PERMISSION_FAULTS` [7:4], `MAPPING_ERROR`
[8], `CID` [17:9], `RW` [18], `ATOMIC` [19], `VMID` [23:20], `VF` [24], `VFID` [29:25]; acknowledge by setting bit 0 of
`GCVM_L2_PROTECTION_FAULT_CNTL`.

### 9.7 Memory ECC (UMC 8.7, Navi 21)

Memory errors arrive as interrupt source 0 of the data-fabric client (`0x17`). The reference programs UMC 8.7 only when the discovery
table reports UMC 8.7.0 (Navi 21 boards with ECC memory; `amdgpu/umc_v8_7.c`, `include/asic_reg/umc/umc_8_7_0_{offset,sh_mask}.h`).

**Topology.** 8 UMC instances × 2 channels = 16 channels. The registers of instance *u*, channel *c* are at dword index
`0x14000 + offset + u × 0x40000 + c × 0x400` (UMC segment 0 base `0x14000`). Those indices are beyond the register BAR, so every UMC
access goes through the SMN pair `PCIE_INDEX2`/`PCIE_DATA2` with byte address = index × 4; the 64-bit registers are read and written
as two dwords (low, then high).

| Register | Offset | Width | Fields |
|---|---|---|---|
| `UMCCH0_0_GeccErrCntSel` | `0x0328` | 32 | `GeccErrCntCsSel` [3:0]: which chip select (rank) the counter shows, 0 = lower, 1 = higher; `GeccErrInt` [13:12]: correctable-error interrupt type, 1 = APIC-based |
| `UMCCH0_0_GeccErrCnt` | `0x0329` | 32 | `GeccErrCnt` [15:0]: correctable error count of the selected chip select; `GeccUnCorrErrCnt` [31:16] |
| `MCA_UMC_UMC0_MCUMC_STATUST0` | `0x03C2` | 64 | `ErrorCode` [15:0], `ErrorCodeExt` [21:16], `Deferred` [44], `UECC` [45], `CECC` [46], `SyndV` [53], `TCC` [55], `PCC` [57], `AddrV` [58], `MiscV` [59], `En` [60], `UC` [61], `Overflow` [62], `Val` [63] |
| `MCA_UMC_UMC0_MCUMC_ADDRT0` | `0x03C4` | 64 | `ErrorAddr` [55:0] (channel address), `LSB` [61:56] (number of low address bits that are not valid) |

The channel index of (instance, channel), used to turn a channel address into a system address: instance 0: 2, 11; 1: 4, 13; 2: 1, 8;
3: 7, 14; 4: 10, 3; 5: 12, 5; 6: 9, 0; 7: 15, 6.

Sequences, per channel:

1. **Init:** select chip select 0 in `GeccErrCntSel` with `GeccErrInt` = 1, write `GeccErrCnt` = 0 (the counter starts at
   `0xFFFF - 0xFFFF`, i.e. the interrupt threshold is the full 16-bit range); select chip select 1 and write `GeccErrCnt` = 0 again.
2. **Count correctable errors:** for each chip select, select it, read `GeccErrCnt.GeccErrCnt` and subtract the initial value (0);
   then read `MCUMC_STATUST0`: if `ErrorCodeExt` = 6, `Val` = 1 and `CECC` = 1, count one more correctable error (an SRAM error).
3. **Count uncorrectable errors:** `MCUMC_STATUST0` with `Val` = 1 and any of `Deferred`, `UECC`, `PCC`, `UC`, `TCC` set counts one.
4. **Error address:** if `MCUMC_STATUST0` is non-zero with `Val` = 1 and `UECC` = 1, read `MCUMC_ADDRT0`, take `ErrorAddr`, clear its
   low `LSB` bits; the system address of the 4 KiB page to retire is `((addr & ~0xFF) << 4) | (channel index << 8) | (addr & 0xFF)`.
   Then write 0 to `MCUMC_STATUST0` (64-bit) to clear the status; clear it also when it is non-zero but not reported.
5. **Reset the counters** after reading: repeat step 1 without changing `GeccErrInt`.

When the SMU firmware supports it, the reference reads the same per-channel data (both counters, `MCUMC_STATUST0` and
`MCUMC_ADDRT0`) from the SMU's ECC information table instead of the registers (`pm/swsmu/smu11/sienna_cichlid_ppt.c`,
`sienna_cichlid_get_ecc_info`; the table is fetched with the SMU table-transfer protocol of [FirmwarePspSmu.md](FirmwarePspSmu.md)).
That path decodes only the status copy, with simpler rules than the register path: a correctable error is counted when `Val` = 1
and `CECC` = 1 (no `ErrorCodeExt` test, no `GeccErrCnt` counter); uncorrectable errors as in step 3; for the error address,
`ErrorAddr` of the address copy is used without clearing the `LSB` low bits, then converted as in step 4; no status is cleared
(the SMU owns the registers). The register path is the fallback when the SMU reports the table unsupported.

## 10. Command submission

### 10.1 PM4 and rings

PM4 type-3 packets, ring layout, padding, MQDs, the KIQ commit, the kernel packets (`WRITE_DATA`, `WAIT_REG_MEM`, `COPY_DATA`,
`INDIRECT_BUFFER`, `RELEASE_MEM`, `ACQUIRE_MEM`, `CONTEXT_CONTROL`, `COND_EXEC`, `FRAME_CONTROL`, `SWITCH_BUFFER`) and the KIQ packets
(`SET_RESOURCES`, `MAP_QUEUES`, `UNMAP_QUEUES`, `QUERY_STATUS`, `INVALIDATE_TLBS`) are those of GFX10, written out with every payload
dword in [Navi1x.md](Navi1x.md) sections 10.1 to 10.5. The opcode list and packet sub-fields for GFX10.3 are in
[Navi2x.Packets.md](Navi2x.Packets.md) section 1 and the MQD layouts in section 3 (graphics MQD and compute MQD of 512 dwords, SDMA
MQD of 130 dwords, the constant-engine and draw-engine IB state records, and the 4096-byte preemption metadata block).

GFX10.3 specifics:

- **Two graphics rings.** Ring 0 is graphics pipe 0 and ring 1 graphics pipe 1 (`MAP_QUEUES` with `ENGINE_SEL` 4, `ME` 0 and `PIPE` 0
  or 1). The HDP-flush reference/mask bit for graphics pipe *p* is `CP0 << p` (bits 0 and 1 of the NBIO flush registers).
- **Cleaner shader** address in `SET_RESOURCES` dwords 4 and 5 (section 7.10), and the `RUN_CLEANER_SHADER` packet (`0xD2`).
- **Register write-then-wait** (`WAIT_REG_MEM` with operation 1) can always be used; GFX10.1's firmware-version gate does not apply.
- **SQ_NON_EVENT.** When the primitive-restart state changes between two draws and no context register is written between them,
  user-mode drivers emit an `EVENT_WRITE` of `SQ_NON_EVENT` (event 0) to avoid a synchronisation bug (section 16).

### 10.2 Ring and indirect-buffer tests, resets

As GFX10 ([Navi1x.md](Navi1x.md) sections 10.6 and 10.7): ring test through `SCRATCH_REG0` (`0xCAFEDEAD` written by MMIO,
`0xDEADBEEF` by `SET_UCONFIG_REG`), IB test through a `WRITE_DATA` to memory, compute queue reset through `CP_HQD_DEQUEUE_REQUEST` =
2 and `SPI_COMPUTE_QUEUE_RESET`, graphics queue reset through `CP_VMID_RESET` (now with `PIPE0_QUEUES` or `PIPE1_QUEUES` depending on
the ring's pipe), graphics preemption through `UNMAP_QUEUES` action 3.

Soft reset of the graphics core on GFX10.3: plan `SOFT_RESET_CP | SOFT_RESET_GFX` if any of the PA, SC, BCI, SX, TA, DB, CB, GDS,
SPI or `GE_BUSY_NO_DMA` busy bits of `GRBM_STATUS` are set; plan only `SOFT_RESET_CP` if `CP_BUSY` or `CP_COHERENCY_BUSY` is set;
plan `SOFT_RESET_RLC` as well if
`GRBM_STATUS2.RLC_BUSY` (bit 26 on GFX10.3) is set. Then stop the RLC, halt the engines, pulse the planned bits (set, read back,
50 µs, clear, read back, 50 µs). On GC 10.3.7 the reference falls into its GFX10.1 branch and tests bit 24. In the GC 10.3 register
layout, which the reference uses for every other GC 10.3.7 register access, bit 24 of `GRBM_STATUS2` is `SDMA2_RQ_PENDING` (bits 22-25
are the four SDMA request-pending bits, 26 `RLC_BUSY`); GC 10.3.7 has a single SDMA instance, so that bit stays 0 and the reference
never plans an RLC reset there. Use bit 26 on every GC 10.3 chip; the hardware check is listed in section 19.

### 10.3 SDMA 5.2

Each instance has one kernel ring ("gfx" queue) with byte-addressed 64-bit read and write pointers; the 64-bit doorbell carries the
write pointer in bytes. Up to four instances (section 1.3, register locations in section 5.2).

**Start** (firmware loaded by the PSP):

1. For each instance: set `GRBM_SOFT_RESET.SOFT_RESET_SDMA0 << instance` (bits 23-26), wait 50 µs, clear it, wait 50 µs.
2. Un-halt: `SDMA0_F32_CNTL.HALT` = 0 on every instance.
3. Context switching: `SDMA0_CNTL.AUTO_CTXSW_ENABLE` = 1, with optional phase quanta (`SDMA0_PHASE0_QUANTUM`, `PHASE1`, `PHASE2`).
4. Per instance, the ring:
   1. `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
   2. `SDMA0_GFX_RB_CNTL.RB_SIZE` = log2(ring bytes / 4).
   3. `SDMA0_GFX_RB_RPTR`, `_RPTR_HI`, `_WPTR`, `_WPTR_HI` = 0.
   4. `SDMA0_GFX_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer slot; `SDMA0_GFX_RB_WPTR_POLL_CNTL.F32_POLL_ENABLE` = 1.
   5. `SDMA0_GFX_RB_RPTR_ADDR_HI` = high bits of the read-pointer slot, `_LO` = low bits & `0xFFFFFFFC`; set
      `RPTR_WRITEBACK_ENABLE`.
   6. `SDMA0_GFX_RB_BASE` = ring address >> 8, `_BASE_HI` = ring address >> 40.
   7. `SDMA0_GFX_MINOR_PTR_UPDATE` = 1; write `SDMA0_GFX_RB_WPTR`/`_HI` = write pointer in bytes; `SDMA0_GFX_DOORBELL.ENABLE` = 1 and
      `SDMA0_GFX_DOORBELL_OFFSET.OFFSET` = doorbell slot index; program the NBIO doorbell range of the instance;
      `SDMA0_GFX_MINOR_PTR_UPDATE` = 0.
   8. `SDMA0_CNTL`: `UTC_L1_ENABLE` = 1, `MIDCMD_PREEMPT_ENABLE` = 1.
   9. `SDMA0_UTCL1_CNTL`: `RESP_MODE` = 3, `REDO_DELAY` = 9.
   10. `SDMA0_UTCL1_PAGE`: keep the value masked with `0x00FF0FFF`, then OR in read policy 2 (no-allocate) in bits [13:12], write
       policy 3 (bypass) in bits [15:14] and **`LLC_NOALLOC` (bit 24)**, so that page-table and descriptor fetches of SDMA do not
       pollute the MALL.
   11. `SDMA0_GFX_RB_CNTL.RB_ENABLE` = 1; `SDMA0_GFX_IB_CNTL.IB_ENABLE` = 1.
5. Ring test (a `WRITE` packet storing `0xDEADBEEF` into a slot that held `0xCAFEDEAD`).

**Van Gogh (SDMA 5.2.1):** doorbell writes can be lost while the engine is power gated. After each doorbell write also write
`SDMA0_GFX_RB_WPTR`/`_HI` directly, and disallow GFXOFF while the ring is in use (allow it again when the ring goes idle).

**Packets.** The packet formats are those of SDMA 5.0 ([Navi1x.md](Navi1x.md) section 10.8, all layouts in
[Navi2x.Packets.md](Navi2x.Packets.md) section 2). SDMA 5.2 adds a **cache-policy** extension: a packet carries a "cache policy valid"
bit (CPV) in its header and one or two 3-bit cache-policy fields (CP). A CP value is the GL2 policy in bits [1:0] (0 LRU, 1 stream,
2 no-allocate, 3 bypass) plus `LLC_NOALLOC` in bit 2 (do not allocate in the MALL). Positions:

| Packet | CPV bit | CP field(s) |
|---|---|---|
| Linear copy | header bit 19 | dword 2: destination CP [20:18], source CP [28:26] |
| Linear sub-window copy | header bit 19 | dword 2 (as linear copy) |
| Tiled sub-window copy | header bit 28 | tiled CP [28:26], linear CP [20:18] of the parameter dword |
| Tiled-to-tiled sub-window copy | header bit 28 | source CP [28:26], destination CP [20:18] |
| Write linear | header bit 28 | dword 3 (count) [28:26] |
| Fence | header bit 28 | header [26:24] |
| Poll register/memory | header bit 24 | header [22:20] |
| Constant fill | header bit 28 | header [26:24] |
| Timestamp | header bit 28 | header [26:24] |

User-mode drivers use read policy `NOA | LLC_NOALLOC` (6) and write policy `BYPASS | LLC_NOALLOC` (7), "the same cache policy as the
kernel". SDMA DCC parameters have their own MALL bit (`LLC_NOALLOC`, bit 14 of the DCC dword).

Size limits on SDMA 5.2: a linear copy moves up to `0x3FFFFF00` bytes per packet (byte count - 1 in dword 1; the field is wider than
on SDMA 5.0, whose limit is `0x3FFF00`). Constant fill: the hardware supports up to 1 GiB per packet, which the kernel uses; Mesa
(and, according to the kernel's own note beside its limit, AMD's PAL driver) limits a fill to the 22-bit count of earlier SDMA
versions, `0x3FFFFC` bytes (byte count - 1, fill size code 2 = dword fill in header bits [31:30]). Either limit is valid on SDMA 5.2.
User-mode copies with dword-aligned source and destination should round the size down to whole dwords and copy the
remainder separately; the firmware then uses a faster dword path.

Kernel-side usage:

- **Indirect buffer:** first `(2 - write pointer) & 7` NOP dwords, then the 6-dword `INDIRECT` packet (header `| vmid << 16`, address &
  `0xFFFFFFE0`, high, length, CSA address low, high). Buffers are padded to 8 dwords with one burst NOP.
- **Cache flush before a buffer:** a `GCR_REQ` packet (opcode 17) with `GL2_INV | GL2_WB | GLM_INV | GL1_INV | GLV_INV | GLK_INV |
  GLI_INV` = 1 (bit layout in [Navi2x.Packets.md](Navi2x.Packets.md) section 2.1).
- **HDP flush:** instances 0 and 1: `POLL_REGMEM` with `HDP_FLUSH` = 1, `FUNC` 3, address low = `GPU_HDP_FLUSH_DONE` index << 2, address
  high = `GPU_HDP_FLUSH_REQ` index << 2, reference = mask = `SDMA0 << instance`, retry `0xFFF`, interval 10. Instances 2 and 3 have no
  bit in the NBIO flush registers: they flush the HDP by a register write of 0 to the remapped HDP memory-flush register instead
  (section 7.2; the reference calls the generic HDP flush for them).
- **Fence:** `FENCE` with memory type 3 in header bits [18:16]; a 64-bit sequence is two fences; then `TRAP` for the interrupt.
- **VM flush:** `SRBM_WRITE`s of the page-table base, then one `POLL_REGMEM` with sub-opcode `VM_INVALIDATION` (4): header
  `GFX_ENG_ID` [20:16] = the ring's invalidation engine, `MM_ENG_ID` [28:24] = `0x1F` (none); dword 1 = the invalidate request;
  dword 2 = `0xFFFFFFFF` (address range low); dword 3 = `INVALIDATEACK` [15:0] = `1 << vmid` | `ADDRESSRANGEHI` [20:16] = `0x1F`.
- **Page-table updates:** `PTEPDE` generate (10 dwords) and linear copies of entries; up to 1 GiB per copy.

**SDMA MQD** (for user-mode or KFD queues): `RB_CNTL` with `RB_SIZE`, `RPTR_WRITEBACK_ENABLE`, `RPTR_WRITEBACK_TIMER` = 6 and
`RB_PRIV` = 1; the doorbell `ENABLE` bit; layout in [Navi2x.Packets.md](Navi2x.Packets.md) section 3.2.

**Stopping, resetting and preemption** are as on SDMA 5.0 ([Navi1x.md](Navi1x.md) section 10.8).

## 11. Rendering and compute state

Register addresses are the byte addresses of [Navi2x.Registers.md](Navi2x.Registers.md), where every field and enumerated value is
listed. State is written with `SET_CONTEXT_REG`, `SET_SH_REG` and `SET_UCONFIG_REG`. This section describes what differs from GFX10
([Navi1x.md](Navi1x.md) section 11) and the two new features.

### 11.1 Geometry pipeline

The geometry pipeline configurations (VS-PS, tessellation, geometry shader, NGG with or without culling, streamout) are those of GFX10
([Navi1x.md](Navi1x.md) section 11.1). On GFX10.3:

- NGG is the normal path for every configuration. The legacy (non-NGG) pipeline still exists and is programmed as on GFX10
  ([Navi1x.md](Navi1x.md) section 11.1): RADV uses NGG on every GFX10.3 chip but falls back to the legacy pipeline when NGG is
  disabled by its debug option, and Mesa keeps a GFX10.3 hardware-bug flag for NGG-to-legacy transitions, so both paths are driven
  in practice. On Navi 21 (and all of GFX10), a transition between NGG and legacy needs a `VGT_FLUSH` event.
- **Passthrough without message.** On Navi 23, Navi 24, Rembrandt, Raphael and Mendocino an NGG passthrough shader that sets
  `PRIMGEN_PASSTHRU_NO_MSG` does not need to send the "allocate GS space" message. Navi 21, Navi 22 and Van Gogh still need it.
- **Mesh and task shaders.** The command processor supports task/mesh dispatch packets (`DISPATCH_TASKMESH_*`), used by Vulkan mesh
  shading; the per-primitive payload path is enabled with `VGT_DRAW_PAYLOAD_CNTL.EN_PRIM_PAYLOAD` [3]. Firmware bug: an indirect
  `DISPATCH_TASKMESH_INDIRECT_MULTI_ACE` with a zero count hangs on MEC firmware older than 100 (older than 18 on Raphael and
  Mendocino).
- `PA_CL_NGG_CNTL.VERTEX_REUSE_DEPTH` (`0x28838`, [9:2]) = 30 on GFX10.3.
- The `GE_CNTL.VERT_GRP_SIZE` workaround of GFX10 (subtracting 5) is not needed on GFX10.3.
- The minimum number of ES vertices in an NGG subgroup is 29 on GFX10.3 (used by the subgroup-size computation of
  [Navi1x.md](Navi1x.md) section 11.4).
- Off-chip tessellation buffering: `VGT_HS_OFFCHIP_PARAM` (`0x3093C`): `OFFCHIP_BUFFERING` [9:0] = total work groups - 1 (all shader
  engines together on GFX10.3, where GFX11 counts per SE), `OFFCHIP_GRANULARITY` [11:10] (0 = 8K, 1 = 4K, 2 = 2K, 3 = 1K dwords).
  The work-group count is min(4 × good CUs per SA × SAs per SE, 128) per SE times the number of SEs.

### 11.2 Shader registers and limits

The per-stage registers (`SPI_SHADER_PGM_LO/HI_*`, `SPI_SHADER_PGM_RSRC1/2/3/4_*`, user-data registers) have the GFX10 layout
([Navi1x.md](Navi1x.md) section 11.2) with these changes:

- At most 16 waves per SIMD (GFX10: 20).
- VGPRs are allocated in blocks of 8 registers for wave64 (16 for wave32), so round the count up to that block; the `RSRC1.VGPRS`
  field keeps the GFX10 encoding (count / 4 - 1 for wave64, count / 8 - 1 for wave32).
- 108 SGPRs per wave including VCC, as GFX10.
- The unfused 32-bit float multiply-add instructions (`v_mad_f32`, `v_mac_f32`) are not used on GFX10.3 (the compiler treats them as
  unavailable), and `v_mad_legacy_f32` is replaced by `v_fma_legacy_f32`; use the fused `v_fma_f32`.
- Image BVH intersection instructions (section 11.10).
- **CU masks for PS (GFX10.3 preamble):** `SPI_SHADER_PGM_RSRC3_PS.CU_EN` [15:0] = a mask of the lowest *n* bits where *n* = the minimum
  number of good CUs in any SA, and `SPI_SHADER_PGM_RSRC4_PS.CU_EN` = that mask >> 16, so every SA runs the same number of pixel
  waves. VS/HS: `RSRC4_*.CU_EN` = `0xFFFF`, `RSRC3_HS` `CU_EN` = `0xFFFF` and `WAVE_LIMIT` = `0x3F`.
- **Late allocation of NGG/GS waves** (`SPI_SHADER_PGM_RSRC4_GS.SPI_SHADER_LATE_ALLOC_GS` [22:16]): none when the SA with the fewest
  good CUs has at most 2 or scratch is used; otherwise that minimum good-CU count per SA × 10 with NGG culling or × 4 without, clamped
  to the field maximum (127), and remove CU 1 from the GS `CU_EN` mask (GFX10 instead removes CUs 2 and 3 and, for NGG, caps the value
  at 64; GFX10.3 does neither).

### 11.3 State preamble

The preamble of GFX10 ([Navi1x.md](Navi1x.md) section 11.6) with these GFX10.3 values:

| Register | Value on GFX10.3 |
|---|---|
| `SPI_SHADER_PGM_RSRC3_PS`, `RSRC4_PS` | CU masks as in section 11.2 |
| `SX_PS_DOWNCONVERT_CONTROL` (`0x28750`) | `0xFF` (format mapping disabled on all 8 targets; RB+ is used on every GFX10.3 chip) |
| `DB_DFSM_CONTROL` (`0x28038`) | `PUNCHOUT_MODE` = force off (as on GFX10) |
| `PA_SC_BINNER_CNTL_1` (`0x28C48`) | `MAX_ALLOC_COUNT` [15:0] = `pc_lines / 3 - 1`, `MAX_PRIM_PER_BATCH` [31:16] = 1023 |
| `PA_SC_NGG_MODE_CNTL` (`0x28C50`) | `MAX_DEALLOCS_IN_WAVE` = 512 |
| `VGT_VERTEX_REUSE_BLOCK_CNTL` | 14 |
| `GE_MIN_VTX_INDX`, `GE_INDX_OFFSET`, `VGT_INSTANCE_BASE_ID`, `GE_STEREO_CNTL`, `GE_USER_VGPR_EN` | 0 |
| `GE_MAX_VTX_INDX` | `0xFFFFFFFF` |
| `VGT_TESS_DISTRIBUTION` | `ACCUM_ISOLINE` 12, `ACCUM_TRI` 30, `ACCUM_QUAD` 24, `DONUT_SPLIT` 24, `TRAP_SPLIT` 6 |
| `VGT_HOS_MAX_TESS_LEVEL` | 64.0 (float bits) |
| `VGT_ESGS_RING_ITEMSIZE` | 1 |
| `SPI_SHADER_REQ_CTRL_PS` (`0xB0C0`) | `SOFT_GROUPING_EN` = 1, `NUMBER_OF_REQUESTS_PER_CU` = 3 |
| `DB_RMI_L2_CACHE_CONTROL`, `CB_RMI_GL2_CACHE_CONTROL` | read/write policies as GFX10; see section 11.5 for the MALL and big-page bits |

### 11.4 Render targets and depth

The colour (`CB_COLORn_*`), depth (`DB_Z_INFO`, `DB_STENCIL_INFO`, `DB_DEPTH_VIEW`, `DB_HTILE_*`) and DCC setup are those of GFX10
([Navi1x.md](Navi1x.md) section 11.7) with:

- **RB+** is allowed on every GFX10.3 chip (GFX10 had it disabled): `SX_PS_DOWNCONVERT`, `SX_BLEND_OPT_EPSILON`,
  `SX_BLEND_OPT_CONTROL` and `SX_MRTn_BLEND_OPT` are programmed per colour target from its format and blend state (section 11.4.1).
- `DB_HTILE_SURFACE` gains `VRS_HTILE_ENCODING` [20:19] (section 11.11).
- The GFX10 bugs `htile_stencil_mipmap`, `zero_index_buffer` and `two_planes_iterate256` are fixed on GFX10.3 (no workaround).
- Displayable DCC with a retiling blit is used only when the chip has more than 4 CUs (Raphael and Mendocino draw more power with
  it).

#### 11.4.1 RB+ (export down-conversion and SX blend optimisation)

RB+ lets the SX pack 32-bit-or-smaller colour exports so that pixel throughput is that of a 32 bpp target; without it the throughput
is that of 64 bpp. Written from Mesa `common/ac_formats.c` (`ac_set_sx_downconvert_state_for_mrt`) and
`src/gallium/drivers/radeonsi/si_state.c` (blend state). Each register has one 4-bit field per target *n* at bits [4n+3:4n].

`SX_PS_DOWNCONVERT_CONTROL` (`0x28750`) stays `0xFF` (section 11.3). `SX_PS_DOWNCONVERT` (`0x28754`) gets per target the
`SX_DOWNCONVERT_FORMAT`: 0 no conversion, 1 `32_R`, 2 `32_A`, 3 `10_11_11`, 4 `2_10_10_10`, 5 `8_8_8_8`, 6 `5_6_5`, 7 `1_5_5_5`,
8 `4_4_4_4`, 9 `16_16_GR`, 10 `16_16_AR`, 11 `9_9_9_E5`. `SX_BLEND_OPT_EPSILON` (`0x28758`) gets per target: 0 exact, 2 10-bit 0.5,
3 10-bit 0.75, 6 8-bit 0.5, 7 8-bit 0.75, 10 6-bit 0.5, 11 6-bit 0.75, 12 5-bit 0.5, 13 5-bit 0.75, 14 4-bit 0.5, 15 4-bit 0.75.
`SX_BLEND_OPT_CONTROL` (`0x2875C`): `MRTn_COLOR_OPT_DISABLE` [4n], `MRTn_ALPHA_OPT_DISABLE` [4n+1], `PIXEN_ZERO_OPT_DISABLE` [31].

Per bound colour target, from the CB format (`CB_COLORn_INFO.FORMAT`), component swap, number type, `FORCE_DST_ALPHA_1`, the
target's write mask and the pixel shader's export format for it (`SPI_SHADER_COL_FORMAT` nibble):

1. **Channels present.** Alpha is present unless `FORCE_DST_ALPHA_1` is set. RGB is present, except for one-channel formats
   (`COLOR_8`, `COLOR_16`, `COLOR_32`), which count as RGB only when they have no alpha. Remove RGB if the write mask has no R, G or
   B bit, remove alpha if it has no A bit, and remove both if the export format is `ZERO`. Set `MRTn_COLOR_OPT_DISABLE` when RGB is
   absent and `MRTn_ALPHA_OPT_DISABLE` when alpha is absent (with both set the SX treats the target as blend-bypass; with the write
   mask also 0, it discards).
2. **Down-conversion** (leave 0 when no rule matches):

   | CB format | Condition on the export format | `SX_PS_DOWNCONVERT` | `SX_BLEND_OPT_EPSILON` |
   |---|---|---|---|
   | `8`, `8_8`, `8_8_8_8` | FP16 or (U/S)INT16 | `8_8_8_8` | 8-bit 0.5, unless the number type is sRGB (then exact) |
   | `16`, `16_16` | FP16, (U/S)INT16 or (U/S)NORM16 | `16_16_GR` when the swap is standard or standard-reversed, else `16_16_AR` | exact |
   | `32` | `32_R` with standard swap | `32_R` | exact |
   | `32` | `32_AR` with alternate-reversed swap | `32_A` | exact |
   | `5_6_5` | FP16 | `5_6_5` | 6-bit 0.5 |
   | `1_5_5_5`, `5_5_5_1` | FP16 | `1_5_5_5` | 5-bit 0.5 |
   | `4_4_4_4` | FP16 | `4_4_4_4` | 4-bit 0.5 |
   | `10_11_11`, `11_11_10` | FP16 | `10_11_11` | exact |
   | `2_10_10_10`, `10_10_10_2` | FP16 or (U/S)INT16 | `2_10_10_10` | 10-bit 0.5 |
   | `5_9_9_9` | FP16, and the write mask is all four channels or none | `9_9_9_E5` | exact |

   Hardware bug (GFX10.3 and GFX11): RB+ with `5_9_9_9` (R9G9B9E5) is broken when the write mask is neither full nor empty. Mesa
   widens a mask of exactly RGB to RGBA, narrows a mask of exactly A to none, and does not enable down-conversion for any other
   partial mask.
3. A target slot without a surface (a hole) gets `32_R`, because the driver exports `32_R` there. If no target got any conversion,
   set target 0 to `32_R` (the first colour export is always enabled).

`SX_MRTn_BLEND_OPT` (`0x28760` + 4n): with blending off for the target, `COLOR_COMB_FCN` = `ALPHA_COMB_FCN` = 6 (blend disabled) and
the rest 0. With blending on:

1. Rewrite `src × DST, dst × 0` as `src × 0, dst × SRC` (for colour with `DST_COLOR`→`SRC_COLOR`, for alpha with both `DST_COLOR` and
   `DST_ALPHA`), swapping subtract and reverse-subtract.
2. Factor to `SX_BLEND_OPT` (separately for colour and alpha): `ZERO` → 0 (preserve none, ignore all); `ONE` → 1 (preserve all,
   ignore none); `SRC_COLOR` → 2 for colour (preserve C1, ignore C0), 4 for alpha; `ONE_MINUS_SRC_COLOR` → 3 for colour, 5 for alpha;
   `SRC_ALPHA` → 4 (preserve A1, ignore A0); `ONE_MINUS_SRC_ALPHA` → 5 (preserve A0, ignore A1); `SRC_ALPHA_SATURATE` → 6 for colour
   (preserve none, ignore A0), 1 for alpha; every other factor → 7 (preserve none, ignore none).
3. If the source factor reads the destination, the destination's code is 7. If the colour source factor is `SRC_ALPHA_SATURATE` and
   the colour destination factor is `ZERO`, `SRC_ALPHA` or `SRC_ALPHA_SATURATE`, the colour destination's code is 6.
4. Equation to `SX_OPT_COMB_FCN`: add 1, subtract 2, min 3, max 4, reverse-subtract 5, anything else 6 (blend disabled); 0 = none,
   7 = safe add.
5. Fields: `COLOR_SRC_OPT` [2:0], `COLOR_DST_OPT` [6:4], `COLOR_COMB_FCN` [10:8], `ALPHA_SRC_OPT` [18:16], `ALPHA_DST_OPT` [22:20],
   `ALPHA_COMB_FCN` [26:24].

With dual-source blending, set every `SX_MRTn_BLEND_OPT` to `COLOR_COMB_FCN` = `ALPHA_COMB_FCN` = 0 (none). RB+ does not work with
dual-source blending, logic operations or the resolve mode: in those cases set `CB_COLOR_CONTROL.DISABLE_DUAL_QUAD`.

### 11.5 MALL and cache-policy bits

Every memory client can ask not to allocate in the MALL:

| Client | Control |
|---|---|
| Page-table mappings | PTE `NOALLOC` bit 58 |
| Buffer descriptors | `LLC_NOALLOC` [27:26] of dword 3 (GFX10.3 layout) |
| Image descriptors | `LLC_NOALLOC` [9:8] of dword 6 (resource bits 201:200). The RDNA 2 ISA guide (section 8.2, image resource table) defines the values in terms of the PTE bit: 0 = use the page's `NOALLOC`; 1 = reads use the page's bit, writes do not allocate; 2 = reads do not allocate, writes allocate; 3 = reads do not allocate (the guide's entry ends there). AMD PAL (`gfx9Device.cpp`, `CalcLlcNoalloc`, used for buffer, image and BVH descriptors) completes it: the value is (bypass on read << 1) \| (bypass on write), so 3 = bypass the MALL for reads, writes and atomics; writes and atomics that bypass invalidate a matching MALL line. Mesa uses 3 for non-temporal access |
| Colour block | `CB_RMI_GL2_CACHE_CONTROL` (`0x28410`): `CMASK_L3_BYPASS` [24], `FMASK_L3_BYPASS` [25], `DCC_L3_BYPASS` [26], `COLOR_L3_BYPASS` [27]; big-page bits `FMASK_BIG_PAGE` [30], `COLOR_BIG_PAGE` [31] |
| Depth block | `DB_RMI_L2_CACHE_CONTROL` (`0x2807C`): `Z_NOALLOC` [26], `S_NOALLOC` [27], `HTILE_NOALLOC` [28], `ZPCPSD_NOALLOC` [29]; `Z_BIG_PAGE` [24], `S_BIG_PAGE` [25] |
| SDMA | CPV/CP fields (section 10.3), `SDMA0_UTCL1_PAGE.LLC_NOALLOC` |

**BIG_PAGE.** GFX10.3 adds a "big page" hint to image descriptors (`BIG_PAGE`, dword 5 bit 31), to the BVH descriptor (bit 123,
section 11.10) and to the CB/DB cache controls. The RDNA 2 ISA guide (BVH resource table, section 8.2.10) defines it: 0 = no page-size
override; 1 = the whole resource uses only pages of 64 KiB or larger. So set it only when every page backing the resource is at least
64 KiB. In page-table terms that is a mapping whose PTE `FRAG` field is at least 4 (2^4 × 4 KiB); this translation to the PTE format
of section 9.2 is this document's reading, not a statement of a source. Mesa notes that BIG_PAGE requires VRAM and enables it only on chips with dedicated VRAM for allocations that are
guaranteed to stay there; on GFX10.3 it sets it nowhere (CB/DB cache controls and image descriptors leave it 0; the only user is
the GFX11 attribute ring), so leaving it 0 is always correct. AMD's PAL driver (`pal/src/core/hw/gfxip/gfx9/gfx9Device.cpp`,
`IsBufferBigPageCompatible`; `gfx9ColorTargetView.cpp`, `gfx9DepthStencilView.cpp`) does set it on GFX10.3, in image descriptors and
in the CB and DB cache controls, but only for allocations that live in VRAM only and whose size, alignment and bound range are
multiples of a big-page alignment reported by the kernel driver; when the kernel driver reports none, PAL leaves it 0 too (the PAL tree
used here has no operating-system back end, so which value the amdgpu kernel driver supplies is not shown; the upstream amdgpu
interface reports no such alignment).

### 11.6 Resource descriptors (GFX10.3 layout)

Descriptors are 4 dwords (buffer, sampler) or 8 dwords (image). Fields that differ from GFX10 are marked "new".

**Buffer descriptor:**

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:0 | `BASE_ADDRESS` low |
| 1 | 15:0 | `BASE_ADDRESS_HI` |
| 1 | 29:16 | `STRIDE` |
| 1 | 30 | `CACHE_SWIZZLE` |
| 1 | 31 | `SWIZZLE_ENABLE` |
| 2 | 31:0 | `NUM_RECORDS` |
| 3 | 2:0, 5:3, 8:6, 11:9 | `DST_SEL_X`, `_Y`, `_Z`, `_W` |
| 3 | 18:12 | `FORMAT` (GFX10.3 buffer-format enumeration) |
| 3 | 22:21 | `INDEX_STRIDE` |
| 3 | 23 | `ADD_TID_ENABLE` |
| 3 | 24 | `RESOURCE_LEVEL` (must be 1) |
| 3 | 27:26 | `LLC_NOALLOC` (new) |
| 3 | 29:28 | `OOB_SELECT` |
| 3 | 31:30 | `TYPE` (0 = buffer) |

**Image descriptor:**

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:0 | `BASE_ADDRESS` (address >> 8) |
| 1 | 7:0 | `BASE_ADDRESS_HI` |
| 1 | 19:8 | `MIN_LOD` |
| 1 | 28:20 | `FORMAT` (image-format enumeration) |
| 1 | 31:30 | `WIDTH_LO` (width - 1, bits 1:0) |
| 2 | 11:0 | `WIDTH_HI` (width - 1, bits 13:2) |
| 2 | 27:14 | `HEIGHT` (height - 1) |
| 2 | 31 | `RESOURCE_LEVEL` |
| 3 | 11:0 | `DST_SEL_X/Y/Z/W` (3 bits each) |
| 3 | 15:12 | `BASE_LEVEL` |
| 3 | 19:16 | `LAST_LEVEL` |
| 3 | 24:20 | `SW_MODE` (swizzle mode) |
| 3 | 27:25 | `BC_SWIZZLE` |
| 3 | 31:28 | `TYPE` (8 = 1D, 9 = 2D, 10 = 3D, 11 = cube, 12 = 1D array, 13 = 2D array, 14 = 2D MSAA, 15 = 2D MSAA array) |
| 4 | 12:0 | `DEPTH` (depth - 1 or last array slice; for a linear 2D image with an explicit pitch: (pitch - 1) bits 12:0) |
| 4 | 13 | `PITCH_MSB` (new: (pitch - 1) bit 13 for linear images) |
| 4 | 28:16 | `BASE_ARRAY` |
| 5 | 3:0 | `ARRAY_PITCH` |
| 5 | 7:4 | `MAX_MIP` |
| 5 | 19:8 | `MIN_LOD_WARN` |
| 5 | 22:20 | `PERF_MOD` |
| 5 | 23 | `CORNER_SAMPLES` |
| 5 | 25 | `LOD_HDW_CNT_EN` |
| 5 | 26 | `PRT_DEFAULT` |
| 5 | 31 | `BIG_PAGE` (new) |
| 6 | 7:0 | `COUNTER_BANK_ID` |
| 6 | 9:8 | `LLC_NOALLOC` (new) |
| 6 | 10 | `ITERATE_256` |
| 6 | 16:15 | `MAX_UNCOMPRESSED_BLOCK_SIZE` |
| 6 | 18:17 | `MAX_COMPRESSED_BLOCK_SIZE` |
| 6 | 19 | `META_PIPE_ALIGNED` |
| 6 | 20 | `WRITE_COMPRESS_ENABLE` |
| 6 | 21 | `COMPRESSION_EN` |
| 6 | 22 | `ALPHA_IS_ON_MSB` |
| 6 | 23 | `COLOR_TRANSFORM` |
| 6 | 31:24 | `META_DATA_ADDRESS_LO` (metadata address bits 15:8) |
| 7 | 31:0 | `META_DATA_ADDRESS` (bits 47:16) |

**Sampler descriptor:**

| Dword | Bits | Fields |
|---|---|---|
| 0 | 2:0, 5:3, 8:6 | `CLAMP_X`, `CLAMP_Y`, `CLAMP_Z` |
| 0 | 11:9 | `MAX_ANISO_RATIO` |
| 0 | 14:12 | `DEPTH_COMPARE_FUNC` |
| 0 | 15 | `FORCE_UNNORMALIZED` |
| 0 | 18:16 | `ANISO_THRESHOLD` |
| 0 | 19 | `MC_COORD_TRUNC` |
| 0 | 20 | `FORCE_DEGAMMA` |
| 0 | 26:21 | `ANISO_BIAS` |
| 0 | 27 | `TRUNC_COORD` |
| 0 | 28 | `DISABLE_CUBE_WRAP` |
| 0 | 30:29 | `FILTER_MODE` |
| 0 | 31 | `SKIP_DEGAMMA` |
| 1 | 11:0 | `MIN_LOD` |
| 1 | 23:12 | `MAX_LOD` |
| 1 | 27:24 | `PERF_MIP` |
| 1 | 31:28 | `PERF_Z` |
| 2 | 13:0 | `LOD_BIAS` |
| 2 | 19:14 | `LOD_BIAS_SEC` |
| 2 | 21:20, 23:22 | `XY_MAG_FILTER`, `XY_MIN_FILTER` |
| 2 | 25:24 | `Z_FILTER` |
| 2 | 27:26 | `MIP_FILTER` |
| 2 | 28 | `MIP_POINT_PRECLAMP` |
| 2 | 29 | `ANISO_OVERRIDE` |
| 2 | 30 | `BLEND_ZERO_PRT` |
| 3 | 11:0 | `BORDER_COLOR_PTR` |
| 3 | 31:30 | `BORDER_COLOR_TYPE` |

The format enumerations and the remaining enumerated values are in [Navi2x.Registers.md](Navi2x.Registers.md) (Enumerations).
Hardware bug: on Navi 23, Van Gogh and Rembrandt an image load, sample or gather from a surface with DCC enabled can return wrong
data when `WRITE_COMPRESS_ENABLE` = 1; keep `WRITE_COMPRESS_ENABLE` = 0 in descriptors used for reads on those chips.

### 11.7 Draw and dispatch packets

As GFX10 ([Navi1x.md](Navi1x.md) section 11.9). `VGT_DRAW_PAYLOAD_CNTL` (`0x28A98`) gains `EN_VRS_RATE` [6], which makes the GE
attach the per-draw `GE_VRS_RATE` to the draw; keep it set on GFX10.3 (turning it off and on costs a context roll). 32-bit predication
in `SET_PREDICATION` requires ME feature version 32 or newer.

### 11.8 Barriers and cache flushes (GCR)

As GFX10 ([Navi1x.md](Navi1x.md) section 11.10): `ACQUIRE_MEM` and `RELEASE_MEM` carry the GCR control word (`GLI_INV`, `GL1_INV`,
`GLV_INV`, `GLK_INV`, `GLM_INV`/`WB`, `GL2_INV`/`WB`, sequence). `GCR_GENERAL_CNTL` moved to MMIO `0x09F80`.

**Non-power-of-two L2 channel count.** When the number of enabled TCCs (L2 channels; `num_tcc_blocks`, i.e. the channels left after
section 7.5 step 6) is not a power of two, the render backends and the shader/texture path reach a given address through different
L2 channels, so L2 is not coherent between them. Mesa (`common/ac_gpu_info.c`, `tcc_rb_non_coherent`; barriers in
`src/gallium/drivers/radeonsi/si_barrier.c` and `si_pipe.h`, `vulkan/radv_cmd_buffer.c`) then applies these rules on GFX10 to GFX11:

| Transition | Coherent chip (power-of-two TCCs) | Non-coherent chip |
|---|---|---|
| CB writes, then shader reads (colour or its metadata) | flush and invalidate CB; invalidate L2 metadata only if the shader reads metadata | flush and invalidate CB; **invalidate the whole L2** (`GL2_INV`) |
| DB writes, then shader reads | flush and invalidate DB; invalidate L2 metadata if shaders read metadata, the whole L2 if the metadata is pipe-misaligned | flush and invalidate DB; **invalidate the whole L2** |
| Shader image stores into a DCC surface, then CB/DB use it | nothing extra | **write back L2** (`GL2_WB`) |
| Compute clear of CMASK or DCC, then CB or image stores use it | nothing extra | **write back L2** |
| Buffer writes by one engine, reads by another | L2 flushes can be skipped | L2 flushes cannot be skipped |

All metadata surfaces are treated as pipe-misaligned on such a chip (`ac_surface_is_meta_pipe_misaligned` returns true). On a
coherent chip the GFX10.3 rule for depth metadata is: with `n` = log2(bytes per element) + log2(samples) and `p` = `GB_ADDR_CONFIG.NUM_PIPES`,
the metadata is misaligned when `n + p > 8`; for colour, with `overlap = max(0, n + p - 8)`, it is misaligned when
`min(log2 samples, overlap) > max(0, log2 samples - MAX_COMPRESSED_FRAGS)`.

### 11.9 Status and performance counters

As GFX10 ([Navi1x.md](Navi1x.md) section 11.11). Note for profilers: when radeonsi stops sampling on GFX10 and GFX10.3 it writes
`CP_PERFMON_CNTL.PERFMON_STATE` = start-counting instead of stop-counting (`never_stop_sq_perf_counters`), so the SQ counters keep
running. AMD's PAL driver (`pal/src/core/hw/gfxip/gfx9/gfx9SettingsLoader.cpp`, workaround `waNeverStopSqCounters`, set for every
GFX10 and GFX10.3 chip; used in `gfx9PerfExperiment.cpp`) gives the reason: writing stop-counting while SQ counters are selected can
leave the SQ counters stuck off until the machine is rebooted. PAL therefore writes start-counting for both `PERFMON_STATE` and
`SPM_PERFMON_STATE` whenever SQ counters are in use (pausing is impossible then) and only uses disable-and-reset when tearing down.
A driver that follows this loses nothing (counters are read as differences).

**SQ thread trace (SQTT) on GFX10.3** (Mesa `common/ac_sqtt.c`, register fields from `registers/gfx103.json`). The trace buffer is
split per shader engine; each SE writes its own buffer and an info record of three dwords. Registers (per SE, selected with
`GRBM_GFX_INDEX` = SE *n*, SA 0, instance broadcast):

| Register | MMIO | Fields |
|---|---|---|
| `SQ_THREAD_TRACE_BUF0_BASE` | `0x08D00` | buffer address >> 12, low 32 bits |
| `SQ_THREAD_TRACE_BUF0_SIZE` | `0x08D04` | `BASE_HI` [3:0] (address >> 44), `SIZE` [29:8] (bytes >> 12) |
| `SQ_THREAD_TRACE_WPTR` | `0x08D10` | `OFFSET` [28:0] (32-byte units), `BUFFER_ID` [31] |
| `SQ_THREAD_TRACE_MASK` | `0x08D14` | `SIMD_SEL` [1:0], `WGP_SEL` [7:4], `SA_SEL` [9], `WTYPE_INCLUDE` [16:10] (shader stages, `0x7F` = all) |
| `SQ_THREAD_TRACE_TOKEN_MASK` | `0x08D18` | `TOKEN_EXCLUDE` [10:0] (1 VMEMEXEC, 2 ALUEXEC, 4 VALUINST, 8 WAVERDY, 16 IMMED1, 32 IMMEDIATE, 64 REG, 128 EVENT, 256 INST, 512 UTILCTR, 1024 WAVEALLOC; the enumeration also names PERF = 2048, which lies outside the 11-bit field on GFX10.3), `BOP_EVENTS_TOKEN_INCLUDE` [12], `REG_INCLUDE` [23:16] (1 SQDEC, 2 SHDEC, 4 GFXUDEC, 8 COMP, 16 CONTEXT, 32 CONFIG, 64 OTHER, 128 READS), `INST_EXCLUDE` [25:24], `REG_EXCLUDE` [28:26], `REG_DETAIL_ALL` [31] |
| `SQ_THREAD_TRACE_CTRL` | `0x08D1C` | `MODE` [1:0], `ALL_VMID` [2], `CH_PERF_EN` [3], `INTERRUPT_EN` [4], `DOUBLE_BUFFER` [5], `HIWATER` [8:6], `REG_STALL_EN` [9], `SPI_STALL_EN` [10], `SQ_STALL_EN` [11], `REG_DROP_ON_STALL` [12], `UTIL_TIMER` [13], `WAVESTART_MODE` [15:14], `RT_FREQ` [17:16], `SYNC_COUNT_MARKERS` [18], `SYNC_COUNT_DRAWS` [19], `LOWATER_OFFSET` [22:20], `AUTO_FLUSH_PADDING_DIS` [28], `AUTO_FLUSH_MODE` [29], `CAPTURE_ALL` [30], `DRAW_EVENT_EN` [31] |
| `SQ_THREAD_TRACE_STATUS` | `0x08D20` | `FINISH_PENDING` [11:0], `FINISH_DONE` [23:12], `UTC_ERR` [24], `BUSY` [25], `EVENT_CNTR_OVERFLOW` [26], `EVENT_CNTR_STALL` [27], `OWNER_VMID` [31:28] |
| `SQ_THREAD_TRACE_DROPPED_CNTR` | `0x08D24` | dropped-token count |

Start, for each SE that has at least one active CU (skip fully harvested SEs):

1. Select the SE. Write `BUF0_SIZE` (size and `BASE_HI`), then `BUF0_BASE`; the buffer must be 4 KiB aligned.
2. `SQ_THREAD_TRACE_MASK` = `WTYPE_INCLUDE` `0x7F`, `SA_SEL` 0, `WGP_SEL` = (first active CU of the SE) / 2, `SIMD_SEL` 0.
3. `SQ_THREAD_TRACE_TOKEN_MASK` = `REG_INCLUDE` SQDEC | SHDEC | GFXUDEC | COMP | CONTEXT | CONFIG, `TOKEN_EXCLUDE` = VMEMEXEC |
   ALUEXEC (plus VALUINST | IMMEDIATE | INST when instruction timing is not wanted), and on GFX10.3 `BOP_EVENTS_TOKEN_INCLUDE` = 1.
   Mesa also ORs in PERF (2048), but its field macro masks the value to the 11 field bits, so that bit is never written; leave it
   out.
4. Last (it starts the trace): `SQ_THREAD_TRACE_CTRL` = `MODE` 1, `HIWATER` 5, `UTIL_TIMER` 1, `RT_FREQ` 2 (4096 clocks),
   `DRAW_EVENT_EN` 1, `REG_STALL_EN` 1, `SPI_STALL_EN` 1, `SQ_STALL_EN` 1, `REG_DROP_ON_STALL` 0, and on GFX10.3 `LOWATER_OFFSET` 4
   and **`AUTO_FLUSH_MODE` 1** (the bit's polarity is inverted on GFX10.3: 1 here gives the behaviour that 0 gives on GFX10).

Stop, for each such SE:

1. Select the SE. Unless the chip has the RB-harvest bug (below), wait with `WAIT_REG_MEM` until `SQ_THREAD_TRACE_STATUS.FINISH_DONE`
   is non-zero (poll interval 4).
2. Write `SQ_THREAD_TRACE_CTRL` with the same value but `MODE` 0.
3. Wait with `WAIT_REG_MEM` until `SQ_THREAD_TRACE_STATUS.BUSY` = 0.
4. Copy `WPTR`, `STATUS` and `DROPPED_CNTR` to the SE's info record with three `COPY_DATA` (source: performance register, destination:
   memory through L2, write confirm).

Restore `GRBM_GFX_INDEX` broadcast at the end. **RB-harvest bug:** `SQ_THREAD_TRACE_STATUS.FINISH_DONE` does not report correctly
on chips with harvested parts, so waiting for it can hang or return early. The two reference user-mode drivers apply the workaround
to different sets of chips:

- Mesa (`has_sqtt_rb_harvest_bug`): Navi 23, Navi 24, Van Gogh and Rembrandt, and only when the number of enabled render backends is
  smaller than the maximum; it simply skips step 1 of the stop sequence.
- AMD PAL (`gfx9SettingsLoader.cpp`, `waBadSqttFinishResults`; `gfx9PerfExperiment.cpp`): Navi 23, Navi 24 and Rembrandt
  unconditionally, not Van Gogh; it states that the field is broken by harvesting and replaces the wait with a full pipeline idle
  wait before stopping.

A driver that wants to be safe on every chip combines them: on Navi 23, Navi 24, Rembrandt and (with harvested RBs) Van Gogh, do a
full idle wait instead of the `FINISH_DONE` poll. The trace is otherwise programmed normally: there is no per-RB thread-trace
programming.

### 11.10 Ray tracing hardware

GFX10.3 adds two vector memory instructions that test a ray against one node of a bounding-volume hierarchy (BVH) in memory. There is
no traversal hardware: the shader keeps its own stack and loop (GFX11 adds LDS stack instructions; GFX10.3 does not have them). The
instruction set level is called "RT 1.1" in the user-mode drivers.

**Instructions** (MIMG encoding):

| Instruction | GFX10.3 opcode | Node pointer |
|---|---|---|
| `IMAGE_BVH_INTERSECT_RAY` | `0xE6` | 32-bit node index (1 VGPR) |
| `IMAGE_BVH64_INTERSECT_RAY` | `0xE7` | 64-bit node pointer (2 VGPRs) |

The opcodes are decimal 230 and 231 in the MIMG opcode table of the AMD "RDNA 2" ISA reference guide (section 12.16). Required
encoding fields (ISA guide section 8.2.10): `DMASK` = `0xF` (all four result dwords), `D16` = 0, `R128` = 1 (128-bit resource; a
256-bit one is not supported), `UNRM` = 1, `DIM` = 0 (1D), `LWE` = 0, `TFE` = 0, `SSAMP` = 0 (no sampler is read). The return-order
setting is ignored: results come back through the in-order return queue. The address operands (32-bit forms), in order: node pointer
(1 or 2 dwords), ray extent `t_max` (1), ray origin x, y, z (3), ray direction x, y, z (3), inverse direction x, y, z (3), for 11 or 12
VGPRs. GFX10.3 accepts them in the NSA (non-sequential address) form; GFX10.1 (Cyan Skillfish) needs one contiguous VGPR range. The
instruction returns 4 dwords and is counted by `VM_CNT`.

With `A16` = 1 the direction and inverse direction become 16-bit floats packed two per VGPR, and the origin, extent and node pointer
stay 32-bit (ISA guide Table 48; the LLVM AMDGPU backend's `llvm.amdgcn.intersect_ray` tests agree). The reference drivers do not use
this form.

| VGPR | `IMAGE_BVH_INTERSECT_RAY`, A16 | `IMAGE_BVH64_INTERSECT_RAY`, A16 |
|---|---|---|
| 0 | node pointer | node pointer [31:0] |
| 1 | ray extent | node pointer [63:32] |
| 2 | origin x | ray extent |
| 3 | origin y | origin x |
| 4 | origin z | origin y |
| 5 | [15:0] dir x, [31:16] dir y | origin z |
| 6 | [15:0] dir z, [31:16] inv dir x | [15:0] dir x, [31:16] dir y |
| 7 | [15:0] inv dir y, [31:16] inv dir z | [15:0] dir z, [31:16] inv dir x |
| 8 | (none: 8 VGPRs) | [15:0] inv dir y, [31:16] inv dir z (9 VGPRs) |

**BVH descriptor** (4 dwords; field definitions from the RDNA 2 ISA guide, Table 49 "Ray Tracing Resource Contents"; the values
the Vulkan driver uses from Mesa `vulkan/nir/radv_nir_rt_common.c`; every bit position below agrees with AMD PAL's `sq_bvh_rsrc_t` in
`pal/src/core/hw/gfxip/gfx9/chip/gfx10_sq_ko_reg.h`, which also names bits 122:121 and states the type value 8 and the two triangle
return modes):

| Bits | Field | Meaning |
|---|---|---|
| 39:0 (dword 0, dword 1 bits 7:0) | Base address | Base of the BVH, 256-byte aligned, stored as address >> 8 (AMD PAL, `gfx9Device.cpp`, BVH descriptor creation, which asserts the low 8 bits are zero and shifts by 8; the ISA guide gives only the width). Mesa sets it to 0 and uses 64-bit node pointers, so one descriptor covers all memory; PAL does the same in its "raw VA" mode, where the node pointer operand is a full tagged address |
| 54:40 | Reserved | 0 on GFX10.3 (GFX11 and GFX12 put sort heuristics in bits 52-54) |
| 62:55 (dword 1 bits 30:23) | Box growing amount | Unsigned number of ULPs by which the hardware enlarges each box in the ray/box test (conservative hit testing); the reference uses 0 |
| 63 (dword 1 bit 31) | Box sorting enable | Return the children of a box node sorted by intersection distance |
| 105:64 (dword 2, dword 3 bits 9:0) | Size | Number of nodes - 1; node indices beyond it fail the bounds check. Mesa uses 2^42 - 1; PAL writes the node count of the BVH - 1 |
| 119:106 | Reserved | 0 on GFX10.3 (bits 115-119 are GFX11/GFX12 node-format and pointer-flag enables) |
| 120 (dword 3 bit 24) | Triangle return mode | 0: triangle results are `{t_num, t_denom, triangle_id, hit_status}`; 1: `{t_num, t_denom, i_num, j_num}` (barycentrics). The reference uses 1 |
| 122:121 (dword 3 bits 26:25) | `LLC_NOALLOC` | MALL policy for BVH fetches, same encoding as in image descriptors (section 11.5). Named by AMD PAL (`pal/src/core/hw/gfxip/gfx9/chip/gfx10_sq_ko_reg.h`, `sq_bvh_rsrc_t`); PAL sets it from its read/write bypass flags on chips with a MALL, Mesa leaves it 0 |
| 123 (dword 3 bit 27) | `big_page` | 1 = every page of the BVH is at least 64 KiB (section 11.5); the reference uses 0 |
| 127:124 (dword 3 bits 31:28) | Type | Must be 8 (binary `1000`), which is why the reference's descriptor has only bit 127 set in that nibble |

**Node pointer.** A node is addressed in 8-byte units: node pointer = (node byte address >> 3) with the node type in the low 3 bits
(nodes are 64-byte aligned, so those bits are free). Types the hardware understands:

| Type | Node |
|---|---|
| 0 | Triangle (64 bytes) |
| 4 | Box with 16-bit float bounds (64 bytes) |
| 5 | Box with 32-bit float bounds (128 bytes) |
| 6 | Instance (128 bytes; a driver convention: the shader recognises the type and never passes such a node to the instruction) |
| 7 | Procedural / AABB leaf (64 bytes; likewise a driver convention handled by the shader) |

The ISA guide describes only box nodes (four ray/box tests, children sorted by distance) and triangle nodes (one ray/triangle test);
it gives no hardware meaning for types 6 and 7, and the reference never executes the instruction on them. A driver must not do so
either (section 19).

`0xFFFFFFFF` is the invalid (empty child) pointer. To turn a 64-bit pointer back into an address, clear the type bits, shift left by
3 and sign-extend (the reference ORs `0xFFFF` into bits 63:48 for upper-half addresses).

**Node layouts** (little-endian, as read by the hardware):

| Node | Offset | Contents |
|---|---|---|
| Box32 | 0 | `children[4]`: 4 child node pointers (32-bit) |
| Box32 | 16 | 4 × bounds: min x, y, z, max x, y, z (6 floats, 24 bytes each) |
| Box32 | 112 | flags (driver use), 12 bytes reserved |
| Box16 | 0 | `children[4]` |
| Box16 | 16 | 4 × bounds as 16-bit floats: min x, y, z, max x, y, z (12 bytes each) |
| Triangle | 0 | 3 vertices × x, y, z (9 floats) |
| Triangle | 36 | 3 dwords reserved, then triangle id (48), geometry id and flags (52; flags in bits 31:28), reserved (56), id (60) |

An unused child slot holds `0xFFFFFFFF`. The reference's software emulation of the instruction also treats a child whose minimum x is
`NaN` as inactive; the BVH builder of the reference never relies on that (it writes `0xFFFFFFFF` into unused slots), so a driver
should mark unused children by the invalid pointer only. Whether the hardware skips a `NaN` box is in section 19.

**Results:**

- **Box node:** the four child pointers, those the ray misses replaced by `0xFFFFFFFF`, sorted by entry distance (nearest first)
  when `BOX_SORT_ENABLE` is set. The reference emulation's test per child: with the inverse direction clamped to ±`FLT_MAX`,
  `b0 = (min - origin) × inv_dir`, `b1 = (max - origin) × inv_dir`, `t_min` = largest per-axis minimum of (b0, b1), `t_max_box` =
  smallest per-axis maximum; the child is hit when its min x is not NaN, `t_max_box >= max(0, t_min)` and `t_min < t_max`, and its
  sort key is `t_min`.
- **Triangle node, return mode 1:** four dwords `{t_num, t_denom, i_num, j_num}` (floats): hit distance t = `t_num / t_denom`,
  barycentrics (`i_num / t_denom`, `j_num / t_denom`); the triangle is front facing when `t_denom` > 0. The shader decides whether it
  is a hit (`0 < t < t_max`, culling, opacity).
- **Triangle node, return mode 0:** `{t_num (float), t_denom (float), triangle_id (uint32), hit_status (uint32, boolean)}`, the
  triangle id being read from the node (ISA guide Table 50).

**Traversal as done by the reference** (driver convention, not hardware): the acceleration structure has a header (BVH offset, root
flags, bounds, sizes, geometry and instance counts) followed by nodes; the root is the box32 node at the header's `bvh_offset` with
node type 5. Instance nodes (128 bytes) hold the bottom-level BVH pointer already shifted to a node pointer, custom index (24 bits)
and mask (8 bits), SBT offset (24 bits) and instance flags (8 bits: force opaque bit 31; bit 30 set when the instance is *not* forced
non-opaque, the inverse of the Vulkan flag; facing-cull disable 29; flip facing 28), the world-to-object 3×4 matrix, instance id, BVH offset
and the object-to-world 3×4 matrix. Ray flags (opaque, culling, terminate on first hit) are evaluated by the shader on GFX10.3.

### 11.11 Variable-rate shading

GFX10.3 can shade one pixel-shader invocation for a 1×1, 1×2, 2×1 or 2×2 block of pixels ("coarse pixels"). Mesa uses the rate as
1 bit per axis (0 = 1 pixel, 1 = 2 pixels) and clamps larger Vulkan rates to 2. AMD's PAL driver
(`pal/src/core/hw/gfxip/gfx9/gfx9UniversalCmdBuffer.cpp`, `GetHwShadingRate`) documents the 2-bit `GE_VRS_RATE` fields as a signed
(two's complement) log2 value per axis: 0 = 1 pixel, 1 = 2 pixels; X = -2 (binary `10`) selects supersampling, with Y choosing the
factor: (X, Y) = (-2, -2) 16×, (-2, -1) 8×, (-2, 0) 4×, (-2, 1) 2× SSAA. Mesa never writes the negative values; a driver that
does not offer supersampled shading needs only 0 and 1. Five rate inputs are combined in order (the per-draw rate, then
four combiner stages), each combiner taking the previous result and the next source:

| Stage | Source | Combiner field |
|---|---|---|
| 1 | Per-draw rate `GE_VRS_RATE` (uconfig `0x3098C`): `RATE_X` [1:0], `RATE_Y` [5:4] | - |
| 2 | Per-vertex (provoking vertex) rate exported by the last geometry stage | `PA_CL_VRS_CNTL.VERTEX_RATE_COMBINER_MODE` [2:0] |
| 3 | Per-primitive rate (mesh shaders) | `PRIMITIVE_RATE_COMBINER_MODE` [5:3] |
| 4 | Rate image stored in the depth buffer's HTILE | `HTILE_RATE_COMBINER_MODE` [8:6] |
| 5 | Sample iteration (sample shading) | `SAMPLE_ITER_COMBINER_MODE` [11:9] |

`PA_CL_VRS_CNTL` is at `0x28848`; combiner modes: 0 passthrough (keep the previous), 1 override (take the new source), 2 min, 3 max,
4 saturate. Saturate is the multiply combiner (PAL calls the same mode "sum", which is the same thing on log2 rates): the Vulkan driver writes the Vulkan combiner operation value straight into the field
(keep 0, replace 1, min 2, max 3, mul 4) and reports the strict multiply property, so mode 4 multiplies the two rates per axis and
clamps the product to the largest rate, 2 pixels (1×2 combined with 2×1 gives 2×2; 2 × 2 gives 2). Further bits: `EXPOSE_VRS_PIXELS_MASK` [13] (apply the coarse-pixel footprint to the sample-coverage input of the pixel
shader), `CMASK_RATE_HINT_FORCE_ZERO` [14] (PAL describes it only as related to exporting the VRS rate into the CMASK buffer as an
output, a feature no client uses; both PAL and Mesa write 0, and so should a driver).
The reference sets the vertex combiner from the pipeline's first Vulkan combiner (or the
primitive combiner when a mesh shader is bound, with the vertex combiner passthrough), the HTILE combiner from the second, sets
`SAMPLE_ITER_COMBINER_MODE` = override when sample shading is on (forcing 1×1), and sets `EXPOSE_VRS_PIXELS_MASK` except on chips with
the depth-export bug below.

**Draw rate.** `VGT_DRAW_PAYLOAD_CNTL.EN_VRS_RATE` [6] must be 1 for `GE_VRS_RATE` to take effect.

**Vertex rate.** The last pre-rasterisation stage exports the rate in the "misc" position vector (`POS1`, the vector that also holds
point size and edge flag), channel 1 (Y): X rate in bits [3:2], Y rate in bits [5:4] (GFX10.3 encoding; GFX11 uses a 4-bit enum).
Enable it with `PA_CL_VS_OUT_CNTL` (`0x2881C`): `USE_VTX_VRS_RATE` [28] and `VS_OUT_MISC_VEC_ENA` [21]; `BYPASS_VTX_RATE_COMBINER`
[29] and `BYPASS_PRIM_RATE_COMBINER` [30] skip the respective combiner.

**Primitive rate** (mesh shaders): in the second channel of the primitive export, bits [29:28] X and [31:30] Y (the vertex encoding
shifted by 26).

**Image rate (HTILE).** The rate image is not a separate surface: it is stored in the HTILE metadata of the depth buffer, one rate per
8×8-pixel HTILE element. Enable it with `DB_HTILE_SURFACE.VRS_HTILE_ENCODING` [20:19] (0 off, 1 2-bit encoding, 2 4-bit encoding).
Mesa uses only the 4-bit encoding. AMD's PAL driver supports both and defaults to the 2-bit one (`settings_gfx9.json`
`VrsHtileEncoding`, `gfx9MaskRam.cpp`, `gfx9RsrcProcMgr.cpp`). PAL gives the HTILE word of a depth buffer with stencil as Z range
[31:12], unused [11:10], SMem [9:8], SR1 [7:6], SR0 [5:4], Z mask [3:0]: the 4-bit encoding takes over SR1 (bits 7:6) and the unused
bits 11:10, so its HTILE initial and clear values must leave SR1 at 0; the 2-bit encoding uses only the previously unused bits
(11:10). How the two rates are packed into those two bits is not given by any source (PAL writes them with a precompiled shader),
so use the 4-bit encoding. In the 4-bit encoding the X rate is in bits [7:6] and the Y rate in bits [11:10] (mask `0xFFFFF33F`
clears them); write them with a compute pass that reads the API's rate image (Vulkan texel: X = min(value >> 2, 1), Y = min(value & 3, 1)) and
read-modify-writes the HTILE words (or writes `0xFFFFF33F | rates` when the HTILE content is not needed). When the depth buffer has no
usable HTILE (no depth buffer, or a mip level without HTILE), point the DB at a driver-owned HTILE buffer: `DB_Z_INFO.TILE_SURFACE_ENABLE`
= 1, `DB_HTILE_DATA_BASE` = buffer address >> 8, `DB_HTILE_SURFACE` = `FULL_CACHE` [1] | `PIPE_ALIGNED` [18] | 4-bit encoding. If HTILE
cannot be used at all, force 1×1 by changing a min/replace HTILE combiner to passthrough with a 1×1 draw rate.

**Forcing a rate.** `DB_VRS_OVERRIDE_CNTL` (`0x28064`): `VRS_OVERRIDE_RATE_COMBINER_MODE` [2:0], `VRS_OVERRIDE_RATE_X` [5:4],
`VRS_OVERRIDE_RATE_Y` [7:6] combines a final rate. The reference uses min with 1×1 when the pixel shader writes the sample mask or uses
fragment-shader interlock (to force full rate), override with 2×2 for a "force coarse shading" debug option, and passthrough
otherwise. `DB_RENDER_OVERRIDE2.FORCE_VRS_RATE_FINE` [26] forces 1×1 for everything.

**Pixel shader view.** The ancillary input VGPR (`SPI_PS_INPUT_ENA.ANCILLARY_ENA`) carries the current coarse rate: X in bits [3:2],
Y in bits [5:4]. Interpolated values are evaluated at the coarse pixel's centre.

**VRS bugs:**

- Navi 21, Navi 22, Van Gogh (and Rembrandt in a compatibility mode of the user-mode driver): the fragment depth (`gl_FragCoord.z`)
  of a coarse pixel with X rate 2 is wrong. Workaround in the shader: when ancillary bits [3:2] = 1, use `z + ddx_fine(z) × 0.0625`.
- Navi 21, Navi 22, Van Gogh: a pixel shader that exports depth or stencil (or reads/writes the sample mask) must run at 1×1; the
  hardware does not apply VRS to the sample-coverage input there, so `EXPOSE_VRS_PIXELS_MASK` must stay 0 and such shaders must force
  1×1 (section 16). This is Mesa's chip list; AMD PAL (`waDisableVrsWithDsExports`) applies it to Navi 21 and Navi 22 only. Applying
  it to Van Gogh as well is the safe choice.
- All GFX10.3 chips (PAL `waVrsStencilUav`): shader (UAV) writes to a stencil surface whose HTILE carries VRS data corrupt that VRS
  data. APIs do not allow such writes; a driver's own internal copies into such a stencil surface must use the graphics path, not a
  compute shader.

## 12. Display

The display block is DCN 3.0 or 3.1, described in [DisplayCore.md](DisplayCore.md). Per chip:

| Chip | DCN | Display pipes (CRTCs, HPD, DIG) | Firmware |
|---|---|---|---|
| Navi 21, Navi 22 | 3.0.0 | 6 | `sienna_cichlid_dmcub.bin` / `navy_flounder_dmcub.bin` |
| Navi 23 | 3.0.2 | 5 | `dimgrey_cavefish_dmcub.bin` |
| Navi 24 | 3.0.3 | 2 | `beige_goby_dmcub.bin` |
| Van Gogh | 3.0.1 | 4 | `vangogh_dmcub.bin` |
| Rembrandt | 3.1.2 / 3.1.3 | 4 | `yellow_carp_dmcub.bin` |
| GC 10.3.6 | 3.1.5 | 4 | `dcn_3_1_5_dmcub.bin` |
| GC 10.3.7 | 3.1.6 | 4 | `dcn_3_1_6_dmcub.bin` |

All use the DMCUB micro-controller (DMUB service) for display power management and PSR. Scan-out of DCC-compressed surfaces is
supported ("displayable DCC"); see [DisplayCore.md](DisplayCore.md) for the surface constraints. The APUs scan out from system memory
through the GART (hence the 1 GiB GART on them).

## 13. Video and other engines

VCN 3.0 / 3.1 and JPEG 3.0 are described in [VideoCodecs.md](VideoCodecs.md). The capabilities reported to user mode
(maximum width × height, maximum level where given):

| VCN | Chips | Decode | Encode |
|---|---|---|---|
| 3.0.0 | Navi 21, Navi 22 | MPEG-2 1920×1088 (level 3), MPEG-4 1920×1088 (5), H.264 4096×4096 (5.2), VC-1 1920×1088 (4), HEVC 8192×4352 (level index 186), JPEG 16384×16384, VP9 8192×4352, AV1 8192×4352 | H.264 4096×4096, HEVC 8192×4352 |
| 3.0.0, instance 0 harvested | Navi 21, Navi 22 | as above without AV1 (the instance-1 list) | as above |
| 3.0.16 | Navi 23 | as 3.0.0 instance 0 | H.264 4096×4096, HEVC 8192×4352 |
| 3.0.2 | Van Gogh | as 3.0.0 instance 0 | H.264 4096×4096, HEVC 8192×4352 |
| 3.0.33 | Navi 24 | H.264 4096×4096 (5.2), HEVC 8192×4352 (186), VP9 8192×4352; no JPEG | none (empty list: no encoder) |
| 3.1.1, 3.1.2 | Rembrandt, Raphael, Mendocino | H.264 4096×4096 (5.2), HEVC 8192×4352 (186), VP9 8192×4352, JPEG 16384×16384, AV1 8192×4352 | H.264 4096×4096, HEVC 8192×4352 |

On Navi 21/22 the decode list depends on harvesting: only VCN instance 0 decodes AV1, so when instance 0 is harvested the list
without AV1 applies. A virtual function reports separate (SR-IOV) lists, not covered here. Van Gogh: on Steam Deck firmware
versions F7A0113 and F7A0114 the VCN "indirect SRAM" mode must be turned off, or the driver fails to probe.

Other blocks present but not described here: the image signal processor on Van Gogh (ISP, base `0x18000`) and the MP2 block of the
APUs (only their segment bases are known from the sources).

## 14. Interrupts

### 14.1 IH ring

The IH ring format (32-byte vectors with client id, source id, ring id, VMID, PASID, timestamp and four source-data dwords) and the
read/write-pointer protocol are those of GFX10 ([Navi1x.md](Navi1x.md) section 14.1). Only ring 0 is used in hardware on these chips
(rings 1 and 2 exist; the reference also keeps a software ring for deferred retry faults).

### 14.2 IH bring-up (OSSSYS 5.2)

As GFX10 ([Navi1x.md](Navi1x.md) section 14.2) with:

1. Ring address: with the PSP loading firmware (all GFX10.3 chips) the ring is addressed by its GPU address. With direct loading and a
   ring in system memory addressed by bus address, set `IH_CHICKEN.MC_SPACE_GPA_ENABLE` [4] at the GFX10.3 location (`0x048B4`) on
   OSSSYS 5.0.3, 5.2.0 and 5.2.1.
2. IH doorbell: `IH_DOORBELL_RPTR` (`0x0449C`) with `OFFSET` [25:0] = IH doorbell slot index (`0x178` × 2) and `ENABLE` [28] = 1; the
   NBIO IH doorbell range likewise.
3. Self-interrupt write-pointer update (OSSSYS >= 5.0.3, i.e. all of these): `IH_CNTL2.SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT` [4:0] = 8,
   `SELF_IV_FORCE_WPTR_UPDATE_ENABLE` [8] = 1. The timeout is 2^timeout × 1024 SOC clock cycles.
4. `RB_USED_INT_THRESHOLD` = 0 in `IH_RB_CNTL_RING1` and `IH_RB_CNTL_RING2` (`0x044B0`, `0x044E0`).
5. IH clock gating through `IH_CLK_CTRL` (`0x045EC`): clear the `*_SOFT_OVERRIDE` bits [31:26] to allow gating, set them to prevent it.

### 14.3 Servicing

As GFX10 ([Navi1x.md](Navi1x.md) section 14.3).

### 14.4 Sources

The graphics sources are those of GFX10 ([Navi1x.md](Navi1x.md) section 14.4: end of pipe 181, privileged register 184, privileged
instruction 185, bad opcode 183, generic interrupts 177 and 178, SQ messages 239, and so on) on client GRBM_CP (`0x14`). GFX10.3
specifics:

| Client id | Source | Meaning |
|---|---|---|
| `0x08` (SDMA0) | 224 (`0xE0`) | SDMA instance 0 trap (fence interrupt) |
| `0x09` (SDMA1) | 224 | SDMA instance 1 trap |
| `0x01` (the id named ACP elsewhere) | 224 | SDMA instance 2 trap (Navi 21) |
| `0x05` (the id named ISP elsewhere) | 224 | SDMA instance 3 trap (Navi 21) |
| SDMA clients | 217-247 | atomic done/timeout, IB preempt, ECC, page fault (221), page null (222), XNACK timeout (223), semaphore timeouts, VM hole, doorbell invalid, frozen, poll timeout, SRBM write protection (the full list in the shared IRQ table, [AmdgpuCore.md](AmdgpuCore.md)) |
| `0x12` (VMC) / `0x1B` (UTCL2) | 0 | MMHUB / GFXHUB page fault or retry fault (bit 7 of `src_data[1]` tells them apart, section 9.6) |
| `0x17` (DF) | 0 | ECC error (memory with UMC ECC, Navi 21) |

Note that SDMA instance 3 on Navi 21 uses client id `0x05`, not the `0x0A` (DCE) that older chips used for a fourth SDMA.

## 15. Power, clocks, thermal and reset

### 15.1 Reset

| MP1 version | Chips | Reset method |
|---|---|---|
| 11.0.7, 11.0.11, 11.0.12, 11.0.13 | Navi 21, 22, 23, 24 | Mode 1 (whole-chip reset through the SMU/PSP) |
| 11.5.0, 11.5.2, 13.0.1, 13.0.3, 13.0.5, 13.0.8 | the APUs | Mode 2 (graphics-side reset through the SMU; memory content and the display survive) |
| other | | BACO if supported, else mode 1 |

A module option that forces mode 1, mode 2, BACO or PCI reset overrides the table. A mode-2 reset loses the GFXHUB registers: save and
restore them around it (section 9.3). Before a reset, halt the GFXHUB (section 9.3).

Mode-2 reset sequence (APUs), in order:

1. Mark the engine as hung in the VBIOS scratch registers (the same flag the GFX10 reset uses).
2. Turn off PCI bus mastering for the device.
3. Save the device's PCI configuration space.
4. Ask the SMU for a mode-2 reset (message in [FirmwarePspSmu.md](FirmwarePspSmu.md)); a failure is reported but the sequence goes on.
5. Restore the PCI configuration space.
6. Wait for the chip to come back: read the NBIO memory-size register every 1 µs until it is not `0xFFFFFFFF`, for at most the
   driver's register timeout (100 000 tries by default).
7. Clear the hung flag in the scratch registers.

Then re-run the IP blocks' resume paths (hubs with the saved registers, rings, firmware) as after a mode-1 reset. Whether a discrete chip
was already initialised (for example by a previous kernel) is decided as on Navi1x ([Navi1x.md](Navi1x.md) section 15.1) through
`MP0_SMN_C2PMSG_81`.

### 15.2 GPU clock counter

The free-running 64-bit counter runs at 100 MHz (its upper half carries over roughly every 42 seconds). Read upper, lower, upper again;
if the two upper values differ, read lower again and use the second upper value. Location by chip (SMUIO):

| Chips | Upper / lower |
|---|---|
| Navi 21, 22, 23, 24 | SMUIO segment 1 offsets: MMIO `0x5AC08` / `0x5AC0C` (as GFX10) |
| Van Gogh, Rembrandt, GC 10.3.7 | SMUIO segment 1 offset `0x0025` / `0x0026`: MMIO `0x5A894` / `0x5A898` on Van Gogh and Rembrandt (segment-1 base `0x16A00`); on GC 10.3.7, whose bases have no header, dword index = SMUIO segment-1 base from discovery + offset (section 19) |
| GC 10.3.6 | SMUIO segment 1 offset `0x002D` / `0x002E`: dword index = (SMUIO segment-1 base from the discovery table) + offset. Every chip whose base header exists has SMUIO segment 1 at `0x16A00`, which would give MMIO `0x5A8B4` / `0x5A8B8`, but GC 10.3.6 has no base header, so take the base from discovery (section 19) |

The user-mode clock-counter query and the `RELEASE_MEM` timestamp use the same clock.

### 15.3 Clock- and power-gating features per chip

| Chip | Clock gating | Power gating |
|---|---|---|
| Navi 21, 22, 23 | GFX MGCG, CGCG, CGLS, 3D CGCG; MC MGCG, MC LS; VCN MGCG; JPEG MGCG; HDP MGCG, HDP LS; IH CG | VCN, VCN DPG, JPEG, ATHUB, MMHUB |
| Navi 24 | GFX MGCG, CGCG, CGLS, 3D CGCG; MC MGCG, MC LS; HDP MGCG, HDP LS; IH CG; VCN MGCG | VCN, VCN DPG, ATHUB, MMHUB |
| Van Gogh | GFX MGCG, MGLS, CP LS, RLC LS, CGCG, CGLS, 3D CGCG, 3D CGLS, FGCG; MC MGCG, MC LS; VCN MGCG; SDMA MGCG, SDMA LS; JPEG MGCG | GFX PG, VCN, VCN DPG, JPEG |
| Rembrandt, GC 10.3.7 | GFX MGCG, MGLS, CGCG, CGLS, 3D CGCG, 3D CGLS, RLC LS, CP LS, FGCG; MC MGCG, MC LS; SDMA MGCG, SDMA LS; HDP MGCG, HDP LS; ATHUB MGCG, ATHUB LS; IH CG; VCN MGCG; JPEG MGCG | GFX PG, VCN, VCN DPG, JPEG |
| GC 10.3.6 | as Rembrandt without SDMA MGCG | GFX PG, VCN, VCN DPG, JPEG |

On a virtual function the reference clears every clock- and power-gating flag on Navi 21 (GC 10.3.0); for the other chips it keeps
the table's flags (no VF of them is handled specially in `nv.c`). The discrete chips have no graphics power gating of their own: graphics
power-off (GFXOFF) is done by the SMU when requested.

### 15.4 Graphics clock and power gating sequences

Clock gating (MGCG, MGLS, CGCG, CGLS, 3D CGCG/CGLS, CP and RLC light sleep) uses the GFX10 sequences ([Navi1x.md](Navi1x.md) section
15.4) with the GFX10.3 register locations (`GCUTCL2_CGTT_CLK_CTRL`, `GCVM_L2_CGTT_CLK_CTRL` at their moved offsets). Differences:

- The GFX10.1 MGCG workaround does not apply.
- ATHUB 2.1 gating: `ATHUB_MISC_CNTL` (`0x03024`) `CG_ENABLE` [6] (set when the MC MGCG feature is enabled) and `CG_MEM_LS_ENABLE`
  [7] (set only when both MC LS and HDP LS are enabled); cleared to disable. Not on a virtual function.
- HDP gating: `HDP_CLK_CNTL` soft-override bits cleared to gate; `HDP_MEM_POWER_CTRL` light-sleep enables (as HDP 5.0 on Navi1x).
- **Fine-grain clock gating (FGCG, APUs):** to enable, clear `RLC_CGTT_MGCG_OVERRIDE.GFXIP_FGCG_OVERRIDE` and
  `RLC_CLK_CNTL.RLC_SRAM_CLK_GATER_OVERRIDE`; set them to disable. `RLC_CGTT_MGCG_OVERRIDE` is GC segment 1 index `0x4C48` (MMIO
  `0x3B120`), `GFXIP_FGCG_OVERRIDE` bit 8; `RLC_CLK_CNTL` is GC segment 1 index `0x5B31` (MMIO `0x3ECC4`),
  `RLC_SRAM_CLK_GATER_OVERRIDE` bit 8. Each register is read, changed and written back only if the value changed, and only when the
  FGCG feature flag is set for the chip.
- **Power gating:** on the discrete chips, "gate" means allowing GFXOFF through the SMU and "un-gate" disallowing it. On the APUs
  (GC 10.3.1, 10.3.3, 10.3.6, 10.3.7): to gate, in RLC safe mode set `RLC_PG_CNTL.GFX_POWER_GATING_ENABLE` and write
  `RLC_PG_DELAY_3` = `0x4E20` (the CGCG-active-before-CGPG hysteresis, 200 µs in reference-clock cycles; the APU RLC firmware takes 16
  bits), exit safe mode, then allow GFXOFF; to un-gate, first disallow GFXOFF, then clear `GFX_POWER_GATING_ENABLE` in safe mode.

### 15.5 NBIO, PCIe and ASPM

Discrete chips use NBIO 2.3: the ASPM programming, link speed and width controls and the bus-interface clock gating of
[Navi1x.md](Navi1x.md) section 15.5 apply, without the Navi 10-only link workarounds. The APUs use NBIO 7.2 (no external PCIe link of
their own); their NBIO sequences are in section 7.2.1 and include no ASPM, link-speed or link-width programming. While a profiling "stable power state" is requested, the reference also turns ASPM off (and disables
performance-monitor clock gating), restoring both afterwards.

### 15.6 SMU and thermal

The SMU message interface, power-play tables and fan control are in [FirmwarePspSmu.md](FirmwarePspSmu.md). MP1 11.0.7-11.0.13 (the
discrete chips, "SMU 11" with the Sienna Cichlid message map), 11.5 (Van Gogh) and 13.0.x (the other APUs). Thermal registers are in
the THM block (base `0x16600`).

### 15.7 Suspend and resume (S3 and S0ix)

On S3 (and on a full shutdown) every block is torn down and brought up again with the section 7 and 9 sequences, as on Navi1x. The
APUs can also enter S0ix (modern standby), where the graphics hub keeps its state, so the memory-controller paths skip it:

- Suspend: the GART disable leaves the GFXHUB alone and disables only the MMHUB.
- Resume: the UTCL2 harvest write, the GFXHUB GART enable, the GFXHUB fault-default write and the GFXHUB VMID 0 TLB flush are all
  skipped; the MMHUB is re-enabled, HDP is re-initialised and flushed, and the MMHUB TLB is flushed as usual.
- Fault-interrupt enable or disable requests change only the MMHUB fault masks while in S0ix (the GFXHUB masks stay as they were).
- When the data fabric (DF) is newer than 3.0.2, the MMHUB and ATHUB clock gating is left enabled across S0ix: the reference returns
  before touching either, because with gating turned off the MMHUB fails to disconnect from DF 3.0.3 and later.

The graphics core, SDMA and firmware in S0ix (Linux `amdgpu/amdgpu_device.c` suspend phases 1 and 2 and resume, `amdgpu_drv.c`,
`amdgpu_fence.c`, `amdgpu_gfx.c`, `pm/swsmu/amdgpu_smu.c`, `pm/swsmu/smu11/vangogh_ppt.c`). The graphics core and SDMA 5.x belong to
the GFX power domain, which the SMU powers down by GFXOFF in S0ix, so their state is kept by the hardware and not rebuilt:

1. Before suspend, the reference allows GFXOFF immediately (no delayed-work hysteresis) and cancels the GFXOFF idle work (GC 10 and
   later).
2. Suspend phase 1 (display first): clock and power gating are not changed for the GFX and SDMA blocks (they stay gated).
3. Suspend phase 2: the GFX, PSP and MES blocks are not suspended at all, and SDMA (version 5.0 and later) is not suspended either; every
   other block (IH, VCN, JPEG, display, SMU, GMC as in the list above) is suspended normally. Fences of rings in the GFX power domain
   are not force-completed (the work survives in the rings).
4. SMU (MP1) side. Van Gogh (MP1 11.5.0 and 11.5.2): the driver does not disable SMU features on S0ix entry, and on resume it skips the
   post-initialisation steps (power limits, the GFXOFF enable message and the rest of the late SMU setup). Rembrandt and Mendocino (MP1 13.0.1, 13.0.3
   and 13.0.8, all driven by the Yellow Carp SMU code) and Raphael (13.0.5): the driver does not send `PrepareMp1ForUnload` when it
   turns the SMU features off for S0ix entry (it does on every other suspend). The platform firmware, not the driver, drives the SoC into and
   out of S0ix.
5. The GFX D3-entry/D0-entry notification to the SMU is implemented only for Renoir in the reference, so nothing is sent on these
   chips.
6. Resume: the reverse, with the same blocks skipped; the hub-side steps of the list above apply, and the GFX rings resume from where
   they stopped.

## 16. Quirks and workarounds

| Chips | Problem | Workaround |
|---|---|---|
| Navi 22 with PCI revision `0xC1`, `0xC2`, `0xC3`, `0xC5`, `0xC7`, `0xCF`, `0xDF` and VCN1 version 3.0.1 | Wrong VCN harvest table | Treat VCN instance 1 as harvested |
| Navi 21 | Binner sends work to an SE whose SAs are all disabled | `PA_SC_ENHANCE_3.FORCE_PBB_WORKLOAD_MODE_TO_ZERO` (section 7.8) |
| Navi 21 | NGG to legacy pipeline transition | `VGT_FLUSH` event between them |
| All GFX10 and GFX10.3 | Primitive-restart update between draws with no context-register write in between is lost | Emit `EVENT_WRITE` `SQ_NON_EVENT` (a no-op event that adds a small delay) between such draws |
| Navi 21, 22, Van Gogh | VRS fragment depth wrong for 2-wide coarse pixels | Shader adjustment (section 11.11) |
| Navi 21, 22, Van Gogh (PAL: Navi 21, 22 only) | Depth/stencil export and sample-mask from multi-pixel fragments | Force 1×1, leave `EXPOSE_VRS_PIXELS_MASK` off |
| Navi 23, Van Gogh, Rembrandt | Image reads of DCC surfaces with write compression | `WRITE_COMPRESS_ENABLE` = 0 in read descriptors |
| Navi 23, 24, Rembrandt (PAL: always; Mesa: with harvested RBs), Van Gogh (Mesa only, with harvested RBs) | Thread-trace `FINISH_DONE` broken by harvesting | Replace that wait by a full idle wait when stopping the trace (section 11.9) |
| All GFX10.3 | `AUTO_FLUSH_MODE` of thread trace inverted | Set it to 1 (section 11.9) |
| GFX10.3 (and GFX11) | RB+ with R9G9B9E5 and a partial write mask | Widen RGB to RGBA, drop an alpha-only mask, else no down-conversion (section 11.4.1) |
| GC 10.3.7 | Reference tests the GFX10.1 RLC-busy bit | Test bit 26 (section 10.2) |
| Van Gogh (SDMA 5.2.1) | Doorbells lost while power gated | Write `SDMA0_GFX_RB_WPTR` directly as well; keep GFXOFF off while busy |
| Van Gogh | Disabling queues while power gated hangs | Un-gate power gating first at shutdown |
| Van Gogh (Steam Deck BIOS F7A0113, F7A0114) | VCN indirect SRAM mode fails | Turn indirect SRAM off |
| SDMA 5.2.1 firmware < 70, 5.2.3 < 47, 5.2.7 < 9 | SDMA clock gating unsafe | Leave SDMA MGCG (and on 5.2.1 LS) off |
| All GFX10.3 dGPU and APU except Raphael/Mendocino: MEC < 100; Raphael/Mendocino: MEC < 18 | Indirect task/mesh dispatch with count 0 hangs | Avoid zero-count indirect task/mesh dispatches |
| Raphael, Mendocino (4 CUs) | Displayable DCC with retiling costs power | Do not use it |
| Non-power-of-two TCC count | RB and texture paths not coherent in L2 | Invalidate or write back the whole L2 at the transitions of section 11.8 |
| NBIO 3.3.0 in pass-through | Stale doorbell interrupt after BACO exit | Clear `BIF_DOORBELL_INT_CNTL` status (section 7.2) |
| All GFX10 / GFX10.3 (AMD PAL `waNeverStopSqCounters`) | Stop-counting with SQ counters selected can leave them stuck off until reboot | Never write stop-counting while SQ counters are in use (section 11.9) |
| All GFX10.3 (PAL `waVrsStencilUav`) | Shader writes to a stencil surface corrupt VRS rates stored in its HTILE | Copy into such surfaces with the graphics path (section 11.11) |
| All GFX10.3 (PAL `waDisableInstancePacking`) | With a query active, instanced (more than one instance) or indirect draws of adjacency primitive types give wrong GE pipeline statistics when instance packing is on | Disable instance packing for those draws |
| All GFX10.3 (PAL `waLegacyGsCutModeFlush`) | Switching between legacy-GS pipelines with different `VGT_GS_MODE.CUT_MODE` | `VGT_FLUSH` event before the new pipeline |
| All GFX10 / GFX10.3, CP microcode < 28 (PAL `waCmaskImageSyncs`) | A ranged GCR cache sync over an image with CMASK can page-fault (old microcode converts the `ACQUIRE_MEM` size wrongly) | Pad the image allocation up to a whole multiple of the page-table fragment size, so the synced range stays mapped |

## 17. Kernel-to-user interface

The interface is the amdgpu one ([AmdgpuCore.md](AmdgpuCore.md)). Values specific to these chips:

- Family: 143 (NV) for Navi 21-24, 144 (VGH), 146 (YC), 149 (GC 10.3.6), 151 (GC 10.3.7). External revision as in section 1.2.
- Graphics IP version 10.3; the user-mode level is GFX10.3 (GFX103).
- Device information that user mode needs from the kernel: `GB_ADDR_CONFIG` (including `NUM_PKRS`), the enabled RB mask, the CU
  bitmap per SE/SA (which reveals harvested SAs), the number of TCCs and the TCC disable mask, the MALL size (`mall_size`: 128, 96, 32
  or 16 MiB; 0 on APUs), the number of shader-visible VGPRs, the ME/PFP/MEC firmware versions (for predication, cleaner shader and
  task/mesh workarounds), and the video capability lists of section 13.
- Rings: two graphics rings (pipe 0 and 1), up to 8 compute rings, one SDMA ring per instance, VCN and JPEG rings.
- VMIDs 1-7 for graphics processes, 8-15 for compute (KFD) processes.

## 18. Implementation checklist

1. Recognise the chip from the discovery table (GC 10.3.x) and set the segment bases (section 4.2), SDMA instance count and family.
2. Common init: ASPM, NBIO registers, HDP flush remap, doorbell aperture (section 7.2; NBIO 7.x on the APUs, section 7.2.1).
3. GMC: UTCL2 harvest on Van Gogh/Rembrandt, GFXHUB 2.1 and MMHUB 2.1/2.3 with the GFX10.3 offsets, GART (512 MiB or 1 GiB), fault
   defaults, VMID 0 flush (section 9).
4. IH ring with doorbell and self-interrupt update (section 14.2).
5. PSP: load SOS/TA (discrete) or TOC/TA (APUs), then every firmware image; SMU firmware on the discrete chips (section 8).
6. Graphics core: golden table, CAM, constants with SA/RB/WGP/TCC masks, RLC, two graphics rings plus compute rings and KIQ, Navi 21
   binner workaround, power brake, cleaner shader if the firmware supports it (section 7).
7. SDMA 5.2: per-instance soft reset, ring setup with `LLC_NOALLOC` in `SDMA0_UTCL1_PAGE`, Van Gogh write-pointer workaround (section
   10.3).
8. Ring and IB tests on every ring.
9. Clock and power gating per the feature table (section 15.3), with APU power-gating hysteresis.
10. Display (DCN 3.x) and video (VCN 3.x) per their documents.
11. User mode: expose the device information of section 17; implement the GFX10.3 preamble, RB+ (section 11.4.1), descriptors with
    `LLC_NOALLOC`/`BIG_PAGE`, the non-power-of-two TCC barrier rules (section 11.8), ray intersection (section 11.10) and VRS (section
    11.11) with the workarounds of section 16.
12. Reset: mode 1 on the discrete chips, mode 2 with hub save/restore on the APUs (section 15.1).
13. ECC on Navi 21 boards that have it (section 9.7); S0ix on the APUs (section 15.7).

## 19. Open gaps

Searched for every entry: the Linux tree (current and v5.15) and its `Documentation/gpu/amdgpu` hardware list, Mesa, libdrm, AMD's
PAL user-mode driver, the LLVM AMDGPU tests, the RDNA 2 ISA reference guide, and the per-chip register headers. Each entry says why a
driver can be written without it, or what run on hardware settles it.

**Not needed by a driver** (the driver reads the value from the chip, or never uses the feature):

- **Minor IP versions.** Which of Navi 22 and Navi 23 reports MMHUB 2.1.0 and which 2.1.1; NBIO 7.5.0 versus 7.5.1, SMUIO, HDP and
  OSSSYS minor versions of the later APUs; which chips report HDP 5.2.1. A driver reads them from the discovery table and selects the
  sequence by version (section 1.3), so it never needs the per-chip answer. To record them anyway: dump the discovery table
  (`ip_discovery` in sysfs on Linux) on each chip.
- **PCI ID `0x1435`** ("AMD Custom GPU 0932" in libdrm only). A driver binds by the discovery table's GC version, never by this ID.
- **SPM sample-delay tables.** GFX10.1 has per-chip tables in Linux; for GFX10.3 neither Linux, Mesa nor PAL programs any, so the
  reset values are what every reference driver uses. Only a profiler's cross-block sample alignment could depend on them.
- **Ray tracing details:** watertightness and exact precision of the ray/triangle test, the exact effect of the box-growing amount,
  the hardware result for instance (6) and AABB (7) node types, and whether a box with a `NaN` bound is skipped. A driver cannot
  change the first; the reference drivers leave growing at 0, never pass types 6 and 7, and mark unused children with `0xFFFFFFFF`
  (section 11.10), which makes the rest irrelevant.
- **VRS:** how the two rates are packed into HTILE bits 11:10 by the 2-bit encoding (section 11.11; PAL writes them with a
  precompiled shader), and what `PA_CL_VRS_CNTL.CMASK_RATE_HINT_FORCE_ZERO` does beyond PAL's description. Use the 4-bit encoding
  and leave the bit 0, as both reference drivers do.
- **Cleaner shader semantics** beyond its machine code (section 7.10): the driver only places and runs the binary.

**Covered by other documents** (checked): SMU 11/13 message maps, power-play tables, fan and thermal control
([FirmwarePspSmu.md](FirmwarePspSmu.md) and its `SmuMessages`, `SwsmuMaps`, `TablesSmu9to12`, `TablesSmu13` companions); DCN 3.0/3.1
register programming ([DisplayCore.md](DisplayCore.md), `RegistersDcn30`, `RegistersDcn31`, `Sequences`); VCN 3.x programming
([VideoCodecs.md](VideoCodecs.md)); KFD compute queues and CWSR, SR-IOV and the RLC-guarded register path
([AmdgpuCore.md](AmdgpuCore.md), [AmdgpuCore.Kfd.md](AmdgpuCore.Kfd.md)).

### Needs a hardware test

- **Segment bases of GC 10.3.6 and GC 10.3.7.** Documented behaviour: no base header exists; the driver takes every base from the
  discovery table (section 4.2), which also fixes the GC 10.3.6 and GC 10.3.7 `GOLDEN_TSC` MMIO address (section 15.2). To record
  them: read the table on a Raphael (`0x164E`) and a Mendocino (`0x1506`) system.
- **Mendocino VCN version (3.1.1 or 3.1.2).** The kernel's hardware list says 3.1.1; the driver handles both with the same code and
  picks the firmware file by the reported version (section 1.3). Read the discovery table on a Mendocino.
- **GC 10.3.7 RLC-busy bit.** Reference behaviour: soft reset tests bit 24 of `GRBM_STATUS2` (the GFX10.1 position); in the GC 10.3
  layout that is `SDMA2_RQ_PENDING`, so the reference never resets the RLC there. Documented GC 10.3 layout: `RLC_BUSY` is bit 26.
  Test on a Mendocino: keep the RLC busy (for example during its firmware load) and read `GRBM_STATUS2` (MMIO `0x08008`): bit 26 set
  confirms the GC 10.3 layout (use bit 26, as section 10.2 says); bit 24 set would mean the chip really uses the GFX10.1 position.
- **Van Gogh `GCUTCL2_HARVEST_BYPASS_GROUPS` location.** Reference behaviour: writes MMIO `0x0A560` (the GC 10.3.3 position) on Van
  Gogh too. Test: write a non-zero pattern to `0x0A560` and to `0x0A568` on a Van Gogh with the GFXHUB idle and read both back; the
  one that holds the value (and the other reading 0 or unrelated data) is the decoded location.
- **CAM on the APUs.** Reference behaviour: the CAM probe and the pair writes are skipped on GC 10.3.1, 10.3.3, 10.3.6 and 10.3.7
  because firmware programs the CAM. Test: run the probe of section 6.1 (it restores the original value) on an APU; reading
  `0xDEADBEEF` back confirms that firmware programmed it and the reference's assumption holds.
- **Reading the RB mask of a fused-off SA** on GC 10.3.1, 10.3.2, 10.3.4, 10.3.5 and 10.3.7. Reference behaviour: those chips do not
  skip disabled SAs when building the RB map (section 7.5 step 4). Test on such a chip with a harvested SA (the SA mask of step 3
  shows one): select the disabled SE/SA with `GRBM_GFX_INDEX` and read `CC_RB_BACKEND_DISABLE` and `GC_USER_RB_BACKEND_DISABLE`:
  all backends reported disabled means the reference result is correct; anything else means disabled SAs must be skipped there as on
  GC 10.3.0, 10.3.3 and 10.3.6.
- **Power-brake disable.** Reference behaviour: enable only (section 7.9). Test: clear `PWRBRK_STALL_EN` in both indirect registers on
  Navi 21, run a heavy shader load and compare the power-brake stall counters (or board power) with the enabled state; a change shows
  the inverse sequence works.
