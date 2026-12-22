# Qualcomm Adreno GMU, firmware and power (A6xx, A7xx, A8xx)

From A6xx on, an Adreno GPU is not powered or clocked by the host directly. A small Cortex-M3 microcontroller, the GPU Management
Unit (GMU), sits in the always-on CX domain next to the GPU. It turns the GX (graphics) rail and its clocks on and off, votes for
voltage corners and bus bandwidth through the SoC's RPMh resource manager, changes the GPU frequency, and collapses the GPU between
frames (IFPC). The host talks to it through register handshakes (OOB requests) and a shared-memory message protocol (HFI).

This document covers everything a driver needs before the first command buffer runs, and the power management that runs beside it:
the CP microcode (SQE) and GMU firmware images and how they are loaded, the GMU registers and boot, the HFI queues and messages,
RPMh voltage and bandwidth votes, OOB requests, frequency scaling, the zap shader and secure mode, hardware clock gating, IFPC,
the GMU-less "GMU wrapper" parts, and the CP crash dumper. The GPU itself (registers, command processor, rendering state) is in
[AdrenoA6xx.md](AdrenoA6xx.md), [AdrenoA7xx.md](AdrenoA7xx.md) and [AdrenoA8xx.md](AdrenoA8xx.md); packets are in
[AdrenoCommandStream.md](AdrenoCommandStream.md).

| Companion | Contents |
|---|---|
| [AdrenoGmu.Registers.md](AdrenoGmu.Registers.md) | Every GMU, AO, RSCC, PDC, CX_MISC and CX_DBGC register with fields, plus the GPU registers the sequences below use, at every generation's offset |
| [AdrenoGmu.Tables.md](AdrenoGmu.Tables.md) | Fixed HFI bandwidth tables per chip, the per-chip hardware clock-gating lists, GBIF CX lists, and the IFPC / power-up register lists |
| [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) | From Qualcomm's KGSL driver: GMU firmware metadata blocks, GMU address windows, the full HFI message set and reply codes, the virtual register bank, thermal table, hardware scheduling (HWSCHED) and the RGMU OOB protocol |
| [AdrenoGmu.Qrisc.md](AdrenoGmu.Qrisc.md) | SQE (QRisc) control and pipe registers, generated from Mesa's register database |

Conventions: register offsets are dword offsets unless written as "byte". "GPU register" means an offset in the GPU register block
(the `kgsl_3d0_reg_memory` resource); "GMU register" means an offset in the same numbering that lives in the GMU block (section 6.1).
Hex values are exact; nothing here has been checked on hardware.

## 1. Scope and identification

### 1.1 Chips

Every A6xx and later chip has one of three power-control arrangements:

| Arrangement | Chips | What the host does |
|---|---|---|
| Full GMU, HFI v1 ("legacy") | A630 family: A615, A618, A619, A630 (6XX_GEN1 chips that have a GMU) | Boots the GMU, talks HFI v1, drives SPTPRAC, GX rail and DCVS through registers |
| Full GMU, HFI v2 | A640/A680 (6XX_GEN2), A621/A623/A650 (GEN3), A660/A663/A690/7c3 (GEN4), all A7xx, all A8xx | Boots the GMU, talks HFI v2; the GMU firmware owns power sequencing |
| No GMU ("GMU wrapper") | A610, A702, A619 "holi" variant; A612 has a reduced "RGMU" that Linux handles the same way (KGSL runs its firmware, section 15.12) | Host drives GDSCs, clocks and OPPs directly; only the GMU register window is used |

Chips covered, with the firmware they need (names as requested from the firmware loader, normally under `qcom/`):

| Chip id | Name | Family | SQE | GMU | Zap shader | Notes |
|---|---|---|---|---|---|---|
| 0x06010000 | A610 | 6XX_GEN1 | a630_sqe.fw | none (wrapper) | a610_zap.mdt | |
| 0x06010200 | A612 | 6XX_GEN1 | a630_sqe.fw | a612_rgmu.bin | none | RGMU, wrapper path |
| 0x06010500 | A615 | 6XX_GEN1 | a630_sqe.fw | a630_gmu.bin | a615_zap.mdt | legacy HFI |
| 0x06010800 | A618 | 6XX_GEN1 | a630_sqe.fw | a630_gmu.bin | a615_zap.mbn on SoC `qcom,sm7150`, none otherwise | legacy HFI; the generic entry has no clock-gating list |
| 0x06010900, 0x06010901 | A619 | 6XX_GEN1 | a630_sqe.fw | a619_gmu.bin | a615_zap.mdt | legacy HFI; separate entries for SoCs `qcom,sm4350` (0x06010900) and `qcom,sm6375` (0x06010901) differ only in speed bins; holi variant is wrapper |
| 0x06020100 | A621 | 6XX_GEN3 | a650_sqe.fw | a621_gmu.bin | a620_zap.mbn | |
| 0x06020300 | A623 | 6XX_GEN3 | a650_sqe.fw | a623_gmu.bin | none | GMU bandwidth scaling (BCMs) |
| 0x06030001, 0x06030002 | A630 | 6XX_GEN1 | a630_sqe.fw | a630_gmu.bin | a630_zap.mdt | legacy HFI |
| 0x06030500 | Adreno 7c3 | 6XX_GEN4 | a660_sqe.fw | a660_gmu.bin | a660_zap.mbn | |
| 0x06040001 | A640 | 6XX_GEN2 | a630_sqe.fw | a640_gmu.bin | a640_zap.mdt | |
| 0x06050002 | A650 | 6XX_GEN3 | a650_sqe.fw | a650_gmu.bin | a650_zap.mdt | |
| 0x06060001 | A660 | 6XX_GEN4 | a660_sqe.fw | a660_gmu.bin | a660_zap.mdt | |
| 0x06060300 | A663 | 6XX_GEN4 | a660_sqe.fw | a663_gmu.bin | none | |
| 0x06080001 | A680 | 6XX_GEN2 | a630_sqe.fw | a640_gmu.bin | a640_zap.mdt | |
| 0x06090000 | A690 | 6XX_GEN4 | a660_sqe.fw | a660_gmu.bin | a690_zap.mdt | |
| 0x07000200, 0x07000400 | A702 | 6XX_GEN1 | a702_sqe.fw | none (wrapper) | a702_zap.mbn | A7xx-numbered, A6xx-like |
| 0x07030001 | A730 | 7XX_GEN1 | a730_sqe.fw | gmu_gen70000.bin | a730_zap.mdt | |
| 0x43020100 | A722 | 7XX_GEN1 | qcom/gen71700_sqe.fw | qcom/gen71700_gmu.bin | none | GMU chip id 0x07110000 |
| 0x43030c00 | (gen71500) | 7XX_GEN2 | gen71500_sqe.fw | gen71500_gmu.bin | none | GMU chip id 0x070f0000 |
| 0x43050a01 | A740 | 7XX_GEN2 | a740_sqe.fw | gmu_gen70200.bin | a740_zap.mdt | GMU chip id 0x07020100 |
| 0x43050c01 | X185 | 7XX_GEN2 | gen70500_sqe.fw | gen70500_gmu.bin | none | GMU chip id 0x07050001; IFPC |
| 0x43051401 | A750 | 7XX_GEN3 | gen70900_sqe.fw | gmu_gen70900.bin | gen70900_zap.mbn | GMU chip id 0x07090100; IFPC |
| 0x44010000 | A810 | 8XX_GEN1 | gen80300_sqe.fw | gen80300_gmu.bin | gen80300_zap.mbn | GMU chip id 0x08030000; 1 slice; IFPC; no AQE |
| 0x44050001 | A830 | 8XX_GEN1 | gen80000_sqe.fw | gen80000_gmu.bin | none | GMU chip id 0x08000100; AQE gen80000_aqe.fw; 3 slices; IFPC |
| 0x44060000 | (X285 family) | 8XX_GEN2 | gen80100_sqe.fw | gen80100_gmu.bin | none | GMU chip id 0x080a0000; AQE gen80100_aqe.fw; 3 slices; soft fuse; no IFPC |
| 0x44070001 | X285 | 8XX_GEN2 | gen80100_sqe.fw | gen80100_gmu.bin | none | GMU chip id 0x08010100; AQE gen80100_aqe.fw; 4 slices; soft fuse; CLX; no IFPC |
| 0x44050a01 | A840 | 8XX_GEN2 | gen80200_sqe.fw | gen80200_gmu.bin | none | GMU chip id 0x08020100; AQE gen80200_aqe.fw; 3 slices; IFPC; CLX |
| 0x44041400 | A845 | 8XX_GEN2 | gen81100_sqe.fw | gen81400_gmu.bin | none | GMU chip id 0x080e0000; AQE gen81100_aqe.fw; 3 slices; IFPC; thin-memory 14 |
| 0x44051401 | A850 | 8XX_GEN2 | gen81100_sqe.fw | gen81100_gmu.bin | none | GMU chip id 0x080b0100; AQE gen81100_aqe.fw; 3 slices; IFPC; thin-memory 14 |

"none" in the zap column means the catalog names no zap image; a device tree can still name one (section 8.6). The GMU chip id
in the notes is the value written to the GMU at boot instead of the derived value (section 7.4, step 9); every A8xx chip has one.
A catalog entry can also name a SoC (top-level machine compatible); such an entry only matches on that SoC, and the first matching
entry for a chip id wins, so the SoC-specific A618/A619 entries precede the generic ones.

### 1.2 Chip id

The GPU chip id is a 32-bit value `core << 24 | major << 16 | minor << 8 | patch`. It is read from the GPU node's compatible:
`qcom,adreno-XYZ.W` gives core X, major Y, minor Z, patch W; `qcom,adreno-%08x` (eight hex digits) is the id itself; older device
trees carry a `qcom,chipid` property. The A7xx-and-later ids in the 0x43xxxxxx/0x44xxxxxx range have no relation to the marketing
number.

Family groupings used below:

| Group | Members |
|---|---|
| A610 family | A610, A612, A702 |
| A615 family | A618, A619 |
| A630 family (legacy GMU) | 6XX_GEN1 chips with a GMU |
| A640 family | 6XX_GEN2 (A640, A680) |
| A650 family | 6XX_GEN3 and 6XX_GEN4 (A621, A623, A650, A660, A663, A690, 7c3) |
| A660 family | 6XX_GEN4 (A660, A663, A690, 7c3) |
| A740 family | 7XX_GEN2 and 7XX_GEN3 (A740, X185, A750, gen71500) |
| A750 family | 7XX_GEN3 |
| A850 family | A845, A850 |

### 1.3 Device-tree identification

| Node | Compatible | Notes |
|---|---|---|
| GMU | `qcom,adreno-gmu-<ver>` followed by `qcom,adreno-gmu`, e.g. `qcom,adreno-gmu-630.2` | Versions named in the binding: 615.0, 618.0, 623.0, 630.2, 635.0, 640.1, 650.2, 660.1, 663.0, 722.0, 730.1, 740.1, 750.1, x185.1, 810.0, 830.1, 840.1, x285.0, x290.1 (any `[6-8]NN.N` or `xNNN.N` matches the pattern) |
| GMU wrapper | `qcom,adreno-gmu-wrapper` | Register window only |
| RGMU | `qcom,adreno-rgmu-612.0` | Interrupts named `oob` and `gmu` (KGSL's binding: `qcom,gpu-rgmu`, interrupts `kgsl_oob` and `kgsl_rgmu`) |
| GPU | `qcom,adreno-XYZ.W` or `qcom,adreno-%08x`, plus `qcom,adreno` | Has a `qcom,gmu` phandle to the GMU node |

## 2. Sources

Linux (`drivers/gpu/drm/msm/`):

- `adreno/a6xx_gmu.c`, `adreno/a6xx_gmu.h`: GMU probe, boot, firmware load, RPMh, OOB, IFPC, slumber, ARC and BCM votes.
- `adreno/a6xx_hfi.c`, `adreno/a6xx_hfi.h`: HFI queues, message formats, fixed bandwidth tables.
- `adreno/a6xx_gpu.c`, `adreno/a6xx_gpu.h`, `adreno/a8xx_gpu.c`, `adreno/a6xx_preempt.c`, `adreno/a8xx_preempt.c`: SQE load and
  version check, CP init, zap/secure mode, clock gating, bus halt, reset, recovery, power-up register list, fenced writes.
- `adreno/a6xx_gpu_state.c`, `adreno/a6xx_gpu_state.h`: crash dumper, indexed debug registers, GMU snapshot.
- `adreno/adreno_gpu.c`, `adreno/adreno_gpu.h`, `adreno/adreno_device.c`: firmware lookup, zap shader loading, chip ids, quirks.
- `adreno/a6xx_catalog.c`, `adreno/a7xx_catalog.c`, `adreno/a8xx_catalog.c`: per-chip firmware names, BCMs, CLX and limits tables,
  clock-gating and register lists.
- `registers/adreno/a6xx_gmu.xml`, `registers/adreno/a6xx.xml`: register database.
- `msm_gpu_devfreq.c`, `msm_gpu.h`, `include/uapi/drm/msm_drm.h`: frequency governor, sysprof, user parameters.
- `Documentation/devicetree/bindings/display/msm/gmu.yaml`, `gpu.yaml`, `qcom,adreno-rgmu.yaml`: device-tree resources.

Mesa (`src/freedreno/`):

- `qrisc/README.rst`, `qrisc/qrisc.xml`, `qrisc/qrisc.h`, `qrisc/util.h`, `qrisc/util.c`, `qrisc/disasm.c`, `qrisc/emu.c`,
  `qrisc/emu-regs.c`: the SQE instruction set, firmware ids and image layout (this directory was formerly named `afuc`).
- `registers/adreno/adreno_control_regs.xml`, `registers/adreno/adreno_pipe_regs.xml`: SQE control and pipe registers.
- `registers/adreno/a6xx_gmu.xml`: same as the Linux copy except that it lacks `CX_GX_CPU_BUSY_IGN_AHB` (bit 30 of
  `GMU_CX_BUSY_STATUS`).
- `decode/crashdec.c`, `decode/crashdec-hfi.c`, `decode/snapshot.h`: crash-dump layout, SQE debug sections, HFI decoding.

Linux, outside `drm/msm`: `drivers/soc/qcom/rpmh-rsc.c` (TCS message-id bits used to decode the PDC commands in section 15.8).

Other sources (they may disagree with mainline; each fact taken from them says so where it is stated):

- Qualcomm KGSL, the vendor's downstream Adreno kernel driver: `reference/kgsl-gen8` (identical to
  `reference/qcom-graphics-kernel-lnx16`), commit `7f4e7b2763c099d927ae41f8209fa054a7f6891c` (2026-08), and
  `reference/qcom-graphics-kernel`, commit `25f92a7d331424887557f62bcf9755c353fd2398` (2022-11). Files: `kgsl_gmu_core.h`,
  `kgsl_gmu_core.c`, `kgsl_util.c`, `kgsl_util.h`, `adreno_hfi.h`, `adreno.h`, `adreno-gpulist.h`, `a6xx_reg.h`, `gen7_reg.h`,
  `gen8_reg.h`, `adreno_a6xx.c`, `adreno_a6xx_gmu.c`, `adreno_a6xx_hfi.c`, `adreno_a6xx_rgmu.c`, `adreno_a6xx_rgmu.h`,
  `adreno_a6xx_preempt.c`, `adreno_a6xx_snapshot.c`, `adreno_gen7.c`, `adreno_gen7_gmu.c`, `adreno_gen7_hfi.c`,
  `adreno_gen7_snapshot.c`, `adreno_gen8.c`, `adreno_gen8_gmu.c`, `adreno_gen8_hfi.c`, `adreno_gen8_hwsched_hfi.c`,
  `adreno_gen8_hwsched_hfi.h`, `adreno_gen8_hwsched.h`, `adreno_gen7_hwsched.c`, `adreno_gen7_hwsched_hfi.c`,
  `adreno_a6xx_hwsched_hfi.c`, `adreno_hwsched.c`, `adreno_debugfs.c`, `adreno.c`. Cited below as "KGSL". KGSL names chips by generation; the mapping to the chip
  ids of section 1.1 is in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md).

## 3. Hardware overview

```
              host CPU (AHB / register bus)
                 |                     |
   GPU register block            GMU register window  ------------- RSCC (GPU RSC) --- PDC --- RPMh (AOP)
   (CP/SQE, RBBM, GBIF, ...)     (CM3 control, HFI regs,                |                       |
        |                         AO block, power counters)            TCS commands        ARC rails (gfx, mx, cx,
        |                              |                                                    gmxc, gbx), BCM buses
   GX domain (gated, collapsible)   Cortex-M3 GMU (CX domain, always on while the GPU is in use)
        ^                              |  ITCM (instructions), DTCM (data)
        |____ GX GDSC, SPTP, clocks ___|  private IOMMU address space for HFI queues, logs, caches
```

- **CX domain**: the always-on part. It holds the GMU core, the "AO" (always-on) register block that keeps the AHB fence, the
  RSCC handshake and the host interrupt; CX_MISC (system cache control, fuses); the GBIF CX side.
- **GX domain**: the rendering GPU. It is powered by the GX GDSC and the gfx rail. On A6xx GEN1 it also has the SPTP (shader
  processor / texture pipe) power rail controlled by SPTPRAC.
- **GMU**: Cortex-M3. Its firmware runs from an ITCM and a DTCM that the host fills through the register window (at GMU dword
  offsets 0x1b400 and 0x1c400), plus, on newer chips, instruction and data caches backed by host memory in the GMU's own IOMMU
  address space.
- **RSCC / PDC**: the GPU's resource state coordinator. When the GMU sleeps, the PDC (power domain controller) sequencer sends the
  "off" TCS commands to RPMh; when it wakes, the "on" commands. On A6xx chips before the A650 family the host programs the PDC; on
  the A650 family and later, the always-on processor (AOP) owns it.
- **RPMh**: the SoC resource manager. GPU rails are voted as ARC corners (`gfx.lvl`, `mx.lvl`, `cx.lvl`, `gmxc.lvl`, `gbx.lvl`
  resources in the command database "cmd-db"); bus bandwidth as BCM votes (SH0, MC0, ACV for DDR; CN0 for the configuration NoC).
