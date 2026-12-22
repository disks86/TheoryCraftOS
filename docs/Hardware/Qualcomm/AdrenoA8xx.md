# Qualcomm Adreno A8xx (A810, A830, A840, A845, A850, X2-85, X2-90)

This document describes the eighth generation of Adreno GPUs well enough to write a kernel driver and the
hardware-facing part of a user-mode driver. It covers what is new or different on A8xx: slices, the pipe and slice
register aperture, the new register map of the command processor (CP), the per-chip register lists, the power-up list
with dynamic triplets, and bring-up and recovery. Subjects that A8xx shares with earlier parts are only summarised here,
and link to their own documents:

- GMU, HFI, RPMh and GMU firmware: [AdrenoGmu.md](AdrenoGmu.md)
- PM4 packets, ring and IB formats, CP events: [AdrenoCommandStream.md](AdrenoCommandStream.md)
- Shader instruction set (ir3): [Ir3ShaderIsa.md](Ir3ShaderIsa.md)
- The A7xx generation that A8xx grows from (BR/BV concurrent binning, LPAC, preemption records): [AdrenoA7xx.md](AdrenoA7xx.md)
- The A6xx generation (UBWC, GBIF, SMMU and pagetable switching, the register layout most blocks still follow):
  [AdrenoA6xx.md](AdrenoA6xx.md)
- The display engine (DPU), which is a separate device: [DisplayMdpDpu.md](DisplayMdpDpu.md)

Companion files, generated from the register databases and the Linux chip table:

| File | Contents |
|---|---|
| [AdrenoA8xx.Registers.md](AdrenoA8xx.Registers.md) | Every non-context register valid on A8xx (RBBM, CP, VSC, UCHE, GBIF, GMU, GMU AO, CX_MISC, CX_DBGC, RSCC), with fields |
| [AdrenoA8xx.StateRegisters.md](AdrenoA8xx.StateRegisters.md) | Context (pipeline state) registers 0x8000-0xffff valid on A8xx, with fields |
| [AdrenoA8xx.Enums.md](AdrenoA8xx.Enums.md) | Enumerations used by the register fields, the A8xx values only |
| [AdrenoA8xx.Descriptors.md](AdrenoA8xx.Descriptors.md) | Sampler, texture/image/buffer and mesh descriptor layouts |
| [AdrenoA8xx.Catalog.md](AdrenoA8xx.Catalog.md) | Per-chip CP protection tables, non-context register values, power-up and IFPC lists, GBIF values |
| [AdrenoA8xx.PerfCounters.md](AdrenoA8xx.PerfCounters.md) | Performance-counter groups, their select and counter registers, and all countables |
| [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md) | The downstream KGSL driver's per-chip entries and lists, compared with Linux; context-record tables of the SQE images; meaning of the commented chicken bits; power-limit and thermal tables |
| [AdrenoA8xx.Snapshot.md](AdrenoA8xx.Snapshot.md) | Crash-dump and debug-bus data from KGSL: cluster, state-type and debug-bus IDs, indexed CP state, per-chip capture lists and register ranges |
| [AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md) | The GMU hardware-scheduler protocol KGSL uses on every A8xx (written by hand from KGSL): queues, bring-up, GPU boot through the GMU, contexts, submission and doorbells, sync objects and hardware fences, fault decoding and recovery, slumber, trace buffer, DCVS hand-off |

## 1. Scope and identification

### Chips

Two families exist. Linux names them `ADRENO_8XX_GEN1` and `ADRENO_8XX_GEN2`; Mesa uses the same split for its
generation properties.

| Chip ID | Marketing name | SoC (code name) | Family | Slices (max) | GMEM | Notes |
|---|---|---|---|---|---|---|
| 0x44010000 | A810 | (not named in the sources) | GEN1 | 1 | 576 KiB | Zap shader `gen80300_zap.mbn`; no AQE firmware |
| 0x44010200 | A812 | - | GEN1 (Mesa only) | 1 | 576 KiB | Mesa entry only (shares the A810 entry); no Linux catalog entry |
| 0x44030000 | A825 | - | GEN1 (Mesa only) | 2 | 2432 KiB | Mesa entry only |
| 0x44030a20 | A829 | - | GEN2 (Mesa only) | 2 | 2432 KiB | Mesa entry only (Mesa gives it the GEN2 properties) |
| 0x44050001 | A830 | SM8750 | GEN1 | 3 | 12 MiB | Mesa also matches 0x44050000 and lists an A831 (0x44050100) with the same parameters |
| 0x44050a01 | A840 | Kaanapali | GEN2 | 3 | 18 MiB | Mesa matches 0x44050a31 (3 slices) and 0x44050a21 (2 slices, 12 MiB) |
| 0x44041400 | A845 | - | GEN2 | 3 | 12 MiB | Uses the A850 lists (except non-context registers), thin-memory config 14 |
| 0x44051401 | A850 | - | GEN2 | 3 | 18 MiB | Thin-memory config 14 |
| 0x44060000 | X2-85 (x285 family) | - | GEN2 | 3 | 15.75 MiB | Mesa: 0x44060030 X2-85, 0x44060020 X2-45 (2 slices, 10.5 MiB) |
| 0x44070001 | X2-85 / X2-90 | Glymur (Snapdragon X2 Elite) | GEN2 | 4 | 21 MiB | Mesa: 0x44070031 X2-85 (3 slices), 0x44070041 X2-90 (4 slices) |

### KGSL revisions and the chips without a Linux entry

