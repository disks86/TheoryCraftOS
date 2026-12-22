# AMD video engines: UVD, VCE, VCN and JPEG

Hardware reference for the fixed-function video engines of AMD Radeon GPUs and APUs from Southern Islands (2012) to the VCN 5.x
generation: the Unified Video Decoder (UVD 3.1 to 7.2), the Video Coding Engine (VCE 1.0 to 4.1), the UVD encoder of Polaris and
Vega (UVD-ENC, HEVC only), the Video Core Next engine that replaced both from Raven on (VCN 1.0 to 5.3), and the JPEG decoder that
lives beside VCN (JPEG 1.0 to 5.3). It covers what a kernel driver needs (firmware load, memory windows, power-up, rings, fences,
interrupts, power gating) and what a user-mode driver needs (the message, feedback and IB formats the firmware understands for
decode and encode).

The GPU around these engines (IP discovery, the memory hub, the interrupt handler, the PSP and SMU firmware, the ring helpers) is
described in the shared documents, which this one links instead of repeating:

| Document | What it gives this one |
|---|---|
| [AmdgpuCore.md](AmdgpuCore.md) | IP discovery, register bases per IP instance, doorbells, the IH ring, the GPU scheduler, VMID/VM flushes |
| [FirmwarePspSmu.md](FirmwarePspSmu.md) | PSP front-door firmware load (ucode ids VCN/VCN1, VCN0_RAM/VCN1_RAM), SMU messages that power the engines |
| [AtomBios.md](AtomBios.md) | VBIOS clock tables for UVD/VCE clocks on pre-SOC15 parts |
| [SouthernSeaIslands.md](SouthernSeaIslands.md) | SI/CIK system context for UVD 3.1, UVD 4.2, VCE 1.0, VCE 2.0 |
| [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) | VI/Polaris context for UVD 5.0/6.x and VCE 3.x |
| [Vega.md](Vega.md) | SOC15 context for UVD 7.x, VCE 4.x, VCN 1.0 (Raven), VCN 2.5/2.6 (Arcturus, Aldebaran) |
| [Navi1x.md](Navi1x.md), [Navi2x.md](Navi2x.md), [Navi3x.md](Navi3x.md), [Navi4x.md](Navi4x.md) | GPUs carrying VCN 2.x, 3.x, 4.x, 5.x |
| [RadeonKmsCore.md](RadeonKmsCore.md) | The older `radeon` kernel driver, which also drives UVD 1.0 to 4.2 and VCE 1.0/2.0 |
| [GcnShaderIsa.md](GcnShaderIsa.md) | Not used by these engines; listed because some format conversions are done by shaders instead |

Long tables are in generated companion files:

| File | Contents |
|---|---|
| [VideoCodecs.Registers.md](VideoCodecs.Registers.md) | Every UVD/VCE/VCN/JPEG register the kernel drivers touch, per register header, with all bit fields; driver-local constants (VCPU-internal offsets) |
| [VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md) | UVD and VCN decode constants, the decode message structures byte by byte (UVD `ruvd_msg`, VCN `rvcn_dec_message_*` for every codec), feedback, unified-queue packets |
| [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md) | VCE, UVD-ENC and VCN encoder command ids, firmware-written structures, the dword layout of every encoder IB packet and the packet order per task |
| [VideoCodecs.SharedMemory.md](VideoCodecs.SharedMemory.md) | Kernel ring command codes, the VCPU shared-memory ("fw_shared") structures of every VCN generation, firmware log layout, JPEG limits |
| [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) | Full MMSCH (SR-IOV) tables of every version, UVD 7 delays, VCN 4.0.3/4.0.5/5.x and JPEG 2.5-5.3 start/stop/power sequences, `UVD_IPX_DLDO` island power, VCN 4.0.3/5.0.1 ring reset, the JPEG 1.0 patch ring, `radeon` UVD 1.0/2.2 |
| [VideoCodecs.Vcn26Registers.md](VideoCodecs.Vcn26Registers.md) | Generated comparison of the VCN 2.5 and VCN 2.6 register headers: shared registers, field differences, registers only in one of them |
| [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) | The `radeon` kernel driver's VCE 1.0/2.0 path (Aruba included), its UVD command-stream checker, kernel messages and UVD/VCE PLL programming for R600 to CIK, and Mesa r600's UVD decode and VCE encode |
| [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md) | The VPE video processing engine: versions, registers, firmware, PSP and direct load, ring and commands, descriptor formats, DPM, power, user interface |

Sections follow the hardware template of [../README.md](../README.md); section 12 (Display) does not apply and is left out.
Throughout, "dword" is 32 bits, little-endian. Register offsets are dword offsets unless a byte address is stated.

## 1. Scope and identification

### 1.1 Engines and where they appear

The engine version is a property of the GPU, not a PCI function: the video engines have no PCI ID of their own and sit in the GPU's
MMIO space. On SI, CIK and VI parts the kernel driver selects the engine version from the chip; from Vega (SOC15) on it reads the
UVD/VCN, VCE and JPEG versions from the IP discovery table (see [AmdgpuCore.md](AmdgpuCore.md)). In the discovery table VCN is listed
under the UVD hardware IP (`UVD_HWIP`), and JPEG under `JPEG_HWIP` (on old tables JPEG shares the VCN version).

| Engine version | Chips | Family | Notes |
|---|---|---|---|
| UVD 3.1 + VCE 1.0 | Tahiti, Pitcairn, Verde; Oland has UVD 3.1 only (no VCE); Hainan has neither | SI | UVD firmware is validated by a key (section 8.2); 40-bit addresses, 256 MB windows |
| UVD (Northern Islands) + VCE 1.0 | Aruba (Trinity and Richland APUs) | NI | `radeon` only (`amdgpu` does not drive Aruba): UVD brought up like UVD 2.2, VCE 1.0 with signature chip id 0x01000017; see [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) |
| UVD 4.2 + VCE 2.0 | Bonaire, Hawaii, Kaveri, Kabini, Mullins | CIK | VCE 2.0 has two pipes |
| UVD 5.0 + VCE 3.0 | Tonga | VI | first UVD with 64-bit addressing |
| UVD 6.0 + VCE 3.0 | Fiji | VI | |
| UVD 6.0 + VCE 3.1 | Carrizo | VI | |
| UVD 6.2 + VCE 3.4 | Stoney | VI | |
| UVD 6.3 + VCE 3.4 | Polaris 10/11/12, VegaM | VI | UVD-ENC (HEVC encode, 2 rings) with firmware >= 1.130.16 |
| UVD 7.0 + VCE 4.0 | Vega 10, Vega 12 | SOC15 | registers through IP bases; PSP firmware load; UVD-ENC |
| UVD 7.2 (2 instances) + VCE 4.1 | Vega 20 | SOC15 | two UVD instances, each with a decode ring and 2 encode rings |
| VCN 1.0 / 1.0.1, JPEG 1.0 | Raven, Picasso, Raven2 | SOC15 | decode ring, 2 encode rings, JPEG ring inside VCN |
| VCN 2.0.0 / 2.0.2, JPEG 2.0 | Navi 10, Navi 12, Navi 14 | NV | DPG (dynamic power gating) |
| VCN 2.2.0, JPEG 2.0 | Renoir, Green Sardine (Lucienne/Cezanne) | SOC15 | VCN 2.0 programming |
| VCN 2.0.3 | Cyan Skillfish | NV | discovery lists it; no video blocks are added (no VCN on this part) |
| VCN 2.5.0, JPEG 2.5 | Arcturus (MI100) | SOC15 | 2 instances, can be harvested |
| VCN 2.6.0, JPEG 2.6 | Aldebaran (MI200) | SOC15 | 2 instances, RAS poison interrupts |
| VCN 3.0.0, 3.0.2, 3.0.16, 3.0.33, 3.1.1, 3.1.2, JPEG 3.0 | Sienna Cichlid, Navy Flounder, Dimgrey Cavefish, Beige Goby, Van Gogh, Yellow Carp (Rembrandt), Mendocino (3.1.2) | NV | 3.0.33 has no JPEG block and no encode rings |
| VCN 4.0.0, 4.0.2, 4.0.4, JPEG 4.0 | 4.0.0: Navi 31, Navi 32 (RX 7900, RX 7800); 4.0.2: Phoenix, Hawk Point (Ryzen 7x40, 8x40); 4.0.4: Navi 33 (RX 7600M/7700S) | SOC21 | unified queue (one ring for decode and encode) |
| VCN 4.0.3, JPEG 4.0.3 | Aqua Vanjaram (MI300) | SOC15 (GC 9.4.3) | many instances across AIDs, 8 JPEG rings per instance, RRMT |
| VCN 4.0.5 / 4.0.6, JPEG 4.0.5 | 4.0.5: Strix Point, Krackan Point, Gorgon Point (Ryzen AI 300/330/350, Ryzen AI 400-series); 4.0.6: Strix Halo (Ryzen AI Max 300) | SOC21 | APU variant of 4.0 |
| VCN 5.0.0, JPEG 5.0.0 | GFX12 GPUs (Navi 4x, see [Navi4x.md](Navi4x.md)) | SOC24 | like 4.0 with a larger fw_shared |
| VCN 5.0.1, JPEG 5.0.1 | MI350 | SOC15 (GC 9.5.0) | like 4.0.3, 10 JPEG rings per instance |
| VCN 5.0.2, JPEG 5.0.2 | a GC 9.x part (no product name in the sources) | SOC15 | like 5.0.1 |
| VCN 5.3.0, JPEG 5.3.0 | APU (no product name in the sources) | SOC21 | VCN 5.0.0 programming, JPEG 5.3 |

The VCN 4.0.x and 4.0.5/4.0.6 product names come from the kernel's ASIC tables (`Documentation/gpu/amdgpu/dgpu-asic-info-table.csv`
and `apu-asic-info-table.csv`), which list the VCN and GC version per product (the APU table also gives the code names). The
discrete RX 7000 rows have no code name; Navi 31, Navi 32 and Navi 33 are assigned from their GC versions 11.0.0, 11.0.3 and 11.0.2
(see [Navi3x.md](Navi3x.md)); the same tables give VCN 5.0.0 for the RX 9070 and RX 9060
XT. No source names a product for VCN 5.0.2 or 5.3.0: the driver and the firmware tree (`vcn_5_3_0.bin`, `vcn_5_3_0_l.bin`,
`vcn_5_3_0_p.bin`) know them only by IP version (Open gaps).

The VPE (video processing engine) of the same APUs is a separate block with its own discovery entry (versions 6.1.x, 2.0, 2.2,
3.0); it is covered in [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md).

### 1.2 Identification registers

The engines have no reliable version register a driver can read. Use the IP discovery version (SOC15 and later) or the chip family
(earlier). Three registers describe what is present:

- `CC_UVD_HARVESTING` (VCN 2.5 and later, one per instance, segment 0): bit 1 `UVD_DISABLE` set means this VCN instance is fused off.
  The JPEG instance of a harvested VCN is also absent.
- VCE 3.x pipe harvesting: on APUs read the SMC-indexed register at 0xC0014074 (`VCE_HARVEST_FUSE_MACRO`), bits 28:27; on dGPUs
  `CC_HARVEST_FUSES.VCE_DISABLE` (SMC index space). Value 1 = VCE0 off, 2 = VCE1 off, 3 = both off. Fiji and Stoney always run with
  pipe 1 off; Polaris 10/11/12 and VegaM run with pipe 1 off when the fuse reads 0.
- The firmware's own version word (section 8.3) tells which features the firmware has.

The IP discovery table can also carry a harvest list and a per-instance "VCN codec disable" mask (`VCN_CODEC_DISABLE_MASK_AV1` bit 0,
`VP9` bit 1, `HEVC` bit 2, `H264` bit 3; taken from the `fuse_data` of the discovery `VCN_INFO` table; see
[VideoCodecs.SharedMemory.md](VideoCodecs.SharedMemory.md)), which removes codecs from what the driver reports for that instance.
Bits 7:6 of the VCN IP entry's revision byte in the discovery table disable queues (`VCN_BLOCK_*_DISABLE_MASK`): 0x80 = encode
disabled, 0x40 = decode disabled, 0xC0 = unified queue disabled.

### 1.3 Codec capabilities

The kernel reports per-chip maximum sizes through `AMDGPU_INFO_VIDEO_CAPS` (section 17). The values are a table in the kernel, not read
from hardware. Representative rows (width x height, then the maximum level the table states; 0 means "no level limit given"):

| Kernel table (chips) | Decode | Encode |
|---|---|---|
| SI, CIK (UVD 3.1, 4.2; VCE 1.0, 2.0) | MPEG2 2048x1152 L3, MPEG4 2048x1152 L5, AVC 2048x1152 L41, VC1 2048x1152 L4 | AVC 2048x1152 |
| Topaz (no UVD/VCE) | none | none |
| Tonga | MPEG2 1920x1088 L3, MPEG4 1920x1088 L5, AVC 4096x4096 L52, VC1 1920x1088 L4 | AVC 4096x2304 |
| Fiji, Carrizo, Stoney | as Tonga plus HEVC 4096x4096 L186, JPEG 4096x4096 | AVC 4096x2304 |
| Polaris 10/11/12, VegaM | as Fiji | AVC 4096x4096, HEVC 4096x4096 (HEVC through UVD-ENC) |
| Vega 10/12/20 (UVD 7 + VCE 4) | MPEG2, MPEG4, VC1 as Tonga; AVC 4096x4096 L52, HEVC 4096x4096 L186 | AVC 4096x4096, HEVC 4096x4096 |
| VCN 1.0 / 1.0.1 (Raven) | as Vega plus JPEG 8192x8192, VP9 4096x4096 | as Vega |
| VCN 2.2, 2.5, 2.6 (Renoir, Arcturus, Aldebaran) | as Vega with HEVC 8192x4352 L186, JPEG 16384x16384, VP9 8192x4352 | as Vega |
| VCN 2.0.0 / 2.0.2 (Navi 1x) | MPEG2 1920x1088 L3, MPEG4 1920x1088 L5, AVC 4096x4096 L52, VC1 1920x1088 L4, HEVC 8192x4352 L186, JPEG 8192x8192, VP9 8192x4352 | AVC 4096x4096, HEVC 4096x4096 |
| VCN 3.0.0 instance 0 (`sc` tables) | MPEG2 1920x1088 L3, MPEG4 1920x1088 L5, AVC 4096x4096 L52, VC1 1920x1088 L4, HEVC 8192x4352 L186, JPEG 16384x16384, VP9 8192x4352, AV1 8192x4352 | AVC 4096x4096, HEVC 8192x4352 |
| VCN 3.0.0 instance 1 | as instance 0 without AV1 | as instance 0 |
| VCN 3.0.2, 3.0.16 | instance 0 table | `sc` encode |
| VCN 3.1.1, 3.1.2 (`yc` tables) | AVC 4096x4096 L52, HEVC 8192x4352 L186, VP9 8192x4352, JPEG 16384x16384, AV1 8192x4352 | `sc` encode |
| VCN 3.0.33 (`bg` tables) | AVC 4096x4096 L52, HEVC 8192x4352 L186, VP9 8192x4352 | none (empty table) |
| VCN 4.0.0 / 4.0.2 / 4.0.4 instance 0 | AVC 4096x4096 L52, HEVC 8192x4352 L186, JPEG 16384x16384, VP9 8192x4352, AV1 8192x4352 | AVC 4096x4096, HEVC 8192x4352, AV1 8192x4352 |
| VCN 4.0.x instance 1 | as instance 0 without AV1 | AVC, HEVC (no AV1) |
| VCN 4.0.3 | AVC 4096x4096 L52, HEVC 8192x4352 L186, JPEG 16384x16384, VP9 8192x4352, AV1 8192x4352 | none (empty table) |
| VCN 5.0.0, 5.3.0 | AVC 4096x4096 L52, HEVC 8192x4352 L186, JPEG 16384x16384, VP9 8192x4352, AV1 8192x4352 | AVC 4096x4096, HEVC 8192x4352, AV1 8192x4352 |
| VCN 5.0.1 | same decode list | none (empty table) |

The kernel also has SR-IOV variants of the VCN 3.0 and 4.0 tables (not compared here). MPEG2, MPEG4 part 2 and VC1 decode were
are absent from the VCN 3.0.33 and 3.1.x tables and from VCN 4.0 on. The asymmetry between instances (AV1 only on instance 0 of
VCN 3.0 and VCN 4.0.0) is enforced by the kernel (section 10.9).

## 2. Sources

Written from Mesa 27.0.0-devel at commit 3a97c266 and Linux 7.4-rc7 at commit 21eda3ea. Paths are relative to each tree.

Linux, amdgpu kernel driver (`drivers/gpu/drm/amd/amdgpu/`):

- Common code: `amdgpu_uvd.c`, `amdgpu_uvd.h`, `amdgpu_vce.c`, `amdgpu_vce.h`, `amdgpu_vcn.c`, `amdgpu_vcn.h`, `amdgpu_jpeg.c`,
  `amdgpu_jpeg.h`, `amdgpu_ucode.h` (firmware header), `amdgpu_discovery.c` (IP version to block mapping).
- UVD: `uvd_v3_1.c`, `uvd_v4_2.c`, `uvd_v5_0.c`, `uvd_v6_0.c`, `uvd_v7_0.c` (and their `.h`).
- VCE: `vce_v1_0.c`, `vce_v2_0.c`, `vce_v3_0.c`, `vce_v4_0.c` (and their `.h`).
- VCN: `vcn_v1_0.c`, `vcn_v2_0.c`, `vcn_v2_5.c`, `vcn_v3_0.c`, `vcn_v4_0.c`, `vcn_v4_0_3.c`, `vcn_v4_0_5.c`, `vcn_v5_0_0.c`,
  `vcn_v5_0_1.c`, `vcn_v5_0_2.c`, `vcn_sw_ring.c`, `vcn_sw_ring.h` (and their `.h`).
- JPEG: `jpeg_v1_0.c`, `jpeg_v2_0.c`, `jpeg_v2_5.c`, `jpeg_v3_0.c`, `jpeg_v4_0.c`, `jpeg_v4_0_3.c`, `jpeg_v4_0_5.c`, `jpeg_v5_0_0.c`,
  `jpeg_v5_0_1.c`, `jpeg_v5_0_2.c`, `jpeg_v5_3_0.c` (and their `.h`).
- Ring command codes: `sid.h`, `cikd.h`, `vid.h`, `soc15d.h`. Codec capability tables: `si.c`, `cik.c`, `vi.c`, `soc15.c`, `nv.c`,
  `soc21.c`, `soc24.c`.
- Registers: `drivers/gpu/drm/amd/include/asic_reg/uvd/` (`uvd_3_1`, `uvd_4_0`, `uvd_4_2`, `uvd_5_0`, `uvd_6_0`, `uvd_7_0`),
  `asic_reg/vce/` (`vce_1_0`, `vce_2_0`, `vce_3_0`, `vce_4_0`), `asic_reg/vcn/` (`vcn_1_0`, `vcn_2_0_0`, `vcn_2_5`, `vcn_2_6_0`,
  `vcn_3_0_0`, `vcn_4_0_0`, `vcn_4_0_3`, `vcn_4_0_5`, `vcn_5_0_0`, `vcn_5_3_0`), offsets and shift/mask headers.
- Interrupt source ids: `drivers/gpu/drm/amd/include/ivsrcid/vcn/`, `ivsrcid/uvd/`, `ivsrcid/vce/`.
- User interface: `include/uapi/drm/amdgpu_drm.h`.

Linux, radeon kernel driver (`drivers/gpu/drm/radeon/`): `radeon_uvd.c`, `uvd_v1_0.c`, `uvd_v2_2.c`, `uvd_v3_1.c`, `uvd_v4_2.c`,
`radeon_vce.c`, `vce_v1_0.c`, `vce_v2_0.c`, `vce.h`, `radeon_asic.c`, `radeon.h`, `r600.c`, `rv770.c`, `evergreen.c`, `ni.c`,
`si.c`, `cik.c`, `kv_dpm.c`, `ppsmc.h`, `r600d.h`, `rv770d.h`, `evergreend.h`, `nid.h`, `sid.h`, `cikd.h`. These drive the same UVD
3.1/4.2 and VCE 1.0/2.0 hardware, VCE 1.0 on Aruba, and UVD 1.0/2.2 on R600 to Northern Islands. The UVD bring-up of `uvd_v1_0.c`
and `uvd_v2_2.c` is in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 8; the VCE path, the UVD command-stream checker
and the PLLs are in [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md).

Linux, VPE: `amdgpu_vpe.c`, `amdgpu_vpe.h`, `vpe_v6_1.c`, `vpe_v2_0.c`, `vpe_v3_0.c`, `vpe_6_1_fw_if.h`, `asic_reg/vpe/`,
`ivsrcid/vpe/irqsrcs_vpe_6_1.h`, `nbio_v7_11.c`, the SMU 14/15 message headers; Mesa `src/amd/vpelib/` and
`src/gallium/drivers/radeonsi/mm/si_vpe.c`. Full list in [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md) section 2.

linux-firmware (`radeon/TAHITI_vce.bin`, `radeon/BONAIRE_vce.bin`, `amdgpu/vpe_*.bin`): container headers and signature tables read
by a parsing script; no image was loaded or run.