- **CP / SQE**: the command processor runs QRisc microcode. A6xx has one SQE (and, from A660, an LPAC SQE carried in the same
  image); A7xx splits the CP into BR, BV and LPAC processors loaded from one image; A8xx adds DDE processors and an AQE engine
  with its own image.

The host's view of power is a request/acknowledge model: before touching GX registers it asks the GMU (OOB "GPU set") to keep GX
on; when idle it sends "prepare slumber" and the GMU collapses everything; frequency changes are HFI messages.

## 4. Bus resources

### 4.1 GMU node

| Resource | Name | Present on | Contents |
|---|---|---|---|
| reg | `gmu` | all | GMU register window (CM3, HFI, AO, power counters, GPU clock controller). Binding example: 0x506a000, size 0x30000 (A630) |
| reg | `rscc` | A623, A635/A660/A663, A650, all A7xx | GPU RSC registers |
| reg | `gmu_pdc` | 615, 618, 623, 630, 635, 640, 650, 660, 663, A7xx | PDC registers (only programmed on chips whose PDC is not owned by AOP) |
| reg | `gmu_pdc_seq` | A615/A618/A630, A640, A650 | PDC sequencer memory |
| interrupts | `hfi`, `gmu` | all GMU chips | Level-high. `hfi` = GMU-to-host message interrupt; `gmu` = AO block interrupt (watchdog, fence, bus errors) |
| clocks | `gmu`, `cxo`, `axi`, `memnoc`; on some chips also `ahb`, `hub`, `smmu_vote`, `demet` | | The driver sets `gmu` to 200 MHz and `hub` to 200 MHz (A740 family) or 150 MHz before boot |
| power-domains | `cx`, `gx`, optional `gmu_mx` | | CX is linked to the GMU's runtime PM; GX is used to force the GX GDSC off on recovery |
| `operating-points-v2` | | | GMU (CX) frequency table, at most 5 levels (6 with the implicit 0) |
| `iommus` | | | The GMU's own stream; it gets a private address space (section 9.1) |
| `qcom,qmp` | | ACD chips | AOSS QMP mailbox for the ACD notification |

A8xx GMU nodes (810, 830, 840, x285, x290) have only the `gmu` region; the RSCC is at the GPU register base + 0x50000 bytes, inside
the GPU block. Their clock lists add `rscc` on the X285/X290 parts.

Where the RSCC lives, by generation: the `rscc` resource (required) on the A650 family and A7xx; GPU block + 0x50000 bytes on A8xx;
the `gmu` mapping + 0x23000 bytes on every other GMU chip (A630 family, A640 family). If the `gmu_pdc` resource is absent, Linux skips
the whole RSCC/PDC programming of section 15.8 (no error).

### 4.2 GPU node resources used here

| Resource | Use |
|---|---|
| `kgsl_3d0_reg_memory` | GPU register block. GMU offsets are computed against its start |
| `cx_mem` | CX_MISC registers (system cache control, TCM retention, fuses, A8xx slice mask) |
| `cx_dbgc` | CX debug-bus controller (crash dumps) |
| `zap-shader` child | `memory-region` (reserved carve-out for the zap image) and optional `firmware-name` |
| `nvmem-cells` `speed_bin` | Speed bin fuse; selects the OPP table subset |
| `qcom,gmu` | Phandle to the GMU (or wrapper) node |

### 4.3 Reaching GMU registers

GMU registers are numbered in the GPU's dword space (e.g. `GMU_CM3_SYSRESET` = 0x1f800) but are reached through the separately
mapped `gmu` resource. With `gmu_offset = gmu_resource_start - gpu_resource_start` (bytes), register `r` is at byte
`r * 4 - gmu_offset` inside the GMU mapping. Example: if the GMU window starts 0x6a000 bytes after the GPU block, `GMU_CM3_SYSRESET`
(byte 0x7e000 in GPU numbering) is at byte 0x14000 of the GMU mapping. RSCC registers are `rscc_base + r * 4`. PDC registers are
`pdc_base + r * 4` with the numbering of section 4 of [AdrenoGmu.Registers.md](AdrenoGmu.Registers.md). CX_MISC registers are
`cx_mem + r * 4`.

## 5. Register reference

The complete register map is in [AdrenoGmu.Registers.md](AdrenoGmu.Registers.md). The registers the sequences in this document
use, grouped by function (A8xx offsets in parentheses where they move):

| Group | Registers (dword offset) |
|---|---|
| CM3 core | CM3_ITCM_START 0x1b400, CM3_DTCM_START 0x1c400, CM3_SYSRESET 0x1f800 (1 = hold in reset), CM3_BOOT_CONFIG 0x1f801, CM3_FW_BUSY 0x1f81a, CM3_FW_INIT_RESULT 0x1f81c, CM3_CFG 0x1f82d, CORE_FW_VERSION 0x1d3f8 (MAJOR 31:28, MINOR 27:16, STEP 15:0) |
| GMU caches and bus | ICACHE_CONFIG 0x1f400, DCACHE_CONFIG 0x1f401, SYS_BUS_CONFIG 0x1f40f, MRC_GBIF_QOS_CTRL 0x1f50b |
| Legacy handshakes | NMI_CONTROL_STATUS 0x1cbf0, BOOT_SLUMBER_OPTION 0x1cbf8, GX_VOTE_IDX 0x1cbf9, MX_VOTE_IDX 0x1cbfa, DCVS_ACK_OPTION 0x1cbfc, DCVS_PERF_SETTING 0x1cbfd, DCVS_BW_SETTING 0x1cbfe, DCVS_RETURN 0x1cbff |
| SPTP (A6xx GEN1) | GX_SPTPRAC_CLOCK_CONTROL 0x1a880, GX_SPTPRAC_POWER_CONTROL 0x1a881, SPTPRAC_PWR_CLK_STATUS 0x1f8d0, SPTPRAC_HYST 0x1f8c2 |
| Power collapse | PWR_COL_INTER_FRAME_CTRL 0x1f8c0, PWR_COL_INTER_FRAME_HYST 0x1f8c1, PWR_COL_KEEPALIVE 0x1f8c3 (0x1f7e4), PWR_COL_PREEMPT_KEEPALIVE 0x1f8c4 (0x1f7e5), GPU_NAP_CTRL 0x1f8e4, RPMH_CTRL 0x1f8e8, RPMH_HYST_CTRL 0x1f8e9, RPMH_POWER_STATE 0x1f8ec (0x1f7e9), GMU_PWR_CLK_STATUS (A8xx) 0x1f7e8 |
| Bus fences | CX_FAL_INTF 0x1f8f0 (0x1f7ec), CX_FALNEXT_INTF 0x1f8f1 (0x1f7ed), AO_AHB_FENCE_CTRL 0x23b10, AHB_FENCE_RANGE_0 0x23b11, AHB_FENCE_RANGE_1 0x23b12, AHB_FENCE_STATUS 0x23b13, AHB_FENCE_STATUS_CLR 0x23b14 |
| HFI | HFI_CTRL_STATUS 0x1f980, HFI_VERSION_INFO 0x1f981, HFI_SFR_ADDR 0x1f982, HFI_MMAP_ADDR 0x1f983, HFI_QTBL_INFO 0x1f984, HFI_QTBL_ADDR 0x1f985, HFI_CTRL_INIT 0x1f986 |
| GMU to host | GMU2HOST_INTR_SET 0x1f990, _CLR 0x1f991, _INFO 0x1f992 (MSGQ bit 0, CM3_FAULT bit 23), _MASK 0x1f993 |
| Host to GMU | HOST2GMU_INTR_SET 0x1f994, _CLR 0x1f995, _RAW_INFO 0x1f996, _EN_0..3 0x1f997-0x1f99a, _INFO_0..3 0x1f99b-0x1f99e |
| Scratch | GENERAL_0 0x1f9c5 (0x1f9c0), GENERAL_1 0x1f9c6 (0x1f9c1), GENERAL_6 0x1f9cb, GENERAL_7 0x1f9cc, A7xx GENERAL_8/9/10 0x1f9cd-0x1f9cf; A8xx GENERAL_6..11 0x1f9c6-0x1f9cb; PWR_COL_CP_MSG 0x1f900, PWR_COL_CP_RESP 0x1f901 |
| Counters | POWER_COUNTER_ENABLE 0x1f840 (0x1fc10), POWER_COUNTER_SELECT_0/1 0x1f841/0x1f842 (A8xx SELECT_XOCLK_0/1 0x1fc40/0x1fc41), XOCLK_0 L/H 0x1f844/0x1f845 (0x1fca0/0x1fca1), ALWAYS_ON_COUNTER L/H 0x1f888/0x1f889 (0x1f840/0x1f841), CX_AO_COUNTER L/H 0x1f880/0x1f881 (A7xx) |
| AO block | AO_INTERRUPT_EN 0x23b03, AO_HOST_INTERRUPT_CLR 0x23b04, AO_HOST_INTERRUPT_STATUS 0x23b05, AO_HOST_INTERRUPT_MASK 0x23b06, RSCC_CONTROL_REQ 0x23b07, RSCC_CONTROL_ACK 0x23b08, CGC_MODE_CNTL 0x23b09, CGC_DELAY_CNTL 0x23b0a, CGC_HYST_CNTL 0x23b0b, GPU_CX_BUSY_STATUS 0x23b0c, GPU_CX_BUSY_STATUS2 0x23b0d, GPU_CX_BUSY_MASK 0x23b0e, AO_SPARE_CNTL 0x23b16 |
| GPU clock controller | GPU_CC_GX_GDSCR 0x24403, GPU_CC_GX_DOMAIN_MISC 0x24542, GPU_CPR_FSM_CTL 0x26801 |

Bit fields that matter:

| Register | Bits |
|---|---|
| AO_HOST_INTERRUPT_STATUS / _MASK / _CLR | 0 WDOG_BITE, 1 RSCC_COMP, 2 VDROOP, 3 FENCE_ERR, 4 DBD_WAKEUP, 5 HOST_AHB_BUS_ERROR |
| GMU2HOST_INTR_INFO / _MASK / _CLR | Linux register database: 0 MSGQ (response queue has data), 1 DSGQ, 2 BLOCKED_MSG, 22:16 GMU error, 23 CM3_FAULT, 31:24 OOB acknowledgements. KGSL: 0 MSGQ, 1 side message queue, 2 debug queue, 15 CM3_FAULT, 31:16 OOB acknowledgements (both drivers' OOB bits of section 10.12 lie in 31:16). The two disagree on CM3_FAULT (section 14) |
| AHB_FENCE_RANGE_0 | 31 range enable; 30:18 number of registers in the range; 17:0 first register (dword offset). Field split from both drivers' writes; meaning of the fields from KGSL, which writes CP_CONTEXT_SWITCH_CNTL as the start (section 7.4, step 7) |
| GPU_CX_BUSY_STATUS | 23 GPU busy ignoring AHB; 30 CX/GX/CPU busy ignoring AHB |
| PWR_COL_INTER_FRAME_CTRL | 0 IFPC_ENABLE, 1 HM_POWER_COLLAPSE_ENABLE, 2 SPTPRAC_POWER_CONTROL_ENABLE, 13:10 NUM_PASS_SKIPS, 31:14 MIN_PASS_LENGTH |
| SPTPRAC_PWR_CLK_STATUS (A6xx) | 0 GDSC powering off, 1 powering on, 2 power off, 3 power on, 4 SP clock off, 5 GMU up, 6 GX head-switch GDSC off, 7 GX head-switch clock off |
| SPTPRAC_PWR_CLK_STATUS (A7xx), GMU_PWR_CLK_STATUS (A8xx) | 0 GX head-switch GDSC off, 1 GX head-switch clock off |
| CX_MISC_GFX_PWR_CLK_STATUS (A8xx, 0x83 in `cx_mem`) | 3 GX GDSC off, 4 GX clock off |
| RPMH_CTRL | 0 RPMH_INTERFACE_ENABLE, 4 LLC_VOTE_ENABLE, 8 DDR_VOTE_ENABLE, 9 MX_VOTE_ENABLE, 10 CX_VOTE_ENABLE, 11 GFX_VOTE_ENABLE, 12 DDR_MIN, 13 MX_MIN, 14 CX_MIN, 15 GFX_MIN |
| GPU_NAP_CTRL | 0 HW_NAP_ENABLE, 8:4 SID |
| AHB_FENCE_STATUS | 0 WRITEDROPPED0, 1 WRITEDROPPED1; cleared through AHB_FENCE_STATUS_CLR. KGSL names the two masks (0x1, 0x2, `kgsl_gmu_core.h`); Linux uses the same two bits unnamed. KGSL checks bit 0 after writing CP_RB_WPTR, which lies outside the AHB_FENCE_RANGE_0 range, and bit 1 after writing the context-switch registers, which lie inside it: bit 1 reports drops inside the programmed range, bit 0 drops of other fenced writes (section 6.3) |
| CX_MISC_SW_FUSE_VALUE (0x400) | 0 FASTBLEND, 1 LPAC, 2 RAYTRACING |
| CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS (0x405) | 8:0 FINALFREQLIMIT (speed bin on soft-fuse chips), 24 SOFTSKUDISABLED |

## 6. Access patterns

### 6.1 Plain GMU register access

GMU registers are ordinary 32-bit MMIO in the GMU mapping (section 4.3). They are reachable whenever the CX domain is powered and
the GMU clocks are on; they do not need GX. Polling loops in the sequences below give an interval and a timeout; a timeout is a
failure of that step.

### 6.2 GX registers and the OOB "GPU set" vote

GPU registers in the GX domain only respond when GX is powered. With the GMU in charge, GX may be collapsed at any time the host
does not hold a vote. Before a burst of GPU register accesses that is not covered by an outstanding GPU job (initialization,
recovery, debug dumps), set the OOB GPU request (section 10.12) and clear it afterwards. Perf-counter programming that must
survive collapse holds the OOB PERFCOUNTER request instead (section 15.5).

### 6.3 AHB fence and fenced writes

The AO block holds an AHB fence. When AO_AHB_FENCE_CTRL is 0 the fence is in "allow" mode and host writes pass. While the GMU is
collapsing or restoring GX, it closes the fence; writes to registers inside the fenced range (programmed at boot, section 7.4)
are then dropped and flagged in AO_AHB_FENCE_STATUS (WRITEDROPPED0 = 0x1, WRITEDROPPED1 = 0x2).

A register the host must not lose while IFPC is enabled (the ring write pointer CP_RB_WPTR, and on preemption
CP_CONTEXT_SWITCH_SMMU_INFO, CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR and CP_CONTEXT_SWITCH_CNTL) is written with a fenced
write. The host write itself wakes the GMU, which reopens the fence and the next write lands:

1. Write the register, then issue a full memory barrier (not a posted write: the domain may be collapsed).
2. Poll AO_AHB_FENCE_STATUS back to back (no delay between reads) for up to 1 ms. A read with `status & mask == 0` (mask 0x1
   for CP_RB_WPTR, 0x2 for the context-switch registers) ends with success. A read with the bit set means the write was dropped:
   wait 10 us, write the register again, full barrier, and keep polling.
3. If 1 ms passes, write the register once more, full barrier, and run the same poll-and-retry loop for another 1 ms. Success in
   this second window is still success (Linux logs it as a delay).
4. If the second window also expires, the write is lost: report failure.

A 64-bit register is written as two fenced writes, low dword at the offset, then high dword at offset + 1, each with its own
retry loop; the high half is skipped if the low half failed.

KGSL (all generations) uses a simpler counted loop with the same effect: write, full barrier, read AHB_FENCE_STATUS; if the mask
bit is clear, done; otherwise wait 10 us and write again; give up after 200 tries (about 2 ms), and log a delay when more than 100
tries were needed.

The fenced range (AHB_FENCE_RANGE_0, section 7.4 step 7) covers the CP context-switch registers from CP_CONTEXT_SWITCH_CNTL
upward; status bit 1 reports drops there, bit 0 drops of other fenced GX writes such as CP_RB_WPTR (from KGSL's use of the two
bits, see section 5).

On a GMU-wrapper chip there is no fence; write directly. The A612 RGMU has a fence (KGSL programs its range and handles its
FENCE_ERR interrupt, section 15.12), so ring write-pointer writes on A612 do go through the fenced-write loop.

### 6.4 Keepalive

Two GMU registers ask the GMU not to start a power collapse:

- PWR_COL_KEEPALIVE (0x1f8c3; 0x1f7e4 on A8xx): set to 1 while the host handles a GPU interrupt, cleared to 0 afterwards. Before
  reading GPU interrupt state, poll AO_AHB_FENCE_CTRL until it reads 0 (1 us interval, 100 us timeout).
- PWR_COL_PREEMPT_KEEPALIVE (0x1f8c4; 0x1f7e5 on A8xx): set to 1 before triggering a preemption, cleared when it completes.

On A8xx the keepalive is 0x1f7e4: KGSL's register file names GMUCX_PWR_COL_KEEPALIVE 0x1f7e4 and
PWR_COL_PREEMPTION_KEEPALIVE 0x1f7e5, and KGSL writes only those. Linux's A8xx hang handling writes the A6xx offset 0x1f8c3,
which on A8xx is not the keepalive (KGSL's A8xx register file names nothing at 0x1f8c3); use 0x1f7e4. KGSL's A8xx interrupt handler sets the keepalive and polls the
fence exactly as the A6xx/A7xx handler of section 14 does (Linux's A8xx handler does neither); in KGSL's hardware-scheduling mode
it sets the keepalive but skips the fence poll.

### 6.5 SQE indexed debug ports

The CP exposes its internal state through address/data register pairs. Write 0 to the ADDR register, then each read of DATA
returns the next word (auto-increment):

| Port | ADDR / DATA | Words | Contents |
|---|---|---|---|
| CP_SQE_STAT | 0x908 / 0x909 | 0x33 (A6xx), 0x40 (A7xx) | Word 0 the SQE program counter, then the register file from $01 upward (Mesa decodes 32 words) |
| CP_SQE_UCODE_DBG | 0x910 / 0x911 | 0x8000 | Debug sections every 0x1000 dwords, each padded with mirrors of its data: 0 instruction cache (0x400 words), 1 unknown (0x80), 2 unknown (0x200), 3 unknown (0x80), 4 packet jump table (0x80 entries), 5 scratch control registers (0x80 words on A6xx, 0x100 on A7xx and later), 7 control registers 0x000-0x3ff (Linux decodes it on A750 and later; KGSL reads control register 0xd3, the hidden CP_ROQ_THRESHOLDS_2 whose bits 31:20 give the ROQ size in 4-dword units, at offset 0x70d3 on every A7xx, for SQE, BV and LPAC, so the section exists on all A7xx); 6 not decoded |
| CP_BV_SQE_STAT, CP_BV_SQE_UCODE_DBG (A7xx) | 0xa87/0xa88, 0xa85/0xa86 | 0x40, 0x8000 | Same for BV |
| CP_SQE_AC_STAT, CP_SQE_AC_UCODE_DBG (A7xx) | 0xb29/0xb2a, 0xb27/0xb28 | 0x40, 0x8000 | Same for LPAC |
| CP_ROQ_DBG | 0x90c / 0x90d | A6xx: CP_ROQ_THRESHOLDS_2 >> 14; A7xx: read through UCODE_DBG offset 0x70d3 | Prefetch queue |
| CP_MEM_POOL_DBG | 0x90e / 0x90f | 0x2060 (A6xx), 0x2200 (A7xx) | CP memory pool; word 0x2000 holds the pool size |

Before dumping the A6xx memory pool: on the A650 family set bit 2 of CP_CHICKEN_DBG (0x841) for the duration; on other A6xx save
CP_MEM_POOL_SIZE (0x8c3), write 0, dump, write the saved value back, and put the saved size into word 0x2000 of the dump. On A7xx
set bit 2 of CP_CHICKEN_DBG (and of CP_BV_CHICKEN_DBG when concurrent binning is used) around the BR and BV memory-pool dumps
(CP_BV_MEM_POOL_DBG is the BV pool port, 0x2200 words). The A7xx ROQ size is not readable directly: write 0x70d3 to
CP_SQE_UCODE_DBG_ADDR and take `4 * (CP_SQE_UCODE_DBG_DATA >> 20)` dwords.

A8xx uses per-pipe versions of these ports selected through the CP aperture: CP_SQE_STAT_ADDR_PIPE 0x8f0, CP_ROQ_DBG_ADDR_PIPE
0x8f4, CP_MEM_POOL_DBG_ADDR_PIPE 0x8f6, CP_SQE_UCODE_DBG_ADDR_PIPE 0x8f8 (DATA at ADDR + 1), and CP_CHICKEN_DBG_PIPE 0x8b2.

## 7. Initialization

### 7.1 Probe (once)

1. Find the GMU node through the GPU's `qcom,gmu` phandle. If it is `qcom,adreno-gmu-wrapper`, or the chip is A612 (RGMU), use
   the wrapper path (section 15.12) and stop here.
2. Read the GPU OPP table and build the GPU frequency table: entry 0 is 0 Hz ("off"), followed by every OPP in ascending order,
   at most 32 entries in total. Build the GMU (CX) table from the GMU OPP table the same way, at most 6 entries. If the chip's
   catalog lists BCMs, build the bandwidth table from the GPU OPPs' peak bandwidth (kBps) the same way (entry 0 = 0), at most 32
   entries. The current performance index starts at the top entry.
3. Build the RPMh votes (section 15.1, 15.2): GX ARC votes per GPU level, on A8xx also dependency votes, CX ARC votes per GMU
   level, and, if the bandwidth table has more than one entry, BCM votes per bandwidth level.
4. Build the ACD table (section 10.8) and notify the AOSS.
5. Allocate the GMU memory objects (section 9.1) and initialize the HFI queue table (section 9.2).
6. Map the GMU window and the RSCC (section 4.1), request the `hfi` and `gmu` interrupts (left disabled), attach the `cx` and `gx`
   power domains.
7. Program the RSCC and PDC once (section 15.8, "RPMh init"). Skip on A8xx.
8. Set the idle level: IFPC if the chip has the IFPC quirk (X185, A750, A810, A830, A840, A845, A850), otherwise ACTIVE.

### 7.2 Resume (GMU boot), common to every power-up

1. Take a runtime-PM reference on the GMU (powers CX) and, except on A8xx, on the GX domain.
2. Set the `gmu` clock to 200 MHz and the `hub` clock to 200 MHz (A740 family) or 150 MHz (others); enable all GMU clocks.
3. Secure init, once per boot of the system (section 15.9).
4. A8xx: read the slice mask (section 16).
5. Vote the bandwidth of the current GPU OPP through the interconnect, so DDR is up while the GMU boots.
6. AO interrupts: write AO_HOST_INTERRUPT_CLR = 0xffffffff, AO_HOST_INTERRUPT_MASK = ~(WDOG_BITE | HOST_AHB_BUS_ERROR | FENCE_ERR)
   = 0xffffffd6, then enable the `gmu` interrupt.
7. Choose warm or cold boot: A7xx/A8xx warm if CX_MISC_TCM_RET_CNTL reads 1; legacy (A630 family) warm if GENERAL_7 reads 1;
   other A6xx always cold. KGSL never takes this shortcut: on every generation it rewrites the TCMs at every GMU boot (A6xx
   legacy image included, and it always sends INIT with boot state "cold"), never reads or writes CX_MISC_TCM_RET_CNTL, and on
   A7xx/A8xx keeps a host copy of the ITCM only for snapshots. KGSL's only warm boot is the HFI record-and-replay of its
   scheduling mode ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 9.8). A driver that always boots cold is therefore safe on
   every chip; the TCM-retention warm boot is an optimisation.
8. GMU firmware start (section 7.4).
9. HFI start (section 10.11).
10. GMU-to-host interrupts: GMU2HOST_INTR_CLR = 0xffffffff, GMU2HOST_INTR_MASK = ~CM3_FAULT = 0xff7fffff, enable the `hfi` interrupt.
11. Set the current frequency (section 15.3) with the "last frequency" forgotten so the message is always sent.
12. If the GMU scales bandwidth (section 15.2), drop the host's own interconnect vote.
13. Activate the last-level-cache slices and program their ids (section 9.5).

On a failure in steps 8-9 Linux disables the `gmu` interrupt, stops the RSC (section 15.8), disables the clocks and drops the
runtime-PM references. Then GPU hardware init (section 7.5).

### 7.3 Firmware load into the TCMs (cold boot only)

See section 8.4 for the image format.

### 7.4 GMU firmware start

1. Veto FAL10 on the A650 family, A7xx and A8xx: write CX_FALNEXT_INTF = 1 and CX_FAL_INTF = 1 (A8xx offsets on A8xx).
2. TCM retention: A7xx writes CX_MISC_TCM_RET_CNTL = 1; A6xx writes GENERAL_7 = 1; A8xx writes nothing.
3. Wake the RSC (section 15.8, "RSC start") if it was put to sleep by the last stop.
4. Cold boot: load the GMU firmware (section 8.4).
5. Write CM3_FW_INIT_RESULT = 0, CM3_BOOT_CONFIG = 0x2.
6. Write HFI_QTBL_ADDR = GMU address of the HFI buffer, HFI_QTBL_INFO = 1.
7. Write AHB_FENCE_RANGE_0 = bit 31 (enable) | count << 18 | first register: the fenced range starts at CP_CONTEXT_SWITCH_CNTL
   (0x8a0 on A6xx and A7xx, 0x8c0 on A8xx) and spans `count` registers. KGSL writes count 0x28 (40) on A6xx and the RGMU and 0x32
   (50) on A7xx and A8xx: 0x80a008a0 (A6xx), 0x80c808a0 (A7xx), 0x80c808c0 (A8xx). Linux writes the same A7xx and A8xx values but
   0x802800a0 (first register 0xa0, count 10) on A6xx, a range that does not contain the context-switch registers whose fenced
   writes Linux checks against bit 1 (section 6.3). Use KGSL's A6xx value.
8. Write CM3_CFG = 0x4052 (this keeps the GMU away from its NMI path).
9. GMU chip id: the catalog's GMU chip id if set, otherwise derived from the GPU chip id as
   `(id & 0xffff0000) | ((id << 4) & 0xf000) | ((id << 8) & 0x0f00)` (A630 0x06030001 becomes 0x06030100). On A7xx and A8xx write it
   to GENERAL_10 and write GENERAL_8 = (log buffer GMU address & 0xfffff000) | (log size / 4096 - 1). On A6xx write it to
   HFI_SFR_ADDR and the log value to PWR_COL_CP_MSG.
10. Write each register/value pair of the chip's GBIF CX list to GPU registers ([AdrenoGmu.Tables.md](AdrenoGmu.Tables.md)
    section 3), in list order. A8xx then writes GBIF_CX_CONFIG = 0x20023000 and GMU MRC_GBIF_QOS_CTRL = 0x33; on the A850 family
    this overwrites the 0x20023020 its list has just written, so the final value is 0x20023000 on every A8xx. KGSL puts the same
    pair in its gen8_0_0/gen8_2_x list (GBIF_CX_CONFIG = 0x20023000, MRC_GBIF_QOS_CTRL = 0x33); its gen8_3_0 (A810) list writes
    GBIF_CX_CONFIG = 0x20023000 without the QoS write, and gen8_8_0 0x40023000. KGSL has no A850-family entry, so whether the
    A850 family wants bit 5 is still open (section 19). Bits 18:16 of GBIF_CX_CONFIG are the GBIF clock-gating mode (KGSL: 0 = off
    at reset, the boot value 2 turns it on; section 15.4). A722 sets bits 31:29 of GBIF_CX_CONFIG to 2 (read-modify-write).
    KGSL A6xx also writes GBIF_HALT = 0 here (every chip but A630) and gen8 writes GBIF_HALT = bit 3, to clear a halt left by a
    reset in which the GDSC did not collapse.
11. Power configuration (section 15.5, "power config").
12. Start the core:
    1. Read the GMU register CM3_DTCM_START + 0xff8 (dword offset 0x1d3f8, also named CORE_FW_VERSION). It is the first of five
       version words the firmware image places at the end of the DTCM: 0xff8 core version, 0xff9 core device version, 0xffa
       power version, 0xffb power device version, 0xffc HFI version, each MAJOR 31:28, MINOR 27:16, STEP 15:0 (KGSL reads all
       five there on A6xx, gen7 and gen8; gen8 skips the read when the image's capability data announces that the versions come
       from the metadata blocks of section 8.4). If the core
       version is at most 0x20010004 the boot handshake is "mask 0xffffffff, value 0xbabeface", otherwise "mask 0x1ff, value
       0x100" (KGSL A6xx makes the same choice; KGSL gen8 always uses 0x100/0x1ff).
    2. Write CM3_SYSRESET = 1.
    3. Clear the firmware log write index: GENERAL_9 on A7xx and A8xx (A8xx offset), PWR_COL_CP_RESP on A6xx.
    4. Write CM3_SYSRESET = 0.
    5. Poll CM3_FW_INIT_RESULT until `value & mask == expected`, every 100 us, up to 100 ms.
13. Legacy chips: put the GX rail on (section 15.5, "legacy GX rail on"), then enable SPTPRAC if the idle level is ACTIVE.
14. Start HFI: write HFI_CTRL_INIT = 1 and poll HFI_CTRL_STATUS bit 0 every 100 us for up to 10 ms.

### 7.5 GPU hardware init (the parts that involve the GMU and firmware)

The rest of GPU init is in the per-generation documents. The firmware and power steps, in order:

1. Set the OOB GPU request (section 10.12); not on GMU-wrapper chips. A failure aborts init.
2. Clear GBIF halts: A619 holi writes GBIF_HALT = 0 and RBBM_GPR0_CNTL = 0; every chip with a GBIF (all but A630) writes GBIF_HALT = 0
   and RBBM_GBIF_HALT = 0, reading each back.
3. Secure video: RBBM_SECVID_TSB_CNTL = 0, TSB_TRUSTED_BASE = 0 (64-bit), TSB_TRUSTED_SIZE = 0. A619 holi enables SPTPRAC here.
4. Enable hardware clock gating (section 15.4). A8xx does this at the very end of init instead.
5. Busy counter: GPU_CX_BUSY_MASK = 0xff000000; POWER_COUNTER_SELECT_0 bits 7:0 = 0x20 (on A8xx SELECT_XOCLK_0); then
   POWER_COUNTER_ENABLE = 1. A7xx and A8xx also select countable 4 on SELECT_1 (A8xx SELECT_XOCLK_1) bits 7:0 to count IFPC
   events.
6. Upload the SQE (section 8.2) and write its GPU address to CP_SQE_INSTR_BASE (0x830, 64-bit; A8xx 0x816). A8xx with an AQE
   image also writes CP_AQE_INSTR_BASE_0 (0x818). Write CP_SQE_CNTL = 1 (0x808; A8xx 0x815) to start the SQE.
7. A7xx: fill the power-up register list (section 9.3) the first time after boot, between starting the SQE and CP init.
8. CP init (section 10.13), and wait for the ring to idle (Linux waits up to 1 s).
9. Zap shader / secure mode (section 8.6). A8xx then fills the power-up register list (first time only) and only then enables
   clock gating (step 4).
10. GMU-wrapper chips stop here. Others: if more than one ring exists, emit CP_SET_PROTECTED_MODE(0), the preemption pseudo
   registers and a yield, and wait for idle; clear the OOB GPU request; legacy chips also clear the BOOT_SLUMBER OOB. If system
   profiling is active (any context has set MSM_PARAM_SYSPROF to 1 or 2; on A8xx also while a perf-counter stream is open), set
   the OOB PERFCOUNTER request (section 15.5).

## 8. Firmware

### 8.1 Files and lookup

Up to three images per chip: SQE microcode (`*_sqe.fw`), GMU firmware (`*_gmu.bin`, `gmu_gen*.bin`), AQE microcode (A8xx,
`*_aqe.fw`), plus the signed zap shader (`*_zap.mdt` with split segments, or a single `*.mbn`). Names are in section 1.1. The
Linux loader tries, in order, `qcom/<name>` directly, `<name>` directly, and `qcom/<name>` through the user-mode helper, and
remembers which of the three worked for later requests. A catalog name that already contains `qcom/` (the A722 entries) is
therefore found by the second attempt. Every name the catalog lists is requested, including `a612_rgmu.bin` (section 8.4);
only GMU-wrapper chips skip the GMU image. The images come from the `linux-firmware` `qcom/` directory or the SoC vendor; they are
redistributable binaries but not open.

### 8.2 SQE (CP microcode) image

Layout of the file, in 32-bit little-endian words:

| Word | Contents |
|---|---|
| 0 | Not uploaded (the host skips the first 4 bytes) |
| 1 | Uploaded word 0, executed as a NOP: its low bits carry the version word, bits 23:12 the firmware id (table below) and bits 11:0 the version. On A6xx the instruction's top byte is 0x01 (the A6xx NOP pattern) |
| 2 | Uploaded word 1, also a NOP: its payload holds the offset of the packet jump table, which the bootstrap code reads |
| 3 .. | Code: the bootstrap routine, then the packet handlers |

The host allocates a GPU buffer of `file size - 4` bytes, copies the file from byte 4, maps it GPU-read-only (write-combined CPU
mapping), and writes its address to CP_SQE_INSTR_BASE. The microcode then runs a bootstrap routine that fills the packet jump
table (0x80 entries, through the control registers PACKET_TABLE_WRITE_ADDR / PACKET_TABLE_WRITE) and, on A7xx and later, starts the
BV and LPAC processors at offsets inside the same image (their bases are programmed by the bootstrap through the BV_INSTR_BASE and
LPAC_INSTR_BASE control registers; on A8xx also DDE_BR_INSTR_BASE, shared by DDE_BR and DDE_BV). A6xx images from A660 carry an
LPAC SQE whose base the bootstrap writes to CP_LPAC_SQE_INSTR_BASE (0xb82). The jump table sits at the end of each processor's
code; on A7xx the code that follows it is aligned to 32 bytes.

Firmware ids (bits 23:12 of the version word):

| Id | Image |
|---|---|
| 0x6ee | a630_sqe.fw |
| 0x6dd | a650_sqe.fw |
| 0x6dc | a660_sqe.fw |
| 0x7aa | a702_sqe.fw |
| 0x730 | a730_sqe.fw |
| 0x740 | a740_sqe.fw |
| 0x512 | gen70500 (X185) |
| 0x310 | gen71500 |
| 0x200 | gen71700 (A722) |
| 0x520 | A750 (gen70900) |
| 0x500 | gen80000 (A830) |
| 0x700 | gen80100 (X285) |
| 0x510 | gen80200 (A840) |
| 0x5ff | A530 (A5xx PFP/PM4 style) |

Version checks before use (the words below are numbered from the uploaded buffer, so `v` is file word 1 and `p` is file word 3):

| SQE image | Accept when |
|---|---|
| a630_sqe.fw (A615-A640 family) | `(v & 0xf) == 0xa` and `(p & 0xf) >= 1` (a patched image), or `(v & 0xfff) >= 0x190`. Such an image supports CP_WHERE_AM_I, which the host needs for the read-pointer shadow on chips without hardware APRIV |
| a650_sqe.fw | `(v & 0xfff) >= 0x095` |
| a660_sqe.fw | always |
| A7xx, A702, A8xx images | always |
| anything else on A6xx | reject |

The AQE image (A8xx) is uploaded the same way (skip 4 bytes, read-only buffer) and its address written to CP_AQE_INSTR_BASE_0
before CP_SQE_CNTL is set. It is only used when more than one ring exists, because it uses the preemption context record as
scratch space.

CP_SQE_CNTL values: 1 starts the SQE; 3 halts it (used before a crash dump or recovery).

### 8.3 SQE instruction set (QRisc), for reference

A driver does not need to write microcode, but decoding SQE_STAT and crash dumps needs the register model. QRisc is a 32-bit
RISC with fixed 32-bit instructions:

- 32 registers: $00 reads 0; $01 holds the current PM4 packet header; $02-$19 general (by convention $02-$11 temporaries, $12 and
  up globals); $1a = $sp, $1b = $lr. Encodings 0x1c-0x1f are special: as source $rem (repeat count), $memdata (data read from
  memory), $regdata (data read from a register), $data (next dword of the packet); as destination $rem, $addr (register write
  address), $usraddr (address with user-mode protection check), $data (write data to the address in $addr / $usraddr). Bit 18 of
  the address disables auto-increment; the top 8 bits select pipe registers.
- Instruction fields: ALU two-source form has opcode in bits 4:0, (peek) bit 8 (A7xx), xmov bits 10:9, dst 15:11, src2 20:16,
  src1 25:21, (rep) bit 26, and bits 31:27 = 10011. Immediate forms put the immediate in 15:0, dst 20:16, src1 25:21 and the
  opcode in 31:27; A7xx shift/rotate immediates use a 12-bit immediate with bits 31:27 = 10010 and a sub-opcode in 15:12.
- Opcode numbers (two-source low bits / immediate high bits):

| Operation | A6xx | A7xx and later |
|---|---|---|
| add, addhi, sub, subhi | 1, 2, 3, 4 | same |
| and, or, xor, not | 5, 6, 7, 8 | same |
| shl, ushr, ishr, rot | 9, 10, 11, 12 | register form 0x12, 0x13, 0x14, 0x15; immediate form 10010 with sub-opcode 2, 3, 4, 5 |
| mul8 (A8xx: mul16) | 13 | 12 |
| min, max (unsigned) | 14, 15 | 10, 11 |
| cmp | 16 (result 0x00 if src1 > src2, 0x2b if equal, 0x1e if less) | 13 |
| bic | none | 9 |
| msb | 0x14 | 0x19 |
| setbit (register) | none | 0x16 |
| popcount | none | 0x1c (A8xx) |
| movi (immediate with shift in 25:21) | 31:27 = 10001 | 31:27 = 01110 |

- Control: `cwrite`/`cread` access control registers (bits 31:27 10101/10111 with bit 15 = 0; 12-bit base in 11:0, src or dst in
  20:16, offset register in 25:21, pre-increment flag bit 14, (sdsN) bits 13:12); `swrite`/`sread` the SQE's own state (same
  opcodes with bit 15 = 1); `store` (10100) and `load` (10110 with bit 15 = 0) access memory directly using the LOAD_STORE_HI
  control register for the upper address bits.