Qualcomm's downstream driver (KGSL, see section 2) names A8xx chips by a revision `8.minor.patch`, and writes `major
<< 24 | minor << 16 | patch << 8` to `GMU_GENERAL_10`, the same register and encoding as Linux's GMU chip ID (section
8). That ties the revisions to chips: 8.0 = A830, 8.1 = X2 0x44070001, 8.2 = A840, 8.3 = A810, 8.10 = x285 0x44060000,
8.11 = A850, 8.14 = A845. KGSL also has entries that Linux lacks. Two of them match Mesa-only chips on GMEM size,
slice count and family: 8.6 (2432 KiB, 2 physical slices, A830 family, all slices always on, like Mesa's GEN1) is the
A825 (0x44030000), and 8.9 (2432 KiB, 2 slices, A840 family, which reads the slice mask, like Mesa's GEN2) is the A829
(0x44030a20). 8.4 (12 MiB, A830 firmware, protect and GBIF lists, its own non-context list) matches Mesa's A831
(0x44050100, A830 parameters). 8.5 (18 MiB, A840 firmware and lists) has no Mesa entry. 8.8 and 8.17 are 1-slice, 576
KiB parts built like A810; Mesa's A812 (0x44010200) may be one of them. These matches are inferred from parameters:
KGSL selects its entry by device-tree compatible string and carries no chip ID. Firmware, lists and limits for every
KGSL entry are in [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md).

The device-tree compatibles name the chip ID: `qcom,adreno-44050001` (SM8750), `qcom,adreno-44050a01` (Kaanapali),
`qcom,adreno-44070001` (Glymur) and `qcom,adreno-44010000` (in the binding only), always followed by `qcom,adreno`. The
GMU node uses `qcom,adreno-gmu-830.1`, `qcom,adreno-gmu-840.1`, `qcom,adreno-gmu-810.0`, `qcom,adreno-gmu-x285.0`,
`qcom,adreno-gmu-x285.1` (Glymur) or `qcom,adreno-gmu-x290.1`, followed by `qcom,adreno-gmu`.

### Chip ID layout

The chip ID is four bytes: core (0x44 on A8xx), major, minor, patch. On A8xx the major byte is not the marketing
number; match the whole ID. The low byte has two nibbles with a meaning of their own:

- Bits 3:0: patch level (the silicon revision in the device tree).
- Bits 7:4: on GEN2 parts, the number of enabled slices. The device tree and the Linux chip table carry 0 here; the
  driver reads the enabled-slice mask after the GMU has booted and ORs the slice count into these bits. A840 0x44050a01
  becomes 0x44050a31 with 3 slices, which is the ID Mesa expects. GEN1 parts do not support partial slice
  configurations: the mask is all slices and the nibble is not changed.

When the chip ID is reported to user space and the table entry has no `revn`, the Linux driver places the speed bin in
bits 63:32 of the 64-bit chip-ID parameter. Mesa treats the upper 16 bits of its 64-bit chip IDs as a speed-bin
wildcard (0xffff matches any bin).

### Slice count and GMEM size

The enabled slices are `CX_MISC_SLICE_ENABLE_FINAL` (CX_MISC word offset 0x87) ANDed with a mask of `max_slices` bits.
GMEM is divided evenly between slices; the usable size is `(table_gmem / max_slices) * enabled_slices`. Mesa's per-chip
table carries the same numbers (for example 18 MiB with 3 slices and 12 MiB with 2 for A840).

### Speed bins

A speed bin selects the OPP entries (`opp-supported-hw`) that the chip may use. The bin comes from the `speed_bin`
nvmem cell if the device tree has one. On chips with the SOFTFUSE quirk (the x285 family) and no nvmem cell, it comes
from `CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS.FINALFREQLIMIT` (bits 8:0, CX_MISC offset 0x405). The fuse value is mapped
through a per-chip table to a bin number. Every table also maps fuse 0 to bin 0. The bin selects the OPP entries whose
`opp-supported-hw` has bit `BIT(bin)` set; a fuse value missing from the table falls back to `BIT(0)` (the driver logs
it).

| Chip | Fuse value -> bin |
|---|---|
| A830 | 252 -> 0, 242 -> 1, 232 -> 2, 221 -> 3, 190 -> 4 |
| X2-85/X2-90 (both IDs) | 388 -> 1, 357 -> 2, 284 -> 3 |
| A840 | 273 -> 1, 252 -> 2, 221 -> 3 |
| A810 | 242 -> 1, 221 -> 2 |
| A845 | 0xd8 (216) -> 0, 0x11c (284) -> 1 |
| A850 | 284 -> 2, 216 -> 3 |

## 2. Sources

All facts were taken from these trees, read as data:

- Mesa, commit 3a97c266:
  - `src/freedreno/registers/adreno/a6xx.xml`, `a6xx_gmu.xml`, `a6xx_enums.xml`, `a7xx_enums.xml`, `a8xx_enums.xml`,
    `a6xx_descriptors.xml`, `a8xx_descriptors.xml`, `a6xx_perfcntrs.xml`, `a7xx_perfcntrs.xml`, `a8xx_perfcntrs.xml`,
    `a8xx_perfcntrs.json`, `adreno_pm4.xml`, `adreno_common.xml`, and `src/freedreno/registers/rules-fd.xsd` for the
    variant syntax.
  - `src/freedreno/common/freedreno_devices.py` (device table, A8xx generation properties, magic registers).
  - `src/freedreno/fdl/fd6_view.cc` (texture and buffer descriptor packing for A8xx).
  - `src/freedreno/vulkan/tu_cmd_buffer.cc`, `tu_lrz.cc`, `tu_cs.h`, `tu_device.cc` and the
    other `A8XX` branches in `src/freedreno/vulkan` (user-mode differences).
- Linux, commit 21eda3ea:
  - `drivers/gpu/drm/msm/adreno/a8xx_gpu.c`, `a8xx_preempt.c`, `a8xx_catalog.c`.
  - `drivers/gpu/drm/msm/adreno/a6xx_gpu.c`, `a6xx_gpu.h`, `a6xx_gmu.c`, `a6xx_gmu.h`, `a6xx_hfi.c`, `a6xx_hfi.h`,
    `adreno_gpu.c`, `adreno_gpu.h`, `adreno_device.c` (shared A6xx-A8xx code with A8xx branches).
  - `drivers/gpu/drm/msm/msm_gpu.h` (ring size and `CP_RB_CNTL` default), `drivers/gpu/drm/msm/registers/adreno/*.xml`
    (used where a name in the Linux chip table is not in Mesa's database).
  - `Documentation/devicetree/bindings/display/msm/gpu.yaml`, `gmu.yaml`;
    `arch/arm64/boot/dts/qcom/sm8750.dtsi`, `kaanapali.dtsi`, `glymur.dtsi`.

Sources other than Mesa and Linux (each fact taken from them names its source where it is stated):

- **KGSL**: Qualcomm's downstream Adreno kernel driver, `git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel`,
  branch `gfx-kernel.lnx.16.0.r15-rel`, commit 7f4e7b27 (August 2026): `adreno-gpulist.h` (gen8 entries and lists),
  `adreno_gen8.c`, `adreno_gen8.h`, `adreno_gen8_gmu.c`, `adreno_gen8_hfi.c`, `adreno_gen8_hwsched.c`,
  `adreno_gen8_hwsched_hfi.h`, `adreno_gen8_preempt.c`, `adreno_gen8_ringbuffer.c`, `adreno_gen8_snapshot.c`,
  `adreno_gen8_snapshot.h`, `adreno_gen8_*_snapshot.h`, `gen8_reg.h`, `adreno.c`, `adreno.h`, `kgsl_util.h`; for the
  hardware-scheduler companion also `adreno_hfi.h`, `adreno_gen8_hwsched_hfi.c`, `adreno_hwsched.c`, `adreno_hwsched.h`,
  `kgsl_gmu_core.h`, `kgsl_gmu_core.c`, `kgsl_sync.c`, `kgsl.h` and `include/uapi/linux/msm_kgsl.h`. KGSL is the
  vendor's own driver and may differ from mainline; where they disagree, both values are given.
- **linux-firmware**: `qcom/gen80000_sqe.fw`, `gen80100_sqe.fw`, `gen80200_sqe.fw`, `gen81100_sqe.fw` and `WHENCE`, inspected
  as data only (the context-record table, section 10); `qcom/gen80000_gmu.bin`, `gen80100_gmu.bin`, `gen80200_gmu.bin`,
  `gen81100_gmu.bin` (commit 69bc1ab), read only for their version words and capability bytes
  ([AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md), section 2).
- **KGSL history**: commit messages ca90af4 and 717e1cd of the same branch, read from a tree-less clone
  (`reference/qcom-graphics-kernel-lnx16-history`), for the purpose of FAST_CONTEXT_DESTROY and the contiguity of the
  deferred-GMEM preemption records ([AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md), sections 5.3 and 6.4).
- **Mesa** parts the first pass did not read: `src/freedreno/common/freedreno_dev_info.py`, `src/freedreno/vulkan/tu_shader.cc`
  (the QCTDD10982019 quirk); **Linux** `drivers/soc/qcom/ubwc_config.c` and `include/linux/soc/qcom/ubwc.h`.

The generator scripts that produced the companion files are kept outside the repository (see section 19).

## 3. Hardware overview

An A8xx GPU is an A7xx-style design that is split into **slices**. Each slice holds its own share of the back end:
render backends (RB) with their colour and depth caches (CCU), part of GMEM, and per-slice copies of some front-end
blocks (primitive control, VPC, LRZ). One set of global blocks serves all slices: the command processor, UCHE (the L2),
GBIF (bus interface to the system NoC), the always-on GMU, RBBM (status, interrupts, clocks, perf-counter control).
The slice count differs per part (one on A810, two on the smaller parts, three on A830/A840/A850, four on X2-90).

Inside the CP there are several **pipes**, each with its own register copy for some CP and front-end registers:

| Pipe ID | Name | Role |
|---|---|---|
| 0 | NONE | Global registers (no aperture) |
| 1 | BR | Binning-render pipe: draws and renders bins |
| 2 | BV | Binning-visibility pipe: runs the binning pass ahead of BR (concurrent binning) |
| 3 | LPAC | Low-priority asynchronous compute pipe (a separate ring) |
| 4 | AQE0 | Auxiliary queue engine 0 (needs `*_aqe.fw`) |
| 5 | AQE1 | Auxiliary queue engine 1 |
| 6 | DDE_BR | DDE engine of the BR side (purpose not described in the sources) |
| 7 | DDE_BV | DDE engine of the BV side |

As on A7xx, BR and BV run the same command stream: the CP splits it with `CP_THREAD_CONTROL`, and they synchronise
through timestamps. The kernel disables concurrent binning by default (see the `CP_THREAD_CONTROL` at CP init).

Other blocks:

- **GMU**: a Cortex-M3 power controller in the CX domain. It boots from a firmware image the kernel loads into its
  TCMs, votes clocks and voltage through RPMh, and does inter-frame power collapse (IFPC). A8xx drops the PDC
  programming that A6xx needed: the AOP firmware sets up the PDC and the RSCC sequences.
- **RSCC**: the RPMh client sequencer of the GPU. On A8xx it sits at byte offset 0x50000 inside the GPU register region
  (not inside the GMU region and not as a separate region as on A650/A7xx).
- **CX_MISC** (`cx_mem`): fuses, slice enable, the GX power status and TCM retention control.
- **SMMU**: the Adreno SMMU (`adreno_smmu`), two stream IDs for the GPU and SID 5 for the GMU.
- **LLCC**: the system cache, used through GBIF slice-cache control registers.

## 4. Bus resources

From the SM8750, Kaanapali and Glymur device trees:

| Resource | SM8750 (A830) | Kaanapali (A840) | Glymur (X2) |
|---|---|---|---|
| GPU registers `kgsl_3d0_reg_memory` | 0x03d00000, 0x6d000 | 0x03d00000, 0x6c000 | 0x03d00000, 0x6c000 |
| `cx_mem` (CX_MISC) | 0x03d9e000, 0x2000 | same | same |
| GPU interrupt | SPI 300 | SPI 300 | SPI 300 |
| GMU registers | 0x03d6c000, 0x32000 | 0x03d6c000, 0x68000 | 0x03d6c000, 0x32000 |
| GMU interrupts | `hfi` SPI 304, `gmu` SPI 305 | same | same |
| GX clock controller (`gxclkctl`) | 0x03d64000 | same | same |
| GPU SMMU | `adreno_smmu`, two stream IDs | same | same |
| GMU SMMU | SID 5 | same | same |

GMU clocks: `ahb`, `gmu`, `cxo`, `axi`, `memnoc`, `hub`; A840 has no `axi`, and Glymur adds `rscc`. The GMU has two
power domains: `cx` (GPU_CC_CX_GDSC) and `gx` (the GX GDSC from `gxclkctl`). It talks to the AOP through `qcom,qmp`.
The GPU node has an OPP table (SM8750: 160 MHz to 1.2 GHz) whose entries carry ACD levels and `opp-supported-hw`
masks for the speed bins.

Address arithmetic:

- Register offsets in this document and the companions are in 32-bit words from the GPU register base.
- The GMU registers (0x1a000-0x1ffff and 0x23b00 up) are listed with GPU-base offsets too. To reach one through the GMU
  region, use byte address `offset * 4 - 0x6c000` within that region (the GMU region starts 0x6c000 bytes above the GPU
  base on all three SoCs). Example: `GMU_ALWAYS_ON_COUNTER_L` 0x1f840 is GMU-region byte 0x12100.
- RSCC registers are listed with offsets from the RSCC base, GPU base + 0x50000 bytes.
- CX_MISC and CX_DBGC registers are listed with offsets from their own regions.

Bus bandwidth votes (BCM) used by the GMU firmware's bandwidth table: SH0 bus width 16 (32 on A845 and A850), MC0 width
4, ACV fixed with performance mode BIT(2). The ACV performance-mode bandwidth is 10687500 on A830, A840 and A810, and
16500000 on the others. The GMU votes both the x and y bandwidth values.

## 5. Register reference

The complete register lists are in [AdrenoA8xx.Registers.md](AdrenoA8xx.Registers.md) and
[AdrenoA8xx.StateRegisters.md](AdrenoA8xx.StateRegisters.md). This section lists the registers a kernel driver uses,
grouped by purpose, with the A8xx offset. Offsets that differ from A7xx are marked "moved".

### Command processor

| Offset | Name | Notes |
|---|---|---|
| 0x00800 | CP_RB_BASE (64-bit) | Ring base |
| 0x00802 | CP_RB_CNTL | BUFSZ bits 5:0 = log2(size/8), BLKSZ bits 13:8 = log2(block/8); Linux writes 0x20c (32 KiB ring, 32-byte blocks) |
| 0x00804 | CP_RB_RPTR_ADDR (64-bit) | BR read-pointer shadow address |
| 0x00806 | CP_RB_RPTR | |
| 0x00807 | CP_RB_WPTR | Written with a fenced write (section 6) |
| 0x00808 | CP_RB_RPTR_ADDR_BV (64-bit) | New: BV read-pointer shadow address |
| 0x0080a | CP_RB_RPTR_BV | New |
| 0x0080b-0x00812 | CP_RB_*_LPAC | LPAC ring (moved) |
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | Programmed from the non-context list (0x101) |
| 0x00815 | CP_SQE_CNTL | Moved (was 0x0808). 1 = run, 3 = halt (used before recovery) |
| 0x00816 | CP_SQE_INSTR_BASE (64-bit) | SQE microcode address |
| 0x00818 / 0x0081a | CP_AQE_INSTR_BASE_0 / _1 (64-bit) | AQE microcode address |
| 0x0081c | CP_APERTURE_CNTL_HOST | Pipe/slice aperture for host accesses (section 6) |
| 0x0081d / 0x0081e | CP_APERTURE_CNTL_GMU / _CD | Same layout for the GMU and for CP register writes from the stream |
| 0x00822 | CP_CP2GMU_STATUS | |
| 0x0082a + i | CP_SCRATCH_GLOBAL[0..3] | Scratch registers (A7xx's CP_SCRATCH_REG moved here); [2] holds the last fence |
| 0x00830 + i | CP_SCRATCH_PIPE[0..4] | Per-pipe scratch |
| 0x0084d | CP_APRIV_CNTL_PIPE | Per pipe |
| 0x0084e | CP_PROTECT_CNTL_PIPE | Per pipe |
| 0x0084f | CP_PROTECT_STATUS_PIPE | Per pipe; read on a protect fault |
| 0x00850 + i | CP_PROTECT_GLOBAL[0..63] | Protection table |
| 0x008a0 + i | CP_PROTECT_PIPE[0..15] | Per-pipe protection entries; only [15] is used |
| 0x008b3 / 0x008b4 | CP_HW_FAULT_STATUS_PIPE / _MASK_PIPE | Per pipe |
| 0x008b5 / 0x008b6 | CP_INTERRUPT_STATUS_GLOBAL / _MASK_GLOBAL | Which pipe raised a fault |
| 0x008b7 / 0x008b8 | CP_INTERRUPT_STATUS_PIPE / _MASK_PIPE | Per pipe |
| 0x008c0 | CP_CONTEXT_SWITCH_CNTL | Preemption trigger |
| 0x008d0 + i | CP_PERFCTR_CP_SEL[0..20] | Moved |

The exact offsets of the preemption pseudo-register addresses (`CP_CONTEXT_SWITCH_SMMU_INFO`,
`CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR`), `CP_RL_ERROR_DETAILS_0/1`, `CP_SQE_STAT_ADDR_PIPE`/`_DATA_PIPE`,
`CP_SQE_UCODE_DBG_ADDR_PIPE`/`_DATA_PIPE`, `CP_THREAD_CONTROL` and the IB state registers are in the Registers companion
(CP section).

### Field layouts used by the kernel

`CP_APERTURE_CNTL_HOST`, `_GMU`, `_CD`:

| Bits | Field |
|---|---|
| 5:4 | CONTEXTID3D |
| 11:8 | CLUSTERID |
| 15:12 | PIPEID (pipe numbers above) |
| 18:16 | SLICEID |
| 23 | USESLICEID |

`CP_APRIV_CNTL_PIPE`: bit 0 ICACHE, 1 RBFETCH, 2 RBPRIVLEVEL, 3 RBRPWB, 4 SCRATCHWT, 5 CDREAD, 6 CDWRITE.

`CP_PROTECT_CNTL_PIPE`: bit 0 ACCESS_PROT_EN, bit 1 ACCESS_FAULT_ON_VIOL_EN, bit 3 LAST_SPAN_INF_RANGE, bits 31:16
HALT_SQE_RANGE.

`CP_PROTECT_GLOBAL[i]` and `CP_PROTECT_PIPE[i]`: bits 17:0 first register (word offset), bits 30:18 count minus one,
bit 31 READ (1 = reads are blocked as well as writes; 0 = only writes are blocked).

`CP_CONTEXT_SWITCH_CNTL`: bit 0 STOP, bits 7:6 LEVEL, bit 8 USES_GMEM, bit 9 SKIP_SAVE_RESTORE.

`CP_INTERRUPT_STATUS_GLOBAL` / `_MASK_GLOBAL`: bits 0-6 HWFAULT for BR, BV, LPAC, AQE0, AQE1, DDE_BR, DDE_BV; bits
16-22 SWFAULT for the same pipes in the same order.

`CP_INTERRUPT_STATUS_PIPE` / `_MASK_PIPE`: bits 0-6 CSF wrap errors (RB, IB1, IB2, IB3, SDS, MRB, VSD), 8 OPCODEERROR,
9 VSDPARITYERROR, 10 REGISTERPROTECTIONERROR, 11 ILLEGALINSTRUCTION, 12 SMMUFAULT, 13 VBIFRESPCLIENT, 19
VBIFRESPTYPE, 21 VBIFRESPREAD, 22 VBIFRESP, 23 RTWROVF, 24 LRZRTWROVF, 25 LRZRTREFCNTOVF, 26 LRZRTCLRRESMISS.

`CP_HW_FAULT_STATUS_PIPE` / `_MASK_PIPE`: bits 0-6 CSF faults (RB, IB1, IB2, IB3, SDS, MRB, VSD), 8 SQEREADBURSTOVF,
9 EVENTENGINEOVF, 10 UCODEERROR.

### RBBM

`RBBM_INT_0_MASK` (0x00062), `RBBM_INT_0_STATUS` (0x0006a) and `RBBM_INT_CLEAR_CMD` (0x00061) keep the A7xx layout:

| Bit | Source | Bit | Source |
|---|---|---|---|
| 0 | RBBM_GPU_IDLE | 17 | CP_RB_DONE_TS |
| 1 | CP_AHB_ERROR | 18 | CP_WT_DONE_TS |
| 4 / 5 | CP_IPC_INTR_0 / _1 | 20 | CP_CACHE_FLUSH_TS |
| 6 | RBBM_ATB_ASYNCFIFO_OVERFLOW | 21 | CP_CACHE_FLUSH_TS_LPAC |
| 7 | RBBM_GPC_ERROR | 22 | RBBM_ATB_BUS_OVERFLOW |
| 8 | CP_SW (preemption) | 23 | RBBM_HANG_DETECT |
| 9 | CP_HW_ERROR | 24 | UCHE_OOB_ACCESS |
| 10 / 11 / 12 | CP_CCU_FLUSH_DEPTH_TS / _COLOR_TS / RESOLVE_TS | 25 | UCHE_TRAP_INTR |
| 13 / 14 | CP_IB2 / CP_IB1 | 26 / 27 | DEBBUS_INTR_0 / _1 |
| 15 | PM4CPINTERRUPT | 28 | TSBWRITEERROR |
| 16 | PM4CPINTERRUPTLPAC | 29 | SWFUSEVIOLATION |
| | | 30 / 31 | ISDB_CPU_IRQ / ISDB_UNDER_DEBUG |

Other RBBM registers the driver uses (offsets in the Registers companion): `RBBM_STATUS` (bit `CP_AHB_BUSY_CX_MASTER`
is ignored in the idle test), `RBBM_MISC_STATUS` (`SMMU_STALLED_ON_FAULT`), `RBBM_SW_FUSE_INT_STATUS`/`_MASK`
(0x00071/0x00072), `RBBM_GBIF_HALT`/`_ACK`, `RBBM_SECVID_TSB_CNTL`, `RBBM_SECVID_TSB_TRUSTED_BASE`/`_SIZE`,
`RBBM_SECVID_TRUST_CNTL`, `RBBM_PERFCTR_CNTL`, `RBBM_SLICE_PERFCTR_CNTL`, `RBBM_PERFCTR_GPU_BUSY_MASKED`,
`RBBM_PERFCTR_FLUSH_HOST_CMD`, `RBBM_SLICE_PERFCTR_FLUSH_HOST_CMD`, `RBBM_PERFCTR_FLUSH_HOST_STATUS`,
`RBBM_PERFCTR_SRAM_INIT_CMD`/`_STATUS`, `RBBM_SLICE_PERFCTR_SRAM_INIT_CMD`, `RBBM_INTERFACE_HANG_INT_CNTL`,
`RBBM_SLICE_INTERFACE_HANG_INT_CNTL`, `RBBM_CLOCK_CNTL_GLOBAL`, `RBBM_CGC_GLOBAL_LOAD_CMD`, `RBBM_CGC_P2S_TRIG_CMD`,
`RBBM_CGC_P2S_STATUS` (`TXDONE`), `RBBM_CGC_0_PC`.

### GMU and GMU always-on (offsets from the GPU base)

| Offset | Name | Notes |
|---|---|---|
| 0x1f7e4 | GMU_PWR_COL_KEEPALIVE | Moved on A8xx |
| 0x1f7e5 | GMU_PWR_COL_PREEMPT_KEEPALIVE | Moved |
| 0x1f7e8 | GMU_PWR_CLK_STATUS | Bit 0 GX_HM_GDSC_POWER_OFF, bit 1 GX_HM_CLK_OFF (used on non-A850 parts) |
| 0x1f7e9 | GPU_GMU_CX_GMU_RPMH_POWER_STATE | Current power level |
| 0x1f7ec | GPU_GMU_CX_GMU_CX_FAL_INTF | |
| 0x1f7ed | GPU_GMU_CX_GMU_CX_FALNEXT_INTF | |
| 0x1f800 | GMU_CM3_SYSRESET | 1 holds the GMU Cortex-M3 in reset |
| 0x1f840 / 0x1f841 | GMU_ALWAYS_ON_COUNTER_L / _H | 19.2 MHz free-running counter |
| 0x1f9c0 up | GMU_GENERAL_0, _1, _6 .. _11 | Boot parameters, see section 8 |
| 0x1f991 / 0x1f993 | GMU_GMU2HOST_INTR_CLR / _MASK | Bit 23 CM3_FAULT |
| 0x1fc10 | GMU_CX_GMU_POWER_COUNTER_ENABLE | |
| 0x1fc40 / 0x1fc41 | GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0 / _1 | |
| 0x1fca0 / 0x1fca1 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L / _H | GPU busy cycles at 19.2 MHz |
| 0x23b04 / 0x23b05 / 0x23b06 | GMU_AO_HOST_INTERRUPT_CLR / _STATUS / _MASK | Bit 0 WDOG_BITE, 3 FENCE_ERR, 5 HOST_AHB_BUS_ERROR |
| 0x23b07 / 0x23b08 | GMU_RSCC_CONTROL_REQ / _ACK | |
| 0x23b09-0x23b0b | GPU_GMU_AO_GMU_CGC_MODE_CNTL, _DELAY_CNTL, _HYST_CNTL | Clock gating of the GMU AO |
| 0x23b0c / 0x23b0d | GPU_GMU_AO_GPU_CX_BUSY_STATUS / _STATUS2 | Bit 23 GPUBUSYIGNAHB (GMU idle test), bit 30 CXGXCPUBUSYIGNAHB (slumber) |
| 0x23b0e | GPU_GMU_AO_GPU_CX_BUSY_MASK | |
| 0x23b10 | GMU_AO_AHB_FENCE_CTRL | 0 = allow mode |
| 0x23b11 | GMU_AHB_FENCE_RANGE_0 | |
| 0x23b13 / 0x23b14 | GMU_AHB_FENCE_STATUS / _STATUS_CLR | Write-dropped bits for fenced writes; write 7 to clear |

### CX_MISC (offsets in `cx_mem`)

| Offset | Name | Fields |
|---|---|---|
| 0x0039 | CX_MISC_TCM_RET_CNTL | 1 = GMU TCMs were retained (warm boot possible) |
| 0x0083 | CX_MISC_GFX_PWR_CLK_STATUS | Bit 3 GX_GDSC_POWER_OFF, bit 4 GX_CLK_OFF |
| 0x0087 | CX_MISC_SLICE_ENABLE_FINAL | One bit per enabled slice |
| 0x0400 | CX_MISC_SW_FUSE_VALUE | Bit 0 FASTBLEND, bit 1 LPAC, bit 2 RAYTRACING |
| 0x0405 | CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS | Bits 8:0 FINALFREQLIMIT, bit 24 SOFTSKUDISABLED |

### UBWC, cache and GMEM-range registers

`GRAS_NC_MODE_CNTL`, `RB_CCU_NC_MODE_CNTL`, `RB_CMP_NC_MODE_CNTL`, `SP_NC_MODE_CNTL`, `TPL1_NC_MODE_CNTL`,
`UCHE_CCHE_GC_GMEM_RANGE_MIN`, `SP_HLSQ_GC_GMEM_RANGE_MIN`, `UCHE_TRAP_BASE`, `UCHE_WRITE_THRU_BASE`,
`UCHE_CCHE_TRAP_BASE`, `UCHE_CCHE_WRITE_THRU_BASE`, `UCHE_CLIENT_PF`, `TPL1_BICUBIC_WEIGHTS_TABLE[0..19]`,
`RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE`, `RB_GC_GMEM_PROTECT`, `GBIF_SCACHE_CNTL0`/`1`, `GBIF_HALT`/`_ACK`,
`GBIF_CX_CONFIG`, `GBIF_QSB_SIDE0..3`. Field layouts are in the Registers companion; the values to write are in
section 7.

## 6. Access patterns

### Pipe and slice aperture

Many CP and front-end registers exist once per pipe, and some once per slice, all at the same offset. A host access
reaches the copy selected by `CP_APERTURE_CNTL_HOST`:

- Write `PIPEID(p) | SLICEID(s)` to `CP_APERTURE_CNTL_HOST`, access the register, then write 0 (pipe NONE, slice 0)
  to return to the global view.
- The aperture is shared state: hold one lock across select-access-clear, and take it with interrupts disabled if the
  interrupt handler also uses the aperture (the fault handlers read per-pipe status registers).
- Linux caches the last value written and skips the write when it is unchanged. Clear the cached value whenever the
  GPU loses power, since the register resets with GX.
- Register lists in [AdrenoA8xx.Catalog.md](AdrenoA8xx.Catalog.md) state which pipes each value must be written
  through. `NONE` means "write with the aperture cleared".
- The dynamic power-up list is read with the pipe and `SLICEID` = the first enabled slice (the lowest set bit of the
  slice mask), `USESLICEID` left 0 (see below).

Selecting one slice's copy (KGSL `adreno_gen8.c`, `gen8_host_aperture_set`, and `adreno_gen8_snapshot.c`): Linux never
sets `USESLICEID` (bit 23). KGSL sets it whenever an access must reach one particular slice and clears it otherwise:

| Access | PIPEID | SLICEID | USESLICEID |
|---|---|---|---|
| Unsliced register through a pipe (non-context lists, protect, UBWC, IB pointers) | pipe | 0 | 0 |
| Read for the dynamic power-up list | pipe | first enabled slice | 0 |
| One slice's copy of a per-slice register (`CP_SLICE_CHICKEN_DBG_PIPE`, slice memory pool, per-slice snapshot ranges) | pipe | slice | 1 |
| Global view ("aperture clear") | 0 | first enabled slice | 0 |

KGSL's "clear" writes pipe NONE with the first enabled slice rather than 0 (its comment: slice 0 may be disabled);
Linux writes 0. No source states what `SLICEID` does while `USESLICEID` is 0: both drivers put the first enabled slice
there for the power-up-list reads, and KGSL also for the clear, so a driver that does the same is safe whichever way the
hardware treats the field (section 19). KGSL resets its cached aperture value to an impossible value
at the start of every hardware init, and issues a full barrier after every aperture write before touching the selected
register. The crash dumper (section 15) uses `CP_APERTURE_CNTL_CD` with the same fields plus `CLUSTERID` (bits 11:8)
and `CONTEXTID` (bits 5:4) to reach cluster registers of one context. The GMU and the CP have their own aperture
registers (`CP_APERTURE_CNTL_GMU`, `CP_APERTURE_CNTL_CD`); in the power-up list the CP takes the pipe from each triplet.

### Fenced writes

While the GPU may be in IFPC, writes that wake it must go through the GMU AHB fence. A fenced write:

1. Write the register, then issue a full memory barrier (a posted write is not enough because the power domain may be
   collapsed).
2. Poll `GMU_AHB_FENCE_STATUS` for up to 1 ms. If any bit of the caller's mask is set (write dropped), wait 10 us,
   write the register again with a barrier, and poll again.
3. If 1 ms passes, rewrite once more and poll for another 1 ms. Report a delay if that succeeds and a failure if not.
4. A 64-bit register is written as two fenced 32-bit writes, low word first.

`CP_RB_WPTR` uses mask bit 0. The preemption registers use mask bit 1. `GMU_AHB_FENCE_RANGE_0` is programmed by the
kernel to `0x80c808c0` (BIT31 | 0x32 << 18 | 0x8c0): the CP context-switch range 0x8c0 up to 0x8f2 is fenced.

### GMU register access

GMU registers live in the GMU region (section 4). GX-domain registers (most of the GPU range) may be read only while
the GX power domain is on and the GMU is not collapsing it: hold the OOB "GPU set" vote or a keep-alive vote around such
accesses (see [AdrenoGmu.md](AdrenoGmu.md)). Reading the 64-bit always-on counter: read `_H`, `_L`, then `_H` again,
and repeat if the two high reads differ.

### Indirect CP debug registers

`CP_SQE_UCODE_DBG_ADDR_PIPE` / `_DATA_PIPE` reach the CP "peripheral" space through each pipe's aperture. The kernel
uses it on a hang to read the current IB pointers:

| Peripheral address | Contents |
|---|---|
| 0x7005 / 0x7006 / 0x7007 / 0x7008 | IB1 base low / high, size, offset |
| 0x7009 / 0x700a / 0x700b / 0x700c | IB2 base low / high, size, offset |
| 0x700d / 0x700e / 0x700f / 0x7010 | IB3 base low / high, size, offset |

`CP_SQE_STAT_ADDR_PIPE` / `_DATA_PIPE`: write 1 to the address register and read the data register to get the SQE
program counter at an opcode error.

The full set of indexed CP debug windows, as KGSL's snapshot reads them (`adreno_gen8_snapshot.c` and the
`gen8_*_cp_indexed_reg_list` tables; per-chip lists in [AdrenoA8xx.Snapshot.md](AdrenoA8xx.Snapshot.md)). Each is an
address/data register pair reached through the pipe aperture: write the start index to the address register, then
read the data register repeatedly (the index advances on each read).

| Address / data | Offsets | Dwords | Pipes |
|---|---|---|---|
| `CP_SQE_STAT_ADDR_PIPE` / `_DATA_PIPE` | 0x8f0 / 0x8f1 | 0x40 | every pipe |
| `CP_DRAW_STATE_ADDR_PIPE` / `_DATA_PIPE` | 0x8f2 / 0x8f3 | 0x200 | BR, BV, LPAC |
| `CP_ROQ_DBG_ADDR_PIPE` / `_DATA_PIPE` | 0x8f4 / 0x8f5 | 0x800 (BR, BV), 0x200 (LPAC), 0x100 (AQE0, AQE1, DDE_BR, DDE_BV) | every pipe |
| `CP_MEM_POOL_DBG_ADDR_PIPE` / `_DATA_PIPE` | 0x8f6 / 0x8f7 | 0x2400 | BR, BV (freeze first, below) |
| `CP_SQE_UCODE_DBG_ADDR_PIPE` / `_DATA_PIPE` | 0x8f8 / 0x8f9 | 0x8000 | every pipe |
| `CP_RESOURCE_TABLE_DBG_ADDR_BV` / `_DATA_BV` | 0x8fa / 0x8fb | 0x4100 | aperture cleared (the registers are BV's own) |
| `CP_FIFO_DBG_ADDR_LPAC` / `_DATA_LPAC` | 0x8fc / 0x8fd | 0x40 | aperture cleared (LPAC's own registers) |
| `CP_FIFO_DBG_ADDR_DDE_PIPE` / `_DATA_DDE_PIPE` | 0x8fe / 0x8ff | 0x1101 | DDE_BR, DDE_BV |
| `CP_SLICE_MEM_POOL_DBG_ADDR_PIPE` / `_DATA_PIPE` | 0xb00 / 0xb01 | 0x2400 | BR, BV, per slice with `USESLICEID` |

Memory-pool reads: set bit 2 ("stabilise MVC") of `CP_CHICKEN_DBG_PIPE` (0x8b2) through the pipe, and of
`CP_SLICE_CHICKEN_DBG_PIPE` (0xb93) through the pipe on each slice with `USESLICEID`, read the pool, then clear the
bit again. KGSL reads the whole 0x8000-dword `CP_SQE_UCODE_DBG` window but names only the IB registers above; the rest
of that space is not described by any source.

## 7. Initialization

### Probe

1. Map the GPU region, `cx_mem` and the GMU region; find the GMU offset from the GPU base. RSCC is at GPU base + 0x50000.
2. Read the speed bin (section 1), choose the OPP set, and create the GMU memory (section 8).
3. Load the firmware files (section 8). Copy the SQE image without its first dword into a read-only GPU buffer, and
   do the same for AQE if present. A8xx performs no SQE version check.
4. Allocate a privileged, write-combined read-pointer shadow (one dword per ring), the power-up list buffer (two
   pages, write-combined, privileged), and, with more than one ring, the preemption records, SMMU info blocks and
   postamble buffer (section 10).
5. Set `uche_trap_base` to 0x0001fffffffff000 (the value the shared A6xx-family code uses; Linux reports it to user
   space).

### GMU resume

The GMU sequence is in [AdrenoGmu.md](AdrenoGmu.md). The A8xx-specific parts are:

1. Take the GMU runtime-PM reference and the GX power-domain vote. Set the GMU core clock to 200 MHz and the hub
   clock to 150 MHz; enable the GMU clocks with the CX GDSC on.
2. Secure init, once per boot of the system: ask the secure monitor to initialise the GPU registers with "always
   enabled" and "temperature sensor enabled" flags, plus "CLX enabled" when the chip has a CLX table (section 8). A
   failed call aborts the resume. Then read `CX_MISC_SW_FUSE_VALUE` back: its RAYTRACING bit is the ray-tracing
   capability reported to user space. Without a secure monitor, write `CX_MISC_SW_FUSE_VALUE` = 7 (FASTBLEND | LPAC |
   RAYTRACING) and assume ray tracing is present (no read-back).
   The request word is a bit mask (KGSL `kgsl_util.h`, `gen8_scm_gpu_init_cx_regs` in `adreno_gen8.c`): bit 0 "always
   enabled" (the access-controlled registers every driver needs), bit 1 BCL (the secure world programs the BCL sensor
   ID), bit 2 CLX, bit 3 temperature sensors (the secure world programs the sensor IDs so that the GMU can read them),
   bit 4 "use a long default temperature-measurement period". Linux sends bits 0, 3 and (with CLX) 2. KGSL also sends
   bit 1 on parts with BCL (every KGSL A8xx entry but 8.3), and only then turns BCL and CLX on in the GMU; on parts whose
   thermal sensors use a dynamic period it later sends bit 3 alone, or bits 3 and 4, to change the measurement period.
3. Read the slice mask and fix the chip ID and GMEM size (section 1). This needs CX_MISC to be readable, so it comes
   after secure init.
4. Vote an initial bus bandwidth for the boot.
5. GMU interrupts: `GMU_AO_HOST_INTERRUPT_CLR` = 0xffffffff, `GMU_AO_HOST_INTERRUPT_MASK` = ~(bit 0 WDOG_BITE | bit 3
   FENCE_ERR | bit 5 HOST_AHB_BUS_ERROR), enable the GMU interrupt line.
6. If `CX_MISC_TCM_RET_CNTL` reads 1, the GMU TCMs were retained: warm boot. Otherwise cold boot.
7. Start the GMU (section 8; a cold boot loads the firmware inside the start sequence), then the HFI start sequence
   (section 8).
8. `GMU_GMU2HOST_INTR_CLR` = 0xffffffff, `GMU_GMU2HOST_INTR_MASK` = ~bit 23 (CM3_FAULT), enable the HFI interrupt line.
9. Set the GPU to the current frequency, and drop the boot bandwidth vote when the GMU scales bandwidth itself.

On a failure after step 5 the driver disables the GMU interrupt, stops RPMh, and releases clocks, GX vote and runtime
PM.

### hw_init

The kernel's hardware init, run after each GMU start (power-up, resume, recovery). All register writes are host writes
with the aperture cleared unless a pipe is named.

1. Set the GMU OOB "GPU set" vote so that GX stays on.
2. Clear the aperture (pipe NONE, slice 0).
3. `GBIF_HALT` = 0 and read it back; `RBBM_GBIF_HALT` = 0 and read it back (release any bus halt left by recovery).
4. `RBBM_SECVID_TSB_CNTL` = 0, `RBBM_SECVID_TSB_TRUSTED_BASE` (64-bit) = 0, `RBBM_SECVID_TSB_TRUSTED_SIZE` = 0.
5. `RBBM_PERFCTR_GPU_BUSY_MASKED` = 0xffffffff.
6. `UCHE_CCHE_GC_GMEM_RANGE_MIN` (64-bit) = 0x4000000 and `SP_HLSQ_GC_GMEM_RANGE_MIN` (64-bit) = 0x4000000. GMEM is
   mapped at 64 MiB in the GPU address space on A8xx; the same value is reported to user space as the GMEM base.
7. `UCHE_TRAP_BASE`, `UCHE_WRITE_THRU_BASE`, `UCHE_CCHE_TRAP_BASE`, `UCHE_CCHE_WRITE_THRU_BASE` (all 64-bit) =
   `uche_trap_base`.
8. `RBBM_PERFCTR_CNTL` = 1 and `RBBM_SLICE_PERFCTR_CNTL` = 1 (enable the counters).
9. `GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_1` = 4 (counts IFPC entries).
10. `CP_PERFCTR_CP_SEL[0]` = 1 (CP counter 0 counts always; reserved for the kernel).
11. UBWC configuration (below).
12. `TPL1_BICUBIC_WEIGHTS_TABLE[0..19]` = 0x00000000, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0, 0x00000000,
    0x3fd093e8, 0x3f4133dc, 0x3ea1dfdb, 0x3e0283e0, 0x0000ac2b, 0x0000f01d, 0x00114412, 0x0021980a, 0x0051ec05,
    0x0000380e, 0x3ff09001, 0x3fc10bfa, 0x3f9193f7, 0x3f7227f7.
13. `UCHE_CLIENT_PF` = 0x81 (bit 7 plus 1).
14. Non-context registers: for each pipe in NONE, BR, BV, AQE0, AQE1, DDE_BR, DDE_BV (LPAC is skipped), select the pipe
    aperture and write every entry of the chip's non-context list (Catalog companion) whose pipe set includes that
    pipe. Exception: do not write `RB_GC_GMEM_PROTECT` here; keep its value for step 28.
15. `RBBM_INTERFACE_HANG_INT_CNTL` = 0x40cfffff (BIT30 | 0xcfffff); `RBBM_SLICE_INTERFACE_HANG_INT_CNTL` = 0x40000000.
16. `GPU_GMU_AO_GPU_CX_BUSY_MASK` = 0xff000000.
17. Set the low byte of `GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0` to 0x20 (keep bits 31:8) so that counter 0 counts
    busy cycles; `GMU_CX_GMU_POWER_COUNTER_ENABLE` = 1.
18. CP protection (below).
19. Through pipe BR: `RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE` = 1.
20. For each pipe BR, BV, AQE0, AQE1, DDE_BR, DDE_BV (LPAC skipped), through that pipe:
    - `CP_APRIV_CNTL_PIPE` = 0x6f on BR (ICACHE, RBFETCH, RBPRIVLEVEL, RBRPWB, CDREAD, CDWRITE) and 0x0f on the others.
    - `CP_INTERRUPT_STATUS_MASK_PIPE` = 0x07e83f7f (all bits listed in section 5). On A845 and A850, the BV pipe gets
      0x07683f7f (RTWROVF removed).
    - `CP_HW_FAULT_STATUS_MASK_PIPE` = 0x0000077f.
21. `CP_INTERRUPT_STATUS_MASK_GLOBAL` = 0x007f007f; `RBBM_INT_0_MASK` = 0x33d283c2 (section 14).
22. `CP_SQE_INSTR_BASE` (64-bit) = SQE address; `CP_AQE_INSTR_BASE_0` (64-bit) = AQE address if AQE is loaded.
23. `CP_RB_BASE` (64-bit) = ring 0 address; `CP_RB_CNTL` = 0x20c; `CP_RB_RPTR_ADDR` (64-bit) = BR shadow address of
    ring 0; `CP_RB_RPTR_ADDR_BV` (64-bit) = BV shadow address of ring 0.
24. Preemption init: reset every ring's read and write pointers and their memory copies, and write 0 to
    `CP_CONTEXT_SWITCH_SMMU_INFO` (64-bit).
25. `CP_SQE_CNTL` = 1 (start the SQE).
26. CP init on ring 0 (packet formats in [AdrenoCommandStream.md](AdrenoCommandStream.md)):
    - `CP_THREAD_CONTROL` with dword 0x08000000 (bit 27 disables concurrent binning).
    - `CP_ME_INIT` with 7 dwords: 0x0000014b (bit 0 multiple hardware contexts, bit 1 error detection, bit 3 default
      reset state, bit 6 do not save and restore perf counters across preemption, bit 8 use the register init list),
      0x00000003 (contexts), 0x20000000 (error detection), 0x00000002 (operation mode), power-up list address low,
      address high, 0x80000000 (the dynamic list is in triplets).
    - Submit and wait until the GPU is idle (section 15). Failure aborts init.
27. Secure mode: if a zap shader is loaded (PAS ID 13), emit `CP_SET_SECURE_MODE` 0 and wait for idle. If the platform
    has no zap shader, write `RBBM_SECVID_TRUST_CNTL` = 0 instead. Other errors abort init.
28. Through pipe BR: `RB_GC_GMEM_PROTECT` = the value kept in step 14. This must happen after leaving secure mode.
29. The first time only: fill the power-up list buffer (section 8, "Power-up list").
30. Enable hardware clock gating (below).
31. Yield ring 0 into preemption (section 10) and clear the OOB "GPU set" vote. If system profiling asks for it, set the
    OOB "perf counter" vote so that IFPC stays off.

### UBWC configuration

From the platform UBWC data (highest bank bit `hbb_raw`, UBWC encoder version, and whether level 2/3 swizzling is
enabled; `l2dis` and `l3dis` are the inverted enables). Derived values:

- `amsbc` = 1 for version >= 3.0. `ubwc_mode` = 1 only for UBWC 1.0. `min_acc_len_64b`: the platform UBWC data in
  Linux (`drivers/soc/qcom/ubwc_config.c`, `qcom_ubwc_min_acc_length_64b`) asks for 64-byte minimum access only on UBWC
  1.0 platforms, and the A8xx path never sets the bit. No A8xx platform is UBWC 1.0 (SM8750 is UBWC 5 with highest bank
  bit 16, Kaanapali UBWC 6 with 16, Glymur UBWC 5 with level 2/3 swizzling off), so 0 is what those platforms need.
  KGSL takes the same bit from the device-tree property `qcom,min-access-length` (32 by default; 64 sets the bit).
- `tag` (the version tag in `RB_CMP_NC_MODE_CNTL` bits 15 and up): 1 for 3.0 <= version < 4.0, 2 for 4.0..4.2, 3 for
  4.3..4.x, 4 for 5.x, 5 for 6.x, 6 for 7.0 and later, 0 below 3.0.

- `hbb` = `hbb_raw` - 13; `hbb_hi` = `hbb` >> 2; `hbb_lo` = `hbb` & 3.
- `yuvnotcomptofc` = 1 for UBWC 6.0 and 7.0.
- `rgba8888_lossless` = 1 for 4.0 <= version < 5.0.
- `fp16compoptdis` = 1 for version < 4.3.
- `rgb565_predicator` = 1 for version >= 4.0.
- Versions below 3.0 and above 7.0 are only logged as errors; the registers are programmed anyway.

| Register | Pipes | Value |
|---|---|---|
| GRAS_NC_MODE_CNTL | BV, BR | `hbb << 5 \| l3dis << 4 \| l2dis << 3` |
| RB_CCU_NC_MODE_CNTL | BR | `yuvnotcomptofc << 6 \| l3dis << 5 \| l2dis << 4 \| hbb_hi << 3 \| hbb_lo << 1` |
| RB_CMP_NC_MODE_CNTL | BR | `tag << 15 \| yuvnotcomptofc << 6 \| rgba8888_lossless << 4 \| fp16compoptdis << 3 \| rgb565_predicator << 2 \| amsbc << 1 \| min_acc_len_64b` |
| SP_NC_MODE_CNTL | global | `l3dis << 13 \| l2dis << 12 \| hbb_hi << 10 \| 2 << 4 \| min_acc_len_64b << 3 \| hbb_lo << 1 \| ubwc_mode` (2 << 4 is the UAV flag-prefetch invalidate setting) |
| TPL1_NC_MODE_CNTL | global | `l3dis << 7 \| l2dis << 6 \| hbb_hi << 4 \| min_acc_len_64b << 3 \| hbb_lo << 1 \| ubwc_mode` |

KGSL (`gen8_start` in `adreno_gen8.c`) programs the same registers with fewer fields, from the device-tree property
`qcom,ubwc-mode` and the highest bank bit (minimum 13):

| UBWC | `amsbc` | `rgb565_predicator` | `fp16compoptdis` | `rgba8888_lossless` | `yuvnotcomptofc` | Tag (bits 17:15) |
|---|---|---|---|---|---|---|
| 3.0 | 1 | 0 | 0 | 0 | 0 | 1 |
| 4.0 | 1 | 1 | 1 | 1 | 0 | 2 |
| 5.0 | 1 | 1 | 0 | 0 | 0 | 4 |
| 6.0 | 0 | 0 | 0 | 0 | 1 | 5 |

Differences from Linux: for UBWC 6.0 KGSL leaves `amsbc` and `rgb565_predicator` at 0 (Linux sets both); KGSL writes
only `hbb` (bits 8:5) to `GRAS_NC_MODE_CNTL` and never sets the level 2/3 swizzle-disable bits or `ubwc_mode` (no A8xx
platform needs them); KGSL puts `hbb_hi` at `TPL1_NC_MODE_CNTL` bit 4 as Linux does. Mainline follows its own table above.

### CP protection

1. Control value = ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE | HALT_SQE_RANGE field (bits 31:16)
   = 0xffff (Linux sets the whole field; KGSL writes the same 0xffff in `GEN8_CP_PROTECT_DEFAULT`; its meaning is in
   section 19, "Needs a hardware test"). Write it to
   `CP_PROTECT_CNTL_PIPE` through BR and through BV.
2. Write each non-zero entry of the chip's table (Catalog companion) to `CP_PROTECT_GLOBAL[i]`.
3. Write the last entry of the table to `CP_PROTECT_PIPE[15]` through BR and BV. With LAST_SPAN_INF_RANGE set, that
   entry covers everything from its start to the end of the register space.

Entry encoding: `(reg & 0x3ffff) | ((count - 1) & 0x3fff) << 18`, plus bit 31 when reads are blocked too. A830 and
A810 have 64 slots; the GEN2 tables (x285, A840, A850) were declared with 15 slots and fill most of 64 GLOBAL entries
plus the PIPE entry (see the counts in the Catalog companion).

### Hardware clock gating

To enable (`on` = 1) or disable (`on` = 0):

1. On x285-family parts and A830, when enabling: `RBBM_CGC_0_PC` = 0x702. KGSL does the same on its A830 family (8.0,
   8.4, 8.6) and explains it: the clock keep-on hysteresis goes from 5 to 8 cycles.
2. `GPU_GMU_AO_GMU_CGC_MODE_CNTL` = the chip's GMU CGC mode when enabling, 0 when disabling (no A8xx entry in the
   Linux chip table sets a GMU CGC mode, so Linux writes 0 on A8xx in both cases);
   `GPU_GMU_AO_GMU_CGC_DELAY_CNTL` = 0x00110111 when enabling, 0 when disabling; `GPU_GMU_AO_GMU_CGC_HYST_CNTL` =
   0x00055555 when enabling, 0 when disabling.
3. `RBBM_CLOCK_CNTL_GLOBAL` = 1; `RBBM_CGC_GLOBAL_LOAD_CMD` = `on`.
4. When enabling: `RBBM_CGC_P2S_TRIG_CMD` = 1, poll `RBBM_CGC_P2S_STATUS.TXDONE` every 1 us for up to 10 us (a timeout
   is an error), then `RBBM_CLOCK_CNTL_GLOBAL` = 0.
5. When disabling: clear bit 0 of `GBIF_CX_CONFIG`.

KGSL (`gen8_hwcg_set` and the `ao_hwcg` lists in `adreno-gpulist.h`) differs in three places, and Linux keeps its own
values:

| Item | Linux | KGSL |
|---|---|---|
| GMU AO CGC MODE / DELAY / HYST, A830 family and A810 family (8.0, 8.3, 8.4, 8.6, 8.8, 8.17) | 0 / 0x00110111 / 0x00055555 | 0x00020000 / 0x00010111 / 0x00005555 |
| Same, A840 family (8.2, 8.5, 8.9) | 0 / 0x00110111 / 0x00055555 | 0x02220000 / 0x00110111 / 0x00055555 |
| P2S TXDONE poll | 1 us steps, up to 10 us | 3 tries 1 us apart; on failure a snapshot and no `CLOCK_CNTL_GLOBAL` = 0 |
| Disabling | clear `GBIF_CX_CONFIG` bit 0 | clear `GBIF_CX_CONFIG` bits 18:16 |

KGSL treats `GBIF_CX_CONFIG` bits 18:16 as the GBIF clock-gating mode: off at reset, switched on during GMU start
(the 0x20023000 written there has 2 in bits 18:16), and cleared to turn GBIF clock gating off. Linux instead clears bit
0, which is 0 in the value either driver writes; no database names bits 0 or 18:16. The two drivers therefore disagree
on which bits disable GBIF clock gating; mainline clears bit 0. Clearing bits 18:16 as KGSL does is the only disable
step backed by a description of the field (section 19).

There is no per-block clock-gating table as on A6xx/A7xx; the hardware loads its own values on the global load command.

### LLCC (system cache)

If the platform gives the GPU a system-cache slice ID `scid`:

- `GBIF_SCACHE_CNTL1` = `scid` placed in bits 29:24, 23:18, 17:12, 11:6 and 5:0.
- `GBIF_SCACHE_CNTL0` = `scid` placed in bits 27:22, 21:16 and 15:10, plus bit 8.

## 8. Firmware

### Files

| Chip | SQE | GMU | AQE | Zap shader |
|---|---|---|---|---|
| A830 | gen80000_sqe.fw | gen80000_gmu.bin | gen80000_aqe.fw | (from the device tree) |
| X2-85/X2-90 | gen80100_sqe.fw | gen80100_gmu.bin | gen80100_aqe.fw | (from the device tree) |
| A840 | gen80200_sqe.fw | gen80200_gmu.bin | gen80200_aqe.fw | (from the device tree) |
| A810 | gen80300_sqe.fw | gen80300_gmu.bin | none | gen80300_zap.mbn |
| A845 | gen81100_sqe.fw | gen81400_gmu.bin | gen81100_aqe.fw | (from the device tree) |
| A850 | gen81100_sqe.fw | gen81100_gmu.bin | gen81100_aqe.fw | (from the device tree) |

- **SQE and AQE**: the file's first dword is a header and is not loaded; the rest is copied into a read-only,
  write-combined GPU buffer whose address goes to `CP_SQE_INSTR_BASE` / `CP_AQE_INSTR_BASE_0`.
- AQE: the image is loaded into a GPU buffer whenever the file exists, and hw_init then writes its address to
  `CP_AQE_INSTR_BASE_0`. User space is told AQE is usable (`MSM_PARAM_AQE`) only when the image is loaded and
  preemption is on (more than one ring), because the AQE uses the ring's preemption record as scratch memory.
- **Zap shader**: an MDT/MBN image loaded through the secure monitor with PAS ID 13.
- **AQE roles** (KGSL `adreno_gen8_hwsched.c`): the CP has two AQE coprocessors, both running the same AQE image.
  AQE0 is the BV pipe's coprocessor (`CP_AQE_INSTR_BASE_0`, 0x818/0x819) and AQE1 the LPAC pipe's
  (`CP_AQE_INSTR_BASE_1`, 0x81a/0x81b). KGSL writes the image address to both, the second only when LPAC is enabled;
  Linux writes only `_0` and does not use LPAC. The 1-slice parts (A810 family) have no AQE.
- **DDE_BR / DDE_BV**: two further CP pipes, one beside BR and one beside BV, with their own SQE status, ROQ, ucode
  debug window, a FIFO debug window (section 6) and their own fault reporting in `CP_INTERRUPT_STATUS_GLOBAL`. Both
  drivers program them like the other pipes (non-context lists, `CP_APRIV_CNTL_PIPE`, interrupt masks); no source says
  what work they do.

### GMU firmware format and boot

The GMU image is a sequence of blocks: a header of four 32-bit words (load address, size in bytes, type, value),
followed by `size` bytes of data. Blocks of size 0 are skipped. Blocks whose address falls in the ITCM (GMU address
0, 16 KiB) or DTCM (GMU address 0x10004000, 16 KiB) windows are written into those TCMs through the GMU region
(`GMU_CM3_ITCM_START` / `GMU_CM3_DTCM_START` plus the word offset); other blocks are copied into whichever GMU buffer
(instruction cache, data cache, dummy page) covers their address, and a block that fits none is reported and dropped.
After loading, `GMU_CORE_FW_VERSION` gives the major, minor and step version. The version block contents and the
general format are covered in [AdrenoGmu.md](AdrenoGmu.md).

Start sequence (cold and warm boot; only step 3 differs):

1. `GPU_GMU_CX_GMU_CX_FALNEXT_INTF` = 1, then `GPU_GMU_CX_GMU_CX_FAL_INTF` = 1 (A8xx offsets 0x1f7ed and 0x1f7ec: vote
   against FAL10). A8xx has no TCM retention register to write here.
2. RPMh start, only if the RSC was put to sleep by an earlier stop (the driver's "PDC sleep" flag):
   `GMU_RSCC_CONTROL_REQ` = bit 1; poll `GMU_RSCC_CONTROL_ACK` bit 1 every 100 us for up to 10 ms; poll the RSCC
   register `RSCC_SEQ_BUSY_DRV0` until it reads 0 (100 us / 10 ms); `GMU_RSCC_CONTROL_REQ` = 0. A timeout aborts the
   start.
3. Cold boot only: load the image as above.
4. `GMU_CM3_FW_INIT_RESULT` = 0, `GMU_CM3_BOOT_CONFIG` = 2, `GMU_HFI_QTBL_ADDR` = HFI queue table address,
   `GMU_HFI_QTBL_INFO` = 1.
5. `GMU_AHB_FENCE_RANGE_0` = 0x80c808c0.
6. `GMU_CM3_CFG` = 0x4052.
7. `GMU_GENERAL_10` = the chip's GMU chip ID (table below); `GMU_GENERAL_8` = (log buffer address & ~0xfff) | (log
   size in 4 KiB units - 1).
8. Write the chip's GBIF CX list (Catalog companion), then `GBIF_CX_CONFIG` = 0x20023000 and
   `GMU_MRC_GBIF_QOS_CTRL` = 0x33. (The A850 GBIF list writes 0x20023020 to `GBIF_CX_CONFIG` first; the later write of
   0x20023000 replaces it, so on Linux the A850 ends with bit 5 clear.) KGSL writes its GBIF list once, with no second
   `GBIF_CX_CONFIG` write: 0x20023000 on 8.0, 8.2, 8.3, 8.4, 8.5, 8.6, 8.9 and 8.17, and 0x40023000 (bits 31:29 = 2) on
   8.8; on the A830 and A840 families the list ends with `GMU_MRC_GBIF_QOS_CTRL` = 0x33, on the A810 family it has
   no QoS write ([AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md)). KGSL has no A850 entry, so the meaning of bit 5 is not
   known (section 19). KGSL treats bits 18:16 of the value (2) as turning GBIF clock gating on (section 7, "Hardware
   clock gating"). Right after the list, KGSL (`adreno_gen8_gmu.c`) writes `GBIF_HALT` = bit 3 to release a halt left
   by an earlier reset when the GDSC did not reset; Linux releases the halt only in hw_init (`GBIF_HALT` = 0).
9. Power configuration: only `GMU_SYS_BUS_CONFIG`, `GMU_ICACHE_CONFIG` and `GMU_DCACHE_CONFIG` = 1 on A8xx.
10. Start: `GMU_CM3_SYSRESET` = 1, `GMU_GENERAL_9` = 0 (log write pointer), `GMU_CM3_SYSRESET` = 0, then poll
   `GMU_CM3_FW_INIT_RESULT` every 100 us for up to 100 ms: if the firmware's version word (read before the reset from
   DTCM word 0xff8, that is `GMU_CM3_DTCM_START` + 0xff8) is 0x20010004 or lower, wait for the whole register to equal
   0xbabeface; otherwise wait for bits 8:0 to equal 0x100.

The value is `major << 24 | minor << 16 | patch << 8` of the chip's KGSL revision (KGSL `ADRENO_GMU_REV`), which is how
section 1 ties KGSL revisions to chips. The KGSL-only entries write 0x08040000 (8.4), 0x08050000 (8.5), 0x08060000
(8.6), 0x08080000 (8.8), 0x08090000 (8.9) and 0x08110000 (8.17).

| Chip | GMU chip ID (`GMU_GENERAL_10`) |
|---|---|
| A830 | 0x08000100 |
| X2-85/X2-90 0x44070001 | 0x08010100 |
| A840 | 0x08020100 |
| A810 | 0x08030000 |
| x285 0x44060000 | 0x080a0000 |
| A845 | 0x080e0000 |
| A850 | 0x080b0100 |

GMU memory (GMU virtual addresses, GMU address space 0 to 0x80000000):

| Buffer | GMU VA | Size |
|---|---|---|
| Instruction cache | 0x00004000 | 16 MiB - 16 KiB |
| Dummy page | 0x60000000 | 16 KiB |
| Debug buffer | 0x60400000 | 28 KiB |
| Log | (allocated) | 16 KiB |
| HFI queues | (allocated) | 16 KiB |

### HFI on A8xx

The HFI queue protocol is the A6xx/A7xx one ([AdrenoGmu.md](AdrenoGmu.md)). A8xx-specific messages, in the order the
kernel sends them at start:

1. Performance table as `HFI_H2F_MSG_TABLE` (id 15), table type `HFI_TABLE_GPU_PERF` (1), with two entries: the GX
   levels (count = number of GPU frequencies, stride 3: GX ARC vote, dependent ARC vote, frequency in kHz) and the CX
   levels (stride 2: CX ARC vote, frequency in kHz).
2. Bandwidth table.
3. ACD table (if the OPP table has ACD levels).
4. CLX: feature control `CLX` (21), then `HFI_H2F_MSG_CLX_TBL` (8), then feature `IFF_PCLX` (32) and a limits table
   (type 10, LIMITS_MIT). The table data is below.
5. IFPC: only when the GMU idle level is IFPC (chips with the IFPC quirk), feature control `IFPC` (9) enable with
   data 0x1680, the IFPC hysteresis in GMU cycles. The x285 family has no IFPC quirk, so its idle level stays ACTIVE
   and this message is not sent.
6. Thin memory: feature 38 with data `cfg << 4` (cfg 14 on A845 and A850).
7. `CORE_FW_START` (14), then `START` (10).

Other A8xx message IDs: `GX_BW_PERF_VOTE` 30, `PREPARE_SLUMBER` 33.

CLX table message (`HFI_H2F_MSG_CLX_TBL`): header word, version word `(2 << 16) | 1`, then two domains (GX first,
then MXG) of six u32 each: `data`, `clxt` (CLX time, us), `clxh` (CLH time, us), `urg_mode`, `lkg_en`, `curr_budget`.
`data` packs bits 15:0 migration time, 21:16 current rating, 27:22 phases, bit 28 path notification, bits 31:29 extra
features. Values (migration time, `clxt`, `clxh` and `lkg_en` are 0 and `urg_mode` is 1 in every domain):

| Chip | Domain | Current rating | Phases | Path | Extra features | `data` | Current budget |
|---|---|---|---|---|---|---|---|
| X2 0x44070001 | GX | 60 | 11 | 0 | 1 | 0x22fc0000 | 100 |
| X2 0x44070001 | MXG | 60 | 3 | 1 | 1 | 0x30fc0000 | 100 |
| A840 | GX | 60 | 5 | 1 | 1 | 0x317c0000 | 100 |
| A840 | MXG | 60 | 1 | 1 | 1 | 0x307c0000 | 50 |

Only two Linux chip entries carry CLX and limits tables: 0x44070001 (Glymur X2-85/X2-90; the tables are named after
the x285 family in the source) and A840. The other x285-family entry, 0x44060000, and all other chips skip step 4,
and the secure-init "CLX enabled" flag is set only for these two.

KGSL (`adreno-gpulist.h`) has CLX tables for three entries: 8.2 and 8.5 point at the A840 table above (8.5 lacks the
`ADRENO_CLX` feature flag, so the secure-init CLX request is not made and the table is never sent), and 8.0 (A830)
has its own, which Linux lacks: GX rated current 55, 4 phases, path 1, extended features 1 (`data` 0x31370000), budget
100; MXG 55, 1 phase, path 1, extended 1 (`data` 0x30770000), budget 50. KGSL sends no limits table for 8.0. KGSL sends
the CLX table only when the secure-init CLX request succeeded. For the other A8xx parts no source has a CLX table, and
both drivers leave CLX off.

Further power-limit features that KGSL enables and Linux does not (feature and table numbers from KGSL `adreno_hfi.h`;
tables in [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md)):

- **BCL** (battery current limiter): feature control `BCL` (11) with a data word: bit 0 response type, bits 24:1 the throttle
  levels of the three BCL alarm levels (KGSL `adreno.h`; when 0 the GMU firmware uses its defaults). KGSL sends 1
  (response type only) on most entries and 0x1f4ba7 on 8.2 and 8.5: 83 in bits 7:1, 75 in bits 14:8 and 62 in bits
  21:15, which KGSL's comment calls throttle levels of 62, 75 and 83 percent (which field is which alarm level is not
  stated). The secure-init BCL request (section 7) must have succeeded first.
- **GMU thermal mitigation** (8.0, 8.2, 8.5, 8.9): feature control `THERMAL` (28), then message `H2F_MSG_THERM_TBL` (9)
  with a thermal profile: junction limit 90.0 degC, sensor window 1.0 to 113.0 degC with margins 3.0 / 2.0 degC,
  hysteresis 250 us and three throttle levels (50, 37, 20 %); the sensor mask has two bits per enabled slice plus two
  (8.0) or three per slice plus two (8.2 family).
- Other HFI feature IDs KGSL uses on A8xx: DCVS 0, HWSCHED 1, IFPC 9, ACD 12, LPAC 24, HW_FENCE 25, AQE 29. Table types:
  BW 0, GPU_PERF 1, ACD 3, CLX_V2 5, THERM 6, LIMITS_MITIGATION 10.

Limits table entries: byte feature ID (IFF 0, PCLX 1), byte domain (GX 0, MX 1), 16-bit revision, then a configuration
of seven u32: enable, message path, leakage enable, mode (bit 0 dynamic, bit 1 Mx/Bx), sensor ID, mitigation time
in microseconds and current limit in mA. The entries are sent with `HFI_H2F_MSG_TABLE`, table type 10, stride = entry
size in words:

| Chip | Feature | Domain | Enable | Sensor ID | Mitigation time (us) | Current limit (mA) |
|---|---|---|---|---|---|---|
| X2 0x44070001 | IFF | GX | 1 | 12 | 5 | 18000 |
| X2 0x44070001 | IFF | MX | 1 | 18 | 2000 | 6000 |
| X2 0x44070001 | PCLX | GX | 1 | 6 | 3 | 66000 |
| X2 0x44070001 | PCLX | MX | 0 | 6 | 3 | 18000 |
| A840 | IFF | GX | 1 | 12 | 5 | 6000 |
| A840 | IFF | MX | 1 | 9 | 2000 | 6000 |
| A840 | PCLX | GX | 1 | 7 | 3 | 30000 |
| A840 | PCLX | MX | 0 | 7 | 3 | 6000 |

### Power-up list

The power-up list buffer (two pages, privileged) tells the CP which registers to restore when the GPU comes back
from IFPC or switches context. Its address goes in `CP_ME_INIT` dwords 5 and 6.

| Byte offset | Field |
|---|---|
| 0 | `gpu_req` (u32) |
| 4 | `cpu_req` (u32) |
| 8 | `turn` (u32) |
| 12 | `ifpc_list_len` (u8): number of pairs in part 1 |
| 13 | `preemption_list_len` (u8): number of pairs in part 2 |
| 14 | `dynamic_list_len` (u16): number of triplets in part 3 |
| 16 | List data, 32-bit words |

The first three words are a CPU/GPU lock (Peterson style) that the kernel and the CP take before changing the dynamic
part. The data holds, in order:

1. The IFPC-only list as (offset, value) pairs.
2. The IFPC + preemption list as (offset, value) pairs.
3. The dynamic list as triplets (`PIPEID << 12`, offset, value): for each pipe BR..DDE_BV, every entry of the chip's
   dynamic list whose pipe set includes the pipe, its value read through that pipe on the first enabled slice.
   Perf-counter select registers programmed later by user space are appended here as more triplets (kernel field
   `dynamic_sel_reglist_offset` marks where they start).

The values are read from the hardware once, after the first successful init; the lists per chip are in the Catalog
companion.

## 9. Memory management

Address translation is the A6xx/A7xx scheme ([AdrenoA6xx.md](AdrenoA6xx.md)): an ARM SMMU-500 with Adreno extensions,
one context bank for the GPU, per-process page tables switched from the ring with `CP_SMMU_TABLE_UPDATE`. A8xx
differences:

- **GMEM base**: GMEM is addressed at GPU virtual address 0x4000000 (64 MiB) in shaders and in the UCHE/HLSQ GMEM
  range registers. User space must not map buffers over that window. Earlier parts reported 0 (A6xx gen3 and later)
  or 0x100000.
- **GMEM size** follows the slice count (section 1).
- **UCHE trap base**: 0x0001fffffffff000 in the four trap/write-through registers. User space reads it through the
  `UCHE_TRAP_BASE` parameter.
- **Pagetable switch** (A8xx additions marked):
  1. `CP_WAIT_TIMESTAMP` on the previous submission, `CP_THREAD_CONTROL` SYNC|BOTH, `CP_RESET_CONTEXT_STATE` (clear the
     on-chip timestamp, the resource table and the BV/BR counter; reset the global and local timestamps), a thread
     sync, `CP_EVENT_WRITE` LRZ_FLUSH_INVALIDATE, then back to thread BR.
  2. (A8xx, skipped while system profiling keeps the perf counters) write 1 to `RBBM_PERFCTR_SRAM_INIT_CMD` and
     `RBBM_SLICE_PERFCTR_SRAM_INIT_CMD` (type 4 writes; A8xx, like A7xx, needs no `CP_SET_PROTECTED_MODE` 0 first).
  3. `CP_SMMU_TABLE_UPDATE`: TTBR0 low; TTBR0 high | ASID; context IDR 0; context bank 0.
  4. `CP_MEM_WRITE` (5 dwords) to the ring's memstore `ttbr0` slot: TTBR0 low, TTBR0 high, the context sequence number.
  5. `CP_THREAD_CONTROL` SYNC | BR (keeps BV from running ahead while BR switches), then `CP_EVENT_WRITE`
     CACHE_INVALIDATE.
  6. (A8xx, skipped while system profiling) `CP_WAIT_REG_MEM` function WRITE_EQ until `RBBM_PERFCTR_SRAM_INIT_STATUS`
     bit 0 is set, so that the counter SRAM clear runs in parallel with the table update.

  The switch is skipped when the ring already runs the submitter's context, or when the page-table parameters cannot be
  read.

  KGSL's ring path (`adreno_gen8_ringbuffer.c`) does the same work in a slightly different order, which confirms the
  A8xx additions: thread sync BOTH, `CP_RESET_CONTEXT_STATE`, sync BR; when the page table changes, `CP_EVENT_WRITE`
  LRZ_CACHE_FLUSH on both threads, the two SRAM-init writes, the table update and ttbr0 memstore write, sync BR, then
  the wait on `RBBM_PERFCTR_SRAM_INIT_STATUS` bit 0. When only the context changes, KGSL writes the context ID into the
  SMMU context bank's CONTEXTIDR register with a type-4 write (word offset = SMMU base + context-bank offset / 4 + 0x0d)
  for fault reports.
- **SMMU fault reports**: the low byte of the SMMU FSYNR1 register names the GPU block that faulted:

| ID | Block | ID | Block |
|---|---|---|---|
| 0 | CP | 5 | Flag cache |
| 1 | UCHE | 6 | PREFETCH |
| 2 | UCHE_LPAC | 7 | GMU |
| 3 | BR/BV client (see below) | 8 | LPAC client (see below) |
| 4 | CCU | 9 | UCHE_HPAC |

  For ID 3, bits 6:0 of `UCHE_CLIENT_PF` index: 0 BR_VFD, 1 BR_SP, 2 BR_VSC, 3 BR_VPC, 4 BR_HLSQ, 5 BR_PC, 6 BR_LRZ,
  7 BR_TP, 8 BV_VFD, 9 BV_SP, 10 BV_VSC, 11 BV_VPC, 12 BV_HLSQ, 13 BV_PC, 14 BV_LRZ, 15 BV_TP, 16 STCHE. For ID 8, the
  same bits give 1 SP_LPAC, 4 HLSQ_LPAC, 7 TP_LPAC. The fault report also reads `CP_SCRATCH_GLOBAL[0..3]`.
- **Surface layout**: tiling, UBWC and the `fdl` layout rules are those of A7xx, with the descriptor changes in
  section 11. The LRZ buffer layout is new (section 11).

## 10. Command submission

The ring and packet formats are those of A7xx ([AdrenoCommandStream.md](AdrenoCommandStream.md),
[AdrenoA7xx.md](AdrenoA7xx.md)). The ring is 32 KiB. Up to four rings are used for priorities; only ring 0 runs before
preemption starts.

### Kernel submission sequence

The shared A7xx/A8xx submit path emits, in this order:

1. `CP_THREAD_CONTROL` SYNC | BR (only BR may run the pagetable switch).
2. Pagetable switch when the context changes (section 9).
3. With preemption (more than one ring): `CP_SET_PSEUDO_REG` (12 dwords: `SMMU_INFO` 0, `NON_SECURE_SAVE_ADDR` = the
   ring's preemption record, `NON_PRIV_SAVE_ADDR` 0, `COUNTER` 0), then `CP_SET_AMBLE` with the postamble address, its
   length in dwords and type KMD.
4. Statistics: `CP_REG_TO_MEM` (64-bit, two dwords) of `RBBM_PERFCTR_CP[0]` (0x001b0) and of `CP_ALWAYS_ON_CONTEXT`
   (0x008e9) to the ring's per-submit statistics slot.
5. `CP_THREAD_CONTROL` BOTH.
6. `CP_SET_MARKER` 0x101 (IFPC disable). It is emitted on every submission, whatever the IFPC state.
7. If the submit queue allows preemption: `CP_SET_MARKER` IB1LIST start (0x0d).
8. One `CP_INDIRECT_BUFFER` (address, size in dwords) per command buffer. A context-restore buffer is skipped when the
   ring's current context is already the submitter's. Every 32 buffers the read-pointer shadow is refreshed (a no-op
   on A8xx, which has the expanded APRIV and needs no `CP_WHERE_AM_I`).
9. If the queue allows preemption: `CP_SET_MARKER` IB1LIST end (0x0e).
10. Statistics again (end values).
11. `CP_SCRATCH_GLOBAL[2]` = the submission's sequence number (type 4 write).
12. Thread BR: `CP_EVENT_WRITE` CCU_INVALIDATE_DEPTH, then CCU_INVALIDATE_COLOR.
13. Thread BV: `CP_EVENT_WRITE` (4 dwords) CACHE_CLEAN | bit 27, address of the ring's BV fence, sequence number.
14. Thread BR: `CP_WAIT_TIMESTAMP` (0, BV fence address, sequence number), then `CP_EVENT_WRITE` CACHE_CLEAN | IRQ |
    bit 27 to the ring's fence with the sequence number.
15. `CP_THREAD_CONTROL` BOTH, `CP_SET_MARKER` 0x100 (IFPC enable).
16. With preemption: `CP_CONTEXT_SWITCH_YIELD` (4 dwords: 0, 0, 1, 0).
17. Flush: if no preemption is in progress and this ring is the current one, write `CP_RB_WPTR` with a fenced write
    (mask bit 0). Otherwise mark the ring so that its write pointer is restored after the switch.
18. Try to start a preemption to a higher-priority ring (below).

The `CP_CACHE_FLUSH_TS` interrupt (bit 20) signals completion: read the memstore fences, retire work and try to
preempt to a higher-priority ring.

### Preemption

Preemption is used only with more than one ring. The kernel's defaults are preemption level 1, USES_GMEM = 1 and
SKIP_SAVE_RESTORE = 1. At hw_init (`a8xx_preempt_hw_init`, step 24 of section 7) each ring's record header is reset:
magic, `info`/`errno`/`data`/`rptr`/`wptr`/`counter` = 0, `cntl` = 0x20c (the `CP_RB_CNTL` default), `rptr_addr` =
the ring's read-pointer shadow, `rbase` = the ring address, `bv_rptr_addr` = the ring's BV read-pointer slot in the
memstore. Then `CP_CONTEXT_SWITCH_SMMU_INFO` (64-bit) = 0 ("no pagetable switch"), `RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE`
= 1, state NONE, current ring = ring 0. Each ring's SMMU info block starts with magic 0x241350d5, TTBR0 = the global
page table, ASID 0xdecafbad and context IDR 0.

At ring start (and after each recovery), ring 0 emits:

- `CP_SET_PROTECTED_MODE` 0.
- The preemption pseudo registers through `CP_SET_PSEUDO_REG`: SMMU info address = 0, non-secure save address = the
  ring's preemption record, non-privileged save address = 0, counter address = 0.
- `CP_SET_AMBLE` with the postamble address, length and type KMD (always emitted; a disabled postamble is a NOP
  block of the same length).
- `CP_CONTEXT_SWITCH_YIELD` (0, 0, 1, 0), the write-pointer flush, and a wait until the GPU is idle (failure aborts
  hw_init).

Postamble (in a kernel buffer, run on every switch): `CP_REG_RMW` on `RBBM_PERFCTR_SRAM_INIT_CMD` (0x00449; mask 0,
value 1), then `CP_WAIT_REG_MEM` with `RBBM_PERFCTR_SRAM_INIT_STATUS` (0x0019f), function "write equal", reference 1,
mask 1. It clears the perf counters so that one context cannot read another's. While system profiling keeps the
counters, disable it without changing its length: replace the first packet header with a `CP_NOP` covering the
remaining dwords; rebuild it when profiling stops. Linux quirk: the postamble is first built by the shared A6xx
preemption init, which uses the A6xx offsets 0x0050e / 0x0050f; the A8xx builder runs only after the postamble was
disabled once. Neither the Mesa register database nor KGSL's `gen8_reg.h` defines a register at 0x0050e or 0x0050f
(they fall between `RBBM_SLICE_PERFCTR_CNTL` at 0x500 and `RBBM_SLICE_INTERFACE_HANG_INT_CNTL` at 0x58f, in no protect range), so the
first Linux postamble writes an undefined register and polls an undefined one; build the A8xx postamble from the start.

KGSL builds it with the A8xx offsets from the start (`gen8_preemption_prepare_postamble`, `adreno_gen8_preempt.c`):

1. Optional (dynamic QoS feature): `CP_MEM_TO_REG` of `RBBM_GBIF_CLIENT_QOS_CNTL` (0x008) from a scratch slot. This part
   is the "boot-up" length and is issued once with `CP_SET_AMBLE` before the first submission, because postambles are
   lost in slumber.
2. Unless profiling keeps the counters: type-4 write `RBBM_PERFCTR_SRAM_INIT_CMD` (0x449) = 1, type-4 write
   `RBBM_SLICE_PERFCTR_SRAM_INIT_CMD` (0x5e8) = 1, then `CP_WAIT_REG_MEM` (dwords 0x3, 0x19f, 0, 1, 1, 0: function
   "equal", poll `RBBM_PERFCTR_SRAM_INIT_STATUS` until bit 0 is 1).

KGSL clears the slice counters too; Linux's postamble clears only the unsliced ones (its pagetable switch clears both).

Triggering a switch to ring *n*:

1. Move the state from NONE to START (if that fails a switch is already in flight). Pick the highest-priority ring
   with work. If there is none, or it is the current ring, only refresh the current ring's write pointer and return to
   NONE.
2. Control value: LEVEL = preemption level, SKIP_SAVE_RESTORE and USES_GMEM as configured, STOP = 1. Copy the target
   ring's current TTBR0 and context IDR (from its memstore) into its SMMU info block, store its write pointer in its
   record's `wptr`, and clear its "restore write pointer" flag.
3. Take a GMU keep-alive vote (`GMU_PWR_COL_PREEMPT_KEEPALIVE`) so that IFPC does not race the switch.
4. Fenced 64-bit writes (mask bit 1) of `CP_CONTEXT_SWITCH_SMMU_INFO` (address of the ring's SMMU info block) and
   `CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR` (the ring's record).
5. Start a 10 s watchdog; enable or disable the postamble for the current profiling state; state TRIGGERED.
6. Fenced write of `CP_CONTEXT_SWITCH_CNTL` with the control value.
7. On the `CP_SW` interrupt (bit 8): if `CP_CONTEXT_SWITCH_CNTL.STOP` is still set, the switch failed; run recovery.
   Otherwise the new ring is current; drop the keep-alive vote and write its saved write pointer.

Preemption record header (followed by the context save area):

| Byte offset | Field |
|---|---|
| 0 | magic 0xAE399D6E |
| 4 | info |
| 8 | errno |
| 12 | data |
| 16 | cntl (ring `CP_RB_CNTL` value) |
| 20 | rptr |
| 24 | wptr |
| 28 | pad |
| 32 | rptr_addr (u64) |
| 40 | rbase (u64) |
| 48 | counter (u64) |
| 56 | bv_rptr_addr (u64), new on A8xx |

SMMU info block (4096 bytes): magic 0x241350d5 at byte 0, pad at 4, TTBR0 (u64) at 8, ASID (u32) at 16, context IDR
(u32) at 20, context bank (u32) at 24.

Preemption record sizes per ring: A830 13536 KiB, X2-85/X2-90 (0x44070001) 23088 KiB, A840 19708 KiB, A810 4558 KiB,
x285 (0x44060000) 17712 KiB, A845 13564 KiB, A850 19708 KiB. Each record grows with GMEM because USES_GMEM saves GMEM.

Where the sizes come from: the SQE image carries a table of record sizes (found by reading the images in
linux-firmware; KGSL `adreno.c`, `adreno_populate_ctxt_record_size`, parses it). Steps, on the image as loaded (without
its first dword):

1. Dword 5 bits 23:0 must be 0xADDED; otherwise there is no table (as in the A7xx image gen70900_sqe.fw).
2. Dword 6 bits 23:0 give the table's dword offset in the image.
3. The table starts with a header: version (bits 11:0 minor, 31:12 major), a 16-bit count of dwords per entry
   (low half of the second dword), a 16-bit entry count (high half), two reserved dwords. Check that all entries lie
   inside the image.
4. Each entry: hardware version (bits 31:28 major, 27:16 minor, 15:0 step), record size in KiB, AQE record size in KiB.
   Take the entry whose major and minor equal the chip's KGSL revision (section 1).
5. Record size = entry size in KiB; from table minor version 2 on, add the chip's GMEM size. AQE record = the AQE
   size. Round both up to a page.

The tables in gen80100, gen80200 and gen81100_sqe.fw (version 2) give, before GMEM: 1248 KiB for 8.0 and 8.4, 1276 for
8.2, 8.5, 8.9 and 8.11 (A850), 1584 for 8.1 (X2) and 8.10 (x285), 940 for 8.6, 462 for 8.3 and 8.8; AQE 16 KiB except
0 on 8.3 and 8.8. With GMEM added these equal the Linux sizes above for A830, X2, A840, A850 and x285. gen80000_sqe.fw
has a version 1 table whose sizes include GMEM. Two disagreements: for A810 (8.3) the tables give 462 + 576 = 1038 KiB
while Linux and KGSL's fixed value are 4558 KiB, and no table has an 8.14 (A845) entry, so the Linux 13564 KiB for A845
cannot be checked. The A810 loads `gen80300_sqe.fw`, which linux-firmware does not carry, so the 1038 KiB comes from
the other chips' images, not from the A810's own. Per-image tables are in [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md). KGSL falls back to its fixed
per-chip size and a 16 KiB AQE record when the table is missing, and reports the total, GMEM and AQE record sizes (in
KiB) to the GMU in its shared "VRB" block. The layout of the save area after the record header is private to the CP
firmware; no source describes it.

### Submission in the downstream driver

KGSL does not use the ring path above on A8xx: every A8xx entry uses its GMU hardware scheduler
(`adreno_gen8_hwsched.c`, `adreno_gen8_hwsched_hfi.c`, `adreno_hfi.h`). There the kernel registers each context with
the GMU (`H2F_MSG_REGISTER_CONTEXT` 128, `CONTEXT_POINTERS` 134, `UNREGISTER_CONTEXT` 129) and writes each submission
(`H2F_MSG_ISSUE_CMD` 130) into that context's own 4 KiB queue in GMU-shared memory, not into an HFI queue: the gen8
HWSCHED path creates only the three default HFI queues (command, message, debug, all with priority 0) and no dispatch
queues. The message is a header, context ID, flags, timestamp, profiling buffer address, IB count and an optional GMU
address of a large IB list, followed by one (64-bit address, 32-bit size) entry per IB; KGSL fills the size in bytes. The kernel then rings
the GMU through `GMU_HOST2GMU_INTR_SET` bit 2 + the context's ring level. The GMU firmware builds the rings, preempts,
and reports completion (memstore timestamps, `F2H_MSG_TS_RETIRE` 133) and faults (`F2H_MSG_CONTEXT_BAD` 150). Linux, and
this document, use the kernel-driven ring path, which works with the same firmware. The complete hardware-scheduler
protocol, enough to drive an A8xx in that mode instead, is in [AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md).

### New and changed packets and events

From Mesa's A8xx paths (encodings in [AdrenoCommandStream.md](AdrenoCommandStream.md)):

- `CP_SET_MARKER` on A8xx: MODE in bits 6:0, USES_GMEM bit 7, MARKER_MODE bit 8. New marker modes:
  RM8_DEPTH_PASS_START 32, RM8_DEPTH_PASS_END 33, RM8_SET_RENDER_TARGET 34, PGMEM_ON 35, PGMEM_OFF 36.
- New packets: `CP_MEMORY_MAP_UPDATE` 0x58 and `CP_BARRIER` 0x59 (Mesa emits it with dword 1 after a wait-for-idle
  as a counter barrier).
- New events: `SUBPASS_SLICE_FENCE` 0x36 (a weaker form of CACHE_INVALIDATE plus WAIT_FOR_IDLE: it invalidates only
  the UCHE GMEM aperture and makes fragment work within one slice wait for the RB; Mesa uses it for by-region
  subpass dependencies),
  `DEPTH_BUFFER_FLIP` 0x3d, `CCH_FAST_CLEAR_CLEAN` 0x1b.
- `CP_WAIT_REG_MEM` and `CP_COND_WRITE` have a new function `POLL_SYSTEM_VARIABLE` (4).
- `CP_DRAW_INDIRECT*` no longer waits for the ME by itself: emit `CP_WAIT_FOR_ME` before an indirect draw whose
  arguments were just written. One indirect draw packet fetches at most ((1 << 20) - 1) * 4 bytes of arguments, so
  Mesa splits a multi-draw into packets of at most that size divided by the stride (at least one draw each).
- After `CP_MEM_TO_REG`, a wait-for-idle is needed before a `CP_REG_RMW` that reads the same register.

## 11. Rendering and compute state

The state registers are in [AdrenoA8xx.StateRegisters.md](AdrenoA8xx.StateRegisters.md); the shader ISA is
[Ir3ShaderIsa.md](Ir3ShaderIsa.md). Differences from A7xx that a user-mode driver must follow:

### Registers the kernel now owns

Non-context registers are programmed by the kernel (section 7) and blocked by CP protection. User space must not write
`SP_UPDATE_CNTL`, `SP_NC_MODE_CNTL_2`, `VPC_LB_MODE_CNTL` or `PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE`, which A7xx user
drivers wrote.

### Registers written at the start of every command stream

Mesa writes these raw values at the start of each command stream (their meaning is not documented):

| Register | Value |
|---|---|
| GRAS_BIN_FOVEAT_XY_FDM_OFFSET + 0..5 | 0 |
| RB_UNKNOWN_8818 .. RB_UNKNOWN_881E | 0 |
| RB_LRZ_CNTL2 | 0 |
| RB_RESOLVE_CNTL_5 | 1 |
| SP_UNKNOWN_AB01 | 0 |
| SP_HLSQ_MODE_CNTL | 0 |
| SP_UNKNOWN_AB23 | 0 |
| TPL1_PS_ROTATION_CNTL | 4 |
| TPL1_PS_SWIZZLE_CNTL | 0 |
| PC_UNKNOWN_980B | 0x00800280 |
| PC_MODE_CNTL | 0x3f00 |

None of these registers appears in KGSL's register header, non-context lists or crash-dump ranges, so neither
downstream source explains them; write the values as given.

### Generation parameters

Mesa has no A845 or A850 entry; its GEN2 devices are A829, A840, X2-85, X2-45 and X2-90.

| Property | GEN1 (A810, A812, A825, A830, A831) | GEN2 (A829, A840, X2-45, X2-85, X2-90) |
|---|---|---|
| Register file size (vec4 per fiber) | 96 | 128 |
| CCU sysmem colour / depth | 128 KiB FULL / 256 KiB FULL | 128 KiB FULL / 192 KiB THREE_QUARTER |
| CCU GMEM colour / depth | 16 KiB EIGHTH / 256 KiB FULL | 16 KiB EIGHTH / 256 KiB FULL (same as GEN1) |
| FS texture prefetch | yes, except A810/A812 | no |
| QCTDD10982019 workaround | yes | no |

QCTDD10982019 (Mesa `freedreno_dev_info.py` names it `double_pvtmem_size`; used in `tu_shader.cc` and
`ir3_gallium.c`): when a shader's private (scratch) memory uses the per-wave layout, the per-SP size of the private
memory buffer must be doubled. Mesa computes per-fiber size = next power of two of the shader's need rounded up to
512 bytes, per-SP size = per-fiber size x fibers per SP rounded up to 4 KiB, then doubles the per-SP size on GEN1
parts in per-wave mode, and allocates per-SP size x SP count.

Common to A8xx: `has_salu_int_narrowing_quirk`; QCTDD10204462, QCTDD10497382 and QCTDD11147232 workarounds off; no
`dp2acc`, no double thread size, dual wave dispatch, FS wave-pair mode, texel-buffer range (1 << 29) - 1,
storage-buffer range (1 << 31) - 1, 32 VSC pipes, 32 KiB compute shared memory, wave granularity 2, 4096 fibers per SP
(64 * 2 * 32), maximum tile height 16384.

Per-device values from Mesa:

| Device | Chip IDs | Family | GMEM | CCUs | Slices | Tile alignment (w x h) | Max tile width | VPC cache class | Other |
|---|---|---|---|---|---|---|---|---|---|
| A810, A812 | 0x44010000, 0x44010200 | GEN1 | 576 KiB | 1 | 1 | 32 x 16 | 16384 | small | no ray tracing, no FS texture prefetch |
| A825 | 0x44030000 | GEN1 | 2432 KiB | 4 | 2 | 64 x 32 | 16384 | medium | |
| A829 | 0x44030a20 | GEN2 | 2432 KiB | 4 | 2 | 64 x 32 | 16384 | medium | max waves 32, max workgroup waves 16, shading rate matches Vulkan (marked "to confirm" in Mesa) |
| A830, A831 | 0x44050000, 0x44050001, 0x44050100 (A831) | GEN1 | 12 MiB | 6 | 3 | 96 x 32 | 16416 | large | QCTDD11454083 workaround |
| A840 (3 slices) | 0x44050a31 | GEN2 | 18 MiB | 6 | 3 | 96 x 32 | 16416 | large | max waves 32 / 16, shading rate matches Vulkan |
| A840 (2 slices) | 0x44050a21 | GEN2 | 12 MiB | 4 | 2 | 64 x 32 | 16384 | large | max waves 32 / 16, shading rate matches Vulkan |
| X2-85 | 0x44070031, 0x44060030 | GEN2 | 15.75 MiB | 6 | 3 | 96 x 32 | 16416 | large | |
| X2-45 | 0x44060020 | GEN2 | 10.5 MiB | 4 | 2 | 64 x 32 | 16384 | large | |
| X2-90 | 0x44070041 | GEN2 | 21 MiB | 8 | 4 | 64 x 64 | 16384 | large | |

Chip IDs without a 0xffff speed-bin wildcard in the upper half (0x44050001 and 0x44050100 for A830/A831, 0x44030a20 for
A829) are the IDs that the downstream KGSL driver reports.

VPC cache sizes (sysmem attribute / position / BV position; GMEM attribute / position / BV position): large 128 / 64 /
32 KiB and 48 / 24 / 32 KiB; medium 128 / 48 / 24 KiB and 48 / 24 / 24 KiB; small 32 / 12 / 20 KiB and 16 / 12 / 20
KiB. The VPC and PC position buffers (`*_POS_BUF`, `*_BV_POS_BUF`) get their GMEM base and size from these.

### Binning and GMEM

- The bin size must be written to every unit that uses it: `GRAS_SC_BIN_CNTL`, `RB_CNTL`, `TPL1_BIN_SIZE`,
  `TPL1_A2D_BIN_SIZE`, `SP_BIN_SIZE`, `RB_MRT_GMEM_DIMENSION[0..7]`, `RB_DEPTH_GMEM_DIMENSION` and
  `RB_STENCIL_GMEM_DIMENSION`.
- `RB_CCU_CACHE_CNTL` takes full offsets on A8xx (no separate high part).
- A texture descriptor that reads GMEM (input attachments) uses the plain GMEM offset; the 64 MiB GMEM base is not
  added.
- Foveation (FDM) uses per-view `GRAS_BIN_FOVEAT_XY_OFFSET` / `RB_BIN_FOVEAT_XY_OFFSET`; LRZ is disabled when FDM
  offsets are in use.
- Tessellation: Mesa sizes the factor buffer at 0x4040 bytes and the parameter buffer at 0x40000 bytes per draw slot,
  for two draws in flight, and halves the subdraw size.
- `SP_ALPHA_TEST_CNTL` is new.

### LRZ buffer layout

LRZ block size depends on the slice count and the sample count:

| Slices | 1 sample | 2 samples | 4 samples | 8 samples |
|---|---|---|---|---|
| 1 | 64 x 128 | 64 x 64 | 32 x 64 | 32 x 32 |
| 2 | 128 x 128 | 128 x 64 | 64 x 64 | 64 x 32 |
| 3 | 192 x 128 | 192 x 64 | 96 x 64 | 96 x 32 |
| 4 | 128 x 256 | 128 x 128 | 64 x 128 | 64 x 64 |

With `blocks_w` and `blocks_h` the image size in blocks:

- pitch = align(blocks_w * 8, 32) bytes;
- slice pitch = blocks_h * 16 * pitch * 2;
- layer size = slice pitch * number of slices; `GRAS_LRZ_BUFFER_SLICE_PITCH` (new) holds the slice pitch;
- fast-clear slice pitch = align(slice_pitch * 2 / 256, 256) / 8; fast-clear layer pitch = align(fc_slice_pitch *
  slices, 64);
- the fast-clear bits are 2 bits per LRZ block of 8 x 16 tiles (256 bytes of LRZ data); each slice's bits start at a
  multiple of the fast-clear slice pitch within the layer;
- fast-clear buffer (placed after the LRZ data): fc1 (two 2048-byte halves A and B), fc2 (two 2048-byte halves, for
  bidirectional LRZ), then 4 KiB of metadata in 1 KiB blocks for buffer 0, buffer 1, the BV current-buffer flag and
  the BR current-buffer flag (both flipped by `LRZ_FLIP_BUFFER`). Each block holds one 64-byte record per slice:
  direction tracking at 0, `GRAS_LRZ_DEPTH_VIEW` copy at 48, the second depth-view byte at 52, the clear value (float)
  at 56. Mesa's own comment says this per-slice metadata layout is assumed and may be 128 bytes per slice on later
  GEN8 parts; no kernel source touches LRZ, so this stays to be checked on hardware (section 19, "Needs a hardware
  test"). After the metadata come two 2048-byte write-disable buffers and two 8096-byte
  compression-mask index buffers (needed from Kaanapali/A840 on; Mesa reserves them on every A8xx).
- The flag RAM holds 2048 bytes of fast-clear bits. If the image needs more, only the slices whose bits fit completely
  are fast-cleared and the rest of the LRZ buffer must be cleared by other means.
- Mesa allocates two LRZ buffers (double-buffering, as on A7xx) and gives up on LRZ when `lrz_height` times the layer
  count exceeds 16384 rows (one clear blit). `lrz_height` = slices * blocks_h * 16 is a pseudo height for that blit.

### Descriptors

Layouts are in [AdrenoA8xx.Descriptors.md](AdrenoA8xx.Descriptors.md). The texture/image/buffer descriptor is 16
dwords; the sampler is 4 dwords. Changes from A7xx:

- The swizzle moved to dword 3 (SWIZ_X..W) and uses a new enumeration: IDENTITY 0, ZERO 1, ONE 2, X 3, Y 4, Z 5, W 6.
  For box-filter (weight) textures the swizzle is 0.
- Base address in dwords 0/1 (low part shifted by 6), type in dword 1 bits 19:17, depth in dword 1 bits 31:20; width,
  height, samples in dword 2; format and swap in dword 3; tile mode, FLAG, TILE_ALL, SRGB in dword 4; MUTABLEEN, flag
  base high and flag pitch in dword 5; line offset in bits (pitch * 8), minimum line offset (`pitchalign - 6`) and mip
  count in dword 6; array slice offset and 3D minimum slice offset in dword 7; flag array pitch and flag LOGW/LOGH in
  dword 8; minimum LOD clamp in dword 9.
- Multi-plane (YUV): U plane base in dwords 4/5, V plane base in dwords 8/9 (zero for two-plane formats), UV pitch in
  dword 9, chroma midpoint offsets as UV_OFFSET_H/V = 0.25 in dword 7.
- Buffers: the address is a byte address (`INSTANCE_DESC_BASE`); there is no start-offset-in-texels field any more.
  NUM_ELEMENTS is a full dword (dword 2); STRUCTSIZETEXELS in dword 1.
- Storage images copy the texture descriptor and replace dwords 1 and 3 with the storage type, depth and format.

### Events and caches

The A8xx event table maps the cache events like A7xx (`CACHE_INVALIDATE7`, `CCU_*`, `LRZ_*`) plus
`SUBPASS_SLICE_FENCE`. Scratch registers for user space are `CP_SCRATCH_GLOBAL`.

## 12. Display

Not part of the GPU. The SoC display engine is described in [DisplayMdpDpu.md](DisplayMdpDpu.md).

## 13. Video and other engines

None in this device. The AQE engines (pipes AQE0/AQE1) belong to the CP: KGSL calls them the coprocessors of the BV
and LPAC pipes (section 8, "Files"); they need their own firmware and use the preemption record as scratch memory.

## 14. Interrupts

### GPU interrupt (SPI 300)

Enable mask (`RBBM_INT_0_MASK`) = 0x33d283c2: CP_AHB_ERROR, RBBM_ATB_ASYNCFIFO_OVERFLOW, RBBM_GPC_ERROR, CP_SW,
CP_HW_ERROR, PM4CPINTERRUPT, CP_RB_DONE_TS, CP_CACHE_FLUSH_TS, RBBM_ATB_BUS_OVERFLOW, RBBM_HANG_DETECT, UCHE_OOB_ACCESS,
UCHE_TRAP_INTR, TSBWRITEERROR, SWFUSEVIOLATION.

Handler order:

1. Read `RBBM_INT_0_STATUS` and write the same value to `RBBM_INT_CLEAR_CMD`.
2. RBBM_HANG_DETECT: if `RBBM_MISC_STATUS.SMMU_STALLED_ON_FAULT` is set, the hang is a stalled SMMU fault; leave it
   to the fault handler. Otherwise set `GMU_PWR_COL_KEEPALIVE` = 1, read the BR and BV ring and IB state (section 6),
   and schedule recovery.
3. CP_AHB_ERROR: read `CP_RL_ERROR_DETAILS_0` and `_1` for the report.
4. CP_HW_ERROR: read `CP_INTERRUPT_STATUS_GLOBAL` to find the faulting pipes (Linux decodes BR and BV only). For a
   pipe with its HWFAULT bit (bits 6:0) set, read `CP_HW_FAULT_STATUS_PIPE` through that pipe on the first enabled
   slice. For a pipe with its SWFAULT bit (bits 22:16) set, read `CP_INTERRUPT_STATUS_PIPE` the same way; in it,
   OPCODEERROR (bit 8): write 1 to `CP_SQE_STAT_ADDR_PIPE` and read `CP_SQE_STAT_DATA_PIPE` (the opcode);
   REGISTERPROTECTIONERROR (bit 10): read `CP_PROTECT_STATUS_PIPE`. Then clear the aperture, write 0 to
   `CP_INTERRUPT_STATUS_MASK_GLOBAL` and to `RBBM_INT_0_MASK` so that no further interrupt arrives, and schedule
   recovery (hw_init restores both masks).
5. UCHE_OOB_ACCESS, UCHE_TRAP_INTR, ATB overflows, GPC_ERROR, TSBWRITEERROR: report.
6. SWFUSEVIOLATION: read `RBBM_SW_FUSE_INT_STATUS`, write 0 to `RBBM_SW_FUSE_INT_MASK`. A RAYTRACING or LPAC violation
   needs recovery; FASTBLEND is only reported.
7. CP_CACHE_FLUSH_TS: retire completed submissions and check for a preemption.
8. CP_SW: preemption finished (section 10).

### GMU interrupts

`hfi` (SPI 304) and `gmu` (SPI 305), as on A7xx; see [AdrenoGmu.md](AdrenoGmu.md). The GMU AO interrupt status layout
(`GMU_AO_HOST_INTERRUPT_STATUS`) is in the Registers companion.

## 15. Power, clocks, thermal, reset

### GPU idle test

The GPU is idle when the GMU reports idle (`GPU_GMU_AO_GPU_CX_BUSY_STATUS` bit 23 GPUBUSYIGNAHB clear),
`RBBM_STATUS` with `CP_AHB_BUSY_CX_MASTER` masked off reads 0, and `RBBM_INT_0_STATUS` does not have RBBM_HANG_DETECT
set. The kernel's wait first lets the CP drain the ring (read pointer equals write pointer), then spins on this test
for up to 1 s and logs `RBBM_STATUS`, `RBBM_INT_0_STATUS` and the ring pointers on a timeout.

### GX power status

On the A850 family (A845, A850), read `CX_MISC_GFX_PWR_CLK_STATUS`: GX is on when bit 3 (GX_GDSC_POWER_OFF) and bit 4
(GX_CLK_OFF) are both clear. On other A8xx parts read `GMU_PWR_CLK_STATUS` (0x1f7e8): GX is on when bit 0
(GX_HM_GDSC_POWER_OFF) and bit 1 (GX_HM_CLK_OFF) are both clear. The CX_MISC register is used on the A850 family because
it reports correctly even when the GMU MX domain is off. The current power level is in `GPU_GMU_CX_GMU_RPMH_POWER_STATE`.

### Frequency scaling and busy time

- Frequencies come from the OPP table; the GMU receives the levels in the performance table (section 8) and is asked
  to change level by HFI (GX_BW_PERF_VOTE on A8xx).
- Busy time: `GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L/_H` counts busy cycles of the 19.2 MHz clock (selected in hw_init step
  17).
- Timestamps: `GMU_ALWAYS_ON_COUNTER_L/_H`, 19.2 MHz.
- Thermal and current limits are handled by the GMU firmware through the CLX and IFF/PCLX tables.

### IFPC and slumber

- IFPC: the GMU idle level is IFPC on chips with the IFPC quirk (A830, A840, A810, A845, A850) and ACTIVE on the x285
  family (0x44060000, 0x44070001), whose Linux entries have the SOFTFUSE quirk and no IFPC quirk; on those the kernel
  never enables IFPC (no HFI IFPC message). The IFPC entry counter is `POWER_COUNTER_SELECT_XOCLK_1` = 4.
- GMU idle: `GPU_GMU_CX_GMU_RPMH_POWER_STATE` equals the idle level and, when that level is IFPC, GX is off. The kernel
  spins on this for up to 1 s.
- Graceful shutdown (power-down when the GMU is not marked hung):
  1. If hw_init has not run since the last wake-up, do a dummy OOB "GPU set" / clear handshake first: the GMU firmware
     mishandles `PREPARE_SLUMBER` otherwise. Failure goes to the forced power-off.
  2. Clear the OOB "perf counter" vote if it is set.
  3. Wait for GMU idle (above); a timeout goes to the forced power-off.
  4. Bus halt (below), including the GX side if the GPU was marked hung.
  5. Notify slumber: `GMU_CX_GMU_POWER_COUNTER_ENABLE` = 0; HFI `PREPARE_SLUMBER` (33) with bandwidth and frequency 0;
     `GMU_AO_AHB_FENCE_CTRL` = 0 (fence in allow mode); GEMNoC workaround (`GPU_GMU_CX_GMU_CX_FALNEXT_INTF` = 1). An
     HFI failure goes to the forced power-off.
  6. Poll `GPU_GMU_AO_GPU_CX_BUSY_STATUS` (0x23b0c) every 100 us for up to 100 ms until bit 30 (CXGXCPUBUSYIGNAHB)
     clears. A timeout is only logged.
  7. Stop HFI, disable the GMU and HFI interrupts (both masks = 0xffffffff), `GMU_CM3_SYSRESET` = 1.
  8. RPMh stop: `GMU_RSCC_CONTROL_REQ` = 1, poll the RSCC register `GPU_RSCC_RSC_STATUS0_DRV0` every 100 us for up to
     10 ms until bit 30 (A840 and the A850 family) or bit 16 (the other A8xx parts) is set, `GMU_RSCC_CONTROL_REQ` = 0.
     The driver records that the RSC is asleep, so the next GMU start runs RPMh start (section 8).
- After either path: drop the bus vote; then the GX power domain: the GX GDSC is not voted by the kernel on A8xx (the
  GMU controls it), so the kernel forces a GX collapse through the GX power domain only if GX is still on; then the GMU
  clocks off and the CX domain released.
- Forced power-off (GMU hung, or a graceful step failed):
  1. `GMU_PWR_COL_KEEPALIVE` = 0 (it may have been set by the hang interrupt).
  2. Stop HFI; disable the GMU and HFI interrupts (`GMU_AO_HOST_INTERRUPT_MASK` and `GMU_GMU2HOST_INTR_MASK` =
     0xffffffff).
  3. GEMNoC workaround (`GPU_GMU_CX_GMU_CX_FALNEXT_INTF` = 1).
  4. Wait for RPMh to have no outstanding votes: poll bit 0 of the RSCC `TCSn_DRV0_STATUS` register for n = 0 to 9 (on
     A8xx at +4 words from the A6xx/A7xx offsets in the Registers companion) every 100 us, for up to 10 ms each, except
     TCS3, TCS7 and TCS9, which get 1 ms. Timeouts are ignored.
  5. `GMU_AHB_FENCE_STATUS_CLR` = 7 (clear the write-dropped bits) and `GMU_AO_AHB_FENCE_CTRL` = 0.
  6. `GMU_CM3_SYSRESET` = 1.
  7. Bus halt including the GX side. (The GPU soft reset through `RBBM_SW_RESET_CMD` is skipped on A8xx.)
  8. RPMh stop as in step 8 above.

### Bus halt

Before a GPU or GMU reset:

Every poll here is a spin of up to 1 s whose timeout is ignored.

1. Only when the caller asks for the GX side too (forced power-off, or the graceful shutdown of a GPU marked hung):
   `RBBM_GBIF_HALT` = 1 and poll `RBBM_GBIF_HALT_ACK` bit 0.
2. `GBIF_HALT` = 1 (client halt), poll `GBIF_HALT_ACK` bit 0; `GBIF_HALT` = 2 (arbiter halt), poll `GBIF_HALT_ACK`
   bit 1; then `GBIF_HALT` = 0.

hw_init releases the halts again (step 3).

### Hang detection and recovery

- Hardware hang detection: `RBBM_INTERFACE_HANG_INT_CNTL` (step 15) raises RBBM_HANG_DETECT.
- Software watchdogs: the preemption watchdog (10 s) and the generic submission timeout.

Recovery:

1. If GX is on, `CP_SQE_CNTL` = 3 to halt the SQE.
2. Collect state for the crash dump if wanted.
3. Stop the GMU and force the CX GDSC to collapse (wait up to 1 s for it to turn off). `RBBM_SW_RESET_CMD` is not used
   on A8xx.
4. Restart the GMU and run hw_init again; resubmit or drop the guilty work.

### Performance counter flush

Before reading counters: write 1 to `RBBM_PERFCTR_FLUSH_HOST_CMD` and `RBBM_SLICE_PERFCTR_FLUSH_HOST_CMD`, then poll
`RBBM_PERFCTR_FLUSH_HOST_STATUS` bit 0 every 100 us for up to 100 ms. See
[AdrenoA8xx.PerfCounters.md](AdrenoA8xx.PerfCounters.md).

### GPU state capture

Mainline Linux has no A8xx crash-state tables. This part follows KGSL's snapshot code (`adreno_gen8_snapshot.c`,
`adreno_gen8_snapshot.h`); all lists, IDs and ranges are in [AdrenoA8xx.Snapshot.md](AdrenoA8xx.Snapshot.md).

Order of a capture (GX must be on; take the OOB "GPU set" vote):

1. `RBBM_SNAPSHOT_STATUS` (0x02e) = bit 0 | bit 1 | (enabled-slice mask << 4): marks GPU and unsliced activity, and
   each slice's, as belonging to the capture. Write 0 at the end.
2. Read the "pre-crash-dumper" lists over AHB (GBIF, the registers the crash dumper itself disturbs, and the secure
   block), each slice's copy through the aperture with `USESLICEID`.
3. Plain register lists through the crash dumper (or over AHB when it cannot run, below).
4. Indexed CP state (section 6), then the CP memory pools with the stabilise bit set.
5. CP registers per pipe, then cluster registers, then SP/TP/HLSQ registers and shader memories (below).
6. Debug bus: GX `DBGC`, the GBIF block, and `CX_DBGC` (below). GMU-side lists (GMU, RSCC, clock controllers, CPR) are
   read through the GMU region.

**Crash dumper.** The CP executes a script of 16-byte entries from memory and copies registers to memory:

| Entry | Qword 0 | Qword 1 |
|---|---|---|
| Register write | value | register offset << 44, bit 21, bit 0 |
| Register read | destination GPU address | register offset << 44, dword count (low bits) |
| End | address of a sentinel word | `CP_CRASH_DUMP_STATUS` offset << 44, bit 0 (a one-dword read), followed by two zero qwords |

1. Build the script. Before a register group, write `CP_APERTURE_CNTL_CD` with `USESLICEID` = 1, the slice, pipe,
   cluster (bits 11:8) and context (bits 5:4); a group that needs a sub-block select writes it next (for example
   `RB_SUB_BLOCK_SEL_CNTL_CD`). Then one read entry per register range.
2. Preset the sentinel (the dword the end entry writes) to 0xaaaaaaaa.
3. `CP_CRASH_DUMP_SCRIPT_BASE_LO/HI` (0x842/0x843) = script address, `CP_CRASH_DUMP_CNTL` (0x844) = 1.
4. Poll the sentinel until it changes, for up to 500 ms.
5. Read `CP_CRASH_DUMP_STATUS` (0x845), then write `CP_CRASH_DUMP_CNTL` = 0 (this also clears the status). Bit 1 of
   the status read set means the script finished. If it is clear the dumper timed out: do not use it again for this
   capture and fall back to AHB reads.
6. Do not use the crash dumper while the SMMU is stalled on a fault or the faulting context bank was terminated; read
   over AHB instead.

KGSL runs one script per register group and slice. Its snapshot also copies the first 128 KiB of the current
preemption record (64 KiB for BR, 64 KiB for BV), plus 16 KiB of AQE record on parts with AQE.

**SP, TP and HLSQ state.** These registers and memories are reached through `SP_READ_SEL` (0xae6d) and the read
window `SP_AHB_READ_APERTURE` starting at 0xc000 (its size is not stated; the largest block KGSL reads through it is
listed in the Snapshot companion). `SP_READ_SEL` fields: bits 30:26 context, 25:21 slice, 20:18 location
(HLSQ_STATE 0, HLSQ_DP 1, SP_TOP 2, USPTP 3, HLSQ_DP_STR 4), 17:16 pipe, 15:8 state type (Snapshot companion), 7:4
uSPTP, 3:0 SP. Write it, issue a barrier, then read register *r* of a block whose base is *b* at 0xc000 + (*r* - *b*),
or the dwords of a shader memory from 0xc000 on. Through the crash dumper the same select is a script write followed
by reads of the window. KGSL does not restore `SP_READ_SEL` afterwards; its non-context list value (0x0001ff00 on the
A840 family) is restored at the next hw_init.

**Debug bus.** Each block (IDs in the Snapshot companion) is read as 0x100 indices of 64 bits plus a 4-bit side value
per index.

1. Set-up, once, for `DBGC` (offsets 0x600 on) and the same for `CX_DBGC` (0x18400 on): `CFG_DBGBUS_CNTLT` (+0x04) =
   0xf << 28; `CNTLM` (+0x05) = 0xf << 24; `IVTL_0..3` (+0x08..0x0b) = 0; `BYTEL_0` (+0x10) = 0x76543210, `BYTEL_1`
   (+0x11) = 0xfedcba98; `MASKL_0..3` (+0x0c..0x0f) = 0 (KGSL clears only `MASKL_0` and `_1` on `CX_DBGC`).
2. For each index: write `index | block_id << 16` (index bits 7:0, block bits 24:16) to `SEL_A`, `SEL_B`, `SEL_C` and
   `SEL_D` (+0x00..0x03), then `SEL_D` a second time (KGSL does this on every chip; its comment names 8.2, 8.9 and 8.11
   as needing it to flush the last segment). Wait 1 us.
3. GX `DBGC`: read `TRACE_BUF2` (0x630) then `TRACE_BUF1` (0x62f): the two halves of the 64-bit value. Side value:
   `DBGC_CFG_DBGBUS_OVER` (0x626) bits 27:24.
4. `CX_DBGC` carries blocks 1-3 (GBIF CX, GMU CX, CX). Blocks 1 and 2 are read like step 3 with the `CX_DBGC`
   registers (`TRACE_BUF2` +0x30, then `TRACE_BUF1` +0x2f). Block 3 (`CX_GC_US_I_0`) has a hardware limitation (KGSL)
   and is read through the internal buffer instead: once for the block set `CNTLM` = 0x70000000, `OPL` (+0x06) =
   0x28000000 (internal buffer, tail mode), `BYTEL_0` = 0x0c, `MASKL_0` = 0xf0, `CNTLM` = 0x07000000; per index, after
   the select and the 1 us wait, write `IDX` (+0x1e) = 0x1918, wait 1 us, read `TRACE_BUF3` (+0x31) for the low half,
   write `IDX` = 0x1a1b, wait 1 us, read `TRACE_BUF3` for the high half. KGSL reads this block's indices out of order:
   0-127, then 192-255, then 128-191. The side value is `CX_DBGC_CFG_DBGBUS_OVER` (+0x26) bits 27:24.

The `DBGC` trace buffer (2 KiB) is read through `DBGC_DBG_TRACE_BUFFER_RD_ADDR`/`_RD_DATA` (0x662/0x663):
`DBGC_TRACE_BUFFER_STATUS` (0x660) bits 31:12 count wraps and bits 8:0 hold the write pointer. Status 0 means empty;
with no wrap read entries 0 to the write pointer; after a wrap read 512 dwords from write pointer + 1.

## 16. Quirks and workarounds

| Chip | Condition | Workaround |
|---|---|---|
| All A8xx | Chip ID in the device tree lacks the slice count (GEN2) | OR the enabled-slice count into bits 7:4 after GMU boot |
| All A8xx | GEMNoC may collapse during GPU power-down and keep the CX GDSC from collapsing | `GPU_GMU_CX_GMU_CX_FALNEXT_INTF` = 1 (assert Qactive) after slumber and in forced power-off |
| All A8xx | `RB_GC_GMEM_PROTECT` must not be written while in secure mode | Write it after `CP_SET_SECURE_MODE` 0 |
| All A8xx | Concurrent binning | Disabled at CP init (`CP_THREAD_CONTROL` bit 27) |
| All A8xx | Software reset | Not used; reset by collapsing the CX GDSC |
| x285 family, A830 (KGSL: 8.0, 8.4, 8.6) | Clock gating | `RBBM_CGC_0_PC` = 0x702 when enabling HWCG (keep-on hysteresis 5 to 8 cycles) |
| x285 family | SOFTFUSE quirk | Speed bin from `CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS` when no nvmem cell |
| x285 family | No IFPC quirk | GMU idle level ACTIVE; IFPC never enabled by Linux |
| X2 0x44070001, A840 | CLX / current limits | CLX table, IFF/PCLX limits table, "CLX enabled" in secure init (section 8) |
| All A8xx (Linux) | Initial postamble built with A6xx offsets | Build the A8xx postamble at preemption init (section 10) |
| A845, A850 | BV pipe | Leave RTWROVF out of `CP_INTERRUPT_STATUS_MASK_PIPE` on BV |
| A845, A850 | GX status | Use `CX_MISC_GFX_PWR_CLK_STATUS` for the GX-on test |
| A840, A850 family | RPMh stop | Poll bit 30 instead of bit 16 |
| A845, A850 | Thin memory | HFI feature 38 with config 14 |
| GEN1 | Partial slice configs | Not supported: all slices are always on |
| GEN1 (Mesa) | QCTDD10982019 | Double the per-SP private-memory size in per-wave mode (section 11) |
| A840 (8.2), A829 (8.9), A850 (8.11); KGSL does it on all | Debug-bus select (KGSL `adreno_gen8_snapshot.c`) | Write `DBGC_CFG_DBGBUS_SEL_D` twice before reading the trace buffers (section 15) |
| All A8xx | CP memory-pool dump | Set `CP_CHICKEN_DBG_PIPE` bit 2 (and the per-slice copy) while reading the pool (section 6) |
| All A8xx | HWCG disable | Linux clears `GBIF_CX_CONFIG` bit 0; KGSL clears bits 18:16, the field it names as the GBIF clock-gating mode (section 7) |
| GMU firmware <= 0x20010004 | Boot result | Wait for 0xbabeface instead of 0x100 in bits 8:0 |
| A810 | No AQE firmware | Run without AQE |

Every chip's non-context list contains "chicken bit" and ECO register values (Catalog companion) that are themselves
workarounds. KGSL comments explain some of them; those explanations, and a comparison of every KGSL list with Linux,
are in [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md) ("What the commented values do"). Notable differences where the
mainline driver keeps its own value: A830 and A840 `TPL1_DBG_ECO_CNTL1` bit 25 (Linux sets it, KGSL does not); A840
`RB_RBP_CNTL` bit 6 (KGSL sets it: no pre-MVCC dead-draw merge between LRZ and RB), `SP_CHICKEN_BITS` bit 24 and
`SP_CHICKEN_BITS_2` bit 12 (Linux sets them, KGSL does not), and `RB_DBG_ECO_CNTL` bit 17, `SP_CHICKEN_BITS_1` bit 3 and
`RBBM_SLICE_PERFCTR_CNTL` (KGSL lists them, Linux writes the last in hw_init). The remaining bits are explained by no
source.

## 17. Kernel-to-user interface

The Linux driver is `msm` with the same ioctls as for A6xx/A7xx. Parameters with A8xx-specific values:

| Parameter | A8xx value |
|---|---|
| `MSM_PARAM_CHIP_ID` | Chip ID with the slice count in bits 7:4 (GEN2); speed bin in bits 63:32 when the entry has no `revn` |
| `MSM_PARAM_GMEM_SIZE` | GMEM scaled to the enabled slices |
| `MSM_PARAM_GMEM_BASE` | 0x4000000 (64 MiB) |
| `MSM_PARAM_UCHE_TRAP_BASE` | 0x0001fffffffff000 |
| `MSM_PARAM_RAYTRACING` | RAYTRACING bit of `CX_MISC_SW_FUSE_VALUE` after secure init; 1 when there is no secure monitor (the kernel wrote the fuse itself) |
| `MSM_PARAM_AQE` | 1 if AQE firmware is loaded and preemption is on |
| `MSM_PARAM_HIGHEST_BANK_BIT`, `MSM_PARAM_UBWC_SWIZZLE`, `MSM_PARAM_MACROTILE_MODE` | From the platform UBWC data (error ENOENT if none) |
| `MSM_PARAM_HAS_PRR` | Whether the SMMU supports partially resident regions |
| `MSM_PARAM_PRIORITIES` | number of rings x scheduler priorities |
| `MSM_PARAM_TIMESTAMP` | GMU always-on counter |

User space must derive its device parameters (slices, CCUs, tile alignment) from the full chip ID including the slice
nibble, and must not program the non-context registers.

## 18. Implementation checklist

1. **Probe**: map the three regions and find RSCC at GPU + 0x50000; read the speed bin; parse the chip ID. Test: the
   chip ID and the regions match the tables in sections 1 and 4.
2. **GMU bring-up** ([AdrenoGmu.md](AdrenoGmu.md) plus section 8): clocks, secure init or the SW fuse write, slice
   mask, firmware load, the A8xx start sequence, HFI start with the A8xx performance table. Test: the boot result
   register reaches the expected value; `GMU_ALWAYS_ON_COUNTER` advances; the HFI `START` reply arrives; the slice mask
   gives the expected chip ID.
3. **Aperture helpers**: a locked select-access-clear helper and a cached-value reset on power loss. Test: write and
   read back a per-pipe register (for example `CP_PROTECT_CNTL_PIPE`) through BR and BV and see two different values.
4. **hw_init without CP**: steps 1-25 of section 7. Test: `RBBM_STATUS` idle, no interrupts pending, the non-context
   values read back through their pipes.
5. **CP init**: `CP_SQE_CNTL` = 1, `CP_ME_INIT`. Test: the read pointer reaches the write pointer and the GPU goes
   idle; no CP_HW_ERROR.
6. **Fences and interrupts**: the submission sequence of section 10 with an empty IB. Test: CP_CACHE_FLUSH_TS fires and
   the fence in the memstore and in `CP_SCRATCH_GLOBAL[2]` advances.
7. **Protection and faults**: submit a write to a protected register and an access to an unmapped address. Test: a
   SWFAULT on BR with REGISTERPROTECTIONERROR, and an SMMU fault decoded with the block table of section 9.
8. **Per-process page tables**: the pagetable switch with the A8xx perf-counter SRAM steps.
9. **Clock gating, power-up list, IFPC**: enable HWCG and the power-up list, then let the GPU idle into IFPC (on chips
   with IFPC; not the x285 family). Test: the IFPC counter (`POWER_COUNTER_XOCLK_1`) increases and work submitted
   afterwards still runs; perf-counter selects survive IFPC.
10. **Power-down**: graceful slumber and forced power-off (section 15). Test: after slumber the next resume takes the
    warm-boot path (`CX_MISC_TCM_RET_CNTL` = 1) or a clean cold boot, and RPMh start succeeds.
11. **Preemption**: four rings, the postamble, the A8xx record layout. Test: a low-priority long job is preempted by a
    high-priority one and both complete.
12. **Recovery**: inject a hang (an endless `CP_WAIT_REG_MEM`). Test: RBBM_HANG_DETECT or the timeout fires, recovery
    collapses CX and the next submission runs.
13. **User mode**: report the parameters of section 17; run a Vulkan or GL driver with A8xx support (Mesa turnip or
    freedreno) and check that it matches its device table entry.
14. **Record sizes from the firmware**: parse the SQE context-record table (section 10) and compare it with the fixed
    sizes. Test: the parsed size plus GMEM equals the table in section 10 for the chip; A810 and A845 are the
    cases to watch (section 19).
15. **State capture**: the crash dumper, indexed CP state and the debug bus (section 15). Test: a script that reads
    `CP_CRASH_DUMP_STATUS` completes with bit 1 set and the sentinel overwritten; reading debug-bus block 11 (RBBM) twice
    on an idle GPU gives the same data.

## 19. Open gaps

What is still unknown after reading Mesa, Linux, KGSL (`graphics-kernel` `gfx-kernel.lnx.16.0.r15-rel`) and the
linux-firmware SQE images. Each item carries its class: **no public source** (nothing public answers it), **not needed
by a driver** (hardware or firmware internals that a driver works without), **not attempted** (a public source exists
but it was not written up). Items that a source documents but only hardware can confirm are in the list after this
one ("Needs a hardware test").

- **Chicken-bit and ECO values** (no public source). KGSL explains about thirty bits
  ([AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md)); the other bits of the non-context lists are explained by no source (Mesa
  XML, Linux, KGSL comments and register headers were searched). A driver writes them as the values given.
- **Bit 5 of `GBIF_CX_CONFIG` on A850** (no public source). The Linux A850 list writes 0x20023020, then Linux
  overwrites it with 0x20023000; KGSL has no A850 (8.11) entry, and no register database names bit 5. Searched: Mesa
  XML, Linux `a8xx_gpu.c`/`a6xx_gmu.c`, KGSL `gen8_reg.h` and all KGSL GBIF lists. Which final value is right is in
  the hardware-test list.
- **Mesa "magic" registers** written at command-stream start (section 11; no public source): not in KGSL's register
  header, lists or snapshot ranges, nor in Linux. A user-mode driver writes the values given.
- **Mesa-only chips** (no public source). A825 and A829 are matched to KGSL 8.6 and 8.9 by GMEM, slices and family,
  and A831 to 8.4; this is an inference, because KGSL matches devices by device-tree compatible and carries no chip ID.
  A812 may be KGSL 8.8 or 8.17, and X2-45 has no counterpart in KGSL or Linux: its firmware, lists and GMU ID are
  unknown. Settling it on a device: read the chip ID and `CX_MISC_SLICE_ENABLE_FINAL` and compare with the KGSL entry.
- **DDE_BR and DDE_BV purpose** (not needed by a driver). Both drivers program and debug these pipes (sections 6 and
  8) exactly like the other pipes, and the document gives every value they need; what work the pipes do is internal to
  the CP. Searched: Mesa `adreno_pm4.xml` and the A8xx register XML, Linux `a8xx_gpu.c`, KGSL gen8 sources and snapshot
  tables.
- **Context-save area layout** (not needed by a driver). The record size is known from the SQE tables (section 10);
  the layout after the 64-byte header belongs to the CP firmware, which writes and reads it itself. KGSL only copies the
  first 128 KiB into its snapshot.
- **The rest of the `CP_SQE_UCODE_DBG` space** beyond the IB pointers (section 6; not needed by a driver): KGSL dumps
  all 0x8000 dwords per pipe but names nothing in it; a driver needs only the IB pointers for hang reports.
- **`SP_AHB_READ_APERTURE` size** (section 15; not needed by a driver): only the start (0xc000) is defined in KGSL and
  Mesa; every block a capture reads through it has its size in the Snapshot companion.
- **GMU hardware-scheduler firmware internals** (not needed by a driver). The protocol KGSL uses is written up in
  [AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md), including the layout of the deferred-GMEM preemption records
  (section 5.3) and the stated purpose of FAST_CONTEXT_DESTROY (section 6.4, from KGSL commit ca90af4). What stays open
  is how the firmware implements FAST_CONTEXT_DESTROY and whether it identifies LPAC contexts by context-flag bit 29 or
  by the LPAC doorbell bit; a driver that sends both, as KGSL does, works either way. That file's section 18 lists the
  experiments that would show it. A driver on the ring path needs none of it.
- **Generator scripts** (not attempted). The scripts that produced the companions (`rnn.py`, `gen_regs.py`,
  `gen_perf.py`, `gen_catalog.py`, and for the KGSL and Snapshot companions `kparse.py`, `snap.py`, `ctx.py`,
  `gen_kgsl.py`, `gen_snap.py`) live in the writers' scratch directories, not in the repository; rerun equivalents
  against new trees to refresh the companions. This does not affect a driver.
- **Checked against the sources**: every row of the Catalog companion (all 26 per-chip arrays), the offsets, widths and
  fields of the Registers and StateRegisters companions, every enumeration value in the Enums companion, every
  countable in the PerfCounters companion, the descriptor fields, and every KGSL list and snapshot table in the Kgsl and
  Snapshot companions (scripted comparisons with the C sources, repeated by an independent check: all 242 snapshot
  range lists, the debug-bus and state-type IDs, the shader-block and indexed-register tables, and every KGSL list). The
  SQE tables were read from the four gen8 SQE images. None of it was tested on hardware.

### Needs a hardware test

Behaviour a source documents, or that both drivers agree on, but that nothing in this document has run on an A8xx:

- **`CP_PROTECT_CNTL_PIPE.HALT_SQE_RANGE`** (bits 31:16): both Linux and KGSL (`GEN8_CP_PROTECT_DEFAULT`) write 0xffff
  there, with ACCESS_PROT_EN, ACCESS_FAULT_ON_VIOL_EN and LAST_SPAN_INF_RANGE. Neither says whether the field is a mask
  of ranges, a count or a range index. Experiment: write a smaller value (for example 1), violate protect ranges 0 and
  2 from an IB, and see which violations halt the SQE.
- **LRZ per-slice metadata stride** (section 11): Mesa assumes 64 bytes and notes that later GEN8 parts may use 128;
  no kernel source touches LRZ. Experiment: on a 2-slice and a 3-slice part, clear LRZ with a known pattern, draw on
  one slice only and find which bytes of the metadata change.
- **A850 final `GBIF_CX_CONFIG`**: Linux ends with 0x20023000 (bit 5 clear) although the A850 list asks for 0x20023020.
  Experiment: run GBIF-heavy work with each value and compare the GBIF debug bus and performance counters; check for
  bus errors.
- **GMU always-on clock-gating values**: Linux writes MODE 0 with DELAY 0x00110111 and HYST 0x00055555 on every A8xx;
  KGSL writes 0x00020000 / 0x00010111 / 0x00005555 on the A830 and A810 families and 0x02220000 / 0x00110111 / 0x00055555
  on the A840 family (section 7). Experiment: with each set, measure GPU power at idle and confirm work still runs
  and the P2S TXDONE bit sets.
- **GBIF clock gating off**: KGSL clears `GBIF_CX_CONFIG` bits 18:16 to disable it; Linux clears bit 0, which is 0 in
  the value both drivers write at GMU start (the GMU firmware may change it later; no source says). Experiment: read
  `GBIF_CX_CONFIG` after GMU start and after each driver's disable step, and watch GBIF clock activity.
- **x285 IFPC**: Linux gives the x285 family (0x44060000, 0x44070001; KGSL 8.10, 8.1) no IFPC, and KGSL has no entry for
  either chip, so whether the hardware lacks IFPC is not stated; every KGSL A8xx entry has IFPC. Experiment: enable the
  IFPC feature with the A8xx hysteresis on an x285 part and check that the GPU enters and leaves IFPC
  (`POWER_COUNTER_XOCLK_1` rises) with work still completing.
- **A810 record size**: the SQE tables of the four public gen8 images give 1038 KiB (462 + 576 KiB GMEM) for 8.3, the
  size KGSL's 8.17 entry uses; Linux and KGSL's 8.3 entry allocate 4558 KiB. The A810's own image (`gen80300_sqe.fw`) is
  not public; on a device, parse its table first (section 10). Experiment: allocate 1038 KiB, fill the rest of a 4558 KiB buffer with a
  pattern, preempt a GMEM-heavy job and check that the CP writes nothing past 1038 KiB.
- **A845 record size**: no SQE table has an 8.14 entry; Linux allocates 13564 KiB. Experiment as for A810.
- **`SLICEID` with `USESLICEID` = 0**: both drivers put the first enabled slice in `SLICEID` for power-up-list reads,
  and KGSL also when clearing the aperture, but no source says whether the field selects anything without
  `USESLICEID`. Experiment: on a part with slice 0 fused off, read a per-slice register with each setting.
- **USESLICEID** for writes: KGSL uses it for per-slice reads and for read-modify-writes of
  `CP_SLICE_CHICKEN_DBG_PIPE`. Experiment: write a per-slice register on slice 1 only with `USESLICEID` = 1 and read
  each slice's copy back.
- **Hardware-scheduler protocol**: the items in section 18 of [AdrenoA8xx.Hwsched.md](AdrenoA8xx.Hwsched.md). These are the
  priority-0 HFI queue headers, the unreachable soft reset, the recurring-command message that carries no IB list, the
  one-byte PLATFORM_CAPS payload of the public gen80200 GMU image (no dynamic-priority bit), the IB size unit (bytes) in
  `ISSUE_CMD`, and the LPAC and sync-object doorbell bits.
- **Everything else**: no part of this document has run on A8xx hardware.