Linux, other: `Documentation/gpu/amdgpu/dgpu-asic-info-table.csv` and `apu-asic-info-table.csv` (VCN version per product);
`drivers/gpu/drm/amd/include/ivsrcid/ivsrcid_vislands30.h` (VI interrupt source ids); `drivers/gpu/drm/amd/pm/swsmu/` (the
`ResetVCN` SMU message ids and capability checks); `drivers/gpu/drm/amd/amdgpu/mmsch_v1_0.h` to `mmsch_v5_0.h` (MMSCH headers).

igt-gpu-tools (`lib/amdgpu/amd_vcn_shared.c`, `lib/amdgpu/amd_jpeg_shared.h`, `tests/amdgpu/amd_vce_enc.c`,
`tests/amdgpu/amd_uvd_enc.c`): the only source that builds the unified-queue signature packet and computes its checksum (10.7),
and the VCE/UVD-ENC test surface alignments (9.3).

Mesa (`src/amd/common/`): `ac_uvd_dec.h`, `ac_uvd_dec.c`, `ac_vcn_dec.h`, `ac_vcn_dec.c`, `ac_vcn.h`, `ac_vcn.c`, `ac_vcn_enc.h`,
`ac_vcn_enc.c`, `ac_vcn_av1_default.h`, `ac_vcn_vp9_default.h`, `ac_vcn_enc_av1_default_cdf.h`, `ac_video.c`, `ac_video.h`,
`ac_video_dec.c`, `ac_video_dec.h`, `ac_cmdbuf_video.c`, `ac_cmdbuf_video.h`.

Mesa radeonsi (`src/gallium/drivers/radeonsi/mm/`): `radeon_vce.c`, `radeon_vce.h`, `radeon_uvd_enc.c`, `radeon_uvd_enc.h`,
`radeon_vcn_enc.c`, `radeon_vcn_enc.h`, `radeon_vcn_enc_1_2.c`, `radeon_vcn_enc_2_0.c`, `radeon_vcn_enc_3_0.c`, `radeon_vcn_enc_4_0.c`,
`radeon_vcn_enc_5_0.c`, `radeon_vcn.c`, `radeon_vcn.h`, `radeon_bitstream.c`, `radeon_bitstream.h`, `si_video.c`, `si_video_dec.c`.

Mesa IB dumper: `src/amd/common/ac_parse_ib.c` (its VCN section names the unified-queue packets). Mesa `src/amd/common/ac_gpu_info.c`
(maps the discovery version to `VCN_*` enums). Mesa radv
(`src/amd/vulkan/`): `radv_video.c`, `radv_video_enc.c`, `radv_video.h` build the same `ac_*` messages for Vulkan video (section
11.1). Mesa r600 (`src/gallium/drivers/r600/`): `r600_uvd.c`, `radeon_uvd.c`, `radeon_uvd.h`, `radeon_video.c`, `radeon_vce.c`
([VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) part 3).

## 3. Hardware overview

### 3.1 Common structure

Every engine in this document has the same shape: a small embedded processor (the VCPU for UVD and VCN, the ECPU for VCE) runs
firmware supplied by the driver, and drives fixed-function decode or encode hardware. The host talks to the firmware, not to the
codec hardware:

```
  host driver                              engine
  -----------                              ------
  ring buffer (GPU memory) --RBC/RB fetch--> VCPU/ECPU firmware --> codec pipeline (entropy, IT/MC, deblock, ...)
  IB (GPU memory)          <--IB fetch-----      |                       |
  message / feedback / DPB / bitstream /  <------+---- LMI (memory interface, through the GPU's VM) ----+
  target surfaces (GPU memory)
  fence memory  <-- fence write; interrupt --> IH
```

- The ring buffer is in GPU memory; the driver writes commands into it and advances a write pointer (register or doorbell).
- The ring commands reference an indirect buffer (IB) built by user mode. For decode the IB is a list of register writes that hand
  buffer addresses to the firmware; for encode (and for VCN 4+ decode) the IB is a list of size-prefixed parameter packets.
- The firmware fetches all its data through the LMI (local memory interface), which goes through the GPU's virtual memory with the
  VMID given in the ring command.
- The firmware reports completion by writing a sequence number to a fence address and raising an interrupt.
- The firmware image, its stack, heap and per-session context live in a GPU buffer that the driver maps into the VCPU through
  "cache windows" (`VCPU_CACHE_OFFSETn`/`SIZEn`, section 9.2).

### 3.2 UVD (UVD 3.1 to 7.2)

One VCPU, one decode ring (the RBC: ring buffer controller) programmed with `UVD_RBC_RB_*` registers, written in "register-write
packets" (type-0 packets naming the GPCOM mailbox registers, section 10.2). UVD 6.3 (Polaris) and UVD 7.x add two encode rings
(`UVD_RB_*` and `UVD_RB_*2`) for HEVC encode with a packet format shared with VCE (section 10.5). Vega 20 has two UVD instances.

### 3.3 VCE (VCE 1.0 to 4.1)

One ECPU with up to three rings (`VCE_RB_*`, `*2`, `*3`): ring 0 general purpose, ring 1 low latency, ring 2 real time (VCE 3.x
and 4.x; VCE 1.0/2.0 have two). VCE 2.0 to 3.4 can have two encode pipes ("instances") that share one register space, selected
through `GRBM_GFX_INDEX.VCE_INSTANCE`. VCE encodes H.264 only.

### 3.4 VCN (VCN 1.0 to 5.3)

VCN merges decode and encode under one VCPU:

- VCN 1.0 to 3.x: one decode ring (the RBC, register-write packets, compatible with UVD's) and up to two encode rings (VCE-style
  command words). VCN 3.x has a firmware-shared "software ring" mode for decode that the driver does not enable.
- VCN 4.0 and later: one "unified" ring per instance, VCE-style command words, carrying both decode and encode IBs. The IB starts
  with an engine-info packet that says whether it is decode or encode (section 10.7).
- Several instances (VCN 2.5/2.6/3.0/4.0: up to 2; VCN 4.0.3/5.0.1: one per XCC partition, up to 4 per socket in the driver's
  arrays (`AMDGPU_MAX_VCN_INSTANCES` = 4)). Each instance has its own registers (its own IP base), its own firmware window and its
  own rings. Instances may differ in codecs (section 1.3).
- Dynamic power gating (DPG): from VCN 1.0 on, the firmware can gate unused tiles itself. In DPG mode many registers are written
  through an "indirect SRAM" that PSP or the VCPU replays (section 7.6).
- From VCN 2.5 on, SR-IOV virtual functions program VCN through the MMSCH (multimedia scheduler) with an init table (section 7.10).

### 3.5 JPEG

From VCN 1.0 on, a JPEG decoder sits beside the VCN codec and has its own ring controller, the JRBC. Its ring is a list of PACKETJ
register writes (section 10.8). It uses VCN's register space (same IP base, JPEG registers at dword offsets 0x4000-0x41ff internal,
and its own SOC15 offsets). JPEG 4.0.3 (MI300) has 8 JRBC rings per instance, JPEG 5.0.1/5.0.2 have 10. On UVD 6.x/7.x and VCN 1.0,
MJPEG can also be decoded through the main decoder (codec MJPEG 8 in the UVD message).

### 3.6 Data flow of a decode job (all generations)

1. User mode allocates: a message buffer, a feedback buffer, a bitstream buffer, a DPB/context buffer, the decode target, and,
   for some codecs, an IT-scaling or probability table and a session context buffer.
2. It fills the message (codec parameters, buffer sizes, the reference list) and builds an IB that passes each buffer address with
   a command code to the firmware (UVD/VCN 1-3: GPCOM register writes; VCN 4+: a decode-buffer package in a unified-queue IB).
3. The kernel validates the IB (sections 10.4 and 10.9), schedules it on the ring with a fence.
4. The firmware decodes the picture into the target, updates the DPB and context, writes feedback, and the ring fence fires.

## 4. Bus resources

### 4.1 MMIO

All engines are reached through the GPU's register BAR (BAR 2 on SI, BAR 5 from Bonaire on; see [AmdgpuCore.md](AmdgpuCore.md)).
There is no separate BAR.

- SI, CIK, VI: fixed dword offsets from the `_d.h` headers, the same for every chip of the family. UVD registers are around dword
  0x3800-0x3dff (byte 0xE000-0xF7FF); the GPCOM mailbox is at byte 0xEF0C-0xEF18. VCE registers are around dword 0x8000-0x88ff.