- Flow: `brne`/`breq` with an immediate (bits 31:26 110000 / 110001) or on a bit (110010 / 110011), 16-bit relative offset in
  15:0, source in 25:21, one delay slot; `ret` (110100, bit 25 = 0) and `iret` (bit 25 = 1); `call` (110101, 26-bit target);
  `waitin` (110110, wait for the next packet); `bl` (111000); `jumpa` (111001, A7xx); `jumpr`/`jumpd` (110111, A7xx);
  `setsecure` (111011) switches secure mode. NOP is 0x01000000 on A6xx and later (0 on A5xx).
- Control registers 0x000-0x0ff are fixed-function; 0x100-0x17f (0x100-0x1ff on A7xx; 0x400-0x4ff on A750 and later) are
  firmware scratch; 0x200-0x27f are shared between processors.

- Modifiers (Mesa `src/freedreno/qrisc/README.rst`, "Set Draw State" and "Peek"; instruction fields from `qrisc.xml`):
  - `(sdsN)` on `cwrite` reads the source N more times (N = 1..3, bits 13:12). Written to the DRAW_STATE_SET_HDR control
    register, the first word is the group header and the N extra words go straight into the draw-state RAM as the group's base
    address and size; this is how CP_SET_DRAW_STATE copies each 3-word group with one `(rep)(sds2)cwrite`. With any other
    control register the extra reads are discarded.
  - `(peek)` (A7xx and later, ALU instructions without an immediate) reads `$data` (Mesa adds: possibly also `$memdata`/`$regdata`) without
    consuming the word, so the next read returns it again. The firmware uses it only in CP_INDIRECT_BUFFER, to look at the next
    packet header and prefetch a following IB; earlier generations used a control register for this.
  - `jumpd` (110111 with bit 20 = 1, SRC1 in 25:21, SRC2 in 4:0, bits 19:5 zero) behaves like `jumpr` to SRC1 as far as Mesa
    can tell. What SRC2 does is unknown; it appears only as `jumpd $lr, $lr` in hand-written AQE support code (section 19).
- `waitin` decodes the next packet header through the packet jump table and branches to its handler without consuming the
  header; by convention its delay slot moves `$data` into `$01`, consuming it. The bootstrap code at the start of the image
  builds the jump table through the PACKET_TABLE_WRITE control register from a table at the end of the image, whose offset is
  in the leading NOP packet (Mesa `qrisc/README.rst`, "Packet Table").

The control and pipe register lists, generated from Mesa's `adreno_control_regs.xml` and `adreno_pipe_regs.xml`, are in
[AdrenoGmu.Qrisc.md](AdrenoGmu.Qrisc.md).

### 8.4 GMU firmware image and load

ITCM GMU address is 0. DTCM GMU address is 0x40000 on A6xx before the A650 family and 0x10004000 on the A650 family, A7xx and
A8xx. Both TCMs are filled through the GMU register window: ITCM through CM3_ITCM_START (0x1b400) and DTCM through
CM3_DTCM_START (0x1c400), one dword per register, 16 KiB of window each.

- **Legacy chips (A630 family)**: the image is raw ITCM contents. It must be at most 0x8000 bytes (32 KiB, a larger image is an
  error) and is written dword by dword from CM3_ITCM_START.
- **Other chips**: the image is a sequence of blocks. Each block is a 16-byte header of four little-endian dwords, followed by
  `size` bytes of payload; the next header starts right after the payload:

| Dword | Field |
|---|---|
| 0 | Load address in the GMU address space |
| 1 | Payload size in bytes |
| 2 | Block type (KGSL; Linux ignores it) |
| 3 | Value (KGSL; Linux ignores it) |

  For each block: skip it if `size` is 0. If the address is within 16 KiB above the ITCM base, write the payload into the ITCM
  window at `(addr - itcm_base) / 4`; else if within 16 KiB above the DTCM base, into the DTCM window; else if the range lies
  inside the GMU icache, dcache or dummy buffer (section 9.1), copy it into that host buffer at the matching offset; otherwise the
  image is invalid. Walk until the end of the file. Linux logs an unmatched block as an error but does not stop the boot (the
  return value of the load is not checked by the resume path); a new driver should treat it as a fatal image error, as KGSL
  does.
- Blocks with `size` 0 are metadata (KGSL, `kgsl_gmu_core.h` and `adreno_gen8_gmu.c`; they come before the loadable blocks):
  `type` 0 none; 1 and 7 ask the host to back the GMU range `addr .. addr + value` with memory before boot (nothing to do if the
  range is in the ITCM, the DTCM or a buffer the host already has; otherwise allocate `value` bytes and map them at `addr`); 2
  core firmware version, 3 core device version, 4 power version, 5 power device version, 6 HFI version, each in `value` with
  the MAJOR/MINOR/STEP split below. Loadable blocks with `type` 2 or 3 additionally carry firmware capability data on A8xx
  (KGSL), a bit array of optional firmware features. Details, the capability bits and the KGSL GMU address windows are in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), sections 1 and 2. Linux
  provides fixed buffers instead (section 9.1), which covers every range the firmware Linux loads asks for.
- After the load, read CORE_FW_VERSION (MAJOR 31:28, MINOR 27:16, STEP 15:0) for diagnostics.

The A612 RGMU image `a612_rgmu.bin` is requested at GPU init (the request fails, and the GPU with it, if the file is missing), but
Linux never writes it to the device: an A612 is driven as a GMU-wrapper chip (section 15.12). KGSL (`adreno_a6xx_rgmu.c`) boots it
on every power-up: the image is raw ITCM contents, like the legacy GMU image, written dword by dword from CM3_ITCM_START after
GENERAL_7 is set to 1; then the core is released through RGMU_CX_PCC_CTRL (section 15.12).

### 8.5 GMU firmware protocol

After boot the GMU speaks HFI (section 10). Version 1 (legacy) and version 2 differ in queue ids, message padding and the startup
sequence. The legacy driver announces support for HFI 1.10 with the value 0x100a0000 (= `1 << 28 | 1 << 19 | 1 << 17`).

### 8.6 Zap shader and secure mode

The CP boots in secure mode. On chips with a TrustZone-controlled GPU, only a signed "zap shader" loaded by the secure world may
take it out of secure mode; writing RBBM_SECVID_TRUST_CNTL from the host is then blocked (and faults).

Loading, done once per system boot:

1. The GPU node needs a `zap-shader` child. Without it (or on a non-Qualcomm build) there is no zap shader: the "no zap" path
   below.
2. If the secure-world peripheral-authentication (PAS) service is not up yet, defer: try again later (Linux returns probe
   deferral).
3. The child needs a `memory-region` (reserved, physically contiguous). Without one, Linux fails this init and takes the "no zap"
   path on every later init; a new driver should take it straight away.
4. The image name is the child's `firmware-name` if present (requested directly, without the loader fallbacks of section 8.1),
   otherwise the catalog's zap name through the normal loader. No name at all is an error. The split segments (`.b00`...) are
   looked up next to the `.mdt`, under `qcom/` unless the loader found the image in the legacy location.
5. Compute the total MDT load size; it must fit the reserved region. Map the region write-combined and load the MDT/MBN segments
   into it for peripheral authentication id (PAS id) 13.
6. Ask the secure world to authenticate and start PAS 13. "Not supported" from the secure world means the platform has no zap
   shader (Linux fails the current init and uses the "no zap" path afterwards; a new driver should use it at once); any other
   error is fatal.

At every GPU init, after CP init:

- Zap shader present: emit `CP_SET_SECURE_MODE` with payload 0 on ring 0, flush, and wait for idle (failure aborts init).
- No zap shader: write RBBM_SECVID_TRUST_CNTL (0xf400) = 0 from the host.
- Any other failure: abort init.

Once loaded successfully the image is never loaded again, not on resume and not after recovery (A5xx used a separate "resume"
secure call; A6xx and later do not). Only the CP_SET_SECURE_MODE packet is repeated.

From the 6XX_GEN1 family on, if the secure world offers the service, the host also asks it at every hardware init to set the
GPU SMMU aperture for context bank 0; a failure is only logged.

## 9. Memory management

### 9.1 GMU address space and buffers

The GMU has its own IOMMU stream and gets a private 32-bit address space of 0 to 0x80000000. Buffers without a fixed address are
placed in 0x60000000 + 4 KiB up to 0x80000000, CPU-mapped write-combined; fixed-address buffers are mapped privileged.

| Buffer | Size | GMU address | Chips |
|---|---|---|---|
| dummy | 4 KiB; 16 KiB on A660 family, A7xx, A8xx | 0x60000000 | all GMU chips (target for stray firmware accesses) |
| debug | 7 x 4 KiB | 0x60400000 | A660 family, A7xx, A8xx |
| debug | 16 KiB | any | A630 family |
| icache | 16 MiB - 16 KiB | 0x00004000 | A650 family, A7xx, A8xx |
| icache | 256 KiB - 16 KiB | 0x00004000 | A640 family |
| dcache | 256 KiB - 16 KiB | 0x00044000 | A640 family |
| log | 16 KiB | any | all |
| hfi | 16 KiB | any | all (queue table and queues, section 9.2) |

The debug buffer address and size are passed to the legacy firmware in the HFI INIT message. The log buffer address goes to
GENERAL_8 / PWR_COL_CP_MSG at boot (section 7.4).

KGSL lays the same space out as named windows (ITCM, cache, DTCM, non-cached kernel at 0x60000000, and on A7xx/A8xx a second
non-cached window at 0xc0000000), makes the log 64 KiB, and adds a 4 KiB "virtual register bank" whose address goes to
GENERAL_11 before boot, through which the firmware and host exchange settings and statistics. Firmware that asks for memory
through PREALLOC metadata blocks (section 8.4) gets exactly the ranges it names. See [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md),
sections 2 and 5.

### 9.2 HFI shared memory

The 16 KiB `hfi` buffer holds the queue table at offset 0 and three queues of 4 KiB each:

| Offset | Contents |
|---|---|
| 0x0000 | Queue table header (6 dwords) followed by three queue headers (12 dwords each) |
| 0x1000 | Command queue (host to GMU), queue id 0 |
| 0x2000 | Response queue (GMU to host), queue id 1 (legacy: 4) |
| 0x3000 | Debug queue (GMU to host), queue id 2 (legacy: 5) |

Queue table header:

| Dword | Field | Value |
|---|---|---|
| 0 | version | 0 |
| 1 | size | Linux: 168 (header plus three queue headers, counted in bytes). KGSL: 210, the size in dwords of a table declared with room for 17 queue headers (6 + 17 x 12), whatever the number of queues used. The field is defined in dwords; since both values work with the shipped firmware, the firmware does not check it (KGSL `adreno_hfi.h`, `adreno_*_hfi.c`) |
| 2 | first queue header offset (dwords) | 6 |
| 3 | queue header size (dwords) | 12 |
| 4 | number of queues | 3 |
| 5 | active queues | 3 |

Queue header:

| Dword | Field | Initial value |
|---|---|---|
| 0 | status | 1 |
| 1 | GMU address of the queue data | buffer + 0x1000 / 0x2000 / 0x3000 |
| 2 | type | `10 << 8 | queue id` (bits 7:0 queue id, 15:8 priority with 1 highest, 23:16 receive type, 31:24 send type; KGSL gives the debug queue priority 40) |
| 3 | size in dwords | 1024 |
| 4 | message size | 0 |
| 5 | dropped message count (Linux name) | 0 |
| 6 | receive watermark (Linux name) | 1 |
| 7 | transmit watermark (Linux name) | 1 |
| 8 | receive request (Linux name) | 1 |
| 9 | transmit request (Linux name) | 0 |
| 10 | read index (dwords) | 0 |
| 11 | write index (dwords) | 0 |

The read and write indices are the only fields that change at run time; on GMU stop (slumber or forced off) the host resets both
to 0 in every queue. KGSL declares dwords 5-9 unused and writes 0 to all of them; the firmware therefore does not rely on the
watermark and request values Linux writes there. KGSL places the queues at 0x350, 0x1350 and 0x2350 (the table size rounded up
to 16 bytes, then 4 KiB apart); the firmware reads each queue's address from its header, so either placement works.

### 9.3 Power-up register list (A7xx, A8xx)

The CP restores registers that do not survive IFPC or a preemption from a host buffer of 2 pages (8 KiB), mapped privileged and
passed in CP_ME_INIT (section 10.13). Linux allocates the buffer on A6xx too but neither fills it nor passes it there. KGSL does
use it on A6xx (ME_INIT field 8, section 10.13), with the A6xx layout described below. Layout:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | gpu_req (lock word owned by the GPU) |
| 4 | 4 | cpu_req (lock word owned by the host) |
| 8 | 4 | turn |
| 12 | 4 | A6xx: list_length (16 bits) and list_offset (16 bits). A7xx and later: ifpc_list_len (8 bits), preemption_list_len (8 bits), dynamic_list_len (16 bits) |
| 16 | n | Entries |

A7xx and later entries, in order:

1. IFPC-only static list: `ifpc_list_len` pairs of dwords (register offset, value).
2. IFPC-and-preemption static list: `preemption_list_len` pairs (offset, value).
3. Dynamic list: `dynamic_list_len` triples (aperture, offset, value). The aperture is the CP_APERTURE_CNTL_HOST value that selects
   the pipe (`pipe << 12` on A7xx; A8xx uses its own pipe-id field), used for registers that exist per pipe. The host walks the
   pipes in order (A7xx: BR then BV; A8xx: every pipe from BR to DDE_BV) and, for each pipe, every catalog entry whose pipe mask
   includes it.

When: A7xx fills the buffer once after boot, after starting the SQE and before CP init (section 7.5, step 7); A8xx fills it once at
the end of hardware init. The host zeroes the three lock words, writes each listed register's current value (A7xx: selects the pipe
through CP_APERTURE_CNTL_HOST, reads the register, and sets the aperture back to "none" at the end; A8xx: reads the per-pipe register
on the first enabled slice through the pipe/slice aperture, then clears it), and remembers where the dynamic list ends so perf-counter
select registers can be appended there. The lists per chip are in [AdrenoGmu.Tables.md](AdrenoGmu.Tables.md) section 4. The
lock words implement Peterson's two-party lock between the host and the CP (KGSL `kgsl_util.c`, used when KGSL edits the
perf-counter part of the list while the GPU may be powering up):

1. Lock: write `cpu_req` = 1, write barrier, write `turn` = 0, full barrier; then spin while `gpu_req` != 0 and `turn` == 0.
   KGSL gives up after 1 s, releases the lock (step 2) and fails the edit.
2. Unlock: write barrier, `cpu_req` = 0.

The CP takes the lock from its side with `gpu_req` and `turn` = 1 while it reads the list. A host that only fills the list before
CP init (as Linux does) never needs the lock.

A6xx layout (KGSL; Linux leaves the A6xx list empty): dword 3 holds `list_length` and `list_offset`; the entries are (register,
value) pairs from offset 16; the CP restores the whole list after IFPC, and only the part starting at dword `list_offset` after a
preemption. KGSL A6xx appends perf-counter select pairs at the end and keeps RBBM_PERFCTR_CNTL = 1 as the last pair; on A7xx and
later it appends triples to the dynamic list, again with RBBM_PERFCTR_CNTL last.

### 9.4 Crash dumper buffer

1 MiB of GPU memory: the script at offset 0, the dumped data from offset 8 KiB. See section 10.14.

### 9.5 Last-level cache (system cache) slices