- SOC15 and later: dword offset = base[ip][instance][segment] + register offset, the base taken from IP discovery. UVD 7 and VCN use
  the `UVD` IP bases, VCE 4 the `VCE` bases, JPEG the `JPEG` bases (equal to VCN's on most parts). VCN 2.5 and later index bases by
  VCN instance.
- VCN 4.0.3 and 5.0.1/5.0.2 "normalize" register offsets: inside the ring and in DPG SRAM writes, an offset is reduced to
  `offset & 0x1FFFF` (the AID-local offset) unless the RRMT (register remap table) is enabled (`VCN_RRMT_CNTL` bit 8, mask 0x100);
  the driver currently runs with RRMT off.

### 4.2 Doorbells

From VCN 2.0 on the rings use doorbells. UVD, VCE and every VCN 1.0 ring (decode, encode, JPEG) use the write-pointer register
only. Doorbell indices are in units of 64-bit doorbells from the start of the GPU's doorbell BAR; the base index for VCN comes from
the chip's doorbell layout (`vcn_ring0_1`, see [AmdgpuCore.md](AmdgpuCore.md)). In the tables, `D` is that index shifted left by one
(32-bit doorbell units). `nenc` is the number of encode rings per instance.

| Engine | Decode ring | Encode ring i | JPEG ring |
|---|---|---|---|
| VCN 1.0 | register WPTR | register WPTR | register WPTR |
| VCN 2.0, 2.2 | `D` | `D + 2 + i` (SR-IOV `D + 1 + i`) | `D + 1` |
| VCN 2.5, 2.6 instance j | `D + 8*j` (SR-IOV `D + 2*j`) | `D + 2 + i + 8*j` (SR-IOV `D + 1 + i + 2*j`) | `D + 1 + 8*j` (JPEG 2.5/2.6) |
| VCN 3.0 instance j | `D + 8*j` (SR-IOV `D + j*(nenc + 1)`) | `D + 2 + i + 8*j` (SR-IOV `D + j*(nenc + 1) + 1 + i`) | `D + 1` (JPEG 3.0, one ring) |
| VCN 4.0 instance j | (unified) | `D + 2 + 8*j` (SR-IOV `D + j*(nenc + 1) + 1`) | `D + 1` (SR-IOV `D + 4`) |
| VCN 4.0.5 instance j | (unified) | `D + 2 + 8*j` | `D + 1 + 8*j` |
| VCN 5.0.0, 5.3 instance j | (unified) | `D + 2 + 8*j` | `D + 1` |
| VCN 4.0.3 instance j (AID-local) | (unified) | `D + 9*j` (SR-IOV `D + 32*j`) | ring k: `D + 1 + k + 9*j`; SR-IOV `D + 4 + k + 32*j` for k < 4, `D + 8 + k + 32*j` for k >= 4 |
| VCN 5.0.1, 5.0.2 instance j | (unified) | `D + 11*j` (SR-IOV `D + 32*j`) | ring k: `D + 1 + k + 11*j`; SR-IOV `D + 2 + k + 32*j` |

The NBIO block must be told the doorbell range of each VCN instance (the `vcn_doorbell_range` hook of NBIO, see
[AmdgpuCore.md](AmdgpuCore.md)) before the doorbells work. VCN 4 and later also program `VCN_RB1_DB_CTRL` (offset and enable bit)
per instance, and JPEG 4.0.3, 4.0.5 and 5.x program `VCN_JPEG_DB_CTRL` (offset and enable bit) per JPEG ring or instance.

Under SR-IOV, JPEG 2.5/2.6, 4.0.5, 5.0.0 and 5.3 use the bare-metal JPEG indices above (their drivers have no SR-IOV branch);
JPEG 2.0 and 3.0 are not created on a virtual function at all (`amdgpu_discovery.c`).

### 4.3 Interrupts

All engines signal through the GPU interrupt handler (IH ring). Client ids and source ids:

| Engine | IH client | Source id | Meaning |
|---|---|---|---|
| UVD 3.1 to 6.x | legacy | 124 | UVD system message (decode fence) |
| UVD 6.x encode (Polaris, VegaM) | legacy | 119 + i | encode ring i: 119 is `VISLANDS30_IV_SRCID_UVD_ENC_GEN_PURP` in `ivsrcid_vislands30.h`; 120 (low latency) is not named in the VI header but is the value the UVD 7 header names `UVD_ENC_LOW_LATENCY` |
| VCE 1.0 to 3.x | legacy | 167 | VCE trap; `src_data[0]` = 0 general purpose ring, 1 low latency ring, 2 real time ring |
| UVD 7.x | `SOC15_IH_CLIENTID_UVD` (`UVD1` for the second instance) | 124 decode; 119 + i encode ring i | |
| VCE 4.x | `SOC15_IH_CLIENTID_VCE0` | 167; context id 0/1/2 selects the ring | |
| VCN 1.0 | `SOC15_IH_CLIENTID_VCN` | 124 decode, 119 + i encode ring i, 126 JPEG decode (JPEG 1.0) | |
| VCN 2.x, 3.x | `SOC15_IH_CLIENTID_VCN` (`VCN1` for instance 1) | 124 decode, 119 + i encode ring i, 153 JPEG decode | 151 is named "JPEG encode" in the header but is the source of JPEG ring 2 on JPEG 4.0.3+ |
| VCN 2.6 | as above | 160 UVD poison, 161 DJPEG0 poison, 162 EJPEG0 poison | RAS |
| VCN 4.0, 5.0 | as above | 119 unified ring; 114 UVD trap (not used); 160/161/162 poison | JPEG ring k: 153, 149, 151, 171-175, 177, 178 (rings 0-9) |
| VCN 4.0.3, 5.0.1 | `SOC15_IH_CLIENTID_VCN` only | 119; the IH entry's `node_id`/`ring_id` field gives the instance | |

### 4.4 Clocks and power

The engines run on their own clocks: VCLK and DCLK for UVD/VCN (VCLK the VCPU and pipeline, DCLK the decode pipeline), ECLK for
VCE. On SI/CIK/VI the driver sets them through the SMU or PLL registers (see [SouthernSeaIslands.md](SouthernSeaIslands.md) and
[VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md)); on SOC15 and later through SMU messages (powering the engine up and down with
`PowerUpVcn`/`PowerDownVcn`, `PowerUpJpeg`/`PowerDownJpeg`, and DPM levels; see [FirmwarePspSmu.md](FirmwarePspSmu.md)). Section 15
describes the engine-side power gating.

## 5. Register reference

Every register the drivers touch, with offsets and all bit fields, is in [VideoCodecs.Registers.md](VideoCodecs.Registers.md). The
groups that matter, by function (names without the `mm`/`reg` prefix):

| Group | Registers | Purpose |
|---|---|---|
| VCPU mailbox | `UVD_GPCOM_VCPU_CMD`, `_DATA0`, `_DATA1`, `UVD_ENGINE_CNTL`, `UVD_NO_OP`, `UVD_CONTEXT_ID` | written by ring and IB packets to pass commands to the firmware (section 10.2) |
| Decode ring | `UVD_RBC_RB_CNTL`, `_RPTR`, `_WPTR`, `_WPTR_CNTL`, `_RPTR_ADDR`, `UVD_LMI_RBC_RB_64BIT_BAR_LOW/HIGH`, `UVD_LMI_RBC_RB_VMID`, `UVD_RBC_IB_SIZE`, `UVD_LMI_RBC_IB_64BIT_BAR_LOW/HIGH`, `UVD_LMI_RBC_IB_VMID` | RBC ring (UVD, VCN 1-3 decode) |
| Encode / unified rings | `UVD_RB_BASE_LO/HI`, `UVD_RB_SIZE`, `UVD_RB_RPTR/WPTR` (and `*2`, `*3`); `VCE_RB_*` on VCE; `VCN_RB_ENABLE`, `VCN_RB1_DB_CTRL` on VCN 4+ | VCE-style rings |
| Firmware windows | `UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW/HIGH`, `UVD_VCPU_CACHE_OFFSET0..2`, `UVD_VCPU_CACHE_SIZE0..2`, `UVD_VCPU_NONCACHE_OFFSET0`, `UVD_VCPU_NONCACHE_SIZE0`, `UVD_LMI_VCPU_NC0_64BIT_BAR_LOW/HIGH`, `UVD_LMI_VCPU_CACHE1/2_64BIT_BAR_*` (VCN) | where the VCPU finds firmware, stack, heap/context, shared memory |
| VCPU control | `UVD_VCPU_CNTL` (`CLK_EN`, `BLK_RST`, `PRB_TIMEOUT_VAL`, `MIF_WR_LOW_THRESHOLD_BP`), `UVD_SOFT_RESET`, `UVD_STATUS`, `UVD_MASTINT_EN`, `UVD_SYS_INT_EN`, `UVD_RB_ARB_CTRL` | boot and reset |
| Memory interface | `UVD_LMI_CTRL`, `UVD_LMI_CTRL2`, `UVD_LMI_SWAP_CNTL`, `UVD_MP_SWAP_CNTL`, `UVD_LMI_STATUS`, `UVD_LMI_ADDR_EXT`, `UVD_LMI_EXT40_ADDR` | coherency, endian swap, stall, idle checks |
| Tiling config | `UVD_UDEC_ADDR_CONFIG`, `UVD_UDEC_DB_ADDR_CONFIG`, `UVD_UDEC_DBW_ADDR_CONFIG`, `UVD_GFX8/9/10_ADDR_CONFIG`, `JPEG_DEC_GFX10_ADDR_CONFIG` | copy of `GB_ADDR_CONFIG` so the engine can address tiled surfaces |
| MPC | `UVD_MPC_CNTL`, `UVD_MPC_SET_MUXA0/A1/B0/B1`, `UVD_MPC_SET_MUX`, `UVD_MPC_SET_ALU` | motion-compensation cache setup, fixed values written at start |
| Power | `UVD_POWER_STATUS`, `UVD_PGFSM_CONFIG`, `UVD_PGFSM_STATUS`, `UVD_CGC_CTRL`, `UVD_CGC_GATE`, `UVD_SUVD_CGC_*`, `UVD_DPG_PAUSE`, `UVD_DPG_LMA_*` | power and clock gating, DPG |
| Scratch | `UVD_SCRATCH2` (DPG write pointer), `UVD_SCRATCH9` (ring test), `UVD_GP_SCRATCH4` (UVD: max sessions), `UVD_GP_SCRATCH8` (reg-wait mask) | |
| VCE | `VCE_STATUS`, `VCE_VCPU_CNTL`, `VCE_SOFT_RESET`, `VCE_LMI_*`, `VCE_VCPU_CACHE_*`, `VCE_CLOCK_GATING_A/B`, `VCE_UENC_*CLOCK_GATING`, `VCE_SYS_INT_EN`, `VCE_SYS_INT_STATUS` | |
| JPEG | `UVD_JRBC_RB_CNTL`, `_RPTR`, `_WPTR`, `_SIZE`, `UVD_LMI_JRBC_RB_64BIT_BAR_*`, `UVD_LMI_JRBC_RB_VMID`, `UVD_JRBC_STATUS`, `UVD_JMI_CNTL`, `UVD_JPEG_POWER_STATUS`, `JPEG_SYS_INT_EN`, `JPEG_CGC_CTRL/GATE`, `UVD_JPEG_*` decode registers | JPEG ring and decoder |

Important bit fields used below (values from the shift/mask headers; per generation the positions can move, so take them from the
companion file for the version in use):

- `UVD_STATUS` (VCN 2.0 layout): bit 0 `RBC_BUSY`, bits 7:1 `VCPU_REPORT`. Values the drivers use: 2 = idle / firmware running
  (`status & 2` after boot), 4 = `UVD_BUSY` (set by the driver during start), 5 = busy, 1 = `RBC_BUSY` (enum
  `engine_status_constants` in `amdgpu_vcn.h`). On stop every VCN version (1.0, 2.0, 2.5, 3.0, 4.0, 4.0.3, 4.0.5, 5.0.0, 5.0.1,
  5.0.2) waits for `UVD_STATUS` == 2 under mask 0x7; `wait_for_idle` waits for value 2 under mask 2.
- `UVD_RBC_RB_CNTL`: `RB_BUFSZ` = log2(ring size in bytes), `RB_BLKSZ` = 1, `RB_NO_FETCH`, `RB_WPTR_POLL_EN`, `RB_NO_UPDATE`,
  `RB_RPTR_WR_EN`.
- `UVD_LMI_CTRL`: `WRITE_CLEAN_TIMER` (value 0x40 on UVD, 8 on VCN DPG), `WRITE_CLEAN_TIMER_EN`, `REQ_MODE`, `DATA_COHERENCY_EN`,
  `VCPU_DATA_COHERENCY_EN`, `MASK_MC_URGENT`, `DISABLE_ON_FWV_FAIL`, `CRC_RESET`.
- `UVD_SOFT_RESET`: `LMI`, `VCPU`, `LBSI`, `RBC`, `CSM`, `CXW`, `TAP`, `LMI_UMC` soft-reset bits.
- `UVD_POWER_STATUS` (VCN 2.0): bits 1:0 `UVD_POWER_STATUS`, bit 2 `UVD_PG_MODE` (DPG), bit 8 `UVD_PG_EN`, bit 31
  `STALL_DPG_POWER_UP`. State values as the drivers use them (`amdgpu_vcn.h`): 1 = `UVD_POWER_STATUS_TILES_OFF` (written before
  gating; the DPG code waits for 1 before pausing); 2 = `UVD_PGFSM_CONFIG__UVDM_UVDU_PWR_ON`, the value written after the tiles are
  powered up and waited for after a DPG pause; 0 = written by the VCN 2.5 non-DPG start, and 1 by the VCN 4.0/4.0.3/5.x DPG start,
  both to turn off the "register anti-hang mechanism" (the driver's name for it) before programming; 3 = written by the VCN 2.5/2.6
  non-DPG stop (the whole 2-bit field set) to turn the anti-hang mechanism on, and never tested by any driver. What the hardware
  does in state 3, beyond the driver's description, is a hardware question (Needs a hardware test). `UVD_JPEG_POWER_STATUS` bit 0 is the JPEG equivalent: 1 = anti-hang on (set at stop), 0 = off.
- `UVD_DPG_PAUSE`: `NJ_PAUSE_DPG_REQ`, `NJ_PAUSE_DPG_ACK`.
- `VCE_STATUS`: `JOB_BUSY` (bit 0); firmware loaded = bit 1 (mask 0x02) on every VCE version.

## 6. Access patterns

- Direct MMIO reads and writes for all control registers. On SOC15 and later, through the per-instance base (section 4.1).
- VCE 3.x with two pipes (VCE 1.0 and 2.0 have one pipe and no selection): select the pipe with
  `GRBM_GFX_INDEX.VCE_INSTANCE` (`GET_VCE_INSTANCE(i)` sets `VCE_INSTANCE = i`
  and `SE_BROADCAST_WRITES` and `SH_BROADCAST_WRITES`), access, then restore `GRBM_GFX_INDEX` to its default (broadcast) value. Hold
  one lock for the whole sequence: `GRBM_GFX_INDEX` is shared with graphics.
- Register writes inside a ring or IB use the engine's own encoding: type-0 packets on the UVD/VCN decode ring, `REG_WRITE` commands
  on VCE-style rings, PACKETJ on the JPEG ring (section 10). Those use the VCPU-internal register offsets for the mailbox registers
  (for example `UVD_GPCOM_VCPU_CMD` internal 0x3c on VCN 2.5+) and, for writes to other blocks, the byte address `reg << 2`.
- DPG mode (VCN 2.0 and later): while the engine is in DPG, most `UVD_*` registers are not reachable directly. Either write them
  through the DPG "LMA" window (`UVD_DPG_LMA_DATA` = value, then `UVD_DPG_LMA_CTL` = (1 << `READ_WRITE`) | (mask_en << `MASK_EN`) |
  (internal offset << `READ_WRITE_ADDR`)), or record `(internal offset, value)` dword pairs into the indirect SRAM buffer that the
  PSP loads (section 7.7). VCN 1.0 has no SRAM path; its helper writes `UVD_DPG_LMA_DATA` = value, `UVD_DPG_LMA_MASK` = byte-lane
  mask (0xFFFFFFFF for a full write), then `UVD_DPG_LMA_CTL` = `READ_WRITE` | (absolute register offset << `READ_WRITE_ADDR`) |
  (sram_sel << `SRAM_SEL`), with sram_sel 0 for every write the driver makes.
- Power-gated engines read 0 or hang the bus. Power the engine (SMU message, then the engine's PG state machine) before touching
  registers, and do not read them from another thread while a gate change is in progress.
- SR-IOV virtual functions cannot write most VCN registers; they program through the MMSCH table (section 7.10) and skip register
  ring tests.

## 7. Initialization

### 7.1 Common order (all generations)

1. Load the firmware file and check its header (section 8).
2. Allocate the VCPU buffer object: firmware (unless loaded by PSP) + stack + heap/context + per-session area (section 9.2). Copy the
   firmware image (the `ucode_size_bytes` bytes at `ucode_array_offset_bytes` of the file; for VCE the whole file from that offset)
   to offset 0 of the buffer unless PSP loads it. Cache window 0 starts at offset 256 (`*_FIRMWARE_OFFSET`), so the first 256 bytes
   of the image (its header area) are outside the window.
3. Allocate rings (UVD/VCE/VCN decode and encode: 512 dwords each by default, page aligned) and the fence/writeback slots.
4. Power the block up through the SMU.
5. Take the engine out of power gating and clock gating, program the memory windows (`mc_resume`), take the VCPU out of reset, wait
   for the firmware to report it is running.
6. Program each ring's base, size, read and write pointers, enable the ring.
7. Run ring tests and IB tests (section 18).
8. On idle (1 s without work: `UVD`, `VCE`, `VCN_IDLE_TIMEOUT` = 1000 ms), power the engine down; power it up again before the next
   submission.

### 7.2 UVD 3.1 (SI) and UVD 4.2 (CIK)

UVD 3.1 and 4.2 share one start sequence, which differs from UVD 5/6. On UVD 3.1, `hw_init` runs `mc_resume` (section 9.2) and the
firmware validation (section 8.2) before the start below; both are skipped if `UVD_FW_START` is non-zero (firmware already
validated: re-programming would break the key check). With DPM off, `hw_init` first sets the UVD clocks (VCLK/DCLK in 10 kHz units)
to 53300/40000 on UVD 3.1 and 10000/10000 on UVD 4.2.

Start:

1. `UVD_STATUS` |= 4 (busy).
2. Clock mode (`set_dcm`): `UVD_CGC_GATE.REGS` = 0. `UVD_CGC_CTRL`: set `DYN_CLOCK_MODE`, `CLK_GATE_DLY_TIMER` = 1,
   `CLK_OFF_DELAY` = 4; for software-controlled gating clear bits 0x7ffff800 (the per-block gate-mode bits) and write the indirect
   `UVD_CGC_CTRL2` (context index 0xc1, section 6) = `DYN_OCLK_RAMP_EN` | `DYN_RCLK_RAMP_EN` | (7 << `GATER_DIV_ID`); for hardware
   mode set bits 0x7ffff800 and write `UVD_CGC_CTRL2` = 0.
3. `UVD_CGC_GATE` = 0.
4. `SRBM_SOFT_RESET.SOFT_RESET_UVD` = 0, wait 5 ms.
5. `UVD_VCPU_CNTL` = 1 << 9 (`CLK_EN`).
6. `UVD_MASTINT_EN` bit 1 = 0.
7. `UVD_LMI_SWAP_CNTL` = 0, `UVD_MP_SWAP_CNTL` = 0 (little endian).
8. `UVD_LMI_CTRL` = 0x203108 (`WRITE_CLEAN_TIMER` 0x40, `WRITE_CLEAN_TIMER_EN`, `REQ_MODE`, `DATA_COHERENCY_EN`,
   `VCPU_DATA_COHERENCY_EN`, `DISABLE_ON_FWV_FAIL`; the same on both).
9. `UVD_MPC_CNTL` |= 0x10.
10. MPC mux values as in 7.3 step 9.
11. UVD 4.2 only: `mc_resume` here.
12. Indirect `UVD_LMI_CACHE_CTRL` (context index 0x9b) &= ~0x10.
13. `UVD_LMI_CTRL2` bit 8 (`STALL_ARB_UMC`) = 0.
14. Release `UVD_SOFT_RESET` in this order: `LMI`, then `LMI_UMC`, then `VCPU`; wait 10 ms.
15. Poll `UVD_STATUS & 2` up to 100 times, 10 ms apart; if not set, pulse `VCPU_SOFT_RESET` (1, 10 ms, 0, 10 ms); up to 10 attempts.
16. `UVD_MASTINT_EN` |= 3 << 1.
17. `UVD_STATUS` &= ~4.
18. `UVD_RBC_RB_CNTL` = 0x11010101; `UVD_RBC_RB_WPTR_CNTL` = 0.
19. `UVD_LMI_EXT40_ADDR` = upper 32 bits of the ring address | (7 << `INDEX`) | `WRITE_ADDR` (selects the ring's 40-bit extension).
20. `UVD_RBC_RB_RPTR` = 0; `UVD_RBC_RB_WPTR` = `UVD_RBC_RB_RPTR`.
21. `UVD_RBC_RB_BASE` (dword 0x3da3) = low 32 bits of the ring address.
22. `UVD_RBC_RB_CNTL` = (old & ~0x11f1f) | (1 << 8) | log2(ring bytes) (`RB_BLKSZ` 1, `RB_BUFSZ`; `RB_NO_FETCH` cleared).

After start, `hw_init` (UVD 3.1, 4.2, 5.0 and 6.x) writes through the decode ring: `UVD_SEMA_WAIT_FAULT_TIMEOUT_CNTL`,
`UVD_SEMA_WAIT_INCOMPLETE_TIMEOUT_CNTL` and `UVD_SEMA_SIGNAL_INCOMPLETE_TIMEOUT_CNTL` = 0xFFFFF, `UVD_SEMA_TIMEOUT_STATUS` = 8 and
`UVD_SEMA_CNTL` = 3 (UVD 7 writes 0 to the three timeout registers). Dword offsets on 3.1/4.2: `SEMA_CNTL` 0x3d00,
`SEMA_TIMEOUT_STATUS` 0x3db0, `WAIT_INCOMPLETE` 0x3db1, `WAIT_FAULT` 0x3db2, `SIGNAL_INCOMPLETE` 0x3db3.

Stop (3.1/4.2): `UVD_RBC_RB_CNTL` = 0x11010101; poll until `UVD_STATUS & 2` is non-zero (10 x 100 polls, 1 ms apart); poll until
`UVD_LMI_STATUS & 0xf` is non-zero (same budget); `UVD_LMI_CTRL2` |= 1 << 8; poll until `UVD_LMI_STATUS & 0x240` is non-zero;
clear bit 2 of register 0x3D49 (no name in the headers); `UVD_VCPU_CNTL` bit 9 = 0; `UVD_SOFT_RESET` = LMI | VCPU | LMI_UMC;
`UVD_STATUS` = 0; restore hardware clock mode (`set_dcm` hardware). A timeout in these polls is not treated as an error.
`UVD_LMI_EXT40_ADDR` fields: `ADDR` bits 7:0, `INDEX` bits 20:16, `WRITE_ADDR` bit 31.

UVD 4.2 power gating (when supported and DPM is off; with DPM the SMU does it): read `CURRENT_PG_STATUS.UVD_PG_STATUS` from SMC space;
gate with `UVD_PGFSM_CONFIG` = `FSM_ADDR` | `POWER_DOWN` | `P1_SELECT` then wait 20 ms; ungate with `FSM_ADDR` | `POWER_UP` |
`P1_SELECT` then wait 30 ms. UVD 4.2 soft reset = stop, `SRBM_SOFT_RESET.SOFT_RESET_UVD` = 1, wait 5 ms, start.

### 7.3 UVD 5.0, 6.x (VI)

Taken from the UVD 6.0 sequence; UVD 5.0 is the same apart from the encode rings (step 22).

1. `UVD_POWER_STATUS.UVD_PG_MODE` = 0 (DPG off) (UVD 6).
2. `mc_resume` (section 9.2).
3. `UVD_MASTINT_EN.VCPU_EN` = 0.
4. `UVD_LMI_CTRL2.STALL_ARB_UMC` = 1, wait 1 ms.
5. `UVD_SOFT_RESET` = LMI | VCPU | LBSI | RBC | CSM | CXW | TAP | LMI_UMC, wait 5 ms.
6. `SRBM_SOFT_RESET.SOFT_RESET_UVD` = 0, wait 5 ms.
7. `UVD_LMI_CTRL` = (0x40 << WRITE_CLEAN_TIMER) | WRITE_CLEAN_TIMER_EN | DATA_COHERENCY_EN | VCPU_DATA_COHERENCY_EN | REQ_MODE |
   DISABLE_ON_FWV_FAIL.
8. `UVD_LMI_SWAP_CNTL` = 0 and `UVD_MP_SWAP_CNTL` = 0 on little-endian hosts (big-endian: LMI swap 0xa, "8 in 32" for ring and IB).
9. `UVD_MPC_SET_MUXA0` = 0x40c2040, `MUXA1` = 0, `MUXB0` = 0x40c2040, `MUXB1` = 0, `UVD_MPC_SET_ALU` = 0, `UVD_MPC_SET_MUX` = 0x88.
10. `UVD_SOFT_RESET` = VCPU only (all other blocks out of reset), wait 5 ms.
11. `UVD_VCPU_CNTL` = CLK_EN.
12. `UVD_LMI_CTRL2.STALL_ARB_UMC` = 0.
13. `UVD_SOFT_RESET` = 0 (VCPU boots), wait 10 ms.
14. Poll `UVD_STATUS & 2` up to 100 times, 10 ms apart. If not set, pulse `UVD_SOFT_RESET.VCPU_SOFT_RESET` (1, wait 10 ms, 0, wait
    10 ms) and poll again; give up after 10 attempts.
15. `UVD_MASTINT_EN` |= VCPU_EN | SYS_EN.
16. Clear bit 2 of `VCPU_REPORT` in `UVD_STATUS` (`UVD_STATUS &= ~(2 << VCPU_REPORT_SHIFT)`).
17. `UVD_RBC_RB_CNTL` = RB_BUFSZ(log2 ring bytes) | RB_BLKSZ(1) | RB_NO_FETCH | RB_NO_UPDATE | RB_RPTR_WR_EN (WPTR_POLL_EN 0).
18. `UVD_RBC_RB_WPTR_CNTL` = 0; `UVD_RBC_RB_RPTR_ADDR` = upper 32 bits of the ring address >> 2.
19. `UVD_LMI_RBC_RB_64BIT_BAR_LOW/HIGH` = ring address (UVD 5.0 and 6.x; UVD 3.1/4.2 use `UVD_RBC_RB_BASE` and
    `UVD_LMI_EXT40_ADDR`, section 7.2).
20. `UVD_RBC_RB_RPTR` = 0, then `UVD_RBC_RB_WPTR` = the read pointer.
21. `UVD_RBC_RB_CNTL.RB_NO_FETCH` = 0.
22. With UVD-ENC (Polaris, firmware >= 1.130.16): encode ring 0 `UVD_RB_RPTR/WPTR` = wptr, `UVD_RB_BASE_LO/HI`, `UVD_RB_SIZE` = ring
    dwords; encode ring 1 the same on `*2`.

Stop (UVD 5.0/6.x): `UVD_RBC_RB_CNTL` = 0x11010101 (forces the RBC idle; the same value on UVD 3.1 to 7.0);
`UVD_LMI_CTRL2.STALL_ARB_UMC` = 1, wait 1 ms; `UVD_SOFT_RESET` = VCPU, wait 5 ms; `UVD_VCPU_CNTL` = 0; `STALL_ARB_UMC` = 0;
`UVD_STATUS` = 0. There are no `UVD_LMI_STATUS` polls on these versions. Clock and power gating follow through the IP's gating hooks.

### 7.4 UVD 7.x (Vega)

UVD 7 uses the same sequence with SOC15 register addressing and these differences: firmware windows use the PSP TMR address when
PSP loads the firmware; the stack/context windows are sized `AMDGPU_UVD_STACK_SIZE + SESSION_SIZE * handles` and heap; two encode
rings per instance; two instances on Vega 20 (each started separately, skipping harvested ones); `UVD_GFX9_ADDR_CONFIG` replaces the
three UDEC config registers; and SR-IOV uses the MMSCH v1 table (section 7.10). Delays: 1 ms after stalling the UMC, 5 ms after
the full soft reset, 5 ms after releasing all but the VCPU, 10 ms after releasing the VCPU, then up to 10 boot attempts of 100 polls
10 ms apart with a 10 ms + 10 ms VCPU reset pulse between attempts; stop waits 1 ms after the stall and 5 ms after the VCPU reset. The
full step table is in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 3.

### 7.5 VCE 1.0 to 4.x

VCE 3.x, for each non-harvested pipe `idx` (0, 1), with `GRBM_GFX_INDEX` selecting the pipe:

1. If this is pipe 0, or pipe 1 when pipe 0 is harvested: program the three rings: `VCE_RB_RPTR`/`WPTR` = wptr, `VCE_RB_BASE_LO/HI`,
   `VCE_RB_SIZE` = ring dwords; the same with `*2` and `*3`. (Both pipes share the rings; only one register set is programmed.)
2. `mc_resume`:
   - `VCE_CLOCK_GATING_A` bit 16 = 0; `VCE_UENC_CLOCK_GATING` = 0x1FF000 under mask 0xFF9FF000; `VCE_UENC_REG_CLOCK_GATING` |= 0x3F;
     `VCE_CLOCK_GATING_B` = 0x1FF.
   - `VCE_LMI_CTRL` = 0x00398000; `VCE_LMI_CACHE_CTRL` bit 0 = 0; `VCE_LMI_SWAP_CNTL` = 0; `VCE_LMI_SWAP_CNTL1` = 0;
     `VCE_LMI_VM_CTRL` = 0; `VCE_VCPU_CNTL` |= 0x00100000.
   - Stoney and later: `VCE_LMI_VCPU_CACHE_40BIT_BAR0/1/2` = BO address >> 8; earlier: `VCE_LMI_VCPU_CACHE_40BIT_BAR` = address >> 8.
   - Window 0: offset 256, size `VCE_V3_0_FW_SIZE` (384 KiB) - 256. Window 1 (stack, 64 KiB) and window 2 (data,
     16 KiB * 16 handles + 52 KiB) follow; pipe 1 uses its own stack and data placed after pipe 0's. Offsets are masked with
     0x7fffffff (pipe 0) or 0x0fffffff (pipe 1).
   - `VCE_LMI_CTRL2` bit 8 = 0; `VCE_SYS_INT_EN.VCE_SYS_INT_TRAP_INTERRUPT_EN` = 1.
3. `VCE_STATUS.JOB_BUSY` = 1.
4. Stoney and later: `VCE_VCPU_CNTL` = 1 under mask ~0x200001 (CLK_EN and bit 21 cleared); earlier: `VCE_VCPU_CNTL.CLK_EN` = 1.
5. `VCE_SOFT_RESET.ECPU_SOFT_RESET` = 0, wait 100 ms.
6. Firmware check: poll `VCE_STATUS` for `VCPU_REPORT_FW_LOADED` up to 100 times, 10 ms apart; if absent pulse
   `ECPU_SOFT_RESET` (1, 10 ms, 0, 10 ms); up to 10 attempts.
7. `VCE_STATUS.JOB_BUSY` = 0.

Finally restore `GRBM_GFX_INDEX`.

VCE 3 stop, per non-harvested pipe with `GRBM_GFX_INDEX` selecting it: clear `VCE_VCPU_CNTL.CLK_EN` (Stoney and later: clear mask
0x200001), `VCE_SOFT_RESET.ECPU_SOFT_RESET` = 1, `VCE_STATUS` = 0.

VCE 2.0 (CIK) has one pipe and no `GRBM_GFX_INDEX` selection. Sizes: 256 KiB firmware, 64 KiB stack, data `24 KiB * 17`. Start:

1. `VCE_STATUS` bit 0 = 1.
2. Clock gating init: `VCE_CLOCK_GATING_A` low 12 bits = 4 << 4, then |= 0x40000; `VCE_UENC_CLOCK_GATING` low 12 bits = 4 << 4;
   `VCE_CLOCK_GATING_B` |= 0x10, &= ~0x100000.
3. Software clock gating off: `VCE_CGTT_CLK_OVERRIDE` = 7.
4. `mc_resume` as for VCE 3 but with `VCE_CLOCK_GATING_B` = 0xf7 and a single 40-bit BAR.
5. Rings 0 and 1 (`VCE_RB_*`, `VCE_RB_*2`).
6. `VCE_VCPU_CNTL.CLK_EN` = 1.
7. `VCE_SOFT_RESET.ECPU_SOFT_RESET` = 1, wait 100 ms, = 0.
8. Firmware poll as VCE 3 step 6.
9. `VCE_STATUS` bit 0 = 0.

VCE 2.0 stop: wait until `VCE_LMI_STATUS & 0x337f` is non-zero (10 x 100 polls, 10 ms apart; on timeout give up and leave the
engine running), wait for the engine idle (same: give up if busy), `VCE_LMI_CTRL2` |= 0x100, wait until `VCE_LMI_STATUS & 0x240` is
non-zero (100 x 1 ms), `VCE_VCPU_CNTL` &= ~0x80001, `VCE_SOFT_RESET` |= 1 (ECPU), `VCE_STATUS` = 0.

VCE 1.0 (SI) has one pipe. Data size = `7808 * 17` aligned up to 32 KiB. Start:

1. `VCE_STATUS` bit 0 = 1.
2. `mc_resume`: if `VCE_LMI_FW_START_KEYSEL` is non-zero (firmware already validated), only clear `VCE_LMI_CTRL2` bit 8 and skip to
   step 4. Otherwise: `VCE_CLOCK_GATING_B` = 0, `VCE_LMI_FW_PERIODIC_CTRL` |= 4, `VCE_SCRATCH7` = 16, the LMI/swap registers as VCE 3,
   then the three windows with absolute addresses (`gpu_addr + 256` and so on, not masked); the BO address must be 32 KiB aligned.
3. Write the key select and validate (section 8.2).
4. Rings 0 and 1.
5. `VCE_VCPU_CNTL.CLK_EN` = 1.
6. `VCE_SOFT_RESET` = ECPU | FME, wait 100 ms, release.
7. Firmware poll as VCE 3 step 6.
8. `VCE_STATUS` = 0.

VCE 1.0 stop is the VCE 2.0 stop except that only `CLK_EN` is cleared and the reset is ECPU | FME.

VCE 4.0 (Vega) uses SOC15 addresses, firmware size 384 KiB, PSP load or the BO at offset 256, and the MMSCH table under SR-IOV.

The `radeon` driver's VCE 1.0/2.0 sequences differ in a few places (it always validates the VCE 1.0 signature, masks the window
offsets with 0x7FFFFFFF, sizes the data window differently, pulses FME on VCE 2.0 too, and has semaphores and an `END` after each
fence); they are in [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) part 1.

### 7.6 VCN 2.0 start without DPG

Taken from VCN 2.0; VCN 1.0 is the same apart from the notes.

1. Static power gating off (section 15.2).
2. `UVD_STATUS` |= `UVD_BUSY`.
3. Software clock gating off.
4. `UVD_VCPU_CNTL` |= CLK_EN.
5. `UVD_MASTINT_EN.VCPU_EN` = 0.
6. `UVD_LMI_CTRL` |= WRITE_CLEAN_TIMER_EN | MASK_MC_URGENT | DATA_COHERENCY_EN | VCPU_DATA_COHERENCY_EN.
7. `UVD_MPC_CNTL.REPLACEMENT_MODE` = 2; `UVD_MPC_SET_MUXA0` = VARA_1..4 = 1, 2, 3, 4; `UVD_MPC_SET_MUXB0` = VARB_1..4 = 1, 2, 3, 4;
   `UVD_MPC_SET_MUX` = SET_0..2 = 0, 1, 2.
8. `mc_resume` (section 9.2).
9. VCN 1.0 only: `UVD_REG_XX_MASK` = 0x10; `UVD_RBC_XX_IB_REG_CHECK` |= 3 (allow IB register writes in the mailbox range). On
   VCN 1.0 these two registers sit at dword 0x05ac and 0x05ab of segment 1, not at the 0x026c/0x026b that later versions use (the
   later offsets are in the driver header `amdgpu_vcn.h`, the 1.0 ones in `vcn_v1_0.c`; none of them is in the generated headers).
   VCN 2.0 to 3.0 write them (0x10 and 0x3) only in the DPG start.
10. `UVD_SOFT_RESET.VCPU_SOFT_RESET` = 0.
11. `UVD_LMI_CTRL2.STALL_ARB_UMC` = 0.
12. `UVD_SOFT_RESET.LMI_SOFT_RESET` = 0 and `LMI_UMC_SOFT_RESET` = 0.
13. `UVD_LMI_SWAP_CNTL` = 0 (0xa on big-endian).
14. Poll `UVD_STATUS & 2` (VCN 1.0: `UVD_STATUS.IDLE`) up to 100 x 10 ms, pulsing VCPU soft reset between up to 10 attempts.
15. `UVD_MASTINT_EN.VCPU_EN` = 1 (VCN 1.0 also `UVD_SYS_INT_EN.UVD_JRBC_EN`).
16. Clear `2 << VCPU_REPORT` in `UVD_STATUS` (VCN 1.0: clear `UVD_BUSY`).
17. `UVD_LMI_RBC_RB_VMID` = 0.
18. VCN 2+: in fw_shared, set `multi_queue.decode_queue_mode |= FW_QUEUE_RING_RESET`.
19. `UVD_RBC_RB_CNTL` = BUFSZ | BLKSZ 1 | NO_FETCH | NO_UPDATE | RPTR_WR_EN; VCN 1.0 only: `UVD_RBC_RB_WPTR_CNTL` = 0 and
    `UVD_RBC_RB_RPTR_ADDR` = upper bits >> 2; `UVD_LMI_RBC_RB_64BIT_BAR_LOW/HIGH`; `UVD_RBC_RB_RPTR` = 0 (VCN 1.0 also
    `UVD_SCRATCH2` = 0); `UVD_RBC_RB_WPTR` = rptr. VCN 1.0 then clears `NO_FETCH`; VCN 2.x and 3.0 leave `NO_FETCH` set (the
    firmware fetches the ring itself after the fw_shared ring-reset handshake) and clear `FW_QUEUE_RING_RESET`.
20. Encode rings 0 and 1: set `FW_QUEUE_RING_RESET` in fw_shared `encode_generalpurpose_queue_mode` (ring 0) or
    `encode_lowlatency_queue_mode` (ring 1), program the ring, then clear the flag. Programming:
    `UVD_RB_RPTR` = `UVD_RB_WPTR` = wptr, `UVD_RB_BASE_LO/HI`, `UVD_RB_SIZE` = dwords; the same with `*2`.
21. VCN 1.0 only: start the JPEG ring (section 7.9).

### 7.7 VCN 2.0 start with DPG

1. Static power gating on (section 15.2), then `UVD_POWER_STATUS` |= `UVD_PG_MODE` | `UVD_PG_EN` (the engine gates itself from
   now on). VCN 4.0 instead writes `UVD_POWER_STATUS.UVD_POWER_STATUS` = 1 first and has no PGFSM step here.
2. If the indirect SRAM is used, start recording register writes into the DPG SRAM buffer instead of writing them.
3. DPG clock gating: `UVD_CGC_CTRL` = (MGCG ? DYN_CLOCK_MODE : 0) | (1 << CLK_GATE_DLY_TIMER) | (4 << CLK_OFF_DELAY);
   `UVD_CGC_GATE` = 0; `UVD_SUVD_CGC_GATE` = 1; `UVD_SUVD_CGC_CTRL` = 0.
4. `UVD_VCPU_CNTL` = (0xFF << PRB_TIMEOUT_VAL) | CLK_EN | MIF_WR_LOW_THRESHOLD_BP (VCN 4: also BLK_RST, cleared at step 12).
5. `UVD_MASTINT_EN` = 0.
6. `UVD_LMI_CTRL` = WRITE_CLEAN_TIMER_EN | REQ_MODE | CRC_RESET | MASK_MC_URGENT | DATA_COHERENCY_EN | VCPU_DATA_COHERENCY_EN |
   (8 << WRITE_CLEAN_TIMER) | 0x00100000.
7. MPC setup as in 7.6 step 7.
8. `mc_resume` through DPG writes.
9. `UVD_REG_XX_MASK` = 0x10; `UVD_RBC_XX_IB_REG_CHECK` = 0x3.
10. `UVD_SOFT_RESET` = 0.
11. `UVD_LMI_CTRL2` = 0x1F << RE_OFLD_MIF_WR_REQ_NUM.
12. `UVD_MASTINT_EN` = VCPU_EN (VCN 4: `UVD_VCPU_CNTL` without BLK_RST here).
13. If the SRAM buffer was used: ask PSP to load it (ucode id `VCN0_RAM` or `VCN1_RAM`, address of the buffer, size in bytes written).
14. `UVD_RBC_RB_CNTL` as 7.6 (`NO_FETCH` stays set); set `UVD_POWER_STATUS.STALL_DPG_POWER_UP`; fw_shared
    `decode_queue_mode |= FW_QUEUE_RING_RESET`; `UVD_RBC_RB_WPTR_CNTL` = 0; `RPTR_ADDR` = upper bits >> 2; BAR; `RPTR` = 0;
    `UVD_SCRATCH2` = 0; `UVD_RBC_RB_WPTR` = rptr; clear `FW_QUEUE_RING_RESET`; clear `STALL_DPG_POWER_UP`.
15. The encode rings are not programmed here on VCN 2.0: the DPG pause path (section 15.3) programs them each time the engine is
    paused for firmware-based work.

VCN 4.0 DPG start differs in these steps: the `UVD_LMI_CTRL` value has no `WRITE_CLEAN_TIMER` = 8 term; there are no
`UVD_REG_XX_MASK`/`UVD_RBC_XX_IB_REG_CHECK` writes and no `UVD_SOFT_RESET` write; `UVD_LMI_CTRL2` = 0x1f << `RE_OFLD_MIF_WR_REQ_NUM`;
RAS poison reporting is enabled before `UVD_MASTINT_EN`; and the unified ring is programmed as in 7.8, ending with
`VCN_RB1_DB_CTRL`.

In DPG mode the driver writes the decode write pointer twice: `UVD_SCRATCH2` = wptr | 0x80000000 (the firmware restores it after a
power cycle), then `UVD_RBC_RB_WPTR` = wptr.

DPG SRAM record format (what the PSP replays): each entry is two dwords, `offset` (the register's internal dword offset, or with
the instance's AID normalization on 4.0.3) then `value`. The driver adds entries in order and passes the total byte count. On
4.0.3/5.0.1/5.0.2 the first record is the pseudo-offset 0xDEADBEEF with the AID id (5.0.2: the physical instance) as value, which
tells the PSP where the following records belong. JPEG 4.0.5 adds a dummy `UVD_NO_OP` record so the image meets the PSP's minimum
size. The driver never records the same register twice; whether the PSP accepts duplicates is not documented (Needs a hardware
test).

### 7.8 VCN 2.5, 3.0, 4.0, 5.0 differences

- VCN 2.5/2.6/3.0: the same sequence per instance, skipping harvested instances, with instance-indexed registers. Every register
  in both the VCN 2.5 and 2.6 headers has the same offset and segment; 2.6 adds 245 registers (the full MMSCH block, JPEG memory
  check and RAS, more LMI BARs) and drops 12, and `UVD_MASTINT_EN.INT_OVERRUN` widens to bits 23:4
  ([VideoCodecs.Vcn26Registers.md](VideoCodecs.Vcn26Registers.md)). 2.5.0 (Arcturus)
  uses MMHUB1 for instance 1's VM hub. VCN 2.5 replaces the low byte of `UVD_LMI_CTRL` with 0x8 (instead of OR-ing the enable bits
  in) and has no PGFSM writes: it writes `UVD_POWER_STATUS` state 0 and leaves tile power to the SMU. VCN 3.0 programs
  `fw_shared.present_flag_0` with SW_RING (unused), MULTI_QUEUE, RB
  (`FW_SHARED_FLAG_0_RB`) and, for 3.1.x APUs, `SMU_VERSION_INFO` with `smu_interface_type` 1 (3.1.1) or 2 (3.1.2).
- VCN 4.0, 4.0.5, 5.0.0: one unified ring per instance. After the VCPU is up:
  1. `VCN_RB1_DB_CTRL` = (doorbell index << OFFSET) | EN.
  2. `UVD_RB_BASE_LO/HI` = ring address; `UVD_RB_SIZE` = ring dwords.
  3. `VCN_RB_ENABLE.RB1_EN` = 0.
  4. fw_shared `sq.queue_mode |= FW_QUEUE_RING_RESET`.
  5. `UVD_RB_RPTR` = 0, `UVD_RB_WPTR` = 0; read `UVD_RB_RPTR` and write it to `UVD_RB_WPTR`.
  6. `VCN_RB_ENABLE.RB1_EN` = 1.
  7. fw_shared `sq.queue_mode &= ~(FW_QUEUE_RING_RESET | FW_QUEUE_DPG_HOLD_OFF)`.
  Also: `UVD_GFX10_ADDR_CONFIG`, clear `UVD_RB_ARB_CTRL.VCPU_DIS`, release `UVD_VCPU_CNTL.BLK_RST` (the boot retry pulses BLK_RST
  instead of the soft reset); DPG start writes `UVD_POWER_STATUS` = 1 first (avoids a hang if the engine was left gated), and
  enables RAS poison reporting.
- VCN 4.0.3 / 5.0.1 / 5.0.2: per XCC partition; `VCN_RB_ENABLE.RB_EN`; registers normalized (section 4.1); doorbell
  `9 * instance` (4.0.3) or `11 * instance` (5.0.1/5.0.2; section 4.2); per-AID MMHUB; HDP flush is not done through VCN; PSP loads
  the firmware only for instance 0 (the image is shared).
- VCN 4.0, 4.0.3 and 5.0.1/5.0.2 under SR-IOV: ring setup goes through `fw_shared.rb_setup` instead of registers (section 7.10).
- The complete DPG start of 4.0.3/5.0.1/5.0.2, the differences of 4.0.5, 5.0.0 and 5.3 from 4.0, and the boot poll delays (10 ms on
  4.0.3, 100 ms on 5.0.1, 1000 ms on 5.0.2) are in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) sections 4 and 5.

### 7.9 JPEG start (JPEG 2.0; 2.5 to 5.x are the same apart from the notes)

1. Power: `UVD_PGFSM_CONFIG.UVDJ_PWR_CONFIG` = 1 (on), wait for `UVD_PGFSM_STATUS.UVDJ_PWR_STATUS` = 0. JPEG 2.0, 3.0, 4.0 and
   4.0.3 do this (3.0 and 4.0 after the SMU `enable_jpeg`, and only with power gating supported); JPEG 2.5/2.6 and 5.0.1/5.0.2 write
   no power register; JPEG 4.0.5, 5.0.0 and 5.3 power island ONO1 through `UVD_IPX_DLDO_CONFIG`
   ([VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 4.1). Then `UVD_JPEG_POWER_STATUS` bit 0 (`JPEG_POWER_STATUS`) = 0
   (anti-hang off; JPEG 2.0 clears bit 0, keeps the others).
2. Clock gating off: `JPEG_CGC_CTRL` (dynamic mode per flags, gate delay, off delay), `JPEG_CGC_GATE` = 0 for each JPEG sub-block.
3. `JPEG_DEC_GFX10_ADDR_CONFIG` = `GB_ADDR_CONFIG`.
4. `UVD_JMI_CNTL.SOFT_RESET` = 0.
5. `JPEG_SYS_INT_EN.DJRBC` = 1 (decode ring interrupt).
6. `UVD_LMI_JRBC_RB_VMID` = 0; `UVD_JRBC_RB_CNTL` = 3 (bit 0 `RB_NO_FETCH`, bit 1 `RB_RPTR_WR_EN`); `UVD_LMI_JRBC_RB_64BIT_BAR_LOW/HIGH`;
   `UVD_JRBC_RB_RPTR` = 0; `UVD_JRBC_RB_WPTR` = 0; `UVD_JRBC_RB_CNTL` = 2 (fetch on); `UVD_JRBC_RB_SIZE` = ring dwords.

JPEG 5.0 adds `VCN_JPEG_DB_CTRL` = (doorbell << OFFSET) | EN before the ring setup. JPEG 4.0.3 and 5.0.1/5.0.2 repeat step 6 for
every JRBC ring of the instance, with ring k's registers at `regUVD_JRBC0_*` + delta(k): delta(0) = 0; on 4.0.3 (8 rings)
delta(k) = `0x40 * k - 0xc80` for k >= 1; on 5.0.1/5.0.2 (10 rings) the same for 1 <= k <= 8 and `0x40 * k - 0x440` for k = 9
(rings 8 and 9 also have their own named registers `regUVD_JRBC8_*`/`regUVD_JRBC9_*` in the driver's `jpeg_v5_0_1.h`).
JPEG 1.0 (Raven) is started from the VCN 1.0 start and uses a "patch ring" (section 10.8.4). The per-version start, stop and DPG
sequences of JPEG 2.5 to 5.3 are in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 6.

JPEG 2.0 stop: `UVD_JMI_CNTL.SOFT_RESET` = 1, clock gating on, then power gating: `UVD_JPEG_POWER_STATUS` state = 1,
`UVD_PGFSM_CONFIG.UVDJ_PWR_CONFIG` = 2, wait for `UVD_PGFSM_STATUS.UVDJ_PWR_STATUS` = 2. Ring reset on JPEG 2.0 to 5.x is stop then
start of the whole JPEG block, except on JPEG 4.0.3 and 5.0.1/5.0.2, which reset one core: `UVD_JMI_CLIENT_STALL` (ring k's
JMI copy) = 0x1F, wait for `UVD_JMI_CLIENT_CLEAN_STATUS & 0x1F` = 0x1F, `JPEG_LMI_DROP` = 0x1F, `JPEG_CORE_RST_CTRL` = 1 << k, then
clear `CLIENT_STALL`, `LMI_DROP` and `JPEG_CORE_RST_CTRL`, and program that ring again (step 6). These rings share the VCN
instance's reset lock because a VCN engine reset also resets JPEG.

### 7.10 SR-IOV: MMSCH

Virtual functions program the engine through the MMSCH (multimedia scheduler firmware) instead of registers. The driver builds a
table in GPU memory (in the VCN/UVD/VCE BO's MM table area): a header, then per engine or instance a list of commands. All
fields are little-endian dwords.

Command header dword: bits 27:0 `reg_offset` (the register's dword offset, absolute, SOC15 base included), bits 31:28
`command_type`. Commands:

| Type | Name | Dwords |
|---|---|---|
| 0 | `DIRECT_REG_WRITE` | header, value |
| 2 | `DIRECT_REG_POLLING` | header, mask, wait value |
| 3 | `DIRECT_REG_READ_MODIFY_WRITE` | header, write data, mask: read from the UVD 7 and VCN tables as new = (old & mask) \| data (bits set in the mask kept); no source states it, and two VCE 4 entries use the opposite argument order (VideoCodecs.Sequences.md section 1.1; Needs a hardware test) |
| 8 | `INDIRECT_REG_WRITE` | header with `reg_offset` in bits 19:0 and `reg_idx_space` in bits 27:20, then value |
| 0xf | `END` | header only; closes one engine's or instance's list |

Header layouts (dword order):

| Version | Used by | Layout |
|---|---|---|
| v1.0 | UVD 7, VCE 4 | version (1), header_size, vce_init_status, uvd_init_status, vce_table_offset, vce_table_size, uvd_table_offset, uvd_table_size |
| v1.1 | VCN 2.5, 2.6 | version (1), total_size, then eng[2] of {init_status, table_offset, table_size} |
| v2 | VCN 2.0 | version (2 << 16), header_size, vcn_init_status, vcn_table_offset, vcn_table_size |
| v3 | VCN 3.0 | version (3 << 16), total_size, inst[2] of {init_status, table_offset, table_size} |
| v4 | VCN 4.0 | version (4 << 16), total_size, inst[2] of {init_status, table_offset, table_size}, jpegdec {same three} |
| v4.0.3 | VCN 4.0.3 | version, total_size, vcn0 {three}, mjpegdec0[4] {three}, mjpegdec1[4] {three} |
| v5 | VCN 5.0.1, 5.0.2 | version (5 << 16), total_size, vcn0 {three}, mjpegdec0[5] {three}, mjpegdec1[5] {three} |

Offsets and sizes are in dwords from the start of the table. Hand-off, the same register set on every version:

1. `MMSCH_VF_CTX_ADDR_LO/HI` = table GPU address; `MMSCH_VF_VMID.VF_CTX_VMID` = 0 (other fields kept); `MMSCH_VF_CTX_SIZE` = total
   table dwords.
2. `MMSCH_VF_MAILBOX_RESP` = 0.
3. `MMSCH_VF_MAILBOX_HOST` = 0x10000001 (v1, v2, v3) or 0x00000001 (v4, v4.0.3, v5).
4. Wait for the response:
   - v1/v2 (UVD 7, VCE 4, VCN 2.0, VCN 2.5): until `(resp & 0x10000002) == 0x10000002`. UVD 7, VCE 4 and VCN 2.0 poll 1000 times
     10 us apart; VCN 2.5 polls 10 times 100 us apart. Timeout is an error.
   - v3: until `resp == 0x10000002`, 1000 us budget, 10 us steps.
   - v4/v4.0.3/v5: until `resp != 0`, 1000 us budget. Values: 1 OK, 2 INCOMPLETE, 3 FAILED, 4 FAILED_SMALL_CTX_SIZE, 5 UNKNOWN_CMD.
     The driver accepts OK, INCOMPLETE, or any value if the instance's `init_status` in the header reads back as 1 (PASS); otherwise it
     only logs the failure and carries on (only the timeout fails the start).

MMSCH VF register offsets (dword, plus the IP base of the named segment):

| Register | UVD 7 / VCE 4 (`VCE_MMSCH_*`, segment 0) | VCN 2.5, 2.6, 3.0 (segment 0) | VCN 4.0, 4.0.3, 5.0 (segment 1) |
|---|---|---|---|
| `MMSCH_VF_VMID` (`VF_CTX_VMID` 3:0, `VF_GPCOM_VMID` 7:4) | 0x10CB | 0x000B | 0x054B |
| `MMSCH_VF_CTX_ADDR_LO` (bits 31:6, 64-byte aligned) / `_HI` | 0x10CC / 0x10CD | 0x000C / 0x000D | 0x054C / 0x054D |
| `MMSCH_VF_CTX_SIZE` | 0x10CE | 0x000E | 0x054E |
| `MMSCH_VF_MAILBOX_HOST` | 0x10D2 | 0x0012 | 0x0552 |
| `MMSCH_VF_MAILBOX_RESP` | 0x10D3 | 0x0013 | 0x0553 |

UVD 7 hands its table off through the VCE block's `VCE_MMSCH_*` registers (one MMSCH serves both). VCN 2.0 uses the same offsets as
2.5 (0x000B to 0x0013, segment 0), defined in the driver header `mmsch_v2_0.h` rather than the generated register header. The segment numbers are the headers' `_BASE_IDX` values.

Table content for VCN 4.0, per instance (the tables of UVD 7, VCE 4, VCN 2.0, 2.5, 3.0, 4.0.3 and 5.0.1/5.0.2 and the JPEG
entries are listed in full in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 2):

1. Read-modify-write `UVD_STATUS` |= `UVD_BUSY`.
2. Firmware window: with PSP load, `UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW/HIGH` = the PSP TMR address of the image and
   `UVD_VCPU_CACHE_OFFSET0` = 0; otherwise the BO address and offset 256 >> 3. `UVD_VCPU_CACHE_SIZE0` = page_align(firmware size + 4).
3. Window 1 = stack, window 2 = context (as section 9.2).
4. `UVD_LMI_VCPU_NC0_64BIT_BAR_LOW/HIGH` = fw_shared address; `UVD_VCPU_NONCACHE_SIZE0` = page_align(size of the VCN 4 fw_shared).
5. `END`.

The ring itself is not set up by table entries: the VF writes it into fw_shared `rb_setup` (`rb_addr_lo/hi`, `rb_size` in dwords),
sets `is_rb_enabled_flags |= RB_ENABLED` (1) and `present_flag_0 |= VF_RB_SETUP` (1 << 14). In ring-decouple mode (VCN 4.0 only, when the
host reports `vcn_rb_decouple` in the SR-IOV message area) it instead fills `rb_info[0]` for instance 0 and `rb_info[2]` for
instance 1 (each skipped if harvested), sets `decouple.is_enabled` = 1 and `present_flag_0` bit 15 (`VF_RB_DECOUPLE`), and the
interrupt handler then takes the instance from the IH entry's `ring_id` instead of the client id. Under SR-IOV a
VCN 4 instance whose encode the host disabled is treated as harvested.

## 8. Firmware

### 8.1 Files

Firmware lives in `amdgpu/` in the Linux firmware tree:

| Engine | Files |
|---|---|
| UVD | `tahiti_uvd.bin`, `verde_uvd.bin`, `pitcairn_uvd.bin`, `oland_uvd.bin`, `bonaire_uvd.bin`, `kabini_uvd.bin`, `kaveri_uvd.bin`, `hawaii_uvd.bin`, `mullins_uvd.bin`, `tonga_uvd.bin`, `carrizo_uvd.bin`, `fiji_uvd.bin`, `stoney_uvd.bin`, `polaris10_uvd.bin`, `polaris11_uvd.bin`, `polaris12_uvd.bin`, `vegam_uvd.bin`, `vega10_uvd.bin`, `vega12_uvd.bin`, `vega20_uvd.bin` |
| VCE | `vce_1_0_0.bin` (SI), `bonaire_vce.bin`, `kabini_vce.bin`, `kaveri_vce.bin`, `hawaii_vce.bin`, `mullins_vce.bin`, `tonga_vce.bin`, `carrizo_vce.bin`, `fiji_vce.bin`, `stoney_vce.bin`, `polaris10_vce.bin`, `polaris11_vce.bin`, `polaris12_vce.bin`, `vegam_vce.bin`, `vega10_vce.bin`, `vega12_vce.bin`, `vega20_vce.bin` |
| VCN | `raven_vcn.bin`, `picasso_vcn.bin`, `raven2_vcn.bin`, `arcturus_vcn.bin`, `renoir_vcn.bin`, `green_sardine_vcn.bin`, `navi10_vcn.bin`, `navi14_vcn.bin`, `navi12_vcn.bin`, `sienna_cichlid_vcn.bin`, `navy_flounder_vcn.bin`, `vangogh_vcn.bin`, `dimgrey_cavefish_vcn.bin`, `aldebaran_vcn.bin`, `beige_goby_vcn.bin`, `yellow_carp_vcn.bin`, `vcn_3_1_2.bin`, `vcn_4_0_0.bin`, `vcn_4_0_2.bin`, `vcn_4_0_3.bin`, `vcn_4_0_4.bin`, `vcn_4_0_5.bin`, `vcn_4_0_6.bin`, `vcn_4_0_6_1.bin`, `vcn_5_0_0.bin`, `vcn_5_0_1.bin`, `vcn_5_0_2.bin`, `vcn_5_3_0.bin` |
| JPEG | none: JPEG runs from the VCN firmware |

Where a part has a separate image per VCN instance (`per_inst_fw`), the file is `amdgpu/<prefix>_<i>.bin` with i the instance. Some
VCN 5.3 parts take variant files with a suffix: `vcn_5_3_0_p.bin` when the PSP (PSP 15.0) reports pre-production signing,
`vcn_5_3_0_l.bin` when it reports the alternate signing key, the plain name otherwise; a part reporting both is refused.

### 8.2 Container and validation

All files start with the amdgpu common firmware header (little-endian):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | `size_bytes`: header plus image |
| 0x04 | 4 | `header_size_bytes` |
| 0x08 | 2+2 | header version major, minor |
| 0x0C | 2+2 | IP version major, minor |
| 0x10 | 4 | `ucode_version` (decoded below) |
| 0x14 | 4 | `ucode_size_bytes` |
| 0x18 | 4 | `ucode_array_offset_bytes`: start of the image from the start of the file |
| 0x1C | 4 | `crc32` of the image |

The image (`ucode_size_bytes` bytes at `ucode_array_offset_bytes`; VCE: everything from that offset to the end of the file, after
zeroing the buffer) is copied to offset 0 of the VCPU buffer (driver-loaded) or handed to the PSP (PSP-loaded; Vega and later,
ucode ids UVD/UVD1, VCE, VCN/VCN1). The VCPU's window 0 begins 256 bytes into it. The PSP authenticates PSP-loaded images itself;
a bad image fails the PSP load.

UVD 3.1 (SI) validation by key: the image carries a key-select word. The driver reads the dword at byte 192 + 16 of the copied image
(= of the VCPU buffer, since the copy starts at offset 0) as a length `L`, then the key select at byte 192 + 16 + `L`. At start:

1. If `UVD_FW_START` is already non-zero, the firmware was validated; skip.
2. `UVD_FW_START` = key select.
3. Poll `UVD_FW_STATUS.DONE` up to 10 x 10 ms; time out otherwise.
4. Require `UVD_FW_STATUS.PASS`; otherwise the image is rejected.
5. Poll until `UVD_FW_STATUS.BUSY` clears (10 x 10 ms).

`UVD_FW_START` is dword 0x3d47 and `UVD_FW_STATUS` 0x3d57. `UVD_FW_STATUS` bits: `BUSY` 0x1, `ACTIVE` 0x2, `SEND_EFUSE_REQ` 0x4,
`DONE` 0x100, `PASS` 0x10000, `FAIL` 0x20000, `INVALID_LENGTH` 0x40000, `INVALID_0_PADDING` 0x80000, `INVALID_NONCE` 0x100000.

VCE 1.0 (SI) validation by signature. The image in `vce_1_0_0.bin` starts (at `ucode_array_offset_bytes`) with a signature table:
`offset` (int32), `length` (uint32), `number` (int32, entries in use), then room for 8 entries of
`{chip_id, keyselect, nonce[4], sigval[4]}` (40 bytes each), 332 bytes in all whatever `number` is; the firmware proper follows at
byte 332 of the image. The driver copies `ucode_size_bytes - 8` bytes of it (it subtracts the size of a pointer where the size of
the table was probably meant; the copy therefore runs past the firmware into whatever follows, harmless because the buffer is
large; `radeon` copies exactly the bytes after the table, see [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) 1.2). Chip ids:
Tahiti 0x01000014, Verde 0x01000015, Pitcairn 0x01000016, and for `radeon` only Aruba 0x01000017 (Oland has no VCE; the
linux-firmware `radeon/TAHITI_vce.bin` table also has an entry 0x01000018 that no driver uses). Loading:

1. Find the entry with this chip's id; fail if absent. The firmware must fit in 256 KiB - 256.
2. Clear the whole VCPU buffer.
3. At byte 192 of the buffer write the entry's 16-byte nonce, at byte 208 the dword `length + 64`, then 44 zero bytes; the firmware
   (the bytes after the table) goes at byte 256.
4. At byte 192 + `length` + 64 write the entry's 16-byte `sigval`.
5. At start, unless `VCE_LMI_FW_START_KEYSEL` is already non-zero (validation fails a second time; then only clear
   `VCE_LMI_CTRL2` bit 8 and continue), program the windows, then write `VCE_LMI_FW_START_KEYSEL` = the entry's `keyselect`.
6. Poll `VCE_FW_REG_STATUS.DONE` (10 x 10 ms), require `PASS`, then wait for `BUSY` to clear (10 x 10 ms).

VCE 1.0's `mc_resume` also writes `VCE_LMI_FW_PERIODIC_CTRL` bit 2 = 1, `VCE_CLOCK_GATING_B` = 0, `VCE_VCPU_SCRATCH7` = 16 (sessions),
and absolute window offsets (BO address + 256) instead of BO-relative ones.

### 8.3 Version words

- UVD: `family_id` = bits 7:0, `version_minor` = bits 15:8, `version_major` = bits 31:24. The driver stores
  `(major << 24) | (minor << 16) | (family << 8)`. Vega 20 and later (not Vega 10/12) use a split format instead: `dec_minor`
  bits 15:8, `enc_minor` bits 29:24, `enc_major` bits 31:30; the driver keeps the raw word and always allows 40 sessions.
  - Before Vega 20: firmware >= 1.80 (major > 1 or minor >= 0x50) supports 40 sessions (`AMDGPU_MAX_UVD_HANDLES`); older 10.
  - Polaris 10/11 with firmware older than 1.66.16 is reported as too old (the driver logs an error but continues).
  - Context buffer support (H.264 perf mode context in a separate buffer): Tonga >= 1.65.10, Carrizo >= 1.87.11, Fiji >= 1.87.12,
    Stoney >= 1.37.15, always on Polaris and later.
  - UVD-ENC: firmware >= 1.130.16 on Polaris.
- VCE: `version_major` bits 31:20, `version_minor` bits 19:8, `binary_id` bits 7:0; stored as `(major << 24) | (minor << 16) |
  (binary_id << 8)`.
  - Firmware major >= 52: the create packet carries 4 more dwords (pre-encode fields) and its kernel-built length is 0x40 instead
    of 0x30.
  - VCE 3: firmware >= 52.8.3 is needed for the third ring; with older firmware the driver uses 2 rings.
  - Firmware older than 53.45 (`AMDGPU_VCE_FW_53_45`) can only address 40 bits, so the driver caps the GPU VM size at 1 << 40
    bytes on chips with such firmware.
  - Whether the VM ring commands (`VCE_CMD_IB_VM`, in-place IB checking) are used depends on the chip, not the firmware: Stoney,
    Polaris and VegaM use VM mode; Tonga, Carrizo and Fiji and the older parts use physical mode with the full CS parser.
- VCN: if bits 23:20 (`fw_check`) are non-zero the new format applies: `fw_rev` bits 11:0, `enc_minor` bits 19:12, `enc_major`
  bits 23:20, `dec_ver` bits 27:24, `vep` bits 31:28. Otherwise the UVD format above.

Mesa reads the encoder interface version from the firmware version the kernel reports (VCN format: `enc_major` bits 23:20,
`enc_minor` bits 19:12) and writes `session_info.interface_version` = (1 << 16) | min(firmware `enc_minor`, its own minor), the
own minor being 9 for the VCN 1 emitter, 20 for VCN 2, 30 for VCN 3, 15 for VCN 4 and 10 for VCN 5 (section 10.6). A driver must
therefore never claim a newer minor than the firmware reports. What the firmware does with a version it does not know is not
documented by any source (Needs a hardware test).

### 8.4 Firmware log (VCN)

When enabled, the fw_shared structure's `fw_log` member points to a log buffer that follows the shared structure in the non-cached
window: `is_enabled`, `addr_lo`, `addr_hi`, `size`. The log buffer starts with a header (`amdgpu_vcn_fwlog`: rptr, wptr,
buffer size, header size, wrapped flag) followed by the ring of text. Layouts are in
[VideoCodecs.SharedMemory.md](VideoCodecs.SharedMemory.md).

## 9. Memory management

### 9.1 Address spaces

- The VCPU's own memory (firmware, stack, heap, session contexts, fw_shared) is reached through the cache windows below. These
  addresses are GPU physical/MC addresses of a kernel buffer (or the PSP TMR region), not VM addresses.
- Ring buffers are read through the VMID 0 (kernel) address space (`UVD_LMI_RBC_RB_VMID` = 0, `UVD_LMI_JRBC_RB_VMID` = 0).
- IBs and all buffers referenced from IBs are read with the VMID given in the ring IB command (`UVD_LMI_RBC_IB_VMID`, the
  `vmid` dword of `VCN_ENC_CMD_IB`, `UVD_LMI_JRBC_IB_VMID`). The kernel flushes that VMID's TLB on the engine before the IB when the
  page table changed (section 10.3).
- UVD before 5.0 (UVD 3.1, 4.2) has 40-bit addressing with a 256 MB segment restriction: every buffer must not cross a 256 MB
  boundary, and the message buffer and the feedback buffer must lie in the same 256 MB segment as the VCPU buffer (the kernel
  checks this, section 10.4). The upper bits come from `UVD_LMI_ADDR_EXT` (bits 31:28 of the VCPU buffer, written into both nibble
  fields) and `UVD_LMI_EXT40_ADDR` (bits 39:32, with 0x9 << 16 and bit 31 set). In the first CS pass the kernel therefore places
  message and feedback buffers in the VCPU buffer's 256 MB segment and every other relocated buffer in the first 256 MB of its
  domain (contiguous when in VRAM).
- VCE before 4.0: VCE buffer addresses in IBs are 32-bit offsets with a 40-bit base; the kernel forces every relocated buffer into
  the low 4 GiB, or entirely above an offset, so that `addr_lo/hi` pairs fit (the `fpfn`/`lpfn` placement in the CS checker).
- VCE 3.x+ in VM mode and all VCN: full 64-bit (48-bit used) VM addresses.

### 9.2 VCPU windows

UVD 5.0 to 7.x: cache windows relative to `UVD_LMI_VCPU_CACHE_64BIT_BAR` = the VCPU buffer address; `OFFSETn` = offset >> 3, sizes in
bytes. UVD 3.1 and 4.2 have no 64-bit BAR: they program absolute addresses, `OFFSETn` = (buffer address + offset) >> 3, and sizes
>> 3:

| Window | Offset | Size |
|---|---|---|
| 0 (firmware) | 256 (`OFFSET0` = 256 >> 3) | page_align(ucode_size + 8) - 256 |
| 1 (heap) | after window 0 | `AMDGPU_UVD_HEAP_SIZE` = 256 KiB |
| 2 (stack + sessions) | after window 1 | `AMDGPU_UVD_STACK_SIZE` (200 KiB) + `AMDGPU_UVD_SESSION_SIZE` (50 KiB) x max sessions (10 or 40) |

Then `UVD_UDEC_ADDR_CONFIG`, `UVD_UDEC_DB_ADDR_CONFIG`, `UVD_UDEC_DBW_ADDR_CONFIG` = `GB_ADDR_CONFIG` (UVD 7: `UVD_GFX9_ADDR_CONFIG`),
and `UVD_GP_SCRATCH4` = max sessions (UVD 6/7: tells the firmware how many sessions fit).

VCN (all versions):

| Window | Base register | Offset | Size |
|---|---|---|---|
| 0 (firmware) | `UVD_LMI_VCPU_CACHE_64BIT_BAR` = PSP TMR address of the image (PSP load), or the VCPU buffer | 0 (PSP), or 256 >> 3 | page_align(ucode_size + 4) (VCN 2/3), page_align(ucode_size + 8) (VCN 4+) |
| 1 (stack) | `UVD_LMI_VCPU_CACHE1_64BIT_BAR` = VCPU buffer + firmware part (0 for PSP) | 0 | `AMDGPU_VCN_STACK_SIZE` = 128 KiB |
| 2 (context) | `UVD_LMI_VCPU_CACHE2_64BIT_BAR` = after the stack | 0 | `AMDGPU_VCN_CONTEXT_SIZE` = 512 KiB |
| NC0 (shared) | `UVD_LMI_VCPU_NC0_64BIT_BAR` = fw_shared buffer | `UVD_VCPU_NONCACHE_OFFSET0` = 0 | page_align(sizeof fw_shared) (+ log) |

VCN also writes `UVD_GFX10_ADDR_CONFIG` (VCN 2+) or `UVD_GFX8_ADDR_CONFIG` (VCN 1.0) = `GB_ADDR_CONFIG`. VCE windows are in 7.5.

### 9.3 Surface layouts the engines accept

- UVD before Vega: decode targets in linear, 1D-tiled or 2D-tiled GFX6-8 layouts (`RUVD_TILE_*`, `RUVD_ARRAY_MODE_*` in the message,
  with bank width/height, macro tile aspect, and the tile split given per surface). NV12 targets: luma then chroma planes, pitch
  aligned to 16 (luma), DPB alignment 16 bytes (32 from Vega).
- UVD 7 / VCN 1-3: "GFX9/GFX10 swizzle" layouts given through `swizzle_mode` and `array_mode` fields of the decode target and DPB
  descriptors; VCN 4/5: "GFX11" addressing (Mesa selects `RDECODE_ARRAY_MODE_ADDRLIB_SEL_GFX9/10/11` per version: GFX10 for VCN 1-3,
  GFX9 for 4.0.3 and 5.0.1, GFX11 for other 4.x/5.x).
- DPB and context buffers: VCN DPB alignment 32 bytes before VCN 2 or for widths <= 32, 64 on VCN 5, 64 for HEVC 10-bit, VP9 and AV1.
- Context sizes Mesa allocates (per stream, bytes; `wmb`, `hmb` = width, height in 16-pixel macroblocks; refs = DPB size):
  - AVC: refs x align(wmb x hmb x 192, 256).
  - HEVC 8-bit: ((w + 255)/16) x ((h + 255)/16) x 16 x refs + 52 KiB (the kernel checks the same for UVD, section 10.4).
  - HEVC 10-bit (64x64 CTBs assumed): with w, h aligned to 16, wctb = ceil(w / 64), hctb = ceil(h / 64), row = align(wctb x 16 x
    16, 256) (16 blocks of 16x16 per CTB, 16 bytes each), m = ceil(h x 8 / 2048); size = refs x row x hctb + 4096 / 16 x (32 + 64) +
    2 x (m x 2 x 2048 + 1024).
  - VP9: 2304 x 5 bytes of probability context, plus on VCN 2.0 and later 32 x 2 x 128 x 68 (SRE collocated) + 9 x 64 x 2 x 128 x 68
    (SMP collocated) + 8 x 2 x 2 x 8192 (SDB left tile); before VCN 2.0 32 x 2 x 64 x 64 + 9 x 64 x 2 x 64 x 64 + 8 x 2 x 4096; plus
    8 x 2 x 4096 for 10-bit.
  - AV1: fixed, independent of the stream. With F = the frame-context size (sizeof the AV1 frame context rounded up to 2048: 22528
    bytes for AV1 version 0, used on VCN 3.x; 20480 bytes for versions 1 and 2), the base is 13 x F + 9 x 64 x 34 x 512 + 9 x 64 x 34
    x 256 x 5. The super-block buffers use pitch p64 = align(32 x 68, 256) x 2 = 4608 and p128 = align(32 x 34, 256) x 2 = 2560 and
    a loop-filter part LF = max(p64 x 27, p128 x 47). Version 2 (VCN 5.x) adds (LF + 68 x align(80 x 3 x 32, 256)) x 2 + 68 x 512;
    versions 0 and 1 add (LF + max(p64 x 51, p128 x 97) + max(p64 x 21, p128 x 37) + max(p64 x 6, p128 x 10)) x 2 + 68 x 512. Results:
    36 416 512 bytes (version 0), 36 389 888 (version 1, VCN 4.x), 36 688 896 (version 2, VCN 5.x). Mesa picks version 1 for VCN 4.0.x
    and 4.0.3, version 2 for 5.0.0, 5.0.1, 5.0.2 and 5.3.0.
  - Every session buffer adds 128 KiB of session context (`RDECODE_SESSION_CONTEXT_SIZE`) to the codec context.
- JPEG targets: Y and UV planes with pitch in units of 16 bytes (JPEG 1-2) or bytes (JPEG 3 format conversion), tiling given by
  `JPEG_DEC_Y_GFX10_TILING_SURFACE` / `UV` `SWIZZLE_MODE` and `JPEG_DEC_ADDR_MODE`.
- Encoder input (VCE, VCN): NV12 or P010 (VCN 2+). Session width and height are aligned to Mesa's per-codec capabilities
  (`ac_video.c`):

  | Engine / codec | Width alignment | Height alignment |
  |---|---|---|
  | VCE (H.264) | 16 | 16 |
  | UVD-ENC (HEVC) | 64 | 16 |
  | VCN H.264 (all) | 16 | 16 |
  | VCN HEVC (all) | 64 | 16 |
  | VCN AV1, VCN 4.x | 64 | 16 |
  | VCN AV1, VCN 5.0.x | 8 | 2 |
  | VCN AV1, VCN 5.3 | 1 | 1 |

  For AV1 with a height alignment of 16, a height that is a multiple of 8 but not of 16 is aligned to 16 after adding 2.
  igt-gpu-tools' VCE and UVD-ENC tests align the input pitch to 256 bytes on Vega (`AMDGPU_FAMILY_AI`) and later and to 16 before,
  with height aligned to 16.
- Encoder reconstructed pictures (Mesa `radeon_vcn_enc.c`): the alignment unit is 16 for H.264 and 64 for HEVC/AV1; pitch =
  align(aligned width, 256); luma size = align(pitch x max(256, aligned height), 256), chroma = luma / 2 (aligned), both doubled for
  10-bit; H.264 colocated buffer = (align(width / 16, 64) / 2) x (height / 16) bytes when B frames are used. Pre-encode copies at
  1/scale: pitch = align(w / scale, 256), height = max(align(h / scale), 256), input pitch = the full pitch when the firmware needs
  the "preenc pitch" workaround. Buffer order before VCN 5: colocated, two-pass search-centre map, three pre-encode RGB planes, AV1
  super-block context (947 200 bytes), then each reconstructed picture and its pre-encode copy (AV1 adds a 22 528-byte CDF table and
  a 1536-byte CDEF context per picture). VCN 5: the DPB holds the AV1 context, pre-encode planes and pictures (chroma pitch = pitch /
  2); a separate metadata buffer holds the search map and, per picture, 1024 bytes of metadata, the H.264 colocated buffer and the
  AV1 CDF and CDEF contexts. Search-centre map: (pre x 4 + full) x 4 bytes for H.264 without B frames and (pre x 52 + full) x 4
  otherwise before VCN 5, full x 8 or full x 24 after 5.0.0, where full and pre count search units of the full and quarter-size
  picture.

## 10. Command submission

### 10.1 Rings and common rules

| Ring | Format | Alignment (dwords) | Write pointer | Read pointer |
|---|---|---|---|---|
| UVD / VCN 1-3 decode | type-0 register writes (10.2) | 16 (`0xf` mask) | `UVD_RBC_RB_WPTR` or doorbell | `UVD_RBC_RB_RPTR` |
| UVD-ENC, VCE, VCN 1-3 encode, VCN 4+ unified | command words (10.5) | 64 (`0x3f` mask) for VCN, VCE 4 and UVD-ENC; VCE 1-3 physical 16 (`0xf`); VCE 3 VM mode 32 (`0x1f`) | `UVD_RB_WPTR(2)`, `VCE_RB_WPTR(2,3)` or doorbell | `*_RPTR` |
| JPEG | PACKETJ (10.8) | 16 | `UVD_JRBC_RB_WPTR` or doorbell | `UVD_JRBC_RB_RPTR` |

All pointers are in dwords. Pad to the alignment with NOPs: decode ring `PACKET0(UVD_NO_OP, 0), 0` pairs (VCN: the internal NOP
offset); encode rings `VCN_ENC_CMD_NO_OP` (0); JPEG `PACKETJ(0, 0, 0, TYPE6)` = 0x60000000.

### 10.2 UVD / VCN 1-3 decode ring: register-write packets

Packet header (type 0): `PACKET0(reg, n)` = `(reg & 0xFFFF) | ((n & 0x3FFF) << 16)`, bits 31:30 = 0, followed by `n + 1` value
dwords written to consecutive registers. The decoder uses `n = 0` everywhere. A type-2 packet (0x80000000) is a one-dword filler.
`reg` is the dword offset (UVD: the MMIO dword offset; VCN: the VCPU-internal offset, for example on VCN 2.5+ `GPCOM_VCPU_CMD`
0x0f, `DATA0` 0x10, `DATA1` 0x11, `CONTEXT_ID` 0x27, `NO_OP` 0x29; on VCN 2.0 `CONTEXT_ID` 0x1fd, `NO_OP` 0x53f; `SCRATCH9` 0xc01d on
both; the full per-version lists are the `*_INTERNAL_OFFSET` constants in [VideoCodecs.Registers.md](VideoCodecs.Registers.md)).

GPCOM commands (written to `UVD_GPCOM_VCPU_CMD`; on VCN, `(VCN_DEC_KMD_CMD | (cmd << 1))` where `VCN_DEC_KMD_CMD` = 0x80000000):

| Command | UVD value | VCN cmd | Data |
|---|---|---|---|
| fence | 0 | `VCN_DEC_CMD_FENCE` 0 | `CONTEXT_ID` = seq, `DATA0` = address bits 31:0, `DATA1` = address bits 39:32 (& 0xff) |
| trap (raise interrupt) | 2 | `VCN_DEC_CMD_TRAP` 1 | `DATA0` = 0, `DATA1` = 0 |
| register write | 8 | `VCN_DEC_CMD_WRITE_REG` 4 | `DATA0` = register byte address (`reg << 2`), `DATA1` = value |
| register wait | 0xC | `VCN_DEC_CMD_REG_READ_COND_WAIT` 6 | `DATA0` = `reg << 2`, `DATA1` = value, `GP_SCRATCH8` = mask |
| memory wait | 0xE | - | (unused) |
| packet start | - | `VCN_DEC_CMD_PACKET_START` 0xa | `DATA0` = 0 |
| packet end | - | `VCN_DEC_CMD_PACKET_END` 0xb | |

Ring sequences (VCN 2.0; UVD the same with UVD values and without start/end):

- Begin a submission: `PACKET0(DATA0), 0, PACKET0(CMD), 0x80000000 | (0xa << 1)`.
- IB: `PACKET0(IB_VMID), vmid, PACKET0(IB_BAR_LOW), addr lo, PACKET0(IB_BAR_HIGH), addr hi, PACKET0(IB_SIZE), length in dwords`.
- Fence: `PACKET0(CONTEXT_ID), seq, PACKET0(DATA0), addr lo, PACKET0(DATA1), addr hi & 0xff, PACKET0(CMD), KMD | (FENCE << 1),
  PACKET0(DATA0), 0, PACKET0(DATA1), 0, PACKET0(CMD), KMD | (TRAP << 1)`.
- End: `PACKET0(CMD), 0x80000000 | (0xb << 1)`.

The fence write is a 32-bit `seq` to the 40-bit address. Fences on these rings carry no 64-bit flag.

### 10.3 VM flush and register writes from rings

The GPU's VM invalidation for an engine ring is the generic sequence of the memory hub (see [AmdgpuCore.md](AmdgpuCore.md)),
emitted as register writes in the engine's own format, then a wait: write the page-directory address and invalidate request
registers of the hub for the VMID, then wait until `ctx0_ptb_addr_lo32 + vmid * ctx_addr_distance` reads back the lower 32 bits of
the new page-directory address (mask 0xffffffff). UVD 6 encode rings and VCE 3 have dedicated commands instead: `UPDATE_PTB`
(0x107: vmid, pd_addr >> 12) and `FLUSH_TLB` (0x108: vmid).

### 10.4 Decode IB format and the kernel's checks (UVD and VCN 1-3)

The user IB is a list of type-0 packets that pass buffer addresses to the firmware: for each buffer, `PACKET0(DATA0), addr lo,
PACKET0(DATA1), addr hi, PACKET0(CMD), cmd << 1`, ending with `PACKET0(ENGINE_CNTL), 1` (start the decode). Mesa's register
addresses (PACKET0 takes the byte address >> 2):

| Engine | CMD | DATA0 | DATA1 | DATA2 | ENGINE_CNTL |
|---|---|---|---|---|---|
| UVD (pre-SOC15) | byte 0xEF0C | 0xEF10 | 0xEF14 | - | 0xEF18 |
| UVD 7 / VCN 1.0 | byte 0x2070C | 0x20710 | 0x20714 | - | 0x20718 |
| VCN 2.0 | dword 0x503 | 0x504 | 0x505 | 0x54C | 0x506 |
| VCN 2.5, 2.6, 3.x | internal byte 0x3C | 0x40 | 0x44 | 0x1A0 | 0x9B4 |

Command codes (`cmd`; table in [VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md)): message 0, DPB 1, decoding target 2,
feedback 3, probability table 4 (VCN), session context 5, bitstream 0x100, IT scaling table 0x204, context 0x206, subsample 0x700
(VCN), write memory 0x800 (VCN 2+). Write memory stores a 32-bit value: `PACKET0(DATA0), addr lo, PACKET0(DATA1), addr hi,
PACKET0(DATA2), value, PACKET0(CMD), 0x800 << 1` (only where a DATA2 register exists).

On UVD the kernel parses the IB in physical mode (no VM) and patches addresses:

- IB length a multiple of 16 dwords.
- Only type-0 and type-2 packets; type-0 may only name `DATA0`, `DATA1`, `CMD`, `ENGINE_CNTL`, `NO_OP`.
- Each `CMD` write relocates the buffer address held in the preceding `DATA0`/`DATA1` to the physical address of the user's buffer
  and checks the size against the minimums: message 3556 bytes, feedback 2048, IT scaling 992, DPB and target and context computed
  from the message (below). Commands other than 0-3, 0x100, 0x204 and 0x206 are rejected.
- A message command must come first. The message must be 64-byte aligned.
- Message types: create (0) allocates a session slot for `handle = msg[2]` (non-zero, unique; up to 10 or 40); decode (1) checks
  the handle belongs to the same file; destroy (2) frees it.
- Decode message checks (`msg[4]` stream type, `msg[6]` width, `msg[7]` height, `msg[9]` DPB size, `msg[28]` pitch): 16 <= width,
  height <= 4096; pitch >= width and <= 4096; image = align(w x h x 3/2, 1024). DPB minimum per codec:
  - H.264 (0): refs = ((msg[61] >> 16) & 0xff) + 1 (<= 17); image x refs + wmb x hmb x refs x 192 + wmb x hmb x 32 (`hmb` = align(h/16, 2)).
  - VC1 (1): image x 3 + wmb x hmb x 128 + wmb x 64 + wmb x 128 + align(max(wmb, hmb) x 7 x 16, 64).
  - MPEG2 (3): image x 3. MPEG4 (4): image x 3 + wmb x hmb x 64 + align(wmb x hmb x 32, 64).
  - H.264 perf (7): as H.264; when the firmware has a context buffer, the macroblock context moves into the context buffer minimum
    (wmb x hmb x refs x 192) and the IT surface is dropped.
  - MJPEG (8): 0.
  - HEVC (16): image = align(align16(w) x align16(h) x 3/2, 256); refs = (msg[59] & 0xff) + 2 (<= 17); DPB = image x refs; context
    = ((w + 255)/16) x ((h + 255)/16) x 16 x refs + 52 KiB.
  - Decoding target minimum = pitch x height x 3/2.

VCN 1-3 decode IBs run in VM mode and are never rewritten. The kernel still looks at some of them:

- VCN 1.0, secure (TMZ) IBs only: for every `PACKET0(GPCOM_VCPU_CMD)` it takes the message address from the preceding
  `DATA0`/`DATA1` writes, requires 8-byte alignment, and if the message buffer is an encrypted BO moves it to VRAM.
- VCN 3.0 decode rings and VCN 4.0 unified rings of instance 1 and up: the message or session is read to steer the job to
  instance 0 when needed (10.9). Rings of instance 0 are not inspected. A malformed message fails the submission.
- VCN 2.x: no inspection.

### 10.5 VCE-style rings (VCE, UVD-ENC, VCN encode, VCN 4+ unified)

Command words, each followed by its arguments:

| Command | Value | Arguments |
|---|---|---|
| `NO_OP` | 0 | - |
| `END` | 1 | - (ring test: the read pointer moves past it) |
| `IB` | 2 | VCE: addr lo, addr hi, length dwords. VCN encode: vmid, addr lo, addr hi, length dwords |
| `FENCE` | 3 | addr lo, addr hi, seq |
| `TRAP` | 4 | - |
| `IB_AUTO` | 5 | (VCE, unused) |
| `SEMAPHORE` | 6 | (VCE, unused) |
| `IB_VM` | 0x102 | vmid, addr lo, addr hi, length (VCE 3/4 VM mode, UVD-ENC) |
| `WAIT_GE` | 0x106 | (unused) |
| `UPDATE_PTB` | 0x107 | vmid, pd address >> 12 |
| `FLUSH_TLB` | 0x108 | vmid |
| `REG_WRITE` | 0x109 (VCE 4) / 0xb (VCN) | `reg << 2`, value |
| `REG_WAIT` | 0x10a (VCE 4) / 0xc (VCN) | `reg << 2`, mask, value |

Fence on these rings: `FENCE, addr lo, addr hi, seq, TRAP` (VCE also appends `END`). VCE without VM: `IB, lo, hi, len`; in VM mode
`IB_VM, vmid, lo, hi, len`. VCN: `IB, vmid, lo, hi, len`.

VCE IB format (user mode): a list of packets `[size in bytes][command id][payload]`; size >= 8 and a multiple of 4. The kernel walks
it (physical mode on VCE 1-3 without VM; VM mode with `parse_cs_vm`) and enforces sessions: the IB must start with a session packet
(0x00000001, handle) followed by commands of that session. Recognised ids: session 1, task info 2, create 0x01000001, destroy
0x02000001, encode 0x03000001, config extension 0x04000001, pic control 0x04000002, rate control 0x04000005, motion estimation
0x04000007, RDO 0x04000008, VUI 0x04000009, context buffer 0x05000001, auxiliary buffer 0x05000002, bitstream buffer 0x05000004,
feedback buffer 0x05000005, clock table 0x05000009, hw config 0x0500000c (Kaveri, Mullins, Carrizo only), MV buffer 0x0500000d.
Physical-mode relocations: encode luma at dwords 9/10 and chroma at 11/12 (size = luma pitch x height x 8 + chroma pitch x
height x 4 from the create packet's dwords 8, 9, 10 or the encode packet's 13, 14, 15), context buffer dwords 2/3 (size x 2),
bitstream 2/3 (size from dword 4), feedback 2/3 (4096 bytes), MV buffer 2/3 and 7/8. At most 16 sessions; a create without a free
slot fails; a session that is not created in the same IB in which it appears first fails.

The packets themselves, dword by dword, are in [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md) part 3 (`radeon_vce.c`).

### 10.6 VCN encode IBs (VCN 1-3 encode ring, VCN 4+ unified ring)

A VCN encode IB is a list of packets `[size in bytes][parameter id][payload]`. A task has this shape (the full per-generation order
and each packet's dword layout are in [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md)):

1. Session info (id 1): firmware interface version (major << 16 | minor; 1.9 on VCN 1.0, 1.20 or 1.30 on VCN 2/3 depending on
   firmware, 1.15 on VCN 4, 1.10 on VCN 5 (versions as Mesa sends them), and the session buffer address (hi, lo) plus the engine
   type (encode = 1).
2. Task info (id 2): total size of the task, task id, `allowed_max_num_feedbacks`.
3. One or more operations: `OP_INITIALIZE` (0x01000001), `OP_CLOSE_SESSION` (0x01000002), `OP_ENCODE` (0x01000003),
   `OP_INIT_RC` (0x01000004), `OP_INIT_RC_VBV_BUFFER_LEVEL` (0x01000005), `OP_SET_SPEED/BALANCE/QUALITY/HIGH_QUALITY_ENCODING_MODE`
   (0x01000006 to 0x01000009); interleaved with parameter packets (session init, layer control, rate control, quality, slice and
   spec-misc, deblocking, slice header template, encode params, context, bitstream, feedback, intra refresh, QP map, input/output
   format, statistics, metadata).
4. The operation packets carry no payload; their position decides which parameters apply.

Begin of stream: session info, task info, `OP_INITIALIZE`, session init, layer control, RC session init, the remaining
per-stream parameters, `OP_INIT_RC`,
`OP_INIT_RC_VBV_BUFFER_LEVEL`. Each frame: session info, task info, the per-picture packets, `OP_SET_*_ENCODING_MODE`, `OP_ENCODE`.
End: session info, task info, `OP_CLOSE_SESSION`.

Slice header template (H.264/HEVC/AV1 headers on VCN 1-3; "bitstream instructions" on VCN 4+): the driver writes the header bits
itself as a template of 16 dwords (bit-packed, MSB first, zero-padded), followed by 16 instruction pairs `(instruction, num_bits)`
that tell the firmware which template bits to copy and where to insert values it computes (first MB/CTB address, slice QP delta,
end). Instruction codes are `RENCODE_HEADER_INSTRUCTION_*`, `RENCODE_H264_HEADER_INSTRUCTION_*`, `RENCODE_HEVC_HEADER_INSTRUCTION_*`.

Feedback: the firmware writes a feedback buffer whose dword 1 is non-zero once the task finished with data; the bitstream size is
dword 6 - dword 8 (VCN). VCE: dword 4 - dword 9 when dword 1 is set. UVD-ENC: `radeon_uvd_enc_feedback_t` (`status` 0 = success,
size = `bitstream_size - extra_bytes`).

The VCN 4+ unified queue wraps the encode IB: engine-info packet (type 2 = encode, 10.7) at the start, the signature packet with a
checksum when enabled, then the packets above.

### 10.7 VCN 4+ unified queue IB

All IBs on VCN 4 and later start with:

| Dword | Value |
|---|---|
| 0 | 0x10 (packet size in bytes) |
| 1 | `RADEON_VCN_ENGINE_INFO` = 0x30000001 |
| 2 | engine type: 2 encode, 3 decode (`RADEON_VCN_ENGINE_TYPE_*`) |
| 3 | size in bytes of the whole IB from the start of this packet (filled in after the IB is built) |

A signature packet `{0x10, 0x30000002 (RADEON_VCN_SIGNATURE), checksum, number of dwords}` is also defined; Mesa's drivers do not
emit it (only its IB dumper decodes it). The Linux kernel's own unified-ring test IBs (`amdgpu_vcn.c`,
`amdgpu_vcn_unified_ring_ib_header`/`_ib_checksum`) and igt-gpu-tools (`lib/amdgpu/amd_vcn_shared.c`) both emit it first, before
the engine-info packet, with the same checksum; igt fills it after the IB is built:

1. n = number of dwords after the signature packet's own size field up to the end of the IB (that is, from the signature's dword 4,
   the engine-info packet, to the last dword).
2. Signature dword 3 = n; engine-info dword 3 = n x 4 (bytes).
3. Signature dword 2 = the 32-bit wrapping sum of those n dwords.

The kernel computes the same sum over its precomputed packet length (dword 3 = that length, engine-info dword 3 = length x 4). No
AMD source says whether the firmware requires or checks the signature; Mesa's unified-queue IBs run without it. Engine type 1 (`COMMON`) is used for IBs
that carry only common operations.

Decode on the unified queue: after the engine-info packet, a decode buffer package `{size = 8 + 132, RDECODE_IB_PARAM_DECODE_BUFFER
(1)}` then a 132-byte `rvcn_decode_buffer_t`: `valid_buf_flag` (OR of `RDECODE_CMDBUF_FLAGS_*`: message 1, DPB 2, bitstream 4,
target 8, feedback 0x10, IT scaling 0x200, context 0x800, probability table 0x1000, subsample 0x40000, session context 0x100000,
ref buffer 0x200000), then for each buffer its address hi and lo, plus `msg_buffer_address_*`, `dpb_*`, `target_*`, `session_contex_*`,
`bitstream_*`, `context_buffer_*`, `feedback_*`, `luma_hist_*`, `prob_tbl_*`, `sclr_coeff_*`, `it_sclr_table_*`, `sclr_target_*`,
`cenc_size_info_*`, `mpeg2_pic_param_*`, `mpeg2_mb_control_*`, `mpeg2_idct_coeff_*` (byte layout in
[VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md)). Other IB parameter types: query 2, predication 3, 64-bit fence 5,
timestamp 6, event 7, copy memory 8, write memory 9, feedback 0xA, dynamic reference list 0xC (VCN 5 DPB tier 3).

Common operations (engine type 1, each as a package `{package size in bytes, package type}` followed by its payload, inside its own
engine-info packet): write memory 0x33000001 `{dest addr lo, dest addr hi, data}`, timestamp 0x31000001 `{addr lo, addr hi}`, "resolve
input parameter layout" 0x31000007 `{map type, map width, map height, input address, input pitch, ...}`. Mesa uses write memory and
timestamp on the encode queue to signal completion values to memory.

### 10.8 JPEG ring and IBs

#### 10.8.1 PACKETJ

`PACKETJ(reg, res, cond, type)` = `(reg & 0x3FFFF) | ((res & 0x3F) << 18) | ((cond & 0xF) << 24) | ((type & 0xF) << 28)`, followed
by one value dword (types 0, 3, 4, 5) or none (types 6, 7 consume the value slot too; the driver always pairs header and value).
Types: 0 = register write, 2 = (with cond 0) wait setup, 3 = conditional (register read compared with `REF_DATA`, cond 3), 4 =
memory write trigger, 6 = NOP, 7 = trap. Conditions: 0 always, 3 read-and-compare. `reg` is the JPEG-internal dword offset
(0x4000-0x41ff) for registers of the JPEG block, or 0 with the address passed through `EXTERNAL_REG`.

#### 10.8.2 Kernel ring sequences (JPEG 2.0 offsets; JPEG 4.0.3 and 5.0.1 use their own internal offsets)

Internal offsets: `UVD_JRBC_EXTERNAL_REG_INTERNAL_OFFSET` 0x1bfff, `JRBC_DEC_EXTERNAL_REG_WRITE_ADDR` 0x18000 (the "write to the
address in EXTERNAL_REG" port), `GPCOM_CMD` 0x4029, `GPCOM_DATA0` 0x402a, `GPCOM_DATA1` 0x402b, `MEM_WR_64BIT_BAR_LOW/HIGH`
0x40ea/0x40eb, `IB_VMID` 0x40cf, `JPEG_VMID` 0x40d1, `IB_64BIT_BAR_LOW/HIGH` 0x40e8/0x40e9, `IB_SIZE` 0x4082, `MEM_RD_64BIT_BAR_LOW/
HIGH` 0x40ec/0x40ed, `COND_RD_TIMER` 0x4085, `REF_DATA` 0x4084, `JRBC_STATUS` 0x4089, `JPEG_PITCH` 0x401f, `SYS_INT/IH_CTRL` 0x4149.

- Fence: `DATA0 = seq`, `DATA1 = seq`, `MEM_WR_BAR_LOW = addr lo`, `MEM_WR_BAR_HIGH = addr hi`, `GPCOM_CMD = 8`, then
  `PACKETJ(GPCOM_CMD, 0, 0, TYPE4), 0` (perform the memory write), `PACKETJ(EXTERNAL_REG, 0, 0, TYPE0), 0x3fbc`, `PACKETJ(0x18000, 0,
  0, TYPE0), 1` (writes 1 to the register whose dword offset is 0x3fbc, i.e. byte 0x3fbc << 2), `PACKETJ(0, 0, 0, TYPE7), 0`
  (trap). No register header in Linux or Mesa names dword 0x3fbc and no source says what the write does; the JPEG 1.0 fence writes
  the same register the same way. This form (`jpeg_v2_0_dec_ring_emit_fence`) is used by JPEG 2.0, 2.5, 2.6, 3.0, 4.0 and 4.0.5.
  JPEG 4.0.3, 5.0.0, 5.0.1, 5.0.2 and 5.3 use `jpeg_v4_0_3_dec_ring_emit_fence` instead: the same `DATA0`, `DATA1`, `MEM_WR_BAR`,
  `GPCOM_CMD` = 8 and TYPE4 packet, then two NOPs (`PACKETJ(0, 0, 0, TYPE6), 0` twice) in place of the 0x3fbc write, then the
  trap. Keep the write on the versions whose driver emits it; whether it matters there is open (Needs a hardware test).
- IB: `IH_CTRL = vmid << IH_VMID`; `IB_VMID` = `vmid | vmid << 4 | vmid << 8`, or 0 when the ring has a CS checker (every
  JPEG 1.0 to 5.x ring: the kernel copies the user IB into a kernel buffer, checks it, and the IB fetch then runs in VMID 0);
  `JPEG_VMID` = `vmid | vmid << 4 | vmid << 8` always (the decoder's own buffer accesses stay in the user VM); `IB_BAR_LOW/HIGH`;
  `IB_SIZE = length`; `MEM_RD_BAR_LOW/HIGH = ring address` (a harmless
  read target); `PACKETJ(0, 0, 0, TYPE2), 0`; `COND_RD_TIMER = 0x01400200`; `REF_DATA = 2`; `PACKETJ(JRBC_STATUS, 0, 3, TYPE3), 2`
  (wait for job done).
- Register write from the ring: if `reg << 2` lies in byte range 0x10000-0x105ff (the JPEG block), write it directly with
  `PACKETJ(reg)`; otherwise `EXTERNAL_REG = reg << 2` then `PACKETJ(0x18000), value`. Register wait: `COND_RD_TIMER = 0x01400200`,
  `REF_DATA = value`, then a TYPE3 cond-3 packet on the register (direct) or through `EXTERNAL_REG`.
- Submission start/end (VCN 2+, needed around every submission so the firmware knows the ring is busy): `EXTERNAL_REG = 0x68e04`,
  then `PACKETJ(0x18000), 0x80010000` (start) or `0x00010000` (end).

#### 10.8.3 User JPEG IBs

Mesa builds the JPEG decode as PACKETJ register writes in the user IB:

1. Soft reset of the decoder with handshakes (`JPEG_DEC_SOFT_RST` set, wait for `RESET_STATUS`, clear).
2. `LMI_JPEG_READ_64BIT_BAR_LOW/HIGH` = bitstream address.
3. `JPEG_RB_BASE` = 0, `JPEG_RB_SIZE` = 0xfffffff0, `JPEG_RB_WPTR` = bitstream size >> 2.
4. `JPEG_PITCH` and `JPEG_UV_PITCH` = target pitch >> 4 (JPEG 3+ with format conversion: in bytes).
5. Tiling: `JPEG_DEC_Y/UV_GFX10_TILING_SURFACE`, `JPEG_DEC_ADDR_MODE`, `JPEG_TILING_CTRL`, `JPEG_UV_TILING_CTRL`.
6. `LMI_JPEG_WRITE_64BIT_BAR_LOW/HIGH` = target address.
7. Output offsets: `JPEG_INDEX` / `JPEG_DATA` pairs (JPEG 1-2) or `JPEG_LUMA_BASE0_0`, `JPEG_CHROMA_BASE0_0`, `JPEG_CHROMAV_BASE0_0`
   (JPEG 3+).
8. Crop rectangle and format-conversion coefficients (JPEG 3+: `JPEG_DEC_*CROP*`, `JPEG_FC_*`).
9. `JPEG_OUTBUF_RPTR` = 0; `JPEG_OUTBUF_CNTL` = (0x1587 & ~0x180) | 0x80 | 0x40.
10. `JPEG_INT_EN` = 0xfffffffe.
11. `JPEG_CNTL` = 0x6 (start; | bit 24 crop; | bits 16 and 18 format conversion).
12. Wait until `JPEG_RB_RPTR` reaches the bitstream end and `JPEG_OUTBUF_WPTR` the output end (cond-read timer 0x01400200).
13. `JPEG_CNTL` = 0x4 (stop).

Mesa has three JPEG register sets: VER1 (VCN 1.0), VER2 (VCN 2-4 except 4.0.3), VER3 (VCN 4.0.3 and 5+). Their internal offsets
(`vcnipUVD_JPEG_*`, `vcnipUVD_JRBC_*`) are in the constants of [VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md).

The kernel checks every user JPEG IB (the rings of JPEG 2.0, 2.5, 2.6, 3.0, 4.0, 4.0.3, 4.0.5, 5.0.0, 5.0.1/5.0.2 and 5.3 all have
the checker; JPEG 1.0 has its own, 10.8.4): every PACKETJ must have res 0; type 0 needs cond 0 and a valid register; type 3 needs
cond 3 and a valid register; type 6 only as the exact NOP 0x60000000; anything else is rejected. Valid registers: 0x4000-0x41c2
except the atomic range 0x4120-0x412a.

#### 10.8.4 JPEG 1.0 (Raven) differences

JPEG 1.0 internal registers are at 0x8000-0x803f plus special registers from 0x8238; the "external register" rule uses byte ranges
0x1f800-0x21fff and 0x1e000-0x1e1ff for direct writes; the NOP is `PACKET0(0x81ff)`; and the ring has a patch area appended after the
ring proper that the ring re-executes on wrap: `MEM_RD_BAR = ring`, three memory reads, `RB_CNTL = 0x13`, `REF_DATA = 1`, a
conditional read, NOPs, `RB_RPTR = 0`, `RB_CNTL = 0x12`. The patch is exactly 64 dwords (the ring is allocated with 256 extra bytes
for it) and starts at dword wptr + `max_dw` x `amdgpu_sched_hw_submission`; the dword-by-dword layout is in
[VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 7.

JPEG 1.0 user IB check: every PACKETJ needs res 0 and cond 0. Registers 0x8000-0x803f are always allowed (for any type the checker
accepts). Outside that range: type 0 only for 0x8238/0x8239 (`LMI_JPEG_WRITE_64BIT_BAR` high/low), 0x825a/0x825b
(`LMI_JPEG_READ_64BIT_BAR` high/low), 0x8328 (`JPEG_CTX_INDEX`), 0x8329 (`JPEG_CTX_DATA`); type 1 only for 0x8329; type 3 only for
0x83a0 (`JPEG_SOFT_RESET`); type 6 only as the exact NOP. Anything else is rejected.

### 10.9 Instance steering (VCN 3.0, 4.0)

Only instance 0 of VCN 3.0 and 4.0.0 decodes AV1 (and on VCN 4, encodes AV1). Because the scheduler may pick either instance,
the kernel inspects each IB and pins the job to instance 0 when it needs it:

- VCN 3.0 decode ring: watch `DATA0`/`DATA1` writes and the `CMD` write with command 0 (message). Read the message at that address:
  it must be 8-byte aligned and at least 16 bytes; `msg[1]` total size, `msg[2]` number of buffers, `msg[3]` type (only type 0,
  `RDECODE_MSG_CREATE`, is inspected further; other messages pass); `msg[1]` / 4 must be >= 6 and leave room for
  `msg[2]` 4-dword entries after dword 6. For each index
  entry at `msg[6 + 4k]` (`message_id`, offset, size, filled) with `message_id` == 1 (create), read the codec at the create
  structure: H.264 perf (7), HEVC (0x10), VP9 (0x11) may run anywhere; any other codec forces instance 0, and fails with -EINVAL if
  instance 0 is harvested.
- VCN 4.0 unified ring: walk the IB packets (`[size bytes][id]`, stopping at a size below 8) for engine-info packets
  (`RADEON_VCN_ENGINE_INFO` = 0x30000001, engine type at packet dword 2). For decode (type 3), the decode buffer package's
  `valid_buf_flag` (packet dword 6, bit 0; if clear, stop) and message address hi/lo (dwords 7, 8) lead to the message, checked as
  above. For encode (type 2), a later session-init packet (id 3) with `encode_standard` (its dword 2) == 2 (AV1) pins to instance 0.
- Only rings of instance 1 and up are inspected (instance 0 can do everything).

### 10.10 Timeouts and ordering

Each ring has its own GPU scheduler with the default job timeout (see [AmdgpuCore.md](AmdgpuCore.md)). Encode and decode rings of
one instance execute independently; fences only order work within a ring. JPEG and VCN rings of one instance share power state: the
driver counts submissions on all of them before powering down.

## 11. Rendering and compute state

The video engines have no programmable pipeline. Their "state" is the per-session context the firmware keeps in
the session/context buffers and the per-picture message (decode) or parameter packets (encode).

Decode messages, in short (layouts in [VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md)):

- UVD: one `ruvd_msg` (3556 bytes) per command: `size`, `msg_type` (create 0, decode 1, destroy 2), `stream_handle`, then a union
  of create (`stream_type`, `width_in_samples`, `height_in_samples`, `dpb_size`) and decode (stream type, width, height, DPB size,
  bitstream size, target pitch and tiling, per-codec parameters `ruvd_h264`, `ruvd_h265`, `ruvd_vc1`, `ruvd_mpeg2`, `ruvd_mpeg4`,
  `ruvd_mjpeg`, and an extension area). Mesa sends DESTROY before CREATE on chips before Polaris (to clear a stale handle), uses
  stream type H264_PERF from Tonga on, and generates the 32-bit stream handle as bit-reverse(pid ^ time) ^ a counter.
- UVD decode IB order: session context (Polaris+), message, DPB, context (H.264 perf with context buffer), IT scaling (H.264 perf,
  HEVC), feedback, bitstream, decoding target, `ENGINE_CNTL` = 1. The feedback buffer's dword 0 must hold its size.
- VCN: a message header (`rvcn_dec_message_header_t`, 40 bytes: header size, total size, number of buffers, message type, stream
  handle, status report feedback number, then index entries of 16 bytes: message id, offset, size, filled) followed by the
  indexed blocks: decode (`rvcn_dec_message_decode_t`, 188 bytes), dynamic DPB, DRM/key blob, and the codec block (AVC 1124 bytes,
  HEVC 296, VP9 120, AV1 3584, MPEG2, VC1, MPEG4, JPEG). Message ids: create 1, decode 2, DRM 3, AVC 6, VC1 7, MPEG2 0xA, HEVC 0xD,
  VP9 0xE, dynamic DPB 0x10, AV1 0x11, key blob 0x14.
- VCN create: header + `rvcn_dec_message_create_t` (16 bytes: stream type, session flags, width, height); IB order: session context
  then message.
- VCN decode IB order: session context, message, DPB (DPB tiers 0-1), context (hardware context), IT scaling (AVC/HEVC) or
  probability table (VP9/AV1), subsample sizes (CENC), feedback (before VCN 4), bitstream, decoding target.
- `decode_flags`: dynamic DPB 1, PAL (picture-adaptive layout) 8, low latency 0x80, DPB resize 0x100, unified DT 0x200.
- DPB tiers: tier 1 (VCN up to 2.6, VP9): `dynamic_dpb` block with per-reference addresses; tier 2 (VCN 3+): `dynamic_dpb_t2` with
  luma/chroma addresses per reference; tier 3 (VCN 5, not for 12-bit): references passed through the dynamic reference list IB
  parameter. AV1 uses `RDECODE_AV1_VER_1` on VCN 4, `VER_2` on VCN 5.
- Session buffer: 128 KiB session context plus the hardware context; probability tables for VP9/AV1 are initialised from default
  tables (`ac_vcn_vp9_default.h`, `ac_vcn_av1_default.h`) by the driver before the first frame.
- Mesa's embedded buffer for each decode: 256-byte header, message (decode + dynamic DPB + DRM + key blob + codec), the IT or
  probability table at the next 256-byte boundary, the feedback (before VCN 4, 44-byte `rvcn_dec_feedback_header`), and the
  subsample area (2048 x 2 x 4 bytes) at a 256-byte boundary. Maximum command dwords: create 64, decode 512.

Encode parameters (all in [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md)): session init (standard H.264 0, HEVC 1,
AV1 2; aligned width/height; padding; pre-encode mode), layer control/select (temporal layers), rate control (method none/CBR/VBR/
QVBR..., target and peak bit rate, frame rate, VBV, min/max QP per picture type), quality params (VBAQ, scene change, two-pass
search center map, ...), spec-misc per codec, slice control, deblocking filter, intra refresh, QP map, input format (color volume,
bit depth, packing), output format, encode params (picture type, input picture address and pitch, reference and reconstructed
picture indices), context buffer (reconstructed picture slots with luma/chroma offsets, pre-encode buffers), bitstream buffer
(mode linear or ring, address, size), feedback (address, type, size, data size), statistics (VCN 4+), metadata (VCN 5).

### 11.1 Vulkan video (radv)

radv implements Vulkan video decode (H.264, H.265, VP9, AV1) and encode (H.264, H.265, AV1) on top of the same Mesa common code
(`ac_video_dec`, `ac_vcn_enc`) that radeonsi uses, so the messages and packets are those of sections 10.4 to 10.7 and the
companions. What radv does differently:

- Enabling: decode and encode are offered only when the queue can write memory from a command buffer (needed for
  `vkCmdSetEvent` on a video queue), as reported by Mesa's `ac_video.c`: VCN 5 and later through PCIe atomics; VCN 4 with encoder
  firmware minor >= 22, VCN 3 with >= 33, VCN 2 with >= 24; VCN 1 and UVD never. An experimental instance flag overrides this,
  which is the only way radv decodes on UVD (H.264 and H.265 through the same message code, with a single-buffer DPB sized by the
  common code). Encode checks the VCN encode queue only, so VCE and UVD-ENC are never used.
- Encoder interface version: radv writes a fixed `session_info.interface_version` per generation: VCN 1 1.15, VCN 2 1.20, VCN 3
  1.27, VCN 4 1.11, VCN 5 1.10 (major.minor, packed as in 8.3). radeonsi instead takes the smaller of its own minor (9, 20, 30, 15,
  10 for the same generations) and the firmware's `enc_minor`. A firmware older than radv's minor thus receives a newer interface
  version than it reports (the "Needs a hardware test" item on newer interface versions applies).
- `session_info` dword 5: the engine type (encode) before VCN 3, 0 from VCN 3 on (radeonsi does the same).
- `session_init`: radv fills only standard, aligned size and padding; every later field is 0 except, on VCN 4 only, the
  workaround word, which radv sets to 1 for AV1 encode on VCN 4.0.2, 4.0.5 and 4.0.6.
- Decode DPB tier: radv uses tier 2 when the decoder supports it, else tier 1, else tier 0; it never uses tier 3 (radeonsi does on
  VCN 5). With tier 2 every reference slot and the setup slot become reference surfaces; for AV1 the unused of the 8 reference
  slots are filled with the destination picture so the firmware always sees 8.
- Intra-only sessions (`maxDpbSlots` 0, and for AV1 only with film grain): radv creates a hidden DPB image of the maximum coded size
  and binds it as a separate session memory (bind index 2) and uses it as the current reference.
- Session memory bind indices: 0 session context (decode; alignment unconstrained, host-visible VRAM preferred when the driver must
  initialise it), 1 AV1 CDF store (encode), 2 intra-only DPB, 3 QP map (encode), 4 encode context.
- Video image alignment: width and height of decode images are aligned to at least 64 on VCN 2 and later when the profile list
  contains H.265 Main 10 (or no profile list is given), else to at least 32, on top of the alignment the Vulkan profile requires.
- Unified queue (VCN 4+): radv writes the engine-info package (size, `RADEON_VCN_ENGINE_INFO`, engine type, then the total size
  patched at the end) as in 10.7 and does not emit the signature package.

## 12. Display

Not applicable: the video engines have no display output. Decoded pictures are scanned out by the display engine, see
[DisplayCore.md](DisplayCore.md).

## 13. Video and other engines

This whole document covers the video engines. Decoded pictures are shown by the display engine, which this document does not
cover (see [DisplayCore.md](DisplayCore.md)); the surface layouts in section 9.3 are the ones it and the 3D engine share.
The VPE (video processing engine) on the same APUs scales, converts colour and blends decoded frames DRAM to DRAM; it has its own
discovery entry (VPE 6.1.x, 2.0, 2.2, 3.0), firmware (two F32 threads, PSP or direct load), ring (SDMA-like, doorbell, opcodes
NOP, VPE_DESC, PLANE_CFG, VPEP_CFG, INDIRECT, FENCE, TRAP, ...), interrupts (IH client 0x18) and SMU power messages. It is covered
in [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md). The AMD NPUs are out of scope.

## 14. Interrupts

- Enable: UVD `UVD_MASTINT_EN` (`VCPU_EN`, `SYS_EN`); UVD 7/VCN `UVD_SYS_INT_EN` (decode/encode bits; VCN 1.0 also `UVD_JRBC_EN`);
  VCE `VCE_SYS_INT_EN.VCE_SYS_INT_TRAP_INTERRUPT_EN`; JPEG `JPEG_SYS_INT_EN.DJRBC` (and per-ring enables on 4.0.3/5.0.1).
- Status and acknowledge: the TRAP command in the ring raises the interrupt; the IH entry identifies the ring (section 4.3). The
  driver's handler only processes fences of that ring (it reads the fence memory). UVD and VCN have no engine status register to
  clear for trap interrupts. VCE 3 clears the trap at the start of its handler by writing 1 to
  `VCE_SYS_INT_STATUS.VCE_SYS_INT_TRAP_INTERRUPT_INT` (write 1 to clear); VCE 1, 2 and 4 do not.
- Poison (RAS) interrupts on VCN 2.6, 4.0, 5.0: source 160 (VCN), 161 (JPEG decode), 162 (JPEG encode) signal that the engine read
  poisoned memory; the driver reports a RAS error and resets the engine.
- Order: the handler maps (client, source, ring id) to a ring and processes its fences; no further acknowledgement on the engine.

## 15. Power, clocks, thermal, reset

### 15.1 Clock gating

- UVD (VI): software clock gating through `UVD_CGC_CTRL` (dynamic mode, gate delay 1, off delay 4) and `UVD_CGC_GATE`,
  `UVD_SUVD_CGC_*`, plus medium-grain gating (MGCG) of memory via `UVD_CGC_MEM_CTRL` and `UVD_SUVD_CGC_CTRL` bits. Setting values per
  block are in [VideoCodecs.Registers.md](VideoCodecs.Registers.md) (fields listed for `UVD_CGC_CTRL`, `UVD_CGC_GATE`, `UVD_SUVD_CGC_GATE`).
- VCE: `VCE_CLOCK_GATING_A/B`, `VCE_UENC_CLOCK_GATING(_2)`, `VCE_UENC_REG_CLOCK_GATING`, `VCE_UENC_DMA_DCLK_CTRL`.
- VCN: `UVD_CGC_CTRL`, `UVD_CGC_GATE` (gate every sub-block: SYS, UDEC, MPEG2, REGS, RBC, LMI_MC, LMI_UMC, IDCT, MPRD, MPC, LBSI,
  LRBBM, UDEC_RE/CM/IT/DB/MP, WCB, VCPU, MMSCH), `UVD_SUVD_CGC_GATE/CTRL`; in DPG mode the dynamic settings are written through
  DPG SRAM.

### 15.2 Power gating (VCN static power gating, VCN 1.0, 2.0, 3.0, 4.0)

Each `UVD_PGFSM_CONFIG` field is 2 bits per tile (1 = power on, 2 = power off); `UVD_PGFSM_STATUS` has the same layout and reads
back the state. The tile set and the field positions (bit shift of each 2-bit field) differ per version:

| Version | Tiles (shift) |
|---|---|
| VCN 1.0, 2.0 | M 0, U 2, F 4, C 6, B 8, IL 10, IR 12, TD 14, TE 16, E 18, W 20 (driver writes W on VCN 1.0 only), J 22 (2.0) |
| VCN 3.0 | M 0, U 2, F 4, C 6, B 8, IRL 10, LM 12, TD 14, TE 16, E 18, AB 20, J 22, ATD 24, NA 26, NB 28 |
| VCN 4.0 | M 0, S 2, F 4, TC 6, B 8, TA 10, LM 12, TD 14, TE 16, E 18, AB 20, J 22, TB 24, NA 26, NB 28 |

Ungate (power the tiles up), with power gating supported:

| Version | Fields set to 1 | Fields set to 2 | Wait `UVD_PGFSM_STATUS` (mask) |
|---|---|---|---|
| VCN 1.0 | M, U | F, C, B, IL, IR, TD, TE, E, W | 0x2AAAA0 (0xFFFFFF) |
| VCN 2.0 | M, U | F, C, B, IL, IR, TD, TE, E | 0xAAAA0 (0xFFFFF) |
| VCN 3.0 | M, U, LM | F, C, B, IRL, TD, TE, E, AB, ATD, NA, NB | 0x2A2A8AA0 (0x3F3FFFFF) |
| VCN 4.0 | M, S, LM | F, TC, B, TA, TD, TE, E, AB, TB, NA, NB | 0x2A2A8AA0 (0x3F3FFFFF) |

Without power-gating support every listed field is written 1 and the wait is for 0 under 0xFFFFFFFF (VCN 4.0 instance 1 waits for
0x2200800 instead). J (JPEG) is left to the JPEG block. Then `UVD_POWER_STATUS` &= ~0x103 and |= 2 | `UVD_PG_EN` (bit 8): state
2 with power gating enabled.

Gate (power the tiles down): `UVD_POWER_STATUS` state = 1 (`UVD_POWER_STATUS_TILES_OFF`), every listed `UVD_PGFSM_CONFIG` field = 2,
wait for every listed `UVD_PGFSM_STATUS` field == 2.

VCN 2.5, 2.6, 4.0.3, 5.0.1 and 5.0.2 write no tile-power registers: tile power is the SMU's (`PowerDownVcn`/`PowerUpVcn`, see
[FirmwarePspSmu.md](FirmwarePspSmu.md)) and the driver only writes `UVD_POWER_STATUS`. VCN 4.0 does both (the SMU message and the
PGFSM writes above). VCN 4.0.5, 5.0.0 and 5.3 replace the PGFSM with `UVD_IPX_DLDO_CONFIG`/`UVD_IPX_DLDO_STATUS` (2-bit fields
per "ONO" island: ONO2-ONO5 are the VCN, ONO1 the JPEG; same 1 = on / 2 = off encoding, status bit 1 = off); the order and waits are
in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 4.1.

### 15.3 DPG pause (VCN 1-3)

The firmware gates the engine dynamically. Before writing ring registers while in DPG, the driver "pauses" it:

1. Wait `UVD_POWER_STATUS` == 1 (`UVD_POWER_STATUS__UVD_POWER_STATUS` field).
2. `UVD_DPG_PAUSE.NJ_PAUSE_DPG_REQ` = 1; wait for `NJ_PAUSE_DPG_ACK`.
3. `UVD_POWER_STATUS.STALL_DPG_POWER_UP` = 1.
4. Re-program the encode rings (base, size, rptr = wptr = 0) and set the decode write pointer from `UVD_SCRATCH2 & 0x7FFFFFFF`.
5. Clear `STALL_DPG_POWER_UP`; wait `UVD_POWER_STATUS` == 2.

Each wait uses the driver's generic register poll: up to 100 000 reads 1 us apart, the count restarting whenever the value
changes. Step 4 on VCN 2.0 wraps each ring's programming in the fw_shared `FW_QUEUE_RING_RESET` handshake of 7.6 (encode general
purpose, encode low latency, then decode). Unpause clears `NJ_PAUSE_DPG_REQ` (VCN 2.5 then waits for `UVD_POWER_STATUS` == 1). The
driver pauses while any encode fence is outstanding or an encode submission is in flight, and unpauses when only decode work
remains. From VCN 4 the firmware handles this itself and the driver only requests/acknowledges the pause (step 2) and waits for the
power status.

### 15.4 Stop

VCN without DPG:

1. Wait `UVD_STATUS` == IDLE (2) under mask 7 (the same on every VCN version, 1.0 to 5.0.2).
2. Wait `UVD_LMI_STATUS` for the clean bits (`VCPU_LMI_WRITE_CLEAN`, `READ_CLEAN`, `WRITE_CLEAN`, `UMC_READ_CLEAN_RAW`,
   `UMC_WRITE_CLEAN_RAW`).
3. `UVD_LMI_CTRL2.STALL_ARB_UMC` = 1; wait for `UVD_LMI_STATUS` UMC clean bits.
4. `UVD_VCPU_CNTL.CLK_EN` = 0.
5. `UVD_SOFT_RESET` LMI_UMC, then LMI, then VCPU soft reset = 1.
6. `UVD_STATUS` = 0.
7. Clock gating on; static power gating on.

VCN 4 also sets `UVD_RB_ARB_CTRL.VCPU_DIS` and `UVD_VCPU_CNTL.BLK_RST`, and sets fw_shared `sq.queue_mode |= FW_QUEUE_DPG_HOLD_OFF`
first. With DPG: unpause, wait `UVD_POWER_STATUS` == 1, wait for every ring's read pointer to equal its write pointer, clear
`UVD_POWER_STATUS.UVD_PG_MODE`.

### 15.5 Suspend, resume and hang recovery

- Suspend: wait for idle, stop the engine, power it off. For UVD and VCN the firmware's session state is in the VCPU buffer, so the
  driver copies the whole buffer to system memory:
  - UVD before Polaris: only if a session handle is open. Polaris and later: always.
  - VCN: always (per non-harvested instance).
  - After a RAS fatal interrupt the copy is skipped (UVD stores zeros, VCN saves nothing), and VCN also skips it during a PCIe DPC
    recovery, because the buffer is then corrupt.
- Resume: if a saved copy exists, write it back and drop it. Otherwise reload the firmware image at offset 0 (driver-loaded firmware
  only) and zero the rest of the buffer; UVD also force-completes its outstanding fences, since the sessions are gone.
- Idle power-down: 1 s after the last fence (`VCN_IDLE_TIMEOUT`, `UVD/VCE_IDLE_TIMEOUT` 1000 ms) the driver gates the engine and
  lowers its clocks; the next submission ungates it first.
- Hang: the GPU scheduler times the job out. Ring reset (the hung job's fence is completed with an error, the others resubmitted):
  - VCN 2.0, 2.5, 3.0 (separate decode/encode rings): stop the schedulers of all rings of the instance, stop and start the instance,
    then restart every ring; one engine reset affects all its rings. Under one per-instance lock.
  - VCN 4.0, 4.0.5, 5.0.0 (unified ring): stop and start that instance.
  - VCN 4.0.3, 5.0.1: the SMU resets the instance (`ResetVCN` with 1 << physical instance), then the driver re-initialises it and
    re-runs DPG start; the instance's JPEG rings are stopped first and restarted after. Offered only with the SMU capability, a
    minimum PSP SOS version and not on a VF; 5.0.2 has no per-queue reset. Steps, firmware thresholds and message ids:
    [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 5.3.
  - JPEG 2.0 to 5.x: stop and start the JPEG block; JPEG 4.0.3 and 5.0.1/5.0.2 reset the single core (7.9), holding the VCN
    instance's reset lock.
  - UVD, VCE and VCN 1.0 have no ring reset and need a full GPU reset (see [AmdgpuCore.md](AmdgpuCore.md)).
- VCE `VCE_SOFT_RESET.ECPU_SOFT_RESET`, UVD `SRBM_SOFT_RESET.SOFT_RESET_UVD` (pre-SOC15) reset the engine alone.

### 15.6 Thermal

No thermal controls on the engines themselves; clocks are limited by the SMU's DPM tables.

## 16. Quirks and workarounds

1. UVD 3.1: do not reprogram the firmware windows if `UVD_FW_START` is non-zero (the firmware is already validated; changing the
   windows breaks it until a full reset).
2. UVD before 5.0: 256 MB segment rule for every buffer, and message/feedback in the VCPU buffer's segment (section 9.1).
3. UVD: session count depends on firmware (10 before 1.80, 40 from 1.80).
4. UVD on Polaris 10/11/12 and VegaM: the encode rings exist only with firmware >= 1.130.16 (a firmware version of 0, before the
   image is parsed, counts as supported). The driver reads no separate encode fuse: on these dGPUs, when `CC_HARVEST_FUSES.UVD_DISABLE` (SMC
   space) is clear the encode rings exist on every SKU, and when it is set the whole UVD block (decode and encode) is skipped.
5. UVD H.264: use stream type H264_PERF (7) from Tonga on; the context buffer exists only with the firmware versions of 8.3.
6. VCE: two pipes share one set of ring registers; when pipe 0 is harvested program the rings through pipe 1.
7. VCE: the hw-config packet (0x0500000c) is only accepted on Kaveri, Mullins and Carrizo.
8. VCE before firmware 52: the create packet has no pre-encode fields; Mesa omits them.
9. Stoney and later VCE: three 40-bit BAR registers instead of one; `VCE_VCPU_CNTL` bit 21 must be cleared at start.
10. VCN 1.0: decode ring register checks (`UVD_REG_XX_MASK` = 0x10, `UVD_RBC_XX_IB_REG_CHECK` |= 3) must be programmed or IB register
    writes are blocked (assumed purpose; the sources give no reason). VCN 1.0 places them at 0x05ac/0x05ab, not 0x026c/0x026b.
11. VCN 2.0.3 (Cyan Skillfish) has no usable VCN; VCN 3.0.33 has no encode rings and no JPEG.
12. VCN 3.0 / 4.0.0: AV1 only on instance 0 (section 10.9).
13. VCN 4.0 DPG start writes `UVD_POWER_STATUS` = 1 first to avoid a hang when the engine was left in an unknown gate state.
14. VCN 4.0.2: fw_shared `drm_key_wa` with method 2 (DRM key injection workaround) is set.
15. VCN 4.0.3 / 5.0.1: register offsets must be normalized to the AID (offset & 0x1FFFF) in ring and SRAM writes when RRMT is off.
16. VCE 3.x: Fiji and Stoney are treated as having only pipe 0; Polaris and VegaM use only pipe 0 when the harvest fuse reads 0
    (section 1.2).
17. The decode ring's fence address is only 40 bits (`DATA1` = address bits 39:32).
18. VCN DPG: write `UVD_SCRATCH2` = wptr | 0x80000000 together with the write pointer, or the firmware loses the pointer after a
    power cycle.
19. VCE 1.0: the firmware copy length is `ucode_size_bytes - 8` (pointer size subtracted instead of the signature table size, 8.2).
20. VCE firmware older than 53.45 limits the whole GPU VM to 40 bits (8.3).
21. UVD 3.1/4.2 stop: register 0x3D49 bit 2 is cleared, a register absent from every header (Open gaps); keep the write. The
    `radeon` driver's stop does not write it.
22. VCN 2.0 under SR-IOV has one encode ring (two otherwise).
23. UVD 3.1/4.2: the VCPU, ring and windows use absolute 40-bit addresses through `UVD_LMI_EXT40_ADDR` index 7 (ring) and 9
    (VCPU), not the 64-bit BARs.

## 17. Kernel-to-user interface

From `include/uapi/drm/amdgpu_drm.h`:

- Hardware IP types for command submission (`AMDGPU_HW_IP_*`): UVD 3, VCE 4, UVD_ENC 5, VCN_DEC 6, VCN_ENC 7 (from VCN 4 also the
  unified queue for decode and encode), VCN_JPEG 8.
- `AMDGPU_INFO_HW_IP_INFO` / `AMDGPU_INFO_HW_IP_COUNT` per type: number of rings and instances, version, and IB alignment: start
  256 bytes for every video type; size alignment 64 bytes (UVD, VCN_DEC, VCN_JPEG) or 4 bytes (VCE, UVD_ENC, VCN_ENC).
- Firmware versions: `AMDGPU_INFO_FW_VERSION` with `AMDGPU_INFO_FW_UVD` (2), `AMDGPU_INFO_FW_VCE` (1), `AMDGPU_INFO_FW_VCN` (0x0e).
- VPE: `AMDGPU_HW_IP_VPE` (9), IB start alignment 256 bytes, size alignment 4 bytes; `AMDGPU_INFO_FW_VPE` (0x1c). See
  [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md) section 17.
- The `radeon` driver has no video query: user mode reads the VCE firmware version through `RADEON_INFO_VCE_FW_VERSION` and runs
  UVD/VCE IBs through `RADEON_CS_RING_UVD`/`RADEON_CS_RING_VCE`, checked as in [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md).
- `AMDGPU_INFO_NUM_HANDLES` (0x1C): UVD session count (max and used).
- `AMDGPU_INFO_VCE_CLOCK_TABLE` (0x1A): VCE clock states (sclk, mclk, eclk) for the encoder's rate control.
- `AMDGPU_INFO_VIDEO_CAPS` (0x21) with `AMDGPU_INFO_VIDEO_CAPS_DECODE` (0) or `_ENCODE` (1): returns `codec_info[8]` (index MPEG2 0,
  MPEG4 1, VC1 2, MPEG4_AVC 3, HEVC 4, JPEG 5, VP9 6, AV1 7), each `{valid, max_width, max_height, max_pixels_per_frame, max_level}`.
- The IB flag `AMDGPU_IB_FLAGS_*` has no video-specific bits; the decode-buffer IB parameter is `AMDGPU_VCN_IB_FLAG_DECODE_BUFFER`
  (kernel-side constant).

Design notes for our own interface: keep the per-engine queue types (decode, encode, JPEG) separate from the unified ring, so that
VCN 4+ can map both to one ring; enforce the session-handle and buffer-size checks for engines that run user IBs without VM (UVD,
VCE 1-3 in physical mode, every JPEG ring) exactly as in sections 10.4, 10.5, 10.8.3 and 10.8.4, since these engines otherwise
write anywhere.

## 18. Implementation checklist

1. IP discovery or chip table: find which engines and versions exist and which instances are harvested (`CC_UVD_HARVESTING`, VCE
   fuses, discovery harvest list).
2. Load firmware; parse the common header; decode the version word; choose session counts and feature flags (8.3).
3. Allocate the VCPU buffer (firmware + windows), fw_shared (VCN), rings, fence slots. Test: buffer addresses meet the 256 MB / 4 GiB
   rules on old parts.
4. Power up through the SMU; ungate (15.2). Test: `UVD_PGFSM_STATUS` reaches the expected value.
5. `mc_resume`; boot the VCPU; wait for the firmware report (7.3 to 7.8). Test: `UVD_STATUS & 2` / `VCE_STATUS` FW_LOADED within 1 s.
6. Program the rings. Ring tests:
   - Decode ring: write 0xCAFEDEAD to `UVD_SCRATCH9` (VCN: the instance's scratch9 at its MMIO offset), submit
     `PACKET0(scratch9 internal offset), 0xDEADBEEF`, poll the register for 0xDEADBEEF.
   - Encode/unified ring: note the read pointer, submit `END`, wait for the read pointer to move.
   - JPEG: write 0xCAFEDEAD to `UVD_JPEG_PITCH`, submit `PACKETJ(JPEG_PITCH internal), 0xABADCAFE`, poll for it.
7. Fences and interrupts: submit a fence + trap, check the IH entry arrives and the fence memory holds `seq`.
8. IB tests:
   - UVD/VCN 1-3 decode: build a create message and a destroy message for a dummy H.264 session in a kernel buffer and submit them as
     IBs (message command only); the fence must signal.
   - VCN 4+: the same messages wrapped in the unified-queue decode package.
   - Encode: a session-info, task-info, `OP_INITIALIZE`, `OP_CLOSE_SESSION` IB; VCE: session + create + destroy.
   - JPEG: an IB writing 0xDEADBEEF to `JPEG_PITCH` followed by NOPs (16 dwords).
9. Power management: idle power-down after 1 s, power-up on submit; DPG pause/unpause around encode work (VCN 1-3).
10. Command-stream checker for physical-address engines (UVD, VCE 1-3, JPEG in VMID 0).
11. User-mode: decode one H.264 and one HEVC stream (create, decode frames, destroy) comparing output with a software decoder; then
    VP9, AV1 (VCN 2+/3+), JPEG; encode H.264/HEVC/AV1 and decode the result.
12. Suspend/resume with an open session; hang recovery (VCN 2.0+ and JPEG ring reset, 15.5).
13. VPE on APUs that have it: follow the checklist in [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md) section 18.
14. Pre-GCN and SI/CIK through the `radeon` model: UVD PLL and VCE clocks, VCE 1.0 signature, the CS checker of
    [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md).

## 19. Open gaps

Every remaining gap is listed once, under the reason it stays open.

### No public source

- Register 0x3D49 (byte 0xF524; bit 2 cleared by the `amdgpu` UVD 3.1/4.2 stop) has no name or field description. Searched: every
  header under `drivers/gpu/drm/amd/include/asic_reg/` (the only 0x3d49 is an unrelated GC 9.4.3 register; `uvd_4_0_d.h` lists
  nothing after `UVD_MASTINT_EN` 0x3D40 in that range), the `radeon` headers (`r600d.h`, `rv770d.h`, `evergreend.h`, `sid.h`,
  `cikd.h`), AMD PAL's `si_ci_vi_merged_offset.h` (pal-18.40), Mesa, and a web search. It sits in the UVD VCPU/interrupt group
  between `UVD_MASTINT_EN` (0x3D40) and `UVD_FW_STATUS` (0x3D57). A driver only needs to repeat the write (quirk 21). Settle it on
  an SI or CIK board: read the register before and after UVD boot and stop, and check whether a stop without the write leaves the
  next start hanging.
- The firmware semantics of many encoder parameters (rate-control methods, quality presets) come only from the driver's emitters and
  the field names; no source documents their exact effect. Settle it by encoding a reference clip with each setting and comparing
  bitrate and quality against the request.
- PACKETJ types 2, 4 and 7 are described by how the drivers use them (wait setup, memory-write trigger, trap); no source defines
  their full semantics (Linux `soc15d.h` and igt-gpu-tools `amd_jpeg_shared.h` give only the numbers). A driver needs only the uses
  documented in 10.8.

### Not needed by a driver

- Products carrying VCN 5.0.2 and VCN 5.3.0 are not named in any source. Searched: the kernel ASIC tables
  (`Documentation/gpu/amdgpu/*-asic-info-table.csv`), `amdgpu_discovery.c`, Mesa `ac_gpu_info.c`, linux-firmware's file list
  (`vcn_5_3_0*.bin` only) and a web search. A driver selects the programming from the IP discovery version, not the product name.

- VPE gaps (6.1.2 and 3.0 without firmware or user-mode support; products per version; opcode 0xB, the VPE 2.0 reuse bit and the
  DPM mailbox, which need a hardware test; the untranscribed pipeline register programming) are listed, classified, in
  [VideoCodecs.Vpe.md](VideoCodecs.Vpe.md) section 19.

### Needs a hardware test

Sources document the expected behaviour (or the drivers' use of it), but only hardware can confirm it:

- `UVD_POWER_STATUS` state 3: only the VCN 2.5/2.6 non-DPG stop writes it ("anti-hang on" in the driver's words) and nothing reads
  it back. Write each state value on a VCN 2.x/3.x part with the engine idle and read `UVD_POWER_STATUS` and `UVD_PGFSM_STATUS`
  back (section 5).
- The MMSCH read-modify-write command: the UVD 7/VCN tables imply "mask bits are kept", two VCE 4 entries imply the opposite
  argument order ([VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 1.1). Run the VCE 4 table on a Vega 10 VF and read
  `VCE_SYS_INT_EN` and `VCE_STATUS` afterwards.
- The JPEG fence's write of 1 to dword 0x3fbc (JPEG 1.0 to 4.0.5; JPEG 4.0.3 and later replace it with two NOPs, 10.8.2): confirm,
  on a JPEG 2.0 to 4.0.5 part, whether omitting it changes the interrupt or a status register.
- Duplicate DPG SRAM records: the driver never produces them. Load an SRAM image with one register recorded twice on a VCN 2.x/3.x
  part and check the register's final value and whether the PSP accepts the image (7.7).
- An encoder `session_info.interface_version` newer than the firmware's `enc_minor`: submit one on VCN 2+ and read the feedback
  status and the ring state (8.3).
- The unified-queue signature checksum (10.7): the kernel's test IBs and igt-gpu-tools compute it as a 32-bit sum; check on VCN 4+
  whether a wrong checksum is rejected.
- The VCN 4.0.3/5.0.1 per-queue reset firmware thresholds and the `IPX_DLDO` island order (VideoCodecs.Sequences.md, sections 4
  and 5) come from the driver; run a forced hang and an idle gate/ungate cycle on those parts.
- radv's fixed encoder interface versions (11.1) against older firmware: run radv encode on a VCN 3 part whose firmware reports an
  `enc_minor` below 27 and check the feedback status.
- Mesa r600's VCE encoder cannot be created in the Mesa tree that was read ([VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) 3.3);
  the `radeon` VCE kernel path is therefore exercised only by the kernel's own IB test. Run that test on an Aruba or SI board
  with the TAHITI firmware.
- Nothing in this document has been run on hardware.