Where the SoC has an LLCC, the GPU gets a slice id (SCID) from the LLCC driver's GPU slice; the GPU page-table walker (HTW) may get
another. The slices are activated, and the SCIDs programmed, after every GMU resume (end of the resume sequence, section 7.2) and
deactivated first thing at every suspend, because the registers do not survive a collapse. A slice that fails to activate is
skipped (its fields are not written). GMU-wrapper chips do not use the LLC.

| Generation | Programming |
|---|---|
| A6xx, SMMU not an MMU-500 | CX_MISC SYSTEM_CACHE_CNTL_1 = SCID (5 bits) in five 5-bit fields at bits 24:0, plus the HTW SCID in bits 29:25; then set the low nibble of SYSTEM_CACHE_CNTL_0 to 3. Nothing is written if neither SCID is available |
| A6xx, MMU-500 | GBIF_SCACHE_CNTL1 bits 24:0 = the same five fields (read-modify-write); the HTW SCID is not programmed (the HTW slice is still activated) |
| A660 family (in addition) | GBIF_SCACHE_CNTL0: bits 14:10 = SCID, bit 8 set (read-modify-write) |
| A7xx | GBIF_SCACHE_CNTL1 = SCID (5 bits) in six fields at 29:25, 24:20, 19:15, 14:10, 9:5, 4:0; GBIF_SCACHE_CNTL0 = SCID << 10 with bit 8 set; HTW slice only activated |
| A8xx | GBIF_SCACHE_CNTL1 = SCID (6 bits) in five fields at 29:24, 23:18, 17:12, 11:6, 5:0; GBIF_SCACHE_CNTL0 = SCID at 27:22, 21:16 and 15:10, with bit 8 set; HTW slice only activated |

Field meanings known from KGSL (`adreno_a6xx.c`, `adreno_gen7.c`, `adreno_gen8.c`):

- GBIF_SCACHE_CNTL0 bits 14:10 carry the SCID for UCHE traffic (KGSL names this for the A660); bit 8 enables GFO, which lets the
  64-byte-line LLC allocate partial cache lines. A8xx writes the same SCID into two more 6-bit fields at 21:16 and 27:22, whose
  clients no source names.
- On A6xx with an MMU-500, bits 19:15 of GBIF_SCACHE_CNTL1 can instead hold the SCID of a separate "GPU MV" slice used for the
  CCU (KGSL programs it when the device tree provides that slice, overwriting the GPU SCID there); the HTW SCID is set by a
  NoC override in the boot loader, which is why the host does not write it.
- SYSTEM_CACHE_CNTL_0 = 3 (KGSL writes the whole register; Linux sets the low nibble): bit 0 write-no-alloc (do not allocate on
  a write miss), bit 1 write-no-alloc override enable, bits 2 and 3 the read equivalents left 0 (allocate on read miss). KGSL
  names the four flags of the value 3 without bit numbers; the order above reads its list from bit 3 down to bit 0. Not written
  with an MMU-500, where page-table attributes decide.

Which GPU client each of the five or six SCID fields of SYSTEM_CACHE_CNTL_1 / GBIF_SCACHE_CNTL1 serves is still unknown (section
19): every driver writes the same SCID into all of them. The GMU itself only votes the LLC through RPMH_CTRL bit 4 (section
15.5).

## 10. Command submission

This section covers the two command channels this document owns: HFI messages to the GMU, and the CP bring-up packets. Ring
buffers and packet formats are in [AdrenoCommandStream.md](AdrenoCommandStream.md).

### 10.1 HFI message header

Every message starts with one header dword:

| Bits | Field |
|---|---|
| 7:0 | Message id |
| 15:8 | Size of the whole message including the header, in dwords (so at most 255 dwords) |
| 19:16 | Type: 0 command, 1 acknowledgement, 2 acknowledgement v1 |
| 31:20 | Sequence number |

The host keeps a counter per queue; the sequence number of a new command is `(counter + 1) % 0xfff`.

### 10.2 Sending and receiving

Send (command queue):

1. Compute free space as in a circular buffer of `size` dwords: `(read - write - 1) mod size`. If it is smaller than the message,
   increment the queue's `dropped` field and fail.
2. Copy the message dwords at `write`, wrapping at `size`.
3. HFI v2: pad with 0xfafafafa until the write index is a multiple of 4.
4. Memory barrier, then store the new write index.
5. Write HOST2GMU_INTR_SET = 1.

Wait for the answer:

1. Poll GMU2HOST_INTR_INFO bit 0 (MSGQ) every 100 us, up to 1 s. Then write GMU2HOST_INTR_CLR = 1.
2. Read one message from the response queue: if read index equals write index, set `rx_request` = 1, treat the queue as empty and
   go back to waiting. Otherwise read the header at `read`, copy `size` dwords (wrapping), on HFI v2 round the read index up to a
   multiple of 4 (mod size), barrier, and store the new read index. A size larger than the reader's buffer means corrupted memory.
3. Responses: an error message (id 100: header, error code, two dwords of payload) is logged and skipped. An acknowledgement (id
   126) has: header, the header of the command it answers, an error word, and up to 16 dwords of payload. Skip acknowledgements
   whose echoed sequence number is not the one sent. A non-zero error word fails the command. Otherwise the payload is the reply.

KGSL reads the error word differently from HFI version 2.5 on (HFI minor version 5, from the image's HFI version): the word is
then the return value and a fourth dword is a status code (0 success, 1 fatal, 2 memory failure, 3 invalid parameter, 4 null
pointer, 5 out of bounds, 6 timeout, 7 not supported, 8 no such entry). Status 8 means the firmware does not know the message
and lets a driver skip an optional feature; anything else non-zero is a failure. A host that keeps to the messages of section
10.3 can keep the Linux rule: KGSL itself still fails any of those
messages whose dword 2 is non-zero, and uses the status word only for GET_VALUE-style requests and optional features. Full list:
[AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 4.

### 10.3 Host-to-GMU messages

| Id | Name | Payload after the header (dwords) |
|---|---|---|
| 0 | INIT (legacy) | seg_id (0), debug buffer GMU address, debug buffer size, boot state (0 warm, 1 cold) |
| 1 | FW_VERSION (legacy) | supported version 0x100a0000; reply payload word 0 is the firmware's version |
| 3 | BW_TABLE | section 10.6 |
| 4 | PERF_TABLE | section 10.5 |
| 5 | TEST (legacy) | none; tells the firmware no more messages follow until the next boot |
| 7 | ACD | section 10.8 |
| 8 | CLX_TBL | section 10.9 |
| 10 | START | none |
| 11 | FEATURE_CTRL | feature id, enable, data (section 10.7) |
| 14 | CORE_FW_START | handle (0) |
| 15 | TABLE | version (0), table type, then entries; each entry is count, stride (dwords per element) and count x stride data dwords |
| 30 | GX_BW_PERF_VOTE | ack type (1 = blocking), GPU performance index, bandwidth index (section 15.3) |
| 33 | PREPARE_SLUMBER | bandwidth (0), frequency (0) |

TABLE types: 0 BW_VOTE, 1 GPU_PERF, 2 DIDT, 3 ACD, 4 CLX_V1 (unused), 5 CLX_V2, 6 THERM, 7 DCVS, 8 SYS_TIME, 9 GMU_DCVS,
10 LIMITS_MIT. Linux sends only types 1 and 10.

GMU-to-host messages: 100 ERROR, 126 ACK. The other ids the firmware understands (GET_VALUE 12, SET_VALUE 13, THERM_TBL 9,
FW_HALT 32, the hardware-scheduling messages 128-157, and the firmware's own requests MEM_ALLOC 20, GMU_CNTR_REGISTER 110,
LOG_BLOCK 102, DEBUG 101) are used only by KGSL and are described with their payloads in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md)
section 4. KGSL also sends no START (10) on A8xx in its non-scheduling mode: it sends the tables and feature controls and ends
with CORE_FW_START; Linux's START there is accepted by the firmware.

### 10.4 Messages without payload

TEST, START and CORE_FW_START (handle 0) are sent with zeroed payloads. KGSL also always sends `seg_id` 0 in INIT and `handle`
0 in CORE_FW_START, and always sends INIT with boot state 1 (cold). What other values of `seg_id` and `handle` would select is
not documented anywhere (section 19); 0 is the only value either driver uses.

### 10.5 Performance table

HFI v1 (legacy), message 4:

| Dword | Field |
|---|---|
| 1 | number of GPU levels |
| 2 | number of GMU levels |
| 3 .. 34 | 16 GX entries of (ARC vote, frequency in kHz) |
| 35 .. 42 | 4 CX entries of (ARC vote, frequency in kHz) |

HFI v2 on A6xx and A7xx, message 4: same, but each of the 16 GX entries is (ARC vote, ACD word = 0xffffffff, frequency in kHz).

A8xx: message 15 TABLE with type 1 (GPU_PERF) and two entries placed back to back:

- GX entry: count = number of GPU levels, stride 3: (GX ARC vote, dependency vote, frequency in kHz) per level.
- CX entry: count = number of GMU levels, stride 2: (CX ARC vote, frequency in kHz) per level.

Level 0 is the "off" level (frequency 0) in every table. Vote formats are in section 15.1.

### 10.6 Bandwidth table

Message 3 layout (all dwords):

| Dword | Field |
|---|---|
| 1 | number of bandwidth levels |
| 2 | number of CNOC commands |
| 3 | number of DDR commands |
| 4 | CNOC wait bitmask (bit n: wait for completion of CNOC command n) |
| 5 | DDR wait bitmask |
| 6 .. 11 | 6 CNOC command addresses |
| 12 .. 23 | CNOC data, 2 levels x 6 commands |
| 24 .. 31 | 8 DDR command addresses |
| 32 .. 159 | DDR data, 16 levels x 8 commands |

Addresses are RPMh resource addresses from cmd-db (the address of the named BCM); data words are BCM votes (section 15.2).

Generated table (chips whose catalog lists BCMs and whose bandwidth table has more than one level):

- DDR commands: one per BCM in catalog order (normally SH0, MC0, ACV); address = cmd-db address of that BCM.
- DDR data: for each bandwidth level, the BCM vote computed in section 15.2. Number of levels = bandwidth table size.
- DDR wait bitmask: bit n set if command n of level 0 has its commit bit set.
- CNOC: one command at the address of `CN0`; level 0 data = 0x40000000 (commit, not valid), level 1 data = 0x60000001 (commit,
  valid, y = 1); wait bitmask 1.

Other chips send a fixed table; all of them are in [AdrenoGmu.Tables.md](AdrenoGmu.Tables.md) section 1.

### 10.7 Feature control ids

| Id | Feature | Id | Feature |
|---|---|---|---|
| 0 | DCVS | 19 | DBQ |
| 1 | HWSCHED | 20 | MINBW |
| 2 | PREEMPTION | 21 | CLX |
| 3 | CLOCKS_ON | 23 | LSR |
| 4 | BUS_ON | 24 | LPAC |
| 5 | RAIL_ON | 25 | HW_FENCE |
| 6 | HWCG | 26 | PERF_NORETAIN |
| 7 | LM (limits management) | 27 | DMS |
| 8 | THROTTLE | 28 | THERMAL |
| 9 | IFPC | 29 | AQE |
| 10 | NAP | 30 | TDCVS |
| 11 | BCL | 31 | DCE |
| 12 | ACD | 32 | IFF_PCLX |
| 13 | DIDT | 38 | THINMEM_CFG |
| 14 | deprecated | 0x10000001 | SOFT_RESET |
| 15 | CB | 0x10000002 | DCVS_PROFILE |
| 16 | KPROF | 0x10000003 | FAST_CTX_DESTROY |
| 17 | BAIL_OUT_TIMER | | |
| 18 | GMU_STATS | | |

Uses in the startup sequence: IFPC (9) enable 1, data 0x1680 (hysteresis in 19.2 MHz XO cycles, 300 us); ACD (12) enable 1, data 0;
CLX (21) and IFF_PCLX (32) enable 1, data 0; THINMEM_CFG (38) enable 1, data = config << 4 (bits 7:4; config 14 on A845/A850).
KGSL documents more data words (`adreno_gen8_gmu.c`, `adreno_a6xx_gmu.c`, `adreno-gpulist.h`): BCL (11) bit 0 response type and
three optional throttle levels in bits 7:1, 14:8 and 21:15 (percent); MINBW (20) bits 15:0 hysteresis in XO cycles (default
0x1e00, 400 us) and bits 23:16 the bandwidth level to drop to (default 1); GMU_STATS (18) sampling interval in 50 us units;
THERMAL (28) data 0, followed by a THERM_TBL message; DCVS (0) data 3 (the GMU runs a governor matching the host's) followed by
a DCVS_DATA table; LM (7, A6xx) a throttle mask of GPU levels; PERF_NORETAIN (26) sent disabled with data 0; DMS (27) data 0.
The feature ids above 0x10000000 and the scheduling features take data 0. Details in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md)
section 6. The data of the remaining ids (CLOCKS_ON, BUS_ON, RAIL_ON, HWCG, THROTTLE, NAP, DIDT, CB, DBQ, TDCVS, DCE) is not
described by any source, and neither driver sends them.

### 10.8 ACD (adaptive clock distribution)

Message 7:

| Dword | Field |
|---|---|
| 1 | version = 1 |
| 2 | enable_by_level: bit i set if GPU level i has an ACD setting |
| 3 | stride = 1 |
| 4 | number of levels with an ACD setting |
| 5 .. 36 | data: one dword per enabled level, in level order (room for 16 levels x stride 2) |

The per-level value is the `qcom,opp-acd-level` property of that OPP (level 0 is skipped). If any level has ACD, the host must also
tell the AOSS through its QMP mailbox with the text `{class: gpu, res: acd, val: 1}` (val 0 when none); failing to reach the AOSS
then is an error. ACD is sent only if enable_by_level is non-zero, preceded by FEATURE_CTRL(ACD, 1, 0).

### 10.9 CLX and current limits (A8xx)

CLX_TBL (message 8), version 0x00020001, two domains (GX first, then MX), each six dwords:

| Dword | Field |
|---|---|
| 0 | data: bits 15:0 migration time, 21:16 current rating, 27:22 number of phases, 28 path notification, 31:29 extra features |
| 1 | CLX time (us) |
| 2 | CLH time (us) |
| 3 | urgent hardware-throttle mode |
| 4 | leakage enable |
| 5 | current budget |

Values in use:

| Chip | Domain | rating, phases, path, extra | clxt, clxh | urg_mode | lkg_en | budget |
|---|---|---|---|---|---|---|
| X285 | GX | 60, 11, 0, 1 (data 0x22fc0000) | 0, 0 | 1 | 0 | 100 |
| X285 | MX | 60, 3, 1, 1 (data 0x30fc0000) | 0, 0 | 1 | 0 | 100 |
| A840 | GX | 60, 5, 1, 1 (data 0x317c0000) | 0, 0 | 1 | 0 | 100 |
| A840 | MX | 60, 1, 1, 1 (data 0x307c0000) | 0, 0 | 1 | 0 | 50 |

Limits table: TABLE (message 15) type 10, one entry with count = number of limits and stride 8. Each element is 8 dwords:
byte 0 feature (0 IFF, 1 PCLX), byte 1 domain (0 GX, 1 MX), bytes 2-3 feature revision, then enable, message path, leakage
enable, mode (bit 0: 1 = dynamic throttle to a hardware-computed level, 0 = fixed level; bit 1: 1 = BX rail, 0 = MX), sid,
mitigation time (us), current limit (mA).

| Chip | Feature / domain | enable | sid | mitigation time | limit (mA) |
|---|---|---|---|---|---|
| X285 | IFF / GX | 1 | 12 | 5 | 18000 |
| X285 | IFF / MX | 1 | 18 | 2000 | 6000 |
| X285 | PCLX / GX | 1 | 6 | 3 | 66000 |
| X285 | PCLX / MX | 0 | 6 | 3 | 18000 |
| A840 | IFF / GX | 1 | 12 | 5 | 6000 |
| A840 | IFF / MX | 1 | 9 | 2000 | 6000 |
| A840 | PCLX / GX | 1 | 7 | 3 | 30000 |
| A840 | PCLX / MX | 0 | 7 | 3 | 6000 |

In every entry the feature revision, message path, leakage enable and mode are 0.

Order: FEATURE_CTRL(CLX, 1, 0), CLX_TBL, then FEATURE_CTRL(IFF_PCLX, 1, 0) and the limits TABLE (only when a limits table exists).

### 10.10 Frequency vote and slumber messages

GX_BW_PERF_VOTE (30): ack type 1, `freq` = index into the GPU performance table, `bw` = index into the bandwidth table, optionally
with an AB vote: on the A750 family, when the bandwidth is non-zero, bits 31:16 hold `clamp(bw * 25 / 100 * 65534 / max_bw, 1,
65534)` and bit 8 is set (bits 7:0 stay the index). PREPARE_SLUMBER (33): both fields 0.

### 10.11 HFI startup sequence

Legacy (A630 family): INIT(boot state), FW_VERSION, PERF_TABLE v1, BW_TABLE, TEST. Failures of TEST are ignored.

HFI v2:

1. PERF_TABLE (A6xx/A7xx message 4; A8xx TABLE type 1).
2. BW_TABLE.
3. ACD, if any level has it (section 10.8).
4. CLX and limits, if the chip has a CLX table (section 10.9).
5. FEATURE_CTRL(IFPC, 1, 0x1680) if the idle level is IFPC.
6. FEATURE_CTRL(THINMEM_CFG, 1, config << 4) if the chip has a thin-memory configuration.
7. CORE_FW_START(0).
8. START.

Every message waits for its acknowledgement before the next is sent.

KGSL (A8xx, without hardware scheduling) sends PERF table, BW table, ACD (then SET_VALUE(LOG_EVENT_ON, 44, 0)), BCL, MINBW, CLX,
IFPC and CORE_FW_START, and no START. With hardware scheduling it uses a longer sequence ending in START, during which the
firmware asks the host for memory ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 9.1). KGSL also resets each queue's read index
to its write index before starting HFI.

### 10.12 OOB requests

An out-of-band (OOB) request is a register handshake for things that cannot wait for HFI. The host sets a bit in
HOST2GMU_INTR_SET; the GMU acknowledges with a bit in GMU2HOST_INTR_INFO; the host clears the acknowledgement and later releases
the request by setting a "clear" bit:

| Request | Legacy (HFI v1) set / ack / clear bit | HFI v2 set / ack / clear bit | Purpose |
|---|---|---|---|
| GPU_SET | 16 / 24 / 24 | 30 / 31 / 31 | Keep GX powered for host register access |
| PERFCOUNTER | 17 / 25 / 25 | 28 / 30 / 29 | Keep GX powered and block IFPC while perf counters are programmed |
| BOOT_SLUMBER | 22 / 30 / 30 | none | Legacy: GX rail on at boot / slumber handshake |
| DCVS | 23 / 31 / 31 | none | Legacy: frequency change |

The register database's legacy GPU bits (set 18, ack 26) differ from the bits the driver uses (16, 24); follow the table above.

Set: write HOST2GMU_INTR_SET = 1 << set; poll GMU2HOST_INTR_INFO for the ack bit every 100 us up to 10 ms; write
GMU2HOST_INTR_CLR = 1 << ack. A timeout is an error (dump GMU2HOST_INTR_INFO for diagnosis). Release: write HOST2GMU_INTR_SET = 1 <<
clear. Requests that do not exist on the running HFI version are errors. KGSL uses the same HFI v2 bits (set `30 - 2n`, ack
`31 - n`, clear `31 - 2n` for request n = 0 GPU, 1 perf counter), polls for 100 ms instead of 10 ms, and reference-counts the
perf-counter request. Linux drives the A612 as a wrapper chip and skips OOB there. Under KGSL the A612 RGMU does have OOB requests
(set bit `16 + n`, ack bit `16 + n`, clear bit `24 + n`; [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 10).

### 10.13 CP_ME_INIT

The first payload dword is a mask of the fields that follow; each set bit adds its dwords in bit order (bit meanings from KGSL
`adreno_a6xx.c`):

| Bit | Field | Dwords that follow |
|---|---|---|
| 0 | Multiple hardware contexts (concurrent rather than serialised) | 1: number of contexts (3) |
| 1 | Error detection (register protection) | 1: 0x20000000 |
| 2 | Header dump (reserved) | 2: dump address, dump enable and size (both 0) |
| 3 | Default reset state for PFP and ME | none |
| 4 | Draw-call filter range | not used by any driver |
| 5 | Microcode workaround mask | 1 (0) |
| 6 | Operation mode | 1: 2 = do not save and restore perf counters across preemption |
| 7 | Register init list | not used by any driver |
| 8 | Register init list with spinlock (the power-up list, section 9.3) | 3: address low, high, then a flags word (0 on A6xx; 0x80000000 = list includes the dynamic triple list, A7xx and later) |

A6xx under Linux: `CP_ME_INIT` with 8 dwords: 0x2f, 0x3, 0x20000000, then five zeros (the two header-dump words, the workaround
word and two trailing zeros). KGSL on A6xx: mask 0x16f, then 0x3, 0x20000000, 0, 0, 0, 0x2, power-up list address low and high,
and 0 (10 payload dwords, 11 with the packet header), so KGSL restores registers after IFPC on A6xx too.

A7xx and A8xx: first `CP_THREAD_CONTROL` with bit 27 set (disables concurrent binning for the init), then `CP_ME_INIT` with 7
dwords: mask 0x14b (bit 0 multiple hardware contexts, 1 error detection, 3 default reset state, 6 no perf-counter save/restore
across preemption, 8 register init list with lock), 0x3 (hardware contexts), 0x20000000 (error detection), 0x2 (operation mode),
power-up list address low, high (section 9.3), and 0x80000000 (dynamic list of triples enabled).

On A6xx, the read-pointer shadow (CP_WHERE_AM_I) is only used when the SQE passed the check in section 8.2 and the chip lacks
hardware APRIV.

### 10.14 Crash dumper

The CP can execute a register-dump script from memory without host register access, which works even when host reads would be
dropped:

Script format: a sequence of 16-byte entries, each two little-endian 64-bit words:

| Entry | Word 0 | Word 1 |
|---|---|---|
| Write register | value | `reg << 44 | 1 << 21 | 1` |
| Read registers | GPU address to store to | `reg << 44 | dword count` |
| End | 0 | 0 |

Run:

1. Do not use it if the SMMU is stalled on a fault (RBBM_STATUS3 bit 24 SMMU_STALLED_ON_FAULT) or the GPU has not been
   initialized; halt the SQE first (CP_SQE_CNTL = 3) when dumping after a hang.
2. SPTPRAC must be on (checked on every chip: on non-legacy chips the status bits are read but the GMU controls them). Write
   barrier.
3. Write CP_CRASH_DUMP_SCRIPT_BASE (64-bit; 0x900, A8xx 0x842) = script address.
4. Write CP_CRASH_DUMP_CNTL (0x902, A8xx 0x844) = 1.
5. Poll CP_CRASH_DUMP_STATUS (0x903, A8xx 0x845) for bit 1 every 100 us, up to 10 ms.
6. Write CP_CRASH_DUMP_CNTL = 0.

Debug buses and cluster registers are read by scripts that first write a selector register and then read a range.

## 14. Interrupts

| Line | Status / clear / mask | Handling |
|---|---|---|
| `gmu` | AO_HOST_INTERRUPT_STATUS 0x23b05 / CLR 0x23b04 / MASK 0x23b06 (1 = masked) | Read status, write it back to CLR. WDOG_BITE (bit 0): the GMU watchdog fired, mark the GMU hung and start recovery. HOST_AHB_BUS_ERROR (bit 5): log. FENCE_ERR (bit 3): read AHB_FENCE_STATUS and log it. Unmasked set: bits 0, 3, 5 |
| `hfi` | GMU2HOST_INTR_INFO 0x1f992 / CLR 0x1f991 / MASK 0x1f993 | Read info, write it back to CLR. CM3_FAULT (bit 23 in Linux): the GMU firmware faulted, mark hung and recover. MSGQ is polled, not interrupt-driven, so it stays masked. Unmasked set: bit 23 only, enabled after a successful boot |

KGSL (all generations, including the 2022 tree) places CM3_FAULT at bit 15 of GMU2HOST_INTR_INFO and unmasks bits 1 (side
message queue), 2 (debug queue) and 15, i.e. writes MASK = 0xffff7ff9 on A6xx/A7xx; it also treats AO_HOST_INTERRUPT bit 3
(FENCE_ERR) as a GMU fault when the fence status shows a drop, and on A8xx handles AO bit 1 only when the chip has LSR. The
two drivers cannot both be right about the fault bit; until a hardware test settles it (section 19), a driver can unmask both
bits 15 and 23 and treat either as a firmware fault: neither bit is used for anything else by either driver.

GPU interrupts (RBBM) are handled by the GPU driver, but with IFPC enabled the handler must keep GX from collapsing while it
reads and clears them. The A6xx/A7xx handler in Linux, on GMU chips:

1. GMU_PWR_COL_KEEPALIVE = 1 (section 6.4).
2. Poll AO_AHB_FENCE_CTRL until it reads 0 (fence in allow mode), every 1 us for up to 100 us. On timeout, log the fence value
   and GMU_RBBM_INT_UNMASKED_STATUS and skip to step 5: the interrupt is not serviced.
3. Read RBBM_INT_0_STATUS and write the value to RBBM_INT_CLEAR_CMD.
4. Handle the bits (hang detect, CP errors and so on, in the per-generation documents).
5. GMU_PWR_COL_KEEPALIVE = 0.

GMU-wrapper chips skip steps 1, 2 and 5. The A8xx handler in Linux takes neither the keepalive nor the fence poll. KGSL's A8xx
handler does both (keepalive at 0x1f7e4, fence poll every 1 us up to 100 tries; on timeout it logs
RBBM_INT_UNMASKED_STATUS_SHADOW 0x23b15 and raises a GMU fault), and clears the keepalive at the end unless a hard fault is being
handled; follow KGSL. In KGSL's hardware-scheduling mode the A8xx handler sets the keepalive but skips the fence poll. Preemption uses the separate
PWR_COL_PREEMPT_KEEPALIVE vote (section 6.4) from the trigger until the preemption-complete interrupt.

## 15. Power, clocks, thermal, reset

### 15.1 RPMh ARC votes

The command database (cmd-db, a table the boot firmware leaves in memory) holds, for each rail resource, an array of 16-bit
voltage corner levels in its auxiliary data, padded with trailing zeros (drop them; an empty list is an error). The GPU's OPPs
carry a "level" (a corner value, from the OPP's `opp-level`).

Vote for one OPP with primary rail P and secondary rail S:

1. `level` = the OPP's level (0 for the 0 Hz entry).
2. `pindex` = first index in P's list whose level is at least `level`. None: error.
3. `sindex` = first index in S's list whose level is at least `P[pindex]` (the chosen primary corner, not the requested level);
   none: the last index.
4. Vote = `P[pindex] << 16 | sindex << 8 | pindex`.

GX votes use P = `gfx.lvl`, S = `gmxc.lvl` if cmd-db has it, else `mx.lvl`. CX votes (GMU frequency table) use P = `cx.lvl`,
S = `mx.lvl`.

A8xx dependency vote per GPU level: level 0 is 0xffffffff. Otherwise `mxi` = first index of `mx.lvl` at least the OPP level
(clamped to the last), vote = `0x3fff << 14 | mxi << 8 | 0xff`. If cmd-db has `gbx.lvl` (a third memory rail), also find the first
`gfx.lvl` index at least the OPP level (none: error), then the first `gbx.lvl` index at least that gfx corner (clamped), and put it
in bits 25:20.

### 15.2 BCM bandwidth votes

A BCM's cmd-db auxiliary data is: unit (32-bit LE), width (16-bit LE), VCD (8-bit), reserved. The catalog gives, per BCM, the GPU-side
bus width and whether it is "fixed" (votes only a performance-mode flag).

| Chip | BCMs (bus width) | ACV fixed perfmode flag | Perfmode threshold (kBps) |
|---|---|---|---|
| A623 | SH0 (16), MC0 (4), ACV | bit 3 | none (always) |
| A722, A740, X185, gen71500 | SH0 (16), MC0 (4), ACV | bit 3 | 16500000 |
| A750 | SH0 (16), MC0 (4), ACV | bit 2 | 10687500 |
| A810, A830, A840 | SH0 (16), MC0 (4), ACV | bit 2 | 10687500 |
| X285, 0x44060000 | SH0 (16), MC0 (4), ACV | bit 2 | 16500000 |
| A845, A850 | SH0 (32), MC0 (4), ACV | bit 2 | 16500000 |

A BCM TCS command word is: bit 30 commit, bit 29 valid, bits 27:14 vote x (AB), bits 13:0 vote y (IB).

For each bandwidth level `bw` (kBps) and each BCM n:

1. Commit = this is the last BCM, or the next BCM's VCD differs from this one's.
2. `bw` = 0: word = commit only (not valid), i.e. 0x40000000 with commit or 0 without.
3. Fixed BCM: valid, x = 0, y = the perfmode flag if (A6xx) or (a threshold exists and `bw` is at least it), else 0.
4. Otherwise `peak = bw * width / buswidth * 1000 / unit` (integer, in that order), clamped to 1..0x3fff. A7xx and A8xx vote
   x = y = peak; A6xx votes x = 0, y = peak.

The GMU "scales bandwidth" (and receives the generated table) only if the chip lists BCMs and the bandwidth table has more than one
level; otherwise the host votes bandwidth itself through the interconnect framework, and the GMU gets a fixed table.

### 15.3 Frequency scaling (DCVS)

The host picks an OPP (frequency plus bandwidth) and tells the GMU:

1. If the frequency equals the current one, do nothing.
2. Performance index = the GPU frequency table index of that frequency (the last index if none matches).
3. If the GMU scales bandwidth, bandwidth index = the index of the OPP's peak bandwidth in the bandwidth table (the last if none),
   plus the AB vote on the A750 family (section 10.10).
4. Remember the new index; if the GPU is suspended, stop here (it is applied at the next resume).
5. HFI v2: send GX_BW_PERF_VOTE. If the bandwidth index is 0 (the GMU does not scale bandwidth), the host also sets the OPP's
   bandwidth through the interconnect.
6. Legacy: write DCVS_ACK_OPTION = 0, DCVS_PERF_SETTING = `3 << 28 | perf index`, DCVS_BW_SETTING = 0xff (let the firmware pick
   bandwidth); set and clear the DCVS OOB; DCVS_RETURN non-zero means the change failed. The host also sets the OPP bandwidth.

GPU busy time for the governor comes from the XOCLK_0 power counter (19.2 MHz ticks while the GPU is busy, set up in section 7.5).
Linux's governor samples every 50 ms, ramps up above 50 % busy with a 10 % down-differential, boosts by a factor of 2 after an idle
period longer than one sample, and on idle clamps to the lowest level only on A618 and 7c3 (on other chips Linux keeps the
frequency, to avoid supply problems seen when dropping it).

### 15.4 Hardware clock gating

A6xx chips whose catalog entry has no register list (the generic A618 entry) skip clock gating entirely, GMU registers included;
A7xx and A8xx always continue. Enable (disable writes 0 everywhere a value is listed):

1. A8xx only: X285 family and A830 write RBBM_CGC_0_PC = 0x702.
2. GMU AO registers: CGC_MODE_CNTL = the chip's `gmu_cgc_mode` (table below), CGC_DELAY_CNTL and CGC_HYST_CNTL:

| Chips | gmu_cgc_mode | delay | hyst |
|---|---|---|---|
| A612 | 0x22 | 0x11 | 0x55 |
| A615 family (A615, A618, A619) | 0x222 | 0x111 | 0x555 |
| A610, A630, A640, A650, 7c3, A680, A702 | 0x20202 | 0x10111 | 0x5555 |
| A621, A623, A663, A690 | 0x20200 | 0x10111 | 0x5555 |
| A660, A730, A722 | 0x20000 | 0x10111 | 0x5555 |
| A740, X185, A750 | 0x20202 | 0x10111 | 0x5555 |
| gen71500 | 0x20222 | 0x10111 | 0x5555 |
| A8xx | not set in the catalog (0) | 0x110111 | 0x55555 |

   On A8xx the Linux catalog gives no mode, so Linux writes CGC_MODE_CNTL = 0 even when enabling. KGSL (`adreno-gpulist.h`,
   lists of GMU AO clock-gating registers per chip) never writes 0 there when enabling:

| KGSL chips | CGC_MODE_CNTL | CGC_DELAY_CNTL | CGC_HYST_CNTL |
|---|---|---|---|
| gen7_0_x (A730 family), gen7_3_0, gen7_4_0, gen7_14_0, gen7_17_0 | 0x00020000 | 0x00010111 | 0x00005555 |
| gen7_2_x (A740 family), gen7_6_0 | 0x00020202 | 0x00010111 | 0x00005555 |
| gen7_9_x (A750), gen7_11_0, gen7_15_0; these also write GMU_CX_GMU_WFI_CONFIG (GMU 0x1f802, KGSL `gen7_reg.h`) = 3 | 0x00020222 | 0x00010111 | 0x00005555 |
| gen8_0_x (A830), gen8_3_0 (A810), gen8_4_0, gen8_6_0, gen8_8_0, gen8_17_0 | 0x00020000 | 0x00010111 | 0x00005555 |
| gen8_2_x (A840), gen8_5_0, gen8_9_0 | 0x02220000 | 0x00110111 | 0x00055555 |

   The two drivers also disagree on the A750: Linux's catalog gives 0x20202, KGSL's gen7_9_x list 0x20222 plus the
   WFI_CONFIG write, which Linux never makes (Linux follows its own value; a hardware comparison is listed in section 19).
   Linux's A8xx delay and hysteresis values are KGSL's gen8_2_x values; for the A830 family KGSL uses the narrower A7xx-style
   values. Use KGSL's per-chip triple; for an A8xx chip KGSL does not list (X285 and A850 families), the gen8_2_x triple matches
   Linux's delay and hysteresis and supplies the missing mode bits.
3. Chips without a register list (A750 and all A8xx): write RBBM_CLOCK_CNTL_GLOBAL = 1 (also when disabling), then
   RBBM_CGC_GLOBAL_LOAD_CMD = 1 to enable or 0 to disable. When enabling, write RBBM_CGC_P2S_TRIG_CMD = 1, poll RBBM_CGC_P2S_STATUS
   bit 0 (TXDONE) every 1 us up to 10 us (KGSL: 3 tries 1 us apart), then RBBM_CLOCK_CNTL_GLOBAL = 0. A8xx disabling in Linux
   clears GBIF_CX_CONFIG bit 0, which the boot value 0x20023000 never sets, so the write changes nothing. KGSL clears bits
   18:16 instead (the GBIF clock-gating mode, off at reset, which the boot value sets to 2 whatever the clock-gating setting);
   the next GMU boot sets the mode again. Follow KGSL.
   KGSL enables A8xx clock gating at the end of init as Linux does, but on gen8_2_x only after the post-start packets. Done.
4. Chips with a list: if RBBM_CLOCK_CNTL already reads the target (0 when disabling; when enabling 0x8aa8aa02 on A630, 0xaaa8aa82 on
   A610/A612, 0xaaaaaa82 on A702, 0x8aa8aa82 otherwise), stop.
5. Except on the A610 family and A7xx, clear bit 0 of GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL (SP clock off).
6. Write every (register, value) of the chip's list ([AdrenoGmu.Tables.md](AdrenoGmu.Tables.md) section 2), or 0 to each register.
7. Set bit 0 of SPTPRAC_CLOCK_CONTROL again (same exceptions).
8. Write RBBM_CLOCK_CNTL = the target value (or 0).

### 15.5 Idle levels, IFPC, SPTP and slumber

Idle levels: ACTIVE (0), SPTP (2), IFPC (3); RPMH_POWER_STATE reports the level the GMU reached.

**Power config** (part of firmware start):

1. Write SYS_BUS_CONFIG = 1, ICACHE_CONFIG = 1, DCACHE_CONFIG = 1.
2. A7xx and A8xx: stop here (the firmware configures the rest from HFI).
3. Write PWR_COL_INTER_FRAME_CTRL = 0x9c40400 (MIN_PASS_LENGTH 10000, NUM_PASS_SKIPS 1).
4. Idle level IFPC: INTER_FRAME_HYST = 0x000a1680 and set bits 0 (IFPC) and 1 (HM power collapse) of INTER_FRAME_CTRL; then also do
   the SPTP step.
5. Idle level SPTP (or IFPC): SPTPRAC_HYST = 0x000a1680 and set bits 0 and 2 (SPTPRAC power control) of INTER_FRAME_CTRL.
   Both hysteresis registers hold two counts in XO (19.2 MHz) cycles: bits 15:0 the main hysteresis (0x1680 = 5760 cycles =
   300 us) and bits 31:16 a short second hysteresis applied after it (0xa = 10 cycles, about 0.5 us).
6. Set RPMH_CTRL bits 0, 4, 8, 9, 10, 11 (interface, LLC, DDR, MX, CX and GFX votes).

**Legacy GX rail on** (A630 family, at boot): BOOT_SLUMBER_OPTION = 0; take the GX vote of the top performance level and write
GX_VOTE_IDX = vote bits 7:0, MX_VOTE_IDX = vote bits 15:8; set the BOOT_SLUMBER OOB (cleared after GPU init).

**SPTPRAC** (legacy chips, host-controlled when the idle level is ACTIVE):

- Enable: write GX_SPTPRAC_POWER_CONTROL = 0x778000; poll SPTPRAC_PWR_CLK_STATUS until `(status & 0x38) == 0x28` (power on, SP
  clock on, GMU up), every 1 us up to 100 us.
- Disable: set bit 11 of GPU_CC_GX_GDSCR (makes the GX GDSC follow SPTPRAC); write GX_SPTPRAC_POWER_CONTROL = 0x778001; poll
  status bit 2 (power off) every 100 us up to 10 ms.
- SPTPRAC is on when neither bit 2 nor bit 4 of the status is set.

**GX on?**: GMU-wrapper chips always report on. A6xx: on when neither status bit 6 nor 7 is set; A7xx: neither bit 0 nor 1; A8xx:
neither bit 0 nor 1 of GMU_PWR_CLK_STATUS, except the A850 family which uses CX_MISC_GFX_PWR_CLK_STATUS bits 3 and 4.

**IFPC**: with IFPC enabled the GMU collapses GX after 300 us of idleness between submissions and restores it when the host writes
the ring write pointer (fenced write, section 6.3). Registers listed in the power-up list (section 9.3) are restored by the CP.
Perf-counter select registers are not in the static lists, so while perf counters are in use system-wide the host holds the
PERFCOUNTER OOB to keep IFPC from happening.

**Idle check** after a collapse request: SPTP counts as IFPC. Read RPMH_POWER_STATE (A8xx offset on A8xx); it must equal the idle
level; for IFPC, GX must also be off.

**GPU idle** (GMU view): GPU_CX_BUSY_STATUS bit 23 clear.

**Slumber** (runtime suspend):

Linux uses forced off (section 15.6) directly when a hang was detected; otherwise:

1. If the GPU was never initialized in this power cycle, set and clear the OOB GPU request once so the GMU firmware finishes its
   own init (sending PREPARE_SLUMBER without that handshake corrupts the firmware's power state).
2. Release the PERFCOUNTER OOB if held.
3. Wait for the GMU to report idle (Linux spins up to 1 s), then halt the GPU bus (section 15.7; GX is also halted if a hang was
   flagged).
4. Notify slumber:
   1. POWER_COUNTER_ENABLE = 0.
   2. If the idle level is below SPTP, disable SPTPRAC.
   3. HFI v2: send PREPARE_SLUMBER. Legacy: BOOT_SLUMBER_OPTION = 1, set and clear the BOOT_SLUMBER OOB, then RPMH_POWER_STATE must
      read 0xf.
   4. AO_AHB_FENCE_CTRL = 0 (fence to allow mode).
   5. GEMNoC workaround: on A7xx, A621 and 7c3 write CX_FALNEXT_INTF = 1 (A8xx offset on A8xx).
5. Poll GPU_CX_BUSY_STATUS bit 30 clear every 100 us up to 100 ms. A timeout here is only logged by Linux; shutdown continues.
   KGSL (`adreno_gen8_gmu.c`, `adreno_a6xx_gmu.c`) treats it as a failure instead: it reads GPU_CX_BUSY_STATUS2 for the log,
   takes a fault snapshot, disables the GMU interrupts, stops HFI and powers down through its forced-off path (section 15.6).
   Follow KGSL.
6. Reset the HFI queue indices, disable both interrupts and mask them (AO and GMU2HOST masks 0xffffffff), write
   CM3_SYSRESET = 1, then stop the RSC (section 15.8).
7. A failure of the dummy OOB handshake in 1, of the idle wait in 3 or of the slumber notification in 4: use the forced-off
   path (section 15.6) instead of steps 4-6.

Then, in both cases: drop the bandwidth vote (clear the GPU OPP), release GX, disable the GMU clocks and drop the CX runtime-PM
reference. Releasing GX on A6xx/A7xx drops the reference taken at resume, which lets the GX domain turn off if the GMU did not.
On A8xx no reference is held while running (its GX clock controller keeps the rail voted while one is held); instead, if GX is
still on at this point, take a reference, ask the domain for a hardware-synchronised power-off, and drop it again, which forces a
GX collapse.

### 15.6 Forced off

Used when the GMU is hung or slumber failed:

1. PWR_COL_KEEPALIVE = 0 (0x1f8c3; 0x1f7e4 on A8xx), dropping a vote the hang interrupt may have taken.
2. Reset the HFI queue indices; disable and fully mask both interrupts (AO mask 0xffffffff, GMU2HOST mask 0xffffffff).
3. Disable SPTPRAC; apply the GEMNoC workaround.
4. RPMh off: poll each RSCC TCSn status register (bit 0 set = idle) every 100 us; TCS0-3 on every chip, TCS4-9 on the A740 family,
   A722 and A8xx, whose TCS status registers are 4 dwords higher. Timeouts 10 ms, except TCS3, TCS7 and TCS9 1 ms.
5. AHB_FENCE_STATUS_CLR = 0x7, AO_AHB_FENCE_CTRL = 0, barrier.
6. CM3_SYSRESET = 1.
7. Halt the GPU bus (section 15.7) and assert the GPU software reset.
8. Stop the RSC.

### 15.7 Bus halt and software reset

Bus halt:

- A619 holi: RBBM_GPR0_CNTL = 0x1e0, poll RBBM_VBIF_GX_RESET_STATUS until `(value & 0xf0) == 0xf0`, then continue with the
  GBIF sequence below (A619 holi has a GBIF).
- No GBIF (A630): VBIF_XIN_HALT_CTRL0 = 0xf, poll VBIF_XIN_HALT_CTRL1 until `(value & 0xf) == 0xf`, then CTRL0 = 0. Done.
- GBIF sequence: if the caller asks for GX to be halted too (forced off, a detected hang), RBBM_GBIF_HALT = 1 and poll
  RBBM_GBIF_HALT_ACK bit 0 (0x16/0x17; A8xx 0x0a/0x0b). Then GBIF_HALT (0x3c45) = 1, poll GBIF_HALT_ACK (0x3c46) bit 0;
  GBIF_HALT = 2, poll GBIF_HALT_ACK bit 1; GBIF_HALT = 0.

Linux polls these with a busy loop limited to 1 s and ignores a timeout silently. KGSL (`adreno.h`, `adreno_gen8_gmu.c`) polls
each acknowledgement every 100 us for up to 100 ms, logs the halt register and status on a timeout, and in the slumber path
fails the power-down, which sends it to the forced-off path (section 15.6) instead. Follow KGSL.

GPU software reset (skipped on A610, whose 11 nm parts have a faulty reset line, and on A8xx): write RBBM_SW_RESET_CMD = 1 (or 0 to
release), read it back, wait 1 us; after asserting, wait a further 100 us.

### 15.8 RSCC and PDC

**RPMh init** (probe, not on A8xx, where AOP sets it up):

RSCC writes (RSCC offsets):

| Register | Value |
|---|---|
| RSC_STATUS0_DRV0 (0x4) | 0x01000000 (bit 24) |
| PDC_SLAVE_ID_DRV0 (0xb) | 1 |
| HIDDEN_TCS_CMD0_DATA (0xe), ADDR (0xd) | 0, 0 |
| HIDDEN_TCS_CMD0_DATA + 2, ADDR + 2 | 0, 0 |
| HIDDEN_TCS_CMD0_DATA + 4 | 0x80000021 on the A740 family and A722, else 0x80000000 |
| HIDDEN_TCS_CMD0_ADDR + 4 | 0 |
| OVERRIDE_START_ADDR (0x100) | 0 |
| PDC_SEQ_START_ADDR (0x8) | 0x4520 |
| PDC_MATCH_VALUE_LO (0x9) | 0x4510 |
| PDC_MATCH_VALUE_HI (0xa) | 0x4514 |

RSCC sequencer microcode, five words written from SEQ_MEM_0_DRV0 (0x180; 0x154 on the A740 family and A722):

| Chips | Words |
|---|---|
| A650 family, A7xx | 0xeaaae5a0, 0xe1a1ebab, 0xa2e0a581, 0xecac82e2, 0x0020edad |
| other A6xx | 0xa7a506a0, 0xa1e6a6e7, 0xa2e081e1, 0xe9a982e2, 0x0020e8a8 |

PDC, only on chips whose PDC is not owned by AOP (everything before the A650 family except A7xx):

1. Sequencer microcode at `gmu_pdc_seq` MEM_0: 0xfebea1e1, 0xa5a4a3a2, 0x8382a6e0, 0xbce3e284, 0x002081fc.
2. TCS1 (CONTROL block at 0x1572): CMD_ENABLE_BANK = 7, CMD_WAIT_FOR_CMPL_BANK = 0, CONTROL = 0; then three commands (each
   MSGID, ADDR, DATA; command n starts at CMD0_MSGID + 4n):
   - cmd0: 0x10108, 0x30010, 1
   - cmd1: 0x10108, 0x30000, 0
   - cmd2: 0x10108, `pdc_address_offset`, 0
3. TCS3 (at 0x15d6): same bank settings; commands:
   - cmd0: 0x10108, 0x30010, 2
   - cmd1: 0x10108, 0x30000, 2 on A618, A619 and the A650 family, otherwise 3
   - cmd2: 0x10108, `pdc_address_offset`, 3
4. `pdc_address_offset` is 0x30090 on A618 and the A640 family, 0x300a0 on A619, otherwise 0x30080.

Always (also for AOP-owned PDCs): PDC GPU_SEQ_START_ADDR (0x1148) = 0, GPU_ENABLE_PDC (0x1140) = 0x80000001, then a write barrier.

What the PDC TCS commands mean (KGSL `adreno_a6xx_gmu.c`, Linux `drivers/soc/qcom/rpmh-rsc.c`):

- MSGID 0x10108 is an RPMh command header: bit 16 write, bit 8 response required, bits 3:0 length 8 (bytes). Each command
  therefore writes one value to one RPMh resource.
- The addresses are RPMh resource addresses from the command database. KGSL looks them up by name at probe: command 0 is the MX
  ARC (`mx.lvl`), command 1 the CX ARC (`cx.lvl`), command 2 the XO clock (`xo.lvl`). Linux's fixed 0x30010, 0x30000 and
  `pdc_address_offset` are the values those names resolve to on the SoCs Linux supports; a new driver should read cmd-db.
- The data words are ARC levels (indices into the resource's level table, section 15.1) or XO states. TCS1 votes MX 1, CX 0 and
  XO 0; TCS3 votes MX 2, CX 2 or 3 and XO 3. From the values (KGSL only calls them the commands for low-power modes), TCS1 is
  the vote the PDC sends when the GPU subsystem goes to sleep and TCS3 the one it sends on wake-up; no source says so directly.
- A620 (KGSL only): a fourth command in each TCS writes the `vrm.soc` resource address + 4 (the VRM regulator's enable field)
  with 0 in TCS1 and 1 in TCS3, so that the SoC regulator follows the GPU. Linux omits it.
- KGSL takes the PDC configuration and sequencer blocks from the device tree when named separately; with a single PDC region
  they sit at +0x80000 and +0x280000 (+0x90000 and +0x290000 on the A640 v2). On A622 with an AOP-owned PDC KGSL skips even the
  sequence start and enable writes.

The PDC and RSCC sequencer microcode words themselves remain opaque: no source decodes their instruction format (section 19).
RSC_STATUS0_DRV0 bit 24, written 1 at RPMh init, disables "SDE" clock gating (KGSL `adreno_a6xx_gmu.c`, `adreno_gen7_gmu.c`
name it so without explaining which block SDE is).

**RSC start** (in firmware start, only if the last stop put the RSC to sleep): GMU RSCC_CONTROL_REQ = 0x2; poll RSCC_CONTROL_ACK
bit 1 every 100 us up to 10 ms; poll RSCC SEQ_BUSY_DRV0 until 0 (100 us, 10 ms); RSCC_CONTROL_REQ = 0. After probe the RSC is
assumed awake (the first start does nothing).

**RSC stop** (only if the firmware was started): RSCC_CONTROL_REQ = 1; poll RSCC RSC_STATUS0_DRV0 for bit 16 (bit 30 on A840 and
the A850 family) every 100 us up to 10 ms; RSCC_CONTROL_REQ = 0; mark the RSC asleep.

### 15.9 Secure init, fuses and speed bins

Once per system boot, on A750 and A8xx: call the secure world's GPU init-registers service (SCM service 0x28, command 0x01, an
SMCCC SiP call with one argument) with request bits ALWAYS_EN (bit 0) | TSENSE_EN (bit 3), plus CLX_EN (bit 2) if the chip has a
CLX table. The bits ask the secure world to program access-controlled GPU registers: ALWAYS_EN those needed whatever the feature
set, BCL_EN (bit 1, not requested by Linux) the battery-current-limit id, CLX_EN the CLX registers, TSENSE_EN the temperature
sensor ids so that the GPU can read its sensors. KGSL (`kgsl_util.h`, `adreno_gen8_gmu.c`) defines one more request bit, 4
TSENSE_MEASURE_DEFAULT_DISABLE: sent together with TSENSE_EN it asks the secure world to switch the sensors to a long
measurement period, and TSENSE_EN alone restores the default; KGSL requests BCL_EN on chips with BCL enabled. When GMU
thermal mitigation is enabled KGSL sends the junction-temperature table described in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md)
section 8 (Tj limit 90.0 C, three throttle levels 50/37/20 % on A830 and A840).
Then read CX_MISC_SW_FUSE_VALUE: bit 2 says ray tracing is available. If no secure world is present, write SW_FUSE_VALUE = 0x7
(ray tracing, fast blend, LPAC) directly and assume ray tracing. A740 always has ray tracing. A failed call is fatal to the boot.

Speed bin, at GPU init:

1. Read the `speed_bin` nvmem cell (a little-endian value of variable size). If the device tree has no such cell and the chip has
   the soft-fuse quirk (X285 family), read CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS bits 8:0 (FINALFREQLIMIT) instead. If neither
   exists, the platform has no speed bin: every OPP is allowed. Any other read error fails the probe.
2. Look the value up in the catalog's (fuse, speed bin) list for the chip (per-chip lists in [AdrenoA6xx.md](AdrenoA6xx.md),
   [AdrenoA7xx.md](AdrenoA7xx.md), [AdrenoA8xx.md](AdrenoA8xx.md)). The OPP supported-hardware mask is `1 << speedbin`; an
   unknown fuse value, or a chip without a list, gets mask `1 << 0` (Linux logs an error).
3. Each OPP in the device tree carries `opp-supported-hw`; only OPPs whose mask overlaps the chip's are used.
4. The value reported to user space (section 17, upper bits of MSM_PARAM_CHIP_ID on catalog entries without a `revn`) is the raw
   fuse value in 16 bits, or 0xffff if there is none or it reads 0.

### 15.10 Timestamps and counters

On GMU-wrapper chips the timestamp is CP_ALWAYS_ON_COUNTER (0x980, 64-bit GPU register) instead. On GMU chips the always-on
counter (19.2 MHz) is read as a 64-bit value with a high/low/high loop (re-read until the high word is stable):
GMU ALWAYS_ON_COUNTER_L/H (0x1f888/0x1f889; A8xx 0x1f840/0x1f841), or CX_AO_COUNTER_L/H (0x1f880/0x1f881) on the A750 family.
The busy counter is XOCLK_0 (section 7.5).

### 15.11 Recovery

1. If GX is on, halt the SQE (CP_SQE_CNTL = 3).
2. GMU-wrapper or RGMU chips: halt the bus, assert then release the software reset.
3. Stop the GMU (forced off if hung, else slumber).
4. Force the CX GDSC off through its power domain and wait (up to 1 s) for the domain's "off" notification, so GX and CX really
   lose state.
5. Resume as in section 7.2.

### 15.12 GMU wrapper and RGMU chips

A610, A612 (RGMU), A702 and A619 holi have no GMU firmware the host talks to. The `gmu` node (wrapper or RGMU) provides only clocks,
a register window and power domains. The driver:

- Treats the chip as legacy (manual SPTPRAC), with no HFI, no firmware load, no OOB, no fence and no keepalive. The core clock is
  handled by the host (OPP table with the core clock), as on pre-A6xx chips.
- Power up (runtime resume): set the GPU OPP at the fast rate (lowest OPP at or above it), power the GMU device, take the GX power
  domain, enable the GPU clocks and then the GMU clocks; A619 holi enables SPTPRAC (section 15.5). Resume devfreq, then activate the
  LLC slices. Any failure undoes the earlier steps in reverse.
- Power down (runtime suspend): deactivate the LLC slices, suspend devfreq, halt the bus including GX (section 15.7), A619 holi
  disables SPTPRAC, disable the GPU clocks and then the GMU clocks, release the GX domain, clear the OPP, release the GMU device. No
  software reset on this path.
- Frequency: set OPPs directly.
- Timestamp (section 15.10): the CP's own CP_ALWAYS_ON_COUNTER (GPU register 0x980, 64-bit), not a GMU register.
- Still writes the GMU AO CGC registers for clock gating (section 15.4) through the window.
- Writes the GBIF CX settings itself during hardware init, right after enabling clock gating: on the A610 family (A610, A612,
  A702) GBIF_QSB_SIDE0-3 = 0x00071620, then RBBM_GBIF_CLIENT_QOS_CNTL = 3 (Linux `a6xx_gpu.c`, hardware init). The catalog's
  GBIF list for these chips holds the same four QSB values; it is the GMU firmware-start path (section 7.4, step 10) that is
  skipped. KGSL writes the same five values (`a640_vbif_regs` plus the QoS register) in its A6xx start for A610, A612 and A702.
  A619 holi gets no QSB write from either path.

The A612 RGMU node (`qcom,adreno-rgmu`) uses the same power functions and register-window setup, but Linux does not mark it as a
wrapper, so a few paths differ: the set/clear OOB functions return at once (no OOB), while ring write-pointer writes still go
through the fenced-write poll (section 6.3), the idle check still asks the GMU, the interrupt handler still takes the keepalive,
GX-on is read from SPTPRAC_PWR_CLK_STATUS, and hardware init continues past CP init into the preemption start like a GMU chip.
Recovery takes the wrapper branch (bus halt and software reset).

**RGMU under KGSL.** KGSL (`adreno_a6xx_rgmu.c`, `adreno_a6xx_rgmu.h`, `a6xx_reg.h`; device-tree compatible `qcom,gpu-rgmu`,
interrupts `kgsl_oob` and `kgsl_rgmu`, clocks `gmu` at 200 MHz and `core`) does run the RGMU firmware, and the AHB fence and
keepalive are real on it. RGMU-only registers (GMU register window dword offsets):

| Register | Offset | Use |
|---|---|---|
| RGMU_CX_INTR_GEN_EN | 0x1f80f | 0x20060: bits 5 and 6 (timers) and 17 (host-to-RGMU) may raise RGMU interrupts |
| RGMU_CX_RGMU_TIMER0 / TIMER1 | 0x1f834 / 0x1f835 | snapshot only |
| RGMU_CX_PCC_CTRL | 0x1f838 | 1 runs the RGMU core (PCC), 0 holds it |
| RGMU_CX_PCC_INIT_RESULT | 0x1f839 | bit 0 set when the firmware has initialised |
| RGMU_CX_PCC_BKPT_CFG, BKPT_ADDR, STATUS, DEBUG | 0x1f83a - 0x1f83d | debug |
| GMU_HOST2GMU_INTR_EN_2 / EN_3 | 0x1f999 / 0x1f99a | 0x00ff0000 / 0xff000000: route OOB set bits 23:16 and clear bits 31:24 to the RGMU |
| GMU_AO_RGMU_GLM_SLEEP_CTRL | 0x23b80 | bit 7 "sleep request valid" |
| GMU_AO_RGMU_GLM_SLEEP_STATUS | 0x23b81 | bit 1 acknowledges the CRC-disable (BCL off) request |
| GMU_AO_RGMU_GLM_HW_CRC_DISABLE | 0x23b82 | 0 enables BCL hardware, 1 disables it |

KGSL power-up of an RGMU chip, after clocks and the CX domain are on:

1. GENERAL_7 = 1 (retention), then write the whole `a612_rgmu.bin` (raw ITCM image) from CM3_ITCM_START.
2. IFPC enabled: GMU_PWR_COL_INTER_FRAME_HYST = 0xa << 16 | 0x1680, GMU_PWR_COL_INTER_FRAME_CTRL = 1 (IFPC enable).
3. RGMU_CX_INTR_GEN_EN = 0x20060; AO_INTERRUPT_EN = bit 3; HOST2GMU_INTR_EN_2 = 0x00ff0000; HOST2GMU_INTR_EN_3 = 0xff000000.
4. AHB_FENCE_RANGE_0 = 0x80a008a0 (as A6xx, section 7.4); AO_AHB_FENCE_CTRL = 0 (allow).
5. GLM_HW_CRC_DISABLE = 0 (BCL hardware interface on; KGSL does this on every start, whether or not BCL is enabled).
6. Barrier, RGMU_CX_PCC_CTRL = 0 then 1; poll PCC_INIT_RESULT bit 0 for up to 100 ms; the firmware version is in GENERAL_0.
7. Unmask GMU2HOST bits 31:24 (RGMU error messages; bit 24 is a firmware error, handled as a GMU fault) and AO FENCE_ERR.
8. OOB GPU request for the GPU start (set bit 16, ack bit 16, clear bit 24; perf counters 17/17/25), then the A6xx start, which
   writes the A640-style GBIF list and QoS value.

Power-down: power counters off (POWER_COUNTER_ENABLE = 0); GLM_HW_CRC_DISABLE = 1 (always), poll GLM_SLEEP_STATUS bit 1 (10 ms),
clear GLM_SLEEP_CTRL bit 7; halt the GBIF arbiter (GBIF_HALT bit 1, wait for the acknowledgement, write 0); with IFPC wait for
the GX GDSC to report off (SPTPRAC_PWR_CLK_STATUS bit 6, 100 ms); RBBM_BLOCK_GX_RETENTION_CNTL = 0; then clocks and domains off.
GX is on when SPTPRAC_PWR_CLK_STATUS bit 6 is clear. On a fault KGSL halts the core (PCC_CTRL = 0) and puts the fence in allow
mode. Whether the RGMU firmware also works with the Linux wrapper path (no firmware loaded: the fence and keepalive writes then
have no firmware behind them, but the register block is hardware) has not been checked (section 19).

## 16. Quirks and workarounds

| Condition | Workaround |
|---|---|
| A650 family, A7xx, A8xx | Veto FAL10 at boot (CX_FALNEXT_INTF and CX_FAL_INTF = 1) |
| A7xx, A621, 7c3 | GEMNoC workaround: CX_FALNEXT_INTF = 1 when collapsing |
| A740 family, A722, A8xx | RSCC TCS status registers are 4 dwords higher; ten TCSs instead of four |
| A740 family, A722 | RSCC sequencer memory at 0x154, hidden TCS command 2 data 0x80000021 |
| A840, A850 family | RSC stop waits for bit 30 instead of 16 |
| GMU firmware whose word at CM3_DTCM_START + 0xff8 is at most 0x20010004 | Boot handshake 0xbabeface instead of 0x100 in bits 8:0 |
| Newer A6xx (non-legacy) | No warm boot: always reload the firmware |
| A8xx | GPU and GMU slice count: slice mask = `(1 << max_slices) - 1` ANDed with CX_MISC_SLICE_ENABLE_FINAL (0x87, not on 8XX_GEN1); the number of slices goes into chip id bits 7:4 |
| A8xx | RSCC inside the GPU block at +0x50000 bytes; PDC/RSCC set up by AOP |
| a630_sqe.fw older than 1.90 without patch | Reject (no CP_WHERE_AM_I, security fixes missing) |
| a650_sqe.fw older than 0.95 | Reject |
| A750 family | AB bandwidth vote at 25 % of the IB vote |
| A6xx BCM votes | Fixed BCMs always vote performance mode |
| Firmware without a zap shader | Write RBBM_SECVID_TRUST_CNTL = 0 from the host |
| A612 | Linux: RGMU firmware not run, no OOB, wrapper power path, but fenced writes and keepalive still used. KGSL: RGMU firmware loaded and run, OOB through bits 16/24 (section 15.12) |
| A6xx | AHB_FENCE_RANGE_0: Linux writes 0x802800a0, KGSL 0x80a008a0 (range from CP_CONTEXT_SWITCH_CNTL); use KGSL's (section 7.4) |
| A8xx | Keepalive is 0x1f7e4; Linux's hang path writes 0x1f8c3 by mistake (section 6.4) |
| A8xx | GMU AO CGC_MODE_CNTL: Linux writes 0, KGSL a per-chip mode (section 15.4) |
| A610 family | GBIF QSB_SIDE0-3 = 0x00071620 written by the host in hardware init, since no GMU firmware start runs (section 15.12) |
| A610, A8xx | No GPU software reset (A610: faulty reset line on 11 nm parts) |
| Generic A618 catalog entry | No clock-gating list: hardware clock gating left untouched |
| A618, 7c3 | Governor may clamp to the lowest frequency when idle; other chips keep the frequency |
| A722 | GBIF_CX_CONFIG bits 31:29 = 2 at boot |
| A8xx | GBIF_CX_CONFIG = 0x20023000 and MRC_GBIF_QOS_CTRL = 0x33 at boot, written after the GBIF list, so the A850 family's list value 0x20023020 does not survive; KGSL agrees for the A830/A840 (it has no A850 entry, section 19) |
| A8xx | KGSL writes GBIF_HALT = bit 3 at GMU boot to clear a halt left by a reset without a GDSC collapse (section 7.4) |
| System profiling active | Hold the PERFCOUNTER OOB (blocks IFPC), because collapse loses perf-counter selects |

## 17. Kernel-to-user interface

Linux exposes almost nothing of the GMU to user space; these parameters depend on it:

| Parameter | Value | Source |
|---|---|---|
| MSM_PARAM_TIMESTAMP (0x05) | 64-bit always-on counter (section 15.10) | GMU counter registers |
| MSM_PARAM_CHIP_ID (0x03) | Chip id (A8xx with the slice count in bits 7:4); for catalog entries without a `revn` (all A7xx and A8xx, and 8 of the 19 A6xx entries), the speed-bin value in bits 47:32 (0xffff if none) | sections 1.2, 15.9 |
| MSM_PARAM_MAX_FREQ (0x04) | Highest GPU OPP | frequency table |
| MSM_PARAM_SUSPENDS (0x0a) | Number of runtime suspends (slumbers) | |
| MSM_PARAM_SYSPROF (0x0b, write, needs perfmon capability) | 1 keeps perf counters across context switches; 2 also keeps the GPU from suspending. While any context has 1 or 2 set, the host holds the PERFCOUNTER OOB on GMU chips | |
| MSM_PARAM_RAYTRACING (0x11) | Ray-tracing fuse (section 15.9) | |
| MSM_PARAM_AQE (0x17) | AQE image loaded and more than one ring | section 8.2 |

Module parameters of the Linux driver relevant here: `disable_acd` (skip ACD), `enable_preemption`.

## 18. Implementation checklist

1. **Identify** the chip from the device tree (section 1.2) and select its catalog row: firmware names, GMU arrangement, chip-id
   override, BCMs, CGC values, lists from the companion tables.
2. **Map** the GPU block, GMU window, RSCC, PDC, CX_MISC (section 4); check the GMU offset arithmetic by reading
   GMU_CORE_FW_VERSION or HFI_CTRL_STATUS with CX powered.
3. **Wrapper chips first** (A610/A702) if available: power domains, clocks, OPPs, bus halt and reset; then SQE load and CP init.
   This exercises section 8.2 and 10.13 without the GMU.
4. **Votes**: parse cmd-db rails and BCMs; print the GX/CX/dependency/BCM vote tables and compare by hand with section 15.1-15.2.
5. **GMU cold boot**: RPMh init, firmware block loader (validate every block range), firmware start up to the 0xbabeface / 0x100
   handshake. Test: CM3_FW_INIT_RESULT reaches the expected value; HFI_CTRL_STATUS bit 0 sets.
6. **HFI**: queue table, send/receive, the startup sequence (section 10.11). Test: every acknowledgement has error 0; deliberately
   send an unknown id and check the error path.
7. **OOB GPU set/clear**, then GPU register access, SQE upload and version check, CP_SQE_CNTL, CP_ME_INIT, zap / secure mode.
   Test: a NOP submission retires; RBBM_SECVID_TRUST_CNTL is not touched when a zap shader is present.
8. **Frequency**: GX_BW_PERF_VOTE at every level; read back through the busy counter and the always-on counter.
9. **Slumber and resume** in a loop (thousands of cycles), cold boot first; then, optionally, the TCM-retention warm boot on
   A7xx/A8xx (section 7.2, step 7), comparing CM3_FW_INIT_RESULT and HFI behaviour with the cold path.
10. **Clock gating** on and off (section 15.4); confirm RBBM_CLOCK_CNTL or the P2S TXDONE handshake.
11. **IFPC** (A750, A8xx): enable, then submit with gaps longer than 300 us; verify fenced writes never report a drop after the
    retry and that power-up-list registers survive (read them back after a collapse).
12. **Faults**: watchdog and CM3 fault interrupts lead to forced off and a clean resume; crash dumper produces a register dump.
    Unmask both candidate CM3_FAULT bits (15 and 23, section 14) and log which one fires.
13. **Fence and keepalive**: with IFPC on, write CP_RB_WPTR and a context-switch register while GX is collapsed and log
    AHB_FENCE_STATUS after each, to confirm which WRITEDROPPED bit each sets (sections 5 and 6.3).
14. **A612 (RGMU)** only if the KGSL-style RGMU path is used: firmware load, PCC_INIT_RESULT, OOB bits 16/24 (section 15.12).

## 19. Open gaps

Searched for every entry: mainline Linux `drm/msm` and `drivers/soc/qcom`, Mesa (`freedreno` registers, `qrisc`, `decode`), and
both KGSL trees named in section 2. Firmware images were not disassembled. Each gap is classified by what would close it.

### Not needed by a driver (hardware or firmware internals)

A driver works without these; it writes the documented values and never needs their meaning.

- **Which GPU client each SCID field selects** (SYSTEM_CACHE_CNTL_1 and GBIF_SCACHE_CNTL1, five or six fields, and the A8xx
  GBIF_SCACHE_CNTL0 fields at 21:16 and 27:22; section 9.5). Every driver writes the same SCID into all of them. KGSL names only
  the UCHE field (CNTL0 14:10) and the A6xx MMU-500 "GPU MV" (CCU) field at CNTL1 19:15. Only matters for per-client slice
  tuning; experiment: give one field at a time a different slice and watch the LLCC per-slice counters.
- **CP_SQE_UCODE_DBG sections 1, 2, 3 and 6** (section 6.5): debug-dump contents that neither Linux, Mesa nor KGSL decodes; a
  crash dump can store them raw.
- **QRisc `jumpd` second source** (section 8.3): only needed to disassemble AQE support code; Mesa observes only `jumpd $lr, $lr`.
- **PDC and RSCC sequencer microcode words and the hidden-TCS data 0x80000021 / 0x80000000** (section 15.8): copied as fixed
  values by both drivers; their instruction format is not public.
- **HFI INIT `seg_id` and CORE_FW_START `handle`**: both drivers send only 0, the value to use.
- **Feature data words** of CLOCKS_ON, BUS_ON, RAIL_ON, HWCG, THROTTLE, NAP, DIDT, CB, DBQ, TDCVS and DCE (section 10.7): no
  driver sends these features, so the firmware's defaults apply.

### Covered by other documents

- **Speed-bin to OPP mapping tables**: per chip in [AdrenoA6xx.md](AdrenoA6xx.md) (section 1), [AdrenoA7xx.md](AdrenoA7xx.md)
  (section 18) and [AdrenoA8xx.md](AdrenoA8xx.md) ("Speed bins"); the lookup itself is section 15.9 here.

### Needs a hardware test

The behaviour below is documented by at least one source, but the sources disagree, only infer it, or leave the recovery
untried:

- **A850 family GBIF_CX_CONFIG bit 5.** Its Linux GBIF list writes 0x20023020, which the generic A8xx boot write of 0x20023000
  then overwrites, so the value in effect under Linux is 0x20023000. KGSL has no A850-family entry (no `gen81100`/`gen81400`
  chip) and its other A8xx lists never set bit 5. Experiment: boot an A850 with each value and compare GBIF_CX_CONFIG
  read-back, bus error interrupts and memory-bound throughput.
- **CM3_FAULT bit**: Linux and its register database say GMU2HOST_INTR_INFO bit 23, KGSL bit 15 (section 14). Unmask both and
  provoke a firmware fault (NMI through CM3_CFG bit 9) to see which bit is set.
- **AHB_FENCE_STATUS bits**: the split "bit 0 = drop outside AHB_FENCE_RANGE_0, bit 1 = drop inside" is inferred from which
  writes KGSL checks against which bit (sections 5 and 6.3). Test as in checklist item 13.
- **A6xx AHB_FENCE_RANGE_0**: KGSL 0x80a008a0 against Linux 0x802800a0 (section 7.4). With IFPC on, check that context-switch
  register writes during collapse are reported (bit 1) only with KGSL's value.
- **A8xx keepalive and fence poll in the GPU interrupt handler**: KGSL does both at 0x1f7e4, Linux neither (sections 6.4 and 14).
  Run IFPC with frequent GPU interrupts and look for lost or spurious RBBM interrupts with each variant.
- **GMU AO CGC_MODE_CNTL**: on A8xx Linux writes 0 and KGSL a per-chip mode; on the A750 Linux writes 0x20202 and KGSL 0x20222
  plus GMU_CX_GMU_WFI_CONFIG = 3 (section 15.4). Compare idle power and GPU stability with both.
- **HFI queue table `size`**: Linux 168, KGSL 210 (section 9.2); both evidently work, so the firmware ignores the field. Confirm
  by booting with each.
- **A612 RGMU**: the KGSL boot sequence (section 15.12) has not been tried with mainline's GMU-wrapper power path, and Linux's
  fenced writes and keepalive on A612 run without the RGMU firmware started.
- **TCM-retention warm boot on A7xx/A8xx** (section 7.2, step 7): Linux uses it, KGSL never does. Compare warm and cold resume
  on a few hundred slumber cycles.
- **Thermal and BCL tables** ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 8): KGSL values for A830/A840 only; their effect
  (throttle points, levels) needs a thermal-load test.
- **Recovery from failures Linux only logs**: a bus-halt poll timeout and a slumber that never clears CX busy now follow KGSL's
  forced-off fallback (sections 15.5 and 15.7); that this fallback leaves the GPU resumable has not been tried.
- Nothing in this document has been tried on hardware.
