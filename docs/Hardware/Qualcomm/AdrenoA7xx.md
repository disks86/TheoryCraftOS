# Qualcomm Adreno A7xx GPUs

The Adreno 7xx generation: A702, A722, A725, A730, A740, A750, X1-45 and X1-85. This document covers what differs from the A6xx
generation. It explains the two command-processor pipes (BV for binning, BR for rendering) and concurrent binning, and gives the
A7xx registers, the bring-up and power sequences, the firmware, submission and preemption. Everything the generations share is
described once in the shared documents and only referenced here:

- [AdrenoA6xx.md](AdrenoA6xx.md): the A6xx base that A7xx extends (UCHE, CCU, GMEM, VSC binning, LRZ, UBWC, ringbuffer basics).
- [AdrenoGmu.md](AdrenoGmu.md): the GMU (Cortex-M3 power controller), its HFI message queues, RPMh voting and the OOB handshake.
- [AdrenoCommandStream.md](AdrenoCommandStream.md): PM4 packet headers (type 4 and type 7), indirect buffers, draw states.
- [Ir3ShaderIsa.md](Ir3ShaderIsa.md): the shader instruction set (the A7xx extensions are listed there).
- [DisplayMdpDpu.md](DisplayMdpDpu.md): the display controller on the same SoCs.
- [AdrenoA8xx.md](AdrenoA8xx.md): the following generation.

Companion files, generated from the freedreno register database:

- [AdrenoA7xx.Registers.md](AdrenoA7xx.Registers.md): every register and field valid on A7xx (GPU, GMU, RSCC, PDC, CX MISC, CX DBGC).
- [AdrenoA7xx.Commands.md](AdrenoA7xx.Commands.md): type-7 opcodes, event numbers and packet payload layouts valid on A7xx.
- [AdrenoA7xx.PerfCounters.md](AdrenoA7xx.PerfCounters.md): performance-counter groups and countables.

A fourth companion is generated from Qualcomm's own kernel driver (KGSL) and from the firmware images:

- [AdrenoA7xx.Vendor.md](AdrenoA7xx.Vendor.md): the vendor driver's per-target table, its clock-gating, GBIF, protect and power-up
  lists, and the block headers of every A7xx GMU image and the header words of every SQE/AQE image.

Statements marked "(unverified)" come from one source only, from naming, or from inference, and were not confirmed by a second
source or by running the hardware. Facts taken from a source other than Mesa and mainline Linux name that source beside them
("KGSL" is Qualcomm's downstream kernel driver, section 2); where it disagrees with mainline, both values are given.

## 1. Scope and identification

### 1.1 Chips

| Name | Chip ID | Linux family | Mesa generation | SoC (device-tree file) | Power controller |
|---|---|---|---|---|---|
| A702 (also "A704" 0x07000400) | 0x07000200 | ADRENO_6XX_GEN1 | A6XX, gen1 "low" (an A6xx design) | QCM2290 / QRB2210 (`agatti`) | GMU wrapper (no GMU core) |
| A710 | 0x07010000 | not supported | A7XX gen1 | SM7435 (`parrot`; Mesa device-table comment) | GMU, host ringbuffer (KGSL gen7_3_0) |
| A720 | 0x43020000 | not supported | A7XX gen1 | SM7550 (`crow`; Mesa device-table comment) | GMU, host ringbuffer (KGSL gen7_14_0) |
| A722 | 0x43020100 | ADRENO_7XX_GEN1 | A7XX gen1 | `eliza` | GMU (`qcom,adreno-gmu-722.0`) |
| A725 ("A730v3") | 0x07030002 | not supported | A7XX gen1 | Snapdragon 7+ Gen 2 (product listings); see section 1.4 | GMU, host ringbuffer (KGSL gen7_4_0, inferred) |
| A730 | 0x07030001 | ADRENO_7XX_GEN1 | A7XX gen1 | SM8450 | GMU |
| X1-45 (A735 family) | 0x43030c00 (also 0x43030b00, 0x43030e01 in Mesa) | ADRENO_7XX_GEN2 | A7XX gen2 | X1P42100 (`purwa`) | GMU (`qcom,adreno-gmu-x145.0`) |
| A740 | 0x43050a01 ("C510v2") | ADRENO_7XX_GEN2 | A7XX gen2 | SM8550 | GMU (`qcom,adreno-gmu-740.1`) |
| X1-85 | 0x43050c01 ("C512v2") | ADRENO_7XX_GEN2 | A7XX gen2 | X1E80100 (`hamoa`) | GMU (`qcom,adreno-gmu-x185.1`) |
| A32 (Mesa "FDA32") | 0x43050a00 | not supported | A7XX gen2 | unknown (Mesa calls it "G3x Gen 2", a gaming-handheld part) | unknown (no KGSL target) |
| A740v3 (Quest 3) | 0x43050b00 | not supported | A7XX gen2 | XR2 Gen 2 (Mesa: "Quest 3") | GMU, GMU hardware scheduling (KGSL gen7_6_0) |
| A750 | 0x43051401 ("C520v2") | ADRENO_7XX_GEN3 | A7XX gen3 | SM8650 | GMU (`qcom,adreno-gmu-750.1`) |
| A735 | 0x43030b00, 0x43030e01 | not supported | A7XX gen2 | unknown | GMU, GMU hardware scheduling (KGSL gen7_11_0, inferred) |
| A753 | 0x43051701 | not supported | A7XX gen3 | unknown | unknown (no KGSL target) |

"Not supported" means the Linux driver has no catalog entry; Mesa knows the chip from vendor-driver traces. A driver should
support exactly the chips with a full catalog row in section 18 and refuse the others until their power and firmware
parameters are known.

A702 is named like an A7xx part but is an A6xx design: one CP pipe, no BV/BR split, no GMU, A6xx packet set. Mesa compiles it as
A6XX and Linux puts it in the A6xx family. Its specifics are kept here because the task covers it; everything else about it is in
[AdrenoA6xx.md](AdrenoA6xx.md).

### 1.2 Chip ID encoding

The chip ID is a 32-bit value `core << 24 | major << 16 | minor << 8 | patch`. Older parts use the decimal model in the fields
(A730 = 0x07030001: core 7, major 3, minor 0, patch 1). Newer parts put a product code in the core byte, 0x43, and the remaining
bytes do not spell the marketing name (A740 = 0x43050a01).

The GPU's own registers do not hold the chip ID. A driver gets it from the device tree:

1. The GPU node's `compatible` has the form `qcom,adreno-XXXXXXXX` (eight hex digits: the chip ID) or the older
   `qcom,adreno-XYZ.W`. For the older form, core = XYZ / 100, major = (XYZ / 10) % 10, minor = XYZ % 10, patch = W
   (`qcom,adreno-730.1` = 0x07030001).
2. If neither form is present, the `qcom,chipid` property holds the value.

A speed bin further selects the frequency table. It is read from the nvmem cell named `speed_bin` (a fuse) and mapped through
the per-chip table in section 18. Mesa identifies a chip by a 64-bit value: the chip ID in bits 31:0 and the speed bin (fuse
value) in bits 47:32, where 0xffff in bits 47:32 is a wildcard that matches any bin. Mesa also accepts table entries whose
patch byte is 0xff as matching any patch level.

### 1.3 Compatibles

The vendor driver (KGSL) uses its own compatibles, `qcom,adreno-gpu-gen7-<major>-<minor>`, and reads the chip ID from
`qcom,chipid`; see section 1.4.

- GPU node: `qcom,adreno-<chipid>` plus `qcom,adreno`.
- GMU node: `qcom,adreno-gmu-<model>` plus `qcom,adreno-gmu`; A702 uses `qcom,adreno-gmu-wrapper`.
- SMMU: `qcom,<soc>-smmu-500`, `qcom,adreno-smmu`, `qcom,smmu-500`, `arm,mmu-500`.

### 1.4 Vendor target names (KGSL)

KGSL names each A7xx target `gen7_<major>_<minor>`; the per-target parameters are in
[AdrenoA7xx.Vendor.md](AdrenoA7xx.Vendor.md). The GMU chip ID that mainline writes to `GMU_GENERAL_10` (section 8.3) is KGSL's
target revision packed as `7 << 24 | major << 16 | minor << 8` for every target except gen7_0_x, gen7_3_0 and gen7_4_0, which take
it from the chip ID instead. That makes the mapping below exact where mainline has a constant for the chip, and inferred from GMEM
size, firmware names and Mesa's comments otherwise.

| KGSL target | Chip | Chip ID | Evidence |
|---|---|---|---|
| gen7_0_0, gen7_0_1 | A730 | 0x07030001 | Mainline and KGSL share `a730_sqe.fw`, `gmu_gen70000.bin`, 2 MiB |
| gen7_2_0, gen7_2_1 | A740 | 0x43050a01 | Mainline gmu_chipid 0x07020100 = gen7_2_1 |
| gen7_3_0 | A710 | 0x07010000 | Mesa comment ("710=gen7_3_0"), 512 KiB, `a710_sqe.fw` |
| gen7_4_0 | A725 (inferred) | 0x07030002 | A730 firmware and lists, chip-ID-derived GMU ID, GMU firmware 4.0.7; no source names the chip ID |
| gen7_5_0 | X1-85 | 0x43050c01 | Mainline gmu_chipid 0x07050001 (KGSL has no such target: the part ships with Windows) |
| gen7_6_0 | A740v3 | 0x43050b00 | `a740v3_sqe.fw`, Mesa "FD740v3" |
| gen7_9_0, gen7_9_1 | A750 | 0x43051401 | Mainline gmu_chipid 0x07090100 = gen7_9_1 (gen7_9_0 is an earlier revision) |
| gen7_11_0 | A735 (inferred) | 0x43030b00 or 0x43030e01 | 1.5 MiB GMEM and gen2 lists like X1-45; `gen71100_*` firmware |
| gen7_14_0 | A720 | 0x43020000 | Mesa comment ("crow/SM7550 DT gen7_14_0"), 1 MiB, HBB 15 |
| gen7_15_0 | X1-45 | 0x43030c00 | Mainline gmu_chipid 0x070f0000, `gen71500_*` firmware |
| gen7_17_0 | A722 | 0x43020100 | Mainline gmu_chipid 0x07110000, `gen71700_gmu.bin` |

linux-firmware also carries `gen71300_*` and `gen71600_*` images (zap shaders under `qcom/nord/`); neither mainline nor KGSL names
the chips that use them.

KGSL splits A7xx into families that change the bring-up path:

- **No concurrent binning** (gen7_3_0 A710, gen7_14_0 A720, gen7_17_0 A722): no BV pipe is programmed. KGSL skips
  `CP_BV_APRIV_CNTL`, writes `GRAS_NC_MODE_CNTL` without the pipe aperture, and uses the no-CB power-up list. Mainline Linux
  drives A722 with the BV path (BV APRIV, per-pipe GRAS write, BV fence); the two drivers disagree, and mainline is the one that
  has been run on A722.
- **gen7_0_x family** (gen7_0_0, gen7_0_1, gen7_3_0, gen7_4_0): chip-ID-derived GMU ID, the shorter IFPC list (which the
  no-concurrent-binning chips use too).
- **gen7_2_x family** (gen7_2_x, gen7_6_0, gen7_9_x, gen7_11_0, gen7_14_0, gen7_15_0, gen7_17_0): BCL throttle counter, A740-era
  defaults.
- **GMU hardware scheduling** (gen7_2_x, gen7_6_0, gen7_9_x, gen7_11_0): KGSL submits through the GMU instead of a host ring
  (section 10.7); the others use the host ring as mainline does for all chips.

## 2. Sources

All sources are open-source and were read at fixed revisions. Nothing was run on hardware.

- Linux (revision 21eda3ea), `drivers/gpu/drm/msm/adreno/`:
  - `a7xx_catalog.c`: per-chip parameters, clock-gating lists, protect table, power-up register lists.
  - `a6xx_catalog.c`: the A702 entry and its tables.
  - `a6xx_gpu.c`, `a6xx_gpu.h`: bring-up, submission, interrupts, faults, UBWC, LLC, recovery.
  - `a6xx_preempt.c`, `a6xx_preempt.h`: ring preemption.
  - `a6xx_gmu.c`, `a6xx_gmu.h`, `a6xx_hfi.c`, `a6xx_hfi.h`: GMU boot, RPMh, OOB, HFI, bandwidth and ACD tables.
  - `a6xx_gpu_state.c`, `adreno_gen7_*_snapshot.h`: crash dumper, debug bus, register-cluster lists for state dumps.
  - `adreno_gpu.c`, `adreno_gpu.h`, `adreno_device.c`: chip-ID parsing, firmware loading, user parameters.
  - `drivers/soc/qcom/ubwc_config.c` and `include/linux/soc/qcom/ubwc.h`: per-SoC UBWC parameters.
  - `include/uapi/drm/msm_drm.h`: the user interface of the reference driver.
  - `arch/arm64/boot/dts/qcom/sm8550.dtsi` (and `sm8450`, `sm8650`, `hamoa`, `purwa`, `eliza`, `agatti`): resources.
- Mesa (revision 3a97c266):
  - `src/freedreno/registers/adreno/a6xx.xml`, `a6xx_gmu.xml`, `adreno_pm4.xml`, `a7xx_enums.xml`, `a7xx_perfcntrs.xml`,
    `a7xx_perfcntrs.json`, `adreno_common.xml`, `adreno_control_regs.xml`, `adreno_pipe_regs.xml`: the register database.
  - `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.py`, `fd6_gmem_cache.h`: per-chip properties, magic
    register values, GMEM carve-outs.
  - `src/freedreno/vulkan/tu_cmd_buffer.cc`, `tu_cs.h`, `tu_common.h`, `tu_knl_drm_msm.cc`: the user-mode command stream for
    A7xx, concurrent binning, the kernel interface as a client sees it.

- Qualcomm KGSL (downstream kernel driver, `git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel`), branch
  `gfx-kernel.lnx.16.0.r15-rel`, commit 7f4e7b2763c099d927ae41f8209fa054a7f6891c (2026-08), shallow-cloned into
  `reference/qcom-graphics-kernel-lnx16`; also the older 2022 tree `reference/qcom-graphics-kernel` (branch
  `gfx-kernel.lnx.1.0.r3-rel`, commit 25f92a7d) for comparison:
  - `adreno-gpulist.h`: targets, lists, protect tables (generated into the Vendor companion).
  - `adreno_gen7.c`, `adreno_gen7.h`, `gen7_reg.h`: hardware init, CP_ME_INIT ordinals, power-up lists, fenced writes, software
    fuses, interrupts, preemption record layout.
  - `adreno_gen7_ringbuffer.c`, `adreno_gen7_preempt.c`, `adreno_a6xx.c`, `adreno_a5xx*.c`: submission, page-table switch,
    CP_CONTEXT_SWITCH_YIELD and CP_ME_INIT field meanings.
  - `adreno_gen7_gmu.c`, `kgsl_gmu_core.c`, `kgsl_gmu_core.h`: GMU boot, firmware block types, GMU address map, fence states.
  - `adreno_gen7_hwsched.c`, `adreno_hfi.h`: GMU hardware scheduling, LPAC, AQE.
  - `adreno_gen7_perfcounter.c`: GBIF and GMU power-counter programming.
  - `adreno_rpmh.c`, `adreno_rpmh.h`, `adreno_gen7_rpmh.c`: BCM vote construction.
  - `kgsl_util.c`, `kgsl_util.h`: the power-up list lock.
  - `adreno.c`: firmware loading, SQE version word, context-record table.
- linux-firmware, commit 69bc1ab24120d05e10f9a223f7ef49a517d0cbf1: `WHENCE` and the headers of the `qcom/` A7xx images (inspected with a
  parsing script, never executed).
- Linux `drivers/soc/qcom/ubwc_config.c` (re-read: it has an `eliza` entry) and `arch/arm64/boot/dts/qcom/eliza*.dts*`.

The generated companions were produced by scripts that read only the database (the Vendor companion: only the KGSL tables and the
firmware headers); the generator keeps every register, field,
enumeration value and packet whose variant attribute includes A7XX.

## 3. Hardware overview

### 3.1 What is new relative to A6xx

| Area | A6xx | A7xx |
|---|---|---|
| CP pipes | One SQE-driven pipe (plus LPAC on some A6xx parts) | Two graphics pipes, BV (binning/visibility) and BR (render), plus LPAC (low-priority async compute). One SQE firmware image drives them all. |
| Binning | Binning pass, then render passes, strictly in order | Concurrent binning: BV runs the binning pass of render pass N+1 while BR renders render pass N |
| Banked registers | Single copy | Many non-context registers and all context registers exist once per pipe; MMIO reaches one copy at a time through `CP_APERTURE_CNTL_HOST` |
| Packets | `CP_EVENT_WRITE`, `CP_WAIT_REG_MEM` etc. | New: `CP_THREAD_CONTROL`, `CP_EVENT_WRITE7` (same opcode 0x46 with a new layout), on-chip timestamps (`CP_WAIT_TIMESTAMP`, `CP_MODIFY_TIMESTAMP`, `CP_MEM_TO_OC_MEM`), BV/BR counters (`CP_BV_BR_COUNT_OPS`), `CP_RESET_CONTEXT_STATE`, resource lists, `CP_SCOPE_CNTL`, `CP_SET_AMBLE` with a BV bin preamble |
| Event numbers | 0x31 = CACHE_INVALIDATE | 0x30 CACHE_RESET, 0x31 CACHE_CLEAN, 0x32 CACHE_FLUSH7, 0x33 CACHE_INVALIDATE7; LRZ cache events renumbered (see the Commands companion) |
| CCU control | `RB_CCU_CNTL` holds everything and needs a WFI | Split: `RB_CCU_CNTL` (static, needs WFI) and `RB_CCU_CACHE_CNTL` (per render pass, needs only CCU flush/invalidate events) |
| Privileged accesses | `CP_APRIV_CNTL` | `CP_APRIV_CNTL` (BR), `CP_BV_APRIV_CNTL`, `CP_LPAC_APRIV_CNTL` |
| Clock gating | Full per-block list | A730/A740 families: short list plus GMU-owned CGC mode; A750: hardware state machine (`RBBM_CGC_P2S_*`), no list |
| Power controller | GMU with legacy OOB bits (A630) or new bits | GMU only with the new OOB bits; PDC sequencer lives in the AOP; extra RSCC TCS banks; TCM retention in CX MISC |
| IFPC | Optional | Default on X1-85 and A750 (inter-frame power collapse) with a power-up register list kept in memory |
| Preemption | Ring-level preemption | Same mechanism with an extra SMMU info record and a BV read-pointer address in the record |
| Software fuses | none | A750: `CX_MISC_SW_FUSE_VALUE` reports FASTBLEND, LPAC, RAYTRACING; a violation raises an interrupt |
| Shader core | ir3 for A6xx | ir3 with A7xx additions: scalar ALU, early preamble, ray intersection (gen2+), see [Ir3ShaderIsa.md](Ir3ShaderIsa.md) |

### 3.2 Blocks

The block list is the A6xx one (CP, RBBM, VSC, PC, VFD, VPC, GRAS, RB, CCU, LRZ, SP/HLSQ, TPL1, UCHE, GBIF) with these changes:

- CP: one SQE micro-engine fetches the ring and indirect buffers and feeds three pipe front ends, BR, BV and LPAC. A packet runs on
  the pipes selected by the most recent `CP_THREAD_CONTROL` (BR, BV or both); packets that touch only one pipe's state are
  ignored by the other. The CP also owns an on-chip memory used for timestamps that both pipes see (section 11.3).
- Geometry front end (PC, VFD, VPC, TSE, RAS, LRZ, GRAS) exists twice: once for BR and once for BV. The BV copy only runs
  binning passes. Performance counters for the BV copies are separate groups (BV_PC, BV_VFD, ...).
- The shader processors (SP, TP, HLSQ) are shared, but are scheduled from both pipes.
- LPAC is a third, compute-only pipe with its own ring-level state, its own APRIV, protect, chicken and interrupt bits, and its own
  UCHE client IDs. Mainline Linux does not use it. KGSL enables it only on targets that use GMU hardware scheduling and have the
  LPAC feature (A740, A740v3, A750; on A750 only if the software fuse allows it), and there LPAC work goes to the GMU, not to a
  host ring (section 10.7).
- AQE (A750 only, KGSL): two coprocessor engines loaded from a separate firmware image, AQE0 attached to BV and AQE1 to LPAC
  (section 8.5).
- GMU: as in [AdrenoGmu.md](AdrenoGmu.md). A7xx adds always-on counter registers in the CX domain, general-purpose registers
  GMU_GENERAL_8 to 10 used at boot, and a TCM-retention control in CX MISC.

### 3.3 Per-chip configuration

| Chip | GMEM | CCUs (= SP cores) | VSC pipes | Tile alignment (w x h) | Max tile | Highest bank bit (default) | CS shared memory | Wave granularity | Fibers per SP |
|---|---|---|---|---|---|---|---|---|---|
| A702 | 128 KiB | 1 | 16 | 32 x 16 | 1024 x 1024 | from SoC | 16 KiB | 1 | 2048 |
| A710 | 512 KiB | 1 | 32 | 64 x 32 | 1024 x 1024 | 15 | 32 KiB | 2 | 4096 |
| A720 | 1 MiB | 2 | 32 | 64 x 32 | 1024 x 1024 | 15 | 32 KiB | 2 | 4096 |
| A722 | 1 MiB | 2 | 32 | 64 x 16 | 1024 x 1024 | from SoC | 32 KiB | 2 | 4096 |
| A725 | 2 MiB | 4 | 32 | 64 x 32 | 1024 x 1024 | 16 | 32 KiB | 2 | 4096 |
| A730 | 2 MiB | 4 | 32 | 64 x 32 | 1024 x 1024 | 16 | 32 KiB | 2 | 4096 |
| X1-45 / A735 | 1.5 MiB | 3 | 32 | 96 x 32 | 2016 x 2032 | from SoC | 32 KiB | 2 | 4096 |
| A740, X1-85 | 3 MiB | 6 | 32 | 96 x 32 | 2016 x 2032 | 16 | 32 KiB | 2 | 4096 |
| A32, A740v3 | 3 MiB | 6 | 32 | 96 x 32 | 2016 x 2032 | from SoC | 32 KiB | 2 | 4096 |
| A750, A753 | 3 MiB | 6 | 32 | 96 x 32 | 2016 x 2032 | 16 | 32 KiB | 2 | 4096 |

GMEM sizes for the chips Linux supports come from the kernel catalog and agree with Mesa. "From SoC" means the value comes from the
SoC's UBWC configuration (section 9.4). Fibers per SP is the number of hardware threads per shader processor
(128 x 2 x 16 = 4096 on A7xx).

Generation-wide properties (from the Mesa device table, which encodes what the vendor driver programs):

- All A7xx (gen1 to gen3): sysmem CCU cache per CCU 256 KiB depth and 64 KiB color; in GMEM mode the color and depth CCU caches
  are an eighth of that; 96 vec4 registers per fiber; 127-entry instruction cache; 8 descriptor sets; LPAC present; LRZ fast
  clear, LRZ direction tracking and LRZ feedback; scalar ALU; early preamble; ASTC HDR; 4 transform-feedback streams; line width
  1.0 to 127.5; texel buffer and storage buffer range 2^27 elements/bytes; quirks QCTDD10204462, 11147232 and 11183148.
- Gen1 (A722, A725, A730): UAV UBWC; TP UBWC flag hint; quirks QCTDD07824087, 08049535, 08407086, 08517960 (and 09112208 on A725).
- Gen2 (A740, X1-85, X1-45): adds 64-bit atomics, primitive shading rate, ray intersection, hardware bin scaling, image
  processing, subpass fence; quirks QCTDD08049535, 08901551, 08517960, 11168486.
- Gen3 (A750): adds a vertex-attribute buffer carved from GMEM (sysmem size 0x20000, GMEM size 0xc000 per CCU), software fuses,
  persistent counters, absolute bin masks, new CP control registers, 64 draw states; quirks QCTDD10497382, 12766770, 13523866,
  10789828 (QCTDD08901551 explicitly off); independent instruction-cache misses. Gen3 is a separate property set, not gen2 plus
  additions: it repeats the gen2 features it keeps, and the gen2 quirks 08049535, 08517960 and 11168486 are not set for A750.

Mesa's quirk numbers are vendor bug identifiers; what each changes in the compiler or command stream is in
[Ir3ShaderIsa.md](Ir3ShaderIsa.md) and in the Mesa sources; they do not affect the kernel driver.

## 4. Bus resources

### 4.1 Memory-mapped windows

The GPU and its GMU are platform devices described in the device tree; there is no PCI function. Example (SM8550, A740):

| Window (reg-names) | Owner node | Base | Size | Contents |
|---|---|---|---|---|
| `kgsl_3d0_reg_memory` | GPU | 0x03d00000 | 0x40000 | GPU registers, dword offsets 0x00000 to 0x0ffff of the Registers companion |
| `cx_mem` | GPU | 0x03d9e000 | 0x1000 | CX MISC (TCM retention, software fuses) |
| `cx_dbgc` | GPU | 0x03d61000 | 0x800 | CX debug bus controller |
| `gmu` | GMU | 0x03d6a000 | 0x35000 | GMU registers; their database offsets count from the GPU base (dword 0x1a800 = byte 0x6a000) |
| `rscc` | GMU | 0x03d50000 | 0x10000 | GPU RSC controller |
| `gmu_pdc` | GMU | 0x0b280000 | 0x10000 | GPU PDC (in the AOP's address range) |

The bases differ per SoC; take them from the device tree. A GMU register with database offset O (dwords) is at byte
`O*4 - (gmu_base - gpu_base)` inside the `gmu` mapping. On A740 and similar parts, the GMU and RSCC windows lie inside the
range the GPU window would cover if it were larger, which is why the database counts GMU offsets from the GPU base.

A702 has no `gmu`, `rscc` or `gmu_pdc` windows; its GMU-wrapper node only provides power domains and clocks (see
[AdrenoA6xx.md](AdrenoA6xx.md)).

### 4.2 Interrupts

| Name | Owner | Use |
|---|---|---|
| (unnamed, single) | GPU | RBBM interrupt: all GPU interrupts, see section 14 (SPI 300 on SM8550) |
| `hfi` | GMU | GMU-to-host message interrupt (SPI 304 on SM8550) |
| `gmu` | GMU | GMU always-on interrupt: watchdog, AHB fence error, host AHB bus error (SPI 305 on SM8550) |

### 4.3 Clocks, power domains, interconnect, IOMMU

- GMU clocks (SM8550 names): `ahb`, `gmu`, `cxo`, `axi`, `memnoc`, `hub`, `demet`. On resume the driver sets `gmu` to 200 MHz and
  `hub` to 200 MHz on the A740 family, 150 MHz otherwise. The core (GX) clock is not set by the host on A7xx: the GMU changes it
  through the frequency table sent over HFI (section 15).
- Power domains on the GMU node: `cx` (GPU_CC_CX_GDSC) and `gx` (GPU_CC_GX_GDSC). The GMU firmware turns GX on and off; the host
  only forces GX off during recovery.
- Interconnect `gfx-mem` (GPU to DDR). On A7xx the bandwidth vote goes through the GMU (BCM votes in the HFI bandwidth table),
  not through the interconnect framework.
- IOMMU: the GPU uses an Arm MMU-500 instance dedicated to the GPU (`adreno_smmu`), two stream entries for the GPU (context
  banks for the kernel and per-process page tables) and a separate stream for the GMU. The SMMU supports split page tables:
  TTBR1 holds the kernel (global) mappings, TTBR0 the current process; the CP switches TTBR0 itself (section 10.4).
- Operating points: `opp-hz`, `opp-level` (RPMh voltage corner), `opp-peak-kBps` (DDR bandwidth for that level) and
  `qcom,opp-acd-level` (adaptive clock distribution setting, sent to the GMU).
- Zap shader: a child node `zap-shader` with `memory-region` (and on some boards `firmware-name`) names the carve-out for the
  secure firmware.
- QMP mailbox to the AOSS (`qcom,qmp`): used to tell the AOSS whether ACD is enabled.

## 5. Register reference

The full list is in [AdrenoA7xx.Registers.md](AdrenoA7xx.Registers.md). Offsets in this document are dword offsets as in the
database; multiply by 4 for the byte offset. 64-bit registers are a low/high dword pair.

### 5.1 Pipe-banked access

A7xx has three copies of many CP-front-end registers and of every context register: one each for BR, BV and LPAC. An MMIO access
from the host reaches the copy selected by `CP_APERTURE_CNTL_HOST` (0x00a00):

| Field | Bits | Meaning |
|---|---|---|
| CONTEXT | 5:4 | Context bank for context registers (used by the crash dumper and debug reads) |
| CLUSTER | 10:8 | Cluster for cluster-banked state, enum a7xx_cluster: 0 NONE, 1 FE, 2 SP_VS, 3 PC_VS, 4 GRAS, 5 SP_PS, 6 VPC_PS, 7 PS |
| PIPE | 13:12 | enum adreno_pipe: 0 PIPE_NONE, 1 PIPE_BR, 2 PIPE_BV, 3 PIPE_LPAC |

Rules:

1. To write a banked register for both graphics pipes, write `CP_APERTURE_CNTL_HOST = PIPE(BR)`, write the register, write
   `PIPE(BV)`, write the register again, then restore `PIPE(PIPE_NONE)` (value 0).
2. Leave the aperture at PIPE_NONE whenever no banked access is in progress; unbanked registers are reached at PIPE_NONE.
3. The crash dumper has its own aperture register, `CP_APERTURE_CNTL_CD` (0x00a03), with the same layout, written from inside a
   crash-dump script.
4. From the command stream, a register write goes to the pipes selected by `CP_THREAD_CONTROL`.

Registers known to be banked (the kernel writes them per pipe): `GRAS_NC_MODE_CNTL` (0x08602) and every performance-counter select
register of a group that has a pipe in the PerfCounters companion. Which other registers are banked is not listed in the
database; the snapshot cluster lists in Linux (`adreno_gen7_*_snapshot.h`) are the best available map of which register ranges
exist per pipe and per cluster. KGSL's snapshot lists (`adreno_gen7_*_snapshot.h`, one per target) give the same kind of map. No
source marks individual registers as banked; the open gap in section 19 says how to establish the list on hardware.

### 5.2 CP registers added or changed on A7xx

| Register | Offset | Fields and use |
|---|---|---|
| CP_RB_BASE | 0x00800 (64-bit) | Ring base address |
| CP_RB_CNTL | 0x00802 | BUFSZ[5:0] = log2(size/8), BLKSZ[13:8] = log2(block/8), NO_UPDATE[27], RPTR_WR_EN[31] (fields as in adreno_common) |
| CP_RB_RPTR_ADDR | 0x00804 (64-bit) | Where the CP writes the BR read pointer |
| CP_RB_WPTR | 0x00807 | Write pointer in dwords; written through the GMU fence (section 6.2) |
| CP_SQE_CNTL | 0x00808 | 1 = start the SQE; 3 = halt (used in recovery) |
| CP_HW_FAULT | 0x00821 | Hardware-fault status, read on CP_HW_ERROR |
| CP_INTERRUPT_STATUS | 0x00823 | OPCODE_ERROR[0], UCODE_ERROR[1], HW_FAULT_ERROR[2], REGISTER_PROTECTION_ERROR[4], AHB_ERROR[5], VSD_PARITY_ERROR[6], ILLEGAL_INSTR_ERROR[7] (and LPAC/BV variants in higher bits, see companion) |
| CP_PROTECT_STATUS | 0x00824 | ADDR[17:0], READ[20], CP_HALTED[21], ACCESS_VIOLATION[22] |
| CP_SQE_INSTR_BASE | 0x00830 (64-bit) | GPU address of the SQE firmware |
| CP_CHICKEN_DBG | 0x00841 | A702 sets bit 24 |
| CP_DBG_ECO_CNTL | 0x00843 | Saved in the IFPC list (A750, X1-85) |
| CP_APRIV_CNTL | 0x00844 | BR privileged-access enables: ICACHE[0], RBFETCH[1], RBPRIVLEVEL[2], RBRPWB[3], SCRATCHWT[4], CDREAD[5], CDWRITE[6] |
| CP_PROTECT_CNTL | 0x0084f | ACCESS_PROT_EN[0], ACCESS_FAULT_ON_VIOL_EN[1], LAST_SPAN_INF_RANGE[3] |
| CP_PROTECT(n) | 0x00850 + n, n = 0..47 | BASE_ADDR[17:0], MASK_LEN[30:18], READ[31] (1 = reads also blocked). The database lists 32 entries; A7xx uses 48 |
| CP_SCRATCH(n) | 0x00883 + n, n = 0..7 | Scratch registers; the kernel puts the submit sequence number in CP_SCRATCH(2) |
| CP_CONTEXT_SWITCH_CNTL | 0x008a0 | STOP[0], LEVEL[7:6], USES_GMEM[8], SKIP_SAVE_RESTORE[9] |
| CP_CONTEXT_SWITCH_SMMU_INFO | 0x008a1 (64-bit) | Address of the SMMU info record for the next context |
| CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR | 0x008a3 (64-bit) | Address of the preemption record to restore |
| CP_PERFCTR_CP_SEL(n) | 0x008d0 + n, n = 0..13 | BR CP counter selects |
| CP_BV_PERFCTR_CP_SEL(n) | 0x008e0 + n, n = 0..6 | BV CP counter selects |
| CP_CRASH_DUMP_SCRIPT_BASE / CNTL / STATUS | 0x00900 / 0x00902 / 0x00903 | Crash dumper (section 6.4) |
| CP_SQE_STAT_ADDR / DATA | 0x00908 / 0x00909 | Index/data pair for SQE status; index 1 gives the opcode that faulted |
| CP_IB1_BASE / REM_SIZE, CP_IB2_BASE / REM_SIZE | 0x00928 / 0x0092a, 0x0092b / 0x0092d | Current IB positions (hang detection) |
| CP_ROQ_AVAIL_RB | 0x00948 | REM[31:16]: remaining dwords in the ring prefetch queue |
| CP_ALWAYS_ON_COUNTER, CP_ALWAYS_ON_CONTEXT | 0x00980, 0x00982 (64-bit) | 19.2 MHz counters; the context one only runs while this context is active |
| CP_AHB_CNTL | 0x0098d | Set to 1 at init |
| CP_APERTURE_CNTL_HOST, CP_APERTURE_CNTL_CD | 0x00a00, 0x00a03 | Section 5.1 |
| CP_BV_RB_RPTR_ADDR | 0x00a98 (64-bit) | Where the CP writes the BV read pointer |
| CP_BV_APRIV_CNTL | 0x00ad0 | As CP_APRIV_CNTL, for BV |
| CP_LPAC_APRIV_CNTL | 0x00b31 | As CP_APRIV_CNTL, for LPAC |

### 5.3 RBBM, UCHE, GBIF registers used by the kernel

| Register | Offset | Use on A7xx |
|---|---|---|
| RBBM_GBIF_CLIENT_QOS_CNTL | 0x00011 | 0x02120212 (A702: 0x3) |
| RBBM_GBIF_HALT / HALT_ACK | 0x00016 / 0x00017 | GX-side bus halt, bit 0 |
| RBBM_INTERFACE_HANG_INT_CNTL | 0x0001f | Hang-detect enable[30] and timeout[23:0] |
| RBBM_INT_CLEAR_CMD | 0x00037 | Write the status bits to clear them |
| RBBM_INT_0_MASK | 0x00038 | Interrupt enables, same bit layout as RBBM_INT_0_STATUS |
| RBBM_SW_RESET_CMD | 0x00043 | 1 = assert soft reset of GX, 0 = release |
| RBBM_CLOCK_CNTL_GLOBAL | 0x000ad | A750: 1 while loading the CGC state, then 0 |
| RBBM_CLOCK_CNTL | 0x000ae | Master clock-gating control: 0x8aa8aa82 enables gating on A7xx (A702: 0xaaaaaa82); 0 disables |
| RBBM_CGC_GLOBAL_LOAD_CMD | 0x0011e | A750: 1 = enable gating, 0 = disable |
| RBBM_CGC_P2S_TRIG_CMD | 0x0011f | A750: 1 = transfer the parallel CGC configuration to the serial chain |
| RBBM_CGC_P2S_STATUS | 0x00122 | TXDONE[0] |
| RBBM_INT_0_STATUS | 0x00201 | Interrupt status (section 14) |
| RBBM_STATUS | 0x00210 | Block busy bits; bit 23 GPU_BUSY_IGN_AHB, bit 0 CP_AHB_BUSY_CX_MASTER (full list in the companion) |
| RBBM_STATUS3 | 0x00213 | SMMU_STALLED_ON_FAULT[24] |
| RBBM_SW_FUSE_INT_STATUS / MASK | 0x002c0 / 0x002c1 | Software-fuse violation (A750) |
| RBBM_PERFCTR_CP(n) | 0x00300 + 2n (64-bit) | CP counters; counter 0 is the kernel's cycle counter |
| RBBM_PERFCTR_CNTL | 0x00500 | 1 = counters run |
| RBBM_PERFCTR_GPU_BUSY_MASKED | 0x0050b | 0xffffffff |
| RBBM_PERFCTR_SRAM_INIT_CMD / STATUS | 0x0050e / 0x0050f | Clear the counter SRAM; status bit 0 = done |
| RBBM_NC_MODE_CNTL | 0x00534 | UBWC macrotile mode (1 = 8-channel) |
| UCHE_MODE_CNTL | 0x00e01 | UBWC: MIN_ACC[23], HBB_LO[22:21] |
| UCHE_WRITE_THRU_BASE | 0x00e07 (64-bit) | Same value as the trap base |
| UCHE_TRAP_BASE | 0x00e09 (64-bit) | 0x1fffffffff000 |
| UCHE_GMEM_RANGE_MIN / MAX | 0x00e0b / 0x00e0d (64-bit) | GPU address range that aliases GMEM |
| UCHE_CACHE_WAYS | 0x00e17 | BIT(23) from the kernel; user space also writes it (section 7.3) |
| UCHE_CLIENT_PF | 0x00e19 | Bit 7 enable plus client select in bits 6:0; read on faults |
| UCHE_GBIF_GX_CONFIG | 0x00e3a | 0x010240e0 |
| UCHE_CMDQ_CONFIG | 0x00e3c | (6 << 16) \| (6 << 12) \| (9 << 8) \| BIT(3) \| BIT(2) \| 2 = 0x0006690e |
| GBIF_CX_CONFIG | 0x03c00 | A722: bits 31:29 = 2 |
| GBIF_SCACHE_CNTL0 / CNTL1 | 0x03c01 / 0x03c02 | System-cache (LLC) slice IDs (section 9.5) |
| GBIF_QSB_SIDE0..3 | 0x03c03..0x03c06 | 0x00071620 each (written before the GMU starts) |
| GBIF_HALT / HALT_ACK | 0x03c45 / 0x03c46 | CX-side bus halt: bit 0 GX clients, bit 1 all clients |
| RBBM_SECVID_TRUST_CNTL | 0x0f400 | 0 when there is no zap shader |
| RBBM_SECVID_TSB_TRUSTED_BASE / SIZE / CNTL | 0x0f800 (64-bit) / 0x0f802 / 0x0f803 | Trusted (secure) buffer range, cleared at init |

### 5.4 GMU registers specific to A7xx

| Register | Offset | Use |
|---|---|---|
| GMU_CX_AO_COUNTER_L / H | 0x1f880 / 0x1f881 | Always-on counter in the CX domain; A750 family reads time here |
| GMU_ALWAYS_ON_COUNTER_L / H | 0x1f888 / 0x1f889 | Always-on counter; other A7xx read time here |
| GMU_GMU_PWR_COL_KEEPALIVE | 0x1f8c3 | 1 = keep GX powered (held across interrupt handling) |
| GMU_PWR_COL_PREEMPT_KEEPALIVE | 0x1f8c4 | 1 = keep GX powered during a preemption |
| GMU_SPTPRAC_PWR_CLK_STATUS (A7XX layout) | 0x1f8d0 | GX_HM_GDSC_POWER_OFF[0], GX_HM_CLK_OFF[1]; GX is on when both are 0 |
| GMU_GENERAL_8 | 0x1f9cd | Log buffer: address bits 31:12 \| (size / 4 KiB - 1) |
| GMU_GENERAL_9 | 0x1f9ce | Written 0 before releasing the GMU core |
| GMU_GENERAL_10 | 0x1f9cf | GMU chip ID (section 8.3) |
| GPU_GMU_AO_GMU_CGC_MODE_CNTL / DELAY_CNTL / HYST_CNTL | 0x23b09 / 0x23b0a / 0x23b0b | GMU-driven clock gating (section 15.3) |
| GPU_GMU_AO_GPU_CX_BUSY_STATUS | 0x23b0c | GPUBUSYIGNAHB[23] |
| GPU_GMU_AO_GPU_CX_BUSY_MASK | 0x23b0e | 0xff000000 |
| GMU_AO_AHB_FENCE_CTRL | 0x23b10 | 0 = ALLOW mode (accesses pass). The GMU moves it out of ALLOW (KGSL calls the other state "drop mode") around power collapse and back to ALLOW when it aborts or finishes one; the host only ever writes 0. The encodings of the non-ALLOW states are not documented (section 19) |
| GMU_AHB_FENCE_RANGE_0 | 0x23b11 | Fenced register range: enable[31], count[30:18], first register[17:0] |
| GMU_AHB_FENCE_STATUS / STATUS_CLR | 0x23b13 / 0x23b14 | Bit set = a fenced write was dropped |

RSCC (own window): RSCC_SEQ_MEM_0_DRV0 is at 0x0180 on A730 only, and at 0x0154 (the "_A740" register) on the A740 family
(7XX_GEN2 and 7XX_GEN3: A740, X1-85, X1-45, A750) and A722. RSCC TCS status registers: TCS0..3 at 0x0346, 0x03ee, 0x0496,
0x053e, and on the A740 family and A722 each
of those plus 4; TCS4..9 at 0x05e6, 0x068e, 0x0736, 0x07de, 0x0886, 0x092e.

CX MISC (window `cx_mem`): CX_MISC_TCM_RET_CNTL (0x0039), 1 = retain the GMU TCMs across collapse; CX_MISC_SW_FUSE_VALUE
(0x0400), FASTBLEND[0], LPAC[1], RAYTRACING[2].

## 6. Access patterns

### 6.1 Ordinary MMIO

32-bit reads and writes, little-endian. A 64-bit register is written low dword then high dword. Registers in the GX power domain
read as 0 and drop writes while GX is collapsed, so the host must hold GX on (GMU OOB "GPU_SET", section 15.2) around any
sequence of GX register accesses outside the fenced set.

### 6.2 Fenced writes (IFPC-safe)

With inter-frame power collapse the GMU may collapse GX at any time. Writes that must reach the GPU even then go through the GMU
AHB fence, which holds them until GX is back:

1. Write the register, then issue a full memory barrier (not a posted write: the domain may be collapsed).
2. Poll `GMU_AHB_FENCE_STATUS` (0x23b13) continuously for up to 1 ms. Each time the status bit of this write class reads 1 (the
   write was dropped), wait 10 µs, write the register again and issue a full barrier. Done when the bit reads 0.
3. If 1 ms passes, write the register once more with a barrier and poll the same way for another 1 ms.
4. If that also times out, fail with a timeout error.

A 64-bit register is two such fenced writes, low dword first. Without a GMU (A702) a plain write is enough. KGSL uses one loop
instead of two: up to 200 retries 10 µs apart (2 ms), logging when more than 100 were needed.

Status bits (KGSL names): WRITEDROPPED0 (bit 0) reports a dropped write to the ring write pointer `CP_RB_WPTR` (0x00807), which
lies outside the programmed range, so it is fenced without being in the range (KGSL `gen7_fenced_write` callers); WRITEDROPPED1 (bit 1) reports a dropped write inside the
programmed range. The host clears bits 2:0 with `GMU_AHB_FENCE_STATUS_CLR = 7`. The range is configured at GMU start:
`GMU_AHB_FENCE_RANGE_0 = BIT(31) | (0x32 << 18) | 0x8a0`, covering 0x32 registers from 0x008a0 (CP_CONTEXT_SWITCH_CNTL and the
context-switch address registers that follow it). A6xx used a count of 0x28 from the same base. `GMU_AHB_FENCE_RANGE_1` (0x23b12)
exists and no driver programs it. Mainline and KGSL make fenced writes only to `CP_RB_WPTR` and to registers in that range.

A fenced write also wakes GX from IFPC ("wake on fence", KGSL). It does not guarantee the GMU has finished the wake-up: before
triggering a preemption, KGSL polls `GPU_GMU_CX_GMU_RPMH_POWER_STATE` (0x1f8ec) bits 3:0 for 0 (ACTIVE), every 100 µs for up to 100 ms,
after the first fenced write.

### 6.3 Interrupt-context access

At the start of the GPU interrupt handler, write `GMU_GMU_PWR_COL_KEEPALIVE = 1`, then poll `GMU_AO_AHB_FENCE_CTRL` until it reads 0
(1 µs interval, 100 µs timeout); only then are GX registers accessible. Write the keep-alive back to 0 at the end of the handler.

### 6.4 Crash dumper

The CP can read and write registers on behalf of the host into memory, including registers behind apertures. A script is a list
of 16-byte entries in GPU memory (two 64-bit words each):

| Entry | Word 0 | Word 1 |
|---|---|---|
| Write register | value | `reg << 44 \| 1 << 21 \| 1` |
| Read registers to memory | destination GPU address | `reg << 44 \| dword_count` |
| End | 0 | 0 |

Run it: write `CP_CRASH_DUMP_SCRIPT_BASE` (64-bit) with the script address, write `CP_CRASH_DUMP_CNTL = 1`, poll
`CP_CRASH_DUMP_STATUS` bit 1 (100 µs interval, 10 ms timeout), then write `CP_CRASH_DUMP_CNTL = 0`. GX must be on. Linux uses a
1 MiB buffer: the first 8 KiB for the script, the rest for data. To read pipe- or cluster-banked state the script first writes
`CP_APERTURE_CNTL_CD` with PIPE, CLUSTER and CONTEXT. Shader-processor internal memories are read through `SP_READ_SEL`
(0x0ae6d: SPTP[3:0], USPTP[7:4], STATETYPE[15:8], PIPE[17:16], LOCATION[20:18], SLICE[25:21], CONTEXT[30:26]) and the window
`SP_AHB_READ_APERTURE` (0x0c000), with `SP_DBG_CNTL` (0x0ae71) bits 1:0 set to 3 during the read.

### 6.5 Debug bus

GX debug bus: write the same selector to `DBGC_CFG_DBGBUS_SEL_A..D` (0x00600..), where on A7xx the selector is
`PING_INDEX[7:0] | PING_BLK_SEL[24:16]`, wait 1 µs, then read `DBGC_CFG_DBGBUS_TRACE_BUF2` and `TRACE_BUF1`. The CX debug bus in the
`cx_dbgc` window works the same way with the A7XX_CX_DBGC selector layout. Block numbers are the enum a7xx_debugbus_id in
`a7xx_enums.xml`.

## 7. Initialization

Bring-up order for a GMU-based A7xx (A722, A730, A740, X1-45, X1-85, A750). A702 follows the A6xx GMU-wrapper path in
[AdrenoA6xx.md](AdrenoA6xx.md) with the A702 values noted below.

### 7.1 One-time probe

1. Read the chip ID (section 1.2) and the speed bin; pick the per-chip parameters (section 18).
2. Map the windows of section 4.1. Get the two GMU interrupts and the GPU interrupt.
3. Load firmware files (section 8): SQE, GMU, and keep the zap-shader name.
4. Allocate GMU memory in the GMU's own address space (an IOMMU domain on the GMU stream, VA range 0 to 0x80000000): see
   section 9.3.
5. Read the operating points; build the GPU frequency table (frequency, RPMh level) and the DDR bandwidth table; read the
   per-OPP ACD levels into the ACD table (bit i of `enable_by_level` for each OPP i that has an ACD level, data[] the values in
   order, version 1, stride 1).
6. Get LLCC slices `GPU` and `GPUHTW` if present.
7. Allocate the GPU kernel buffers: ring(s) of 32 KiB each, the memptrs page (section 10.1), the read-pointer shadow (one dword per
   ring, privileged), the power-up register list (two pages), the preemption records and SMMU info records (section 10.6), and the
   preemption postamble.

### 7.2 GMU and GX power-up (every resume)

The order below is the reference driver's; steps 2-4 come before the GMU interrupts are enabled, and the HFI (CM3 fault)
interrupt is enabled only after the HFI session has started. A failure at any step undoes the earlier ones in reverse (interrupt
off, RPMh stop, clocks off, GX and CX domains released).

1. Turn on CX GDSC (runtime power of the GMU node) and take a reference on the GX power domain (it is not switched on by the host;
   the reference only keeps the framework from turning it off under the GMU). Enable the GMU clocks with `gmu` = 200 MHz and `hub` =
   200 MHz on the A740 family (7XX_GEN2/GEN3), 150 MHz otherwise.
2. A750 secure init (first resume only; described after this list).
3. Initial bandwidth vote: set the host-side operating point for the current GPU frequency, so DDR has a bandwidth vote while the
   GMU boots.
4. Clear and mask GMU always-on interrupts: `GMU_AO_HOST_INTERRUPT_CLR = 0xffffffff`; unmask only WDOG_BITE, HOST_AHB_BUS_ERROR and
   FENCE_ERR in `GMU_AO_HOST_INTERRUPT_MASK` (mask = ~(BIT0 | BIT5 | BIT3)); enable the GMU interrupt line.
5. Decide warm or cold boot: warm if `CX_MISC_TCM_RET_CNTL` reads 1 (the TCMs were retained), else cold.
6. GMU firmware start:
   1. `GPU_GMU_CX_GMU_CX_FALNEXT_INTF = 1` and `GPU_GMU_CX_GMU_CX_FAL_INTF = 1` (vote against FAL10 low-voltage mode).
   2. `CX_MISC_TCM_RET_CNTL = 1`.
   3. Start the RPMh handshake: `GMU_RSCC_CONTROL_REQ = BIT(1)`; poll `GMU_RSCC_CONTROL_ACK` bit 1 (10 ms); poll RSCC
      `RSCC_SEQ_BUSY_DRV0` until 0 (10 ms); write `GMU_RSCC_CONTROL_REQ = 0`.
   4. Cold boot only: load the GMU firmware blocks (section 8.2).
   5. `GMU_CM3_FW_INIT_RESULT = 0`; `GMU_CM3_BOOT_CONFIG = 2`.
   6. `GMU_HFI_QTBL_ADDR` = GMU address of the HFI queue table; `GMU_HFI_QTBL_INFO = 1`.
   7. `GMU_AHB_FENCE_RANGE_0 = 0x80c808a0` (BIT31 \| 0x32 << 18 \| 0x8a0).
   8. `GMU_CM3_CFG = 0x4052`.
   9. `GMU_GENERAL_10` = GMU chip ID (section 8.3); `GMU_GENERAL_8` = (log buffer GMU address & 0xfffff000) \| (log size / 4096 - 1).
   10. Write the GBIF CX list: `GBIF_QSB_SIDE0..3 = 0x00071620`. A722 additionally sets `GBIF_CX_CONFIG` bits 31:29 to 2.
   11. Power configuration: `GMU_SYS_BUS_CONFIG = 1`, `GMU_ICACHE_CONFIG = 1`, `GMU_DCACHE_CONFIG = 1`. No idle-level registers
       are written on A7xx; idle behaviour is requested over HFI.
   12. Start the core: read the DTCM word at `GMU_CM3_DTCM_START + 0xff8`. If it is at most 0x20010004 (older firmware), the
       "boot done" pattern is `value & 0xffffffff == 0xbabeface`, else `value & 0x1ff == 0x100`. Write `GMU_CM3_SYSRESET = 1`,
       `GMU_GENERAL_9 = 0`, `GMU_CM3_SYSRESET = 0`, then poll `GMU_CM3_FW_INIT_RESULT` for the pattern (100 µs interval,
       100 ms timeout).
   13. HFI start: `GMU_HFI_CTRL_INIT = 1`; poll `GMU_HFI_CTRL_STATUS` bit 0 (10 ms).
7. HFI session start (messages in [AdrenoGmu.md](AdrenoGmu.md)): send the performance table, the bandwidth table (section 15.4),
   the ACD feature enable and table if any OPP has an ACD level, the CLX table if the chip has one (none of the A7xx entries do),
   the IFPC feature enable with hysteresis 0x1680 (300 µs of 19.2 MHz ticks) on chips with the IFPC quirk, the thin-memory
   configuration if the chip has one, `CORE_FW_START`, and `START`.
8. HFI interrupt: `GMU_GMU2HOST_INTR_CLR = 0xffffffff`, then `GMU_GMU2HOST_INTR_MASK = ~BIT(23)`, and enable the HFI interrupt
   line. A set bit masks its source, so only CM3_FAULT (GMU firmware crash) interrupts the host; HFI replies are polled (see
   [AdrenoGmu.md](AdrenoGmu.md)). While the GMU is stopped the mask is all ones.
9. Set the initial GPU frequency and bandwidth over HFI (`GX_BW_PERF_VOTE`, section 15.4).
10. If the GMU scales bandwidth itself (the chip has BCMs and more than one bandwidth level, section 15.4), drop the host-side
    bandwidth vote of step 3.

A750 secure init (step 2, first resume only): ask the secure monitor to program the GPU init registers (always-on, temperature
sensor and, if the chip has a CLX table, CLX enables), then read `CX_MISC_SW_FUSE_VALUE` and record RAYTRACING. Without a secure
monitor, mainline writes `CX_MISC_SW_FUSE_VALUE = FASTBLEND | LPAC | RAYTRACING` directly. KGSL never writes this register: it
makes the secure call (requesting always-on, BCL if the target has it, CLX if it has it, and TSENSE on A750) and then only reads the
fuse value. A740 always has ray tracing; other chips have none.

What the hardware does when software uses a feature the fuse does not grant (KGSL): it raises `SWFUSEVIOLATION` (RBBM interrupt
bit 29) with the feature's bit set in `RBBM_SW_FUSE_INT_STATUS`. For FASTBLEND this is not a fault: the render backend sends the
work to the ordinary blender. For LPAC and RAYTRACING it is a fault and KGSL recovers the GPU. `RBBM_INT_CLEAR_CMD` does not clear
this interrupt; write `RBBM_SW_FUSE_INT_MASK = 0` to clear it. Whether a direct write of the fuse register on a part whose real
fuses lack a feature is accepted or ignored is not documented (section 19, hardware test).

### 7.3 GPU hardware init (every resume, after section 7.2)

Request GMU OOB GPU_SET first (keeps GX on), and clear it at the end.

| Step | Register | Value |
|---|---|---|
| 1 | GBIF_HALT (0x03c45) | 0, then read back |
| 2 | RBBM_GBIF_HALT (0x00016) | 0, then read back |
| 3 | RBBM_SECVID_TSB_CNTL (0x0f803) | 0 |
| 4 | RBBM_SECVID_TSB_TRUSTED_BASE (0x0f800, 64-bit) | 0 |
| 5 | RBBM_SECVID_TSB_TRUSTED_SIZE (0x0f802) | 0 |
| 6 | Clock gating on | Section 15.3 |
| 7 | RBBM_GBIF_CLIENT_QOS_CNTL (0x00011) | 0x02120212 (A702: 0x3 and GBIF_QSB_SIDE0..3 = 0x00071620) |
| 8 | UCHE_GBIF_GX_CONFIG (0x00e3a) | 0x010240e0 |
| 9 | RBBM_PERFCTR_GPU_BUSY_MASKED (0x0050b) | 0xffffffff |
| 10 | UCHE_TRAP_BASE (0x00e09, 64-bit), UCHE_WRITE_THRU_BASE (0x00e07, 64-bit) | 0x0001fffffffff000 |
| 11 | UCHE_GMEM_RANGE_MIN / MAX (0x00e0b / 0x00e0d, 64-bit) | Not on A730 or A702. Min = 16 MiB on the A740 family (A740, X1-85, A750, X1-45) and A722, else 1 MiB; max = min + GMEM size - 1 |
| 12 | UCHE_CACHE_WAYS (0x00e17) | BIT(23). A702 instead: UCHE_FILTER_CNTL 0x804, UCHE_CACHE_WAYS 0x4, CP_ROQ_THRESHOLDS_2 0x00800060, CP_ROQ_THRESHOLDS_1 0x40201b16, CP_MEM_POOL_SIZE 64, CP_MEM_POOL_DBG_ADDR 63, PC_DBG_ECO_CNTL 0xc000 |
| 13 | CP_AHB_CNTL (0x0098d) | 1 |
| 14 | RBBM_PERFCTR_CNTL (0x00500) | 1 |
| 15 | GMU_CX_GMU_POWER_COUNTER_SELECT_1 (0x1f842) | 4 (IFPC counter) |
| 16 | CP_PERFCTR_CP_SEL(0) (0x008d0) | PERF_CP_ALWAYS_COUNT (0) |
| 17 | UBWC registers | Section 9.4 |
| 18 | RBBM_INTERFACE_HANG_INT_CNTL (0x0001f) | (1 << 30) \| 0xcfffff on all GMU-based A7xx; A702: (1 << 30) \| 0x3ffff |
| 19 | UCHE_CLIENT_PF (0x00e19) | BIT(7) \| 1 |
| 20 | TPL1_BICUBIC_WEIGHTS_TABLE(0..4) (0x0b608..) | X1-85 only (from the kernel): 0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0 |
| 21 | GPU_GMU_AO_GPU_CX_BUSY_MASK (0x23b0e) | 0xff000000 |
| 22 | GMU_CX_GMU_POWER_COUNTER_SELECT_0 (0x1f841) | read-modify-write: bits 7:0 = 0x20, countable 0x20 (GPU busy, filtered by GPU_CX_BUSY_MASK) on XOCLK counter 0; see section 15.5 |
| 23 | GMU_CX_GMU_POWER_COUNTER_ENABLE (0x1f840) | 1 |
| 24 | CP_PROTECT_CNTL (0x0084f) and CP_PROTECT(n) | Section 7.4 |
| 25 | CP_CHICKEN_DBG (0x00841) | A702 only: BIT(24) |
| 26 | UCHE_CMDQ_CONFIG (0x00e3c) | 0x0006690e |
| 27 | CP_APRIV_CNTL (0x00844) | 0x6f (ICACHE \| RBFETCH \| RBPRIVLEVEL \| RBRPWB \| CDREAD \| CDWRITE: bits 0-3, 5, 6; SCRATCHWT bit 4 clear) |
| 28 | CP_BV_APRIV_CNTL (0x00ad0), CP_LPAC_APRIV_CNTL (0x00b31) | 0x0f (ICACHE \| RBFETCH \| RBPRIVLEVEL \| RBRPWB) |
| 29 | RB_CMP_DBG_ECO_CNTL (0x08e28) | A750: set bit 19 and write TPL1_DBG_ECO_CNTL1 (0x0b602) = 0x000c0700; other A7xx: set bit 11 (read-modify-write) |
| 30 | RBBM_INT_0_MASK (0x00038) | Section 14 |
| 31 | Secure monitor: SMMU aperture | Ask the secure monitor to set the GPU SMMU aperture for context bank 0 (needed so the CP may program TTBR0) |
| 32 | CP_SQE_INSTR_BASE (0x00830, 64-bit) | SQE firmware GPU address |
| 33 | CP_RB_BASE (0x00800, 64-bit) | Ring 0 address |
| 34 | CP_RB_CNTL (0x00802) | 0x20c (BUFSZ 12 for 32 KiB, BLKSZ 2); NO_UPDATE is not set because hardware APRIV allows the CP to write the shadow |
| 35 | CP_RB_RPTR_ADDR (0x00804, 64-bit) | Shadow read-pointer address for ring 0 |
| 36 | CP_BV_RB_RPTR_ADDR (0x00a98, 64-bit) | memptrs `bv_rptr` address for ring 0 |
| 37 | Preemption hardware init | Section 10.6 |
| 38 | CP_SQE_CNTL (0x00808) | 1 (start the SQE) |
| 39 | Power-up list | Section 10.5 |
| 40 | CP init | Section 10.2, then wait for idle |
| 41 | Zap shader | Section 8.4: on success emit `CP_SET_SECURE_MODE` with payload 0 and wait idle; if no zap shader exists, write RBBM_SECVID_TRUST_CNTL (0x0f400) = 0 |
| 42 | Preemption start | Section 10.6 |

A702 differences: the reference driver does not treat A702 as an A7xx (its family is 6XX_GEN1, in the A610 family), so on A702:
after step 5 write each A6xx `*_ADDR_MODE_CNTL` register (CP, VSC, GRAS, RB, PC, HLSQ, VFD, VPC, UCHE, SP, TPL1,
RBBM_SECVID_TSB) = 1 for 64-bit addressing; there is no GMU, so the GBIF QSB values are written here (step 7) instead of by the GMU
start; step 8 and step 26 are skipped; step 10 also writes `UCHE_WRITE_RANGE_MAX` (64-bit) = trap base + 0xfc0; step 15 is
skipped; steps 21-23 are still written, through the GMU-wrapper register window that A702 maps in place of a GMU. KGSL does the
same on every A6xx-family chip without a GMU core (its comment says the busy counter applies to all of them) and reads
`GMU_CX_GMU_POWER_COUNTER_XOCLK_0` for frequency scaling on A702 exactly as on GMU chips (busy µs = ticks x 10 / 192), so the
counter block runs in the CX always-on domain without a GMU core;
steps 27-28 become a single `CP_APRIV_CNTL = 0x6e` (bits 1, 2, 3, 5, 6); step 30 uses the A6xx interrupt mask; step 40 uses the
A6xx `CP_ME_INIT` (8 dwords: 0x2f, 3, 0x20000000, then five zeros) instead of section 10.2; there is no power-up list (step 39),
no preemption (steps 37 and 42) and no OOB handshake. See [AdrenoA6xx.md](AdrenoA6xx.md) for that path.

KGSL's hardware init (`gen7_start`, `gen7_hwcg_set`, the GMU start) differs from the table above in these points; mainline
follows the table:

| Item | KGSL | Mainline |
|---|---|---|
| RBBM_GBIF_CLIENT_QOS_CNTL | 0x3 on A710, 0x02120212 otherwise; A740v3 also has a per-priority QoS table (0x03230323) | 0x02120212 |
| GBIF_QSB_SIDE0..3 | 0x00071620 on the gen7_0_x and no-CB families; 0x00071e20 on the A740 family, A750, A735, X1-45, plus GMU_CX_MRC_GBIF_QOS_CTRL (0x1f50b) = 0x33 | 0x00071620 everywhere |
| GBIF_CX_CONFIG bits 31:29 | 1 on A750, 2 on A720 and A722 | 2 on A722 only |
| GMU_CX_GMU_WFI_CONFIG (0x1f802) | 3 on A750, A735, X1-45 (part of the GMU clock-gating list) | not written |
| GPU_GMU_AO_GMU_CGC_MODE_CNTL | 0x00020222 on A750, A735, X1-45 | 0x00020202 on A750 |
| CP_CHICKEN_DBG, CP_BV_CHICKEN_DBG (and CP_LPAC_CHICKEN_DBG when LPAC is on) | 1 (instruction-cache prefetch off) on A730, A725, A740, A740v3, A735, X1-45 | only A702 bit 24 |
| SP_CHICKEN_BITS_2, SP_LPAC_CHICKEN_BITS_2 | BIT(4) (L0 STCHE off) on the A740 family when LPAC is on | not written |
| UCHE_DBG_CNTL_1 | bit 30 set when LPAC is on (LPAC hard-sync event off) | not written |
| CP_AQE_APRIV_CNTL (0x00b78) | BIT(0) on A750 | not written |
| GMU_CX_GMU_POWER_COUNTER_SELECT_1 bits 15:8 | 0x26 (time in BCL throttle) on gen7_2_x-family chips with BCL | not written |
| RB_CMP_DBG_ECO_CNTL bit 11 | not set on A735 and X1-45 | set on all but A750 |
| RBBM_CLOCK_CNTL3_TP0 (A740 list) | 0x22220222 (same as the A730 list) | 0x22222222 |
| RBBM_CLOCK_MODE_GPC | rewritten as 0x02222222 after the list on A735 and X1-45 | list value |
| UCHE_GBIF_GX_CONFIG bits 18:16 | set to 2 when clock gating is turned on and to 0 when it is turned off, on every A7xx except A750 (`gen7_hwcg_set`, after the GMU CGC list) | not written (the register keeps 0x010240e0) |
| TPL1_BICUBIC_WEIGHTS_TABLE | entries 1 to 4 (same values as step 20) on A750 only, entry 0 not written; saved in the A750 IFPC list | entries 0 to 4 on X1-85 only |
| GBIF_CX_CONFIG bits 18:16 | cleared to 0 when clock gating is turned off | not written |
| Preemption record size | A750 4208 KiB (KGSL's snapshot code counts 16 KiB of AQE state in the record, section 8.5); A730 2860, A740 4192, A722 1536 KiB as mainline | A750 3572 KiB |
| GMU_GENERAL_9 | the GMU log write index saved at the last power-down (log retention) | 0 |

The full KGSL lists are in [AdrenoA7xx.Vendor.md](AdrenoA7xx.Vendor.md).

User space (or a kernel that wants to own these) also writes a set of non-context "magic" registers once per command buffer start;
the per-chip values are in section 7.5. On A8xx the kernel owns them; on A7xx user space writes them and the protect table
leaves them writable.

### 7.4 Protect tables

Each `CP_PROTECT(n)` value is `READ[31] | (count & 0x3fff) << 18 | (first & 0x3ffff)` and covers registers first to first +
count. READ = 1 blocks reads and writes, READ = 0 blocks writes only. With LAST_SPAN_INF_RANGE set, the last slot (47) covers from
its first register to the end of the register space. The CP checks these ranges for register accesses from command buffers (not
from the ring when RBPRIVLEVEL is set) and raises CP_HW_ERROR with REGISTER_PROTECTION_ERROR. Write
`CP_PROTECT_CNTL = 0x0b` (ACCESS_PROT_EN \| ACCESS_FAULT_ON_VIOL_EN \| LAST_SPAN_INF_RANGE), then each slot. Slots 45 and 46 are
left untouched on A7xx (they keep their reset value). The register database declares only 32 `CP_PROTECT` entries; KGSL's
`gen7_reg.h` and both drivers use 48 (0x00850..0x0087f), and KGSL saves and restores all 48 in its IFPC list, which confirms the
count. KGSL uses three different tables (A730 family and no-CB chips; A740 family, A735, X1-45; A750), listed in the Vendor companion;
mainline uses the single table below for all A7xx. Note that CP counter-select registers 0x008d0 to 0x008dd and 0x008e0 to
0x008e6 are left out of the protected ranges on purpose so that profiling tools can program them from command buffers.

#### A7xx protect table (all A7xx chips, 48 slots)

| Slot | Mode | First register | Last register | Encoded value |
|---|---|---|---|---|
| 0 | read only | 0x00000 | 0x004ff | 0x13fc0000 |
| 1 | read only | 0x0050b | 0x00563 | 0x0160050b |
| 2 | no read, no write | 0x0050e | 0x0050e | 0x8000050e |
| 3 | no read, no write | 0x00510 | 0x00510 | 0x80000510 |
| 4 | no read, no write | 0x00534 | 0x00534 | 0x80000534 |
| 5 | read only | 0x005fb | 0x00698 | 0x027405fb |
| 6 | no read, no write | 0x00699 | 0x00882 | 0x87a40699 |
| 7 | no read, no write | 0x008a0 | 0x008a8 | 0x802008a0 |
| 8 | no read, no write | 0x008ab | 0x008cf | 0x809008ab |
| 9 | no read, no write | 0x008de | 0x008df | 0x800408de |
| 10 | read only | 0x008e7 | 0x00a32 | 0x052c08e7 |
| 11 | no read, no write | 0x00900 | 0x0094d | 0x81340900 |
| 12 | no read, no write | 0x0098d | 0x00a3f | 0x82c8098d |
| 13 | no read, no write | 0x00a41 | 0x00bff | 0x86f80a41 |
| 14 | no read, no write | 0x00df0 | 0x00df1 | 0x80040df0 |
| 15 | no read, no write | 0x00e01 | 0x00e01 | 0x80000e01 |
| 16 | no read, no write | 0x00e07 | 0x00e0f | 0x80200e07 |
| 17 | no read, no write | 0x03c00 | 0x03cc3 | 0x830c3c00 |
| 18 | read only | 0x03cc4 | 0x05cc3 | 0x7ffc3cc4 |
| 19 | no read, no write | 0x08630 | 0x087ff | 0x873c8630 |
| 20 | no read, no write | 0x08e00 | 0x08e00 | 0x80008e00 |
| 21 | no read, no write | 0x08e08 | 0x08e08 | 0x80008e08 |
| 22 | no read, no write | 0x08e50 | 0x08e6f | 0x807c8e50 |
| 23 | no read, no write | 0x08e80 | 0x09100 | 0x8a008e80 |
| 24 | no read, no write | 0x09624 | 0x097ff | 0x876c9624 |
| 25 | no read, no write | 0x09e40 | 0x09e40 | 0x80009e40 |
| 26 | no read, no write | 0x09e64 | 0x09e71 | 0x80349e64 |
| 27 | no read, no write | 0x09e78 | 0x09fff | 0x861c9e78 |
| 28 | no read, no write | 0x0a630 | 0x0a7ff | 0x873ca630 |
| 29 | no read, no write | 0x0ae02 | 0x0ae02 | 0x8000ae02 |
| 30 | no read, no write | 0x0ae50 | 0x0ae5f | 0x803cae50 |
| 31 | no read, no write | 0x0ae66 | 0x0ae69 | 0x800cae66 |
| 32 | no read, no write | 0x0ae6f | 0x0ae72 | 0x800cae6f |
| 33 | no read, no write | 0x0b604 | 0x0b607 | 0x800cb604 |
| 34 | no read, no write | 0x0ec00 | 0x0fbff | 0xbffcec00 |
| 35 | read only | 0x0fc00 | 0x11bff | 0x7ffcfc00 |
| 36 | no read, no write | 0x18400 | 0x18453 | 0x814d8400 |
| 37 | read only | 0x18454 | 0x18458 | 0x00118454 |
| 38 | no read, no write | 0x18459 | 0x1a458 | 0xfffd8459 |
| 39 | no read, no write | 0x1a459 | 0x1c458 | 0xfffda459 |
| 40 | no read, no write | 0x1c459 | 0x1e458 | 0xfffdc459 |
| 41 | no read, no write | 0x1f400 | 0x1f843 | 0x910df400 |
| 42 | read only | 0x1f844 | 0x1f8bf | 0x01edf844 |
| 43 | no read, no write | 0x1f860 | 0x1f860 | 0x8001f860 |
| 44 | no read, no write | 0x1f878 | 0x1f8a2 | 0x80a9f878 |
| 45 | not written | - | - | - |
| 46 | not written | - | - | - |
| 47 | no read, no write | 0x1f8c0 | open-ended (LAST_SPAN_INF_RANGE) | 0x8001f8c0 |

#### A702 protect table (the A650 table, 48 slots)

| Slot | Mode | First register | Last register | Encoded value |
|---|---|---|---|---|
| 0 | read only | 0x00000 | 0x004ff | 0x13fc0000 |
| 1 | read only | 0x00501 | 0x00506 | 0x00140501 |
| 2 | read only | 0x0050b | 0x007ff | 0x0bd0050b |
| 3 | no read, no write | 0x0050e | 0x0050e | 0x8000050e |
| 4 | no read, no write | 0x00510 | 0x00510 | 0x80000510 |
| 5 | no read, no write | 0x00534 | 0x00534 | 0x80000534 |
| 6 | no read, no write | 0x00800 | 0x00882 | 0x82080800 |
| 7 | no read, no write | 0x008a0 | 0x008a8 | 0x802008a0 |
| 8 | no read, no write | 0x008ab | 0x008cf | 0x809008ab |
| 9 | read only | 0x008de | 0x0098c | 0x02b808de |
| 10 | no read, no write | 0x00900 | 0x0094d | 0x81340900 |
| 11 | no read, no write | 0x0098d | 0x00bff | 0x89c8098d |
| 12 | no read, no write | 0x00e00 | 0x00e01 | 0x80040e00 |
| 13 | no read, no write | 0x00e03 | 0x00e0f | 0x80300e03 |
| 14 | no read, no write | 0x03c00 | 0x03cc3 | 0x830c3c00 |
| 15 | read only | 0x03cc4 | 0x05cc3 | 0x7ffc3cc4 |
| 16 | no read, no write | 0x08630 | 0x087ff | 0x873c8630 |
| 17 | no read, no write | 0x08e00 | 0x08e00 | 0x80008e00 |
| 18 | no read, no write | 0x08e08 | 0x08e08 | 0x80008e08 |
| 19 | no read, no write | 0x08e50 | 0x08e6f | 0x807c8e50 |
| 20 | no read, no write | 0x08e80 | 0x090ff | 0x89fc8e80 |
| 21 | no read, no write | 0x09624 | 0x097ff | 0x876c9624 |
| 22 | no read, no write | 0x09e60 | 0x09e71 | 0x80449e60 |
| 23 | no read, no write | 0x09e78 | 0x09fff | 0x861c9e78 |
| 24 | no read, no write | 0x0a630 | 0x0a7ff | 0x873ca630 |
| 25 | no read, no write | 0x0ae02 | 0x0ae02 | 0x8000ae02 |
| 26 | no read, no write | 0x0ae50 | 0x0b17f | 0x8cbcae50 |
| 27 | no read, no write | 0x0b604 | 0x0b604 | 0x8000b604 |
| 28 | no read, no write | 0x0b608 | 0x0b60f | 0x801cb608 |
| 29 | no read, no write | 0x0be02 | 0x0be03 | 0x8004be02 |
| 30 | no read, no write | 0x0be20 | 0x0d5ff | 0xdf7cbe20 |
| 31 | no read, no write | 0x0f000 | 0x0fbff | 0xaffcf000 |
| 32 | read only | 0x0fc00 | 0x11bff | 0x7ffcfc00 |
| 33 | no read, no write | 0x18400 | 0x1a3ff | 0xfffd8400 |
| 34 | no read, no write | 0x1a800 | 0x1c7ff | 0xfffda800 |
| 35 | no read, no write | 0x1f400 | 0x1f843 | 0x910df400 |
| 36 | read only | 0x1f844 | 0x1f8bf | 0x01edf844 |
| 37 | no read, no write | 0x1f887 | 0x1f8a2 | 0x806df887 |
| 47 | no read, no write | 0x1f8c0 | open-ended (LAST_SPAN_INF_RANGE) | 0x8001f8c0 |

### 7.5 Clock-gating lists and user-space static registers

#### A730 clock-gating list (also used by A722)

| Register | Offset | Value |
|---|---|---|
| RBBM_CLOCK_CNTL_SP0 | 0x000b0 | 0x02222222 |
| RBBM_CLOCK_CNTL2_SP0 | 0x000b4 | 0x02022222 |
| RBBM_CLOCK_HYST_SP0 | 0x000bc | 0x0000f3cf |
| RBBM_CLOCK_DELAY_SP0 | 0x000b8 | 0x00000080 |
| RBBM_CLOCK_CNTL_TP0 | 0x000c0 | 0x22222220 |
| RBBM_CLOCK_CNTL2_TP0 | 0x000c4 | 0x22222222 |
| RBBM_CLOCK_CNTL3_TP0 | 0x000c8 | 0x22220222 |
| RBBM_CLOCK_CNTL4_TP0 | 0x000cc | 0x00222222 |
| RBBM_CLOCK_HYST_TP0 | 0x000e0 | 0x77777777 |
| RBBM_CLOCK_HYST2_TP0 | 0x000e4 | 0x77777777 |
| RBBM_CLOCK_HYST3_TP0 | 0x000e8 | 0x77777777 |
| RBBM_CLOCK_HYST4_TP0 | 0x000ec | 0x00077777 |
| RBBM_CLOCK_DELAY_TP0 | 0x000d0 | 0x11111111 |
| RBBM_CLOCK_DELAY2_TP0 | 0x000d4 | 0x11111111 |
| RBBM_CLOCK_DELAY3_TP0 | 0x000d8 | 0x11111111 |
| RBBM_CLOCK_DELAY4_TP0 | 0x000dc | 0x00011111 |
| RBBM_CLOCK_CNTL_UCHE | 0x0010b | 0x22222222 |
| RBBM_CLOCK_HYST_UCHE | 0x00110 | 0x00000004 |
| RBBM_CLOCK_DELAY_UCHE | 0x0010f | 0x00000002 |
| RBBM_CLOCK_CNTL_RB0 | 0x000f0 | 0x22222222 |
| RBBM_CLOCK_CNTL2_RB0 | 0x000f4 | 0x01002222 |
| RBBM_CLOCK_CNTL_CCU0 | 0x000f8 | 0x00002220 |
| RBBM_CLOCK_HYST_RB_CCU0 | 0x00100 | 0x44000f00 |
| RBBM_CLOCK_CNTL_RAC | 0x00104 | 0x25222022 |
| RBBM_CLOCK_CNTL2_RAC | 0x00105 | 0x00555555 |
| RBBM_CLOCK_DELAY_RAC | 0x00106 | 0x00000011 |
| RBBM_CLOCK_HYST_RAC | 0x00107 | 0x00440044 |
| RBBM_CLOCK_CNTL_TSE_RAS_RBBM | 0x00108 | 0x04222222 |
| RBBM_CLOCK_MODE2_GRAS | 0x00286 | 0x00000222 |
| RBBM_CLOCK_MODE_BV_GRAS | 0x00285 | 0x00222222 |
| RBBM_CLOCK_MODE_GPC | 0x00114 | 0x02222223 |
| RBBM_CLOCK_MODE_VFD | 0x00111 | 0x00002222 |
| RBBM_CLOCK_MODE_BV_GPC | 0x00288 | 0x00222222 |
| RBBM_CLOCK_MODE_BV_VFD | 0x00287 | 0x00002222 |
| RBBM_CLOCK_HYST_TSE_RAS_RBBM | 0x0010a | 0x00000000 |
| RBBM_CLOCK_HYST_GPC | 0x00116 | 0x04104004 |
| RBBM_CLOCK_HYST_VFD | 0x00113 | 0x00000000 |
| RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 0x00109 | 0x00004000 |
| RBBM_CLOCK_DELAY_GPC | 0x00115 | 0x00000200 |
| RBBM_CLOCK_DELAY_VFD | 0x00112 | 0x00002222 |
| RBBM_CLOCK_MODE_HLSQ | 0x0011b | 0x00002222 |
| RBBM_CLOCK_DELAY_HLSQ | 0x0011c | 0x00000000 |
| RBBM_CLOCK_HYST_HLSQ | 0x0011d | 0x00000000 |
| RBBM_CLOCK_DELAY_HLSQ_2 | 0x00117 | 0x00000002 |
| RBBM_CLOCK_MODE_BV_LRZ | 0x00284 | 0x55555552 |
| RBBM_CLOCK_MODE_CP | 0x00260 | 0x00000223 |
| RBBM_CLOCK_CNTL | 0x000ae | 0x8aa8aa82 |
| RBBM_ISDB_CNT | 0x00533 | 0x00000182 |
| RBBM_RAC_THRESHOLD_CNT | 0x00044 | 0x00000000 |
| RBBM_SP_HYST_CNT | 0x00042 | 0x00000000 |
| RBBM_CLOCK_CNTL_GMU_GX | 0x00118 | 0x00000222 |
| RBBM_CLOCK_DELAY_GMU_GX | 0x00119 | 0x00000111 |
| RBBM_CLOCK_HYST_GMU_GX | 0x0011a | 0x00000555 |

#### A740 clock-gating list (A740, X1-85 and chip 0x43030c00)

| Register | Offset | Value |
|---|---|---|
| RBBM_CLOCK_CNTL_SP0 | 0x000b0 | 0x02222222 |
| RBBM_CLOCK_CNTL2_SP0 | 0x000b4 | 0x22022222 |
| RBBM_CLOCK_HYST_SP0 | 0x000bc | 0x003cf3cf |
| RBBM_CLOCK_DELAY_SP0 | 0x000b8 | 0x00000080 |
| RBBM_CLOCK_CNTL_TP0 | 0x000c0 | 0x22222220 |
| RBBM_CLOCK_CNTL2_TP0 | 0x000c4 | 0x22222222 |
| RBBM_CLOCK_CNTL3_TP0 | 0x000c8 | 0x22222222 |
| RBBM_CLOCK_CNTL4_TP0 | 0x000cc | 0x00222222 |
| RBBM_CLOCK_HYST_TP0 | 0x000e0 | 0x77777777 |
| RBBM_CLOCK_HYST2_TP0 | 0x000e4 | 0x77777777 |
| RBBM_CLOCK_HYST3_TP0 | 0x000e8 | 0x77777777 |
| RBBM_CLOCK_HYST4_TP0 | 0x000ec | 0x00077777 |
| RBBM_CLOCK_DELAY_TP0 | 0x000d0 | 0x11111111 |
| RBBM_CLOCK_DELAY2_TP0 | 0x000d4 | 0x11111111 |
| RBBM_CLOCK_DELAY3_TP0 | 0x000d8 | 0x11111111 |
| RBBM_CLOCK_DELAY4_TP0 | 0x000dc | 0x00011111 |
| RBBM_CLOCK_CNTL_UCHE | 0x0010b | 0x22222222 |
| RBBM_CLOCK_CNTL2_UCHE | 0x0010c | 0x00222222 |
| RBBM_CLOCK_HYST_UCHE | 0x00110 | 0x00000444 |
| RBBM_CLOCK_DELAY_UCHE | 0x0010f | 0x00000222 |
| RBBM_CLOCK_CNTL_RB0 | 0x000f0 | 0x22222222 |
| RBBM_CLOCK_CNTL2_RB0 | 0x000f4 | 0x01002222 |
| RBBM_CLOCK_CNTL_CCU0 | 0x000f8 | 0x00002220 |
| RBBM_CLOCK_HYST_RB_CCU0 | 0x00100 | 0x44000f00 |
| RBBM_CLOCK_CNTL_RAC | 0x00104 | 0x25222022 |
| RBBM_CLOCK_CNTL2_RAC | 0x00105 | 0x00555555 |
| RBBM_CLOCK_DELAY_RAC | 0x00106 | 0x00000011 |
| RBBM_CLOCK_HYST_RAC | 0x00107 | 0x00440044 |
| RBBM_CLOCK_CNTL_TSE_RAS_RBBM | 0x00108 | 0x04222222 |
| RBBM_CLOCK_MODE2_GRAS | 0x00286 | 0x00000222 |
| RBBM_CLOCK_MODE_BV_GRAS | 0x00285 | 0x00222222 |
| RBBM_CLOCK_MODE_GPC | 0x00114 | 0x02222223 |
| RBBM_CLOCK_MODE_VFD | 0x00111 | 0x00222222 |
| RBBM_CLOCK_MODE_BV_GPC | 0x00288 | 0x00222222 |
| RBBM_CLOCK_MODE_BV_VFD | 0x00287 | 0x00002222 |
| RBBM_CLOCK_HYST_TSE_RAS_RBBM | 0x0010a | 0x00000000 |
| RBBM_CLOCK_HYST_GPC | 0x00116 | 0x04104004 |
| RBBM_CLOCK_HYST_VFD | 0x00113 | 0x00000000 |
| RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 0x00109 | 0x00000000 |
| RBBM_CLOCK_DELAY_GPC | 0x00115 | 0x00000200 |
| RBBM_CLOCK_DELAY_VFD | 0x00112 | 0x00000000 |
| RBBM_CLOCK_MODE_HLSQ | 0x0011b | 0x00002222 |
| RBBM_CLOCK_DELAY_HLSQ | 0x0011c | 0x00000000 |
| RBBM_CLOCK_HYST_HLSQ | 0x0011d | 0x00000000 |
| RBBM_CLOCK_MODE_BV_LRZ | 0x00284 | 0x55555552 |
| RBBM_CLOCK_HYST2_VFD | 0x0012f | 0x00000000 |
| RBBM_CLOCK_MODE_CP | 0x00260 | 0x00000222 |
| RBBM_CLOCK_CNTL | 0x000ae | 0x8aa8aa82 |
| RBBM_ISDB_CNT | 0x00533 | 0x00000182 |
| RBBM_RAC_THRESHOLD_CNT | 0x00044 | 0x00000000 |
| RBBM_SP_HYST_CNT | 0x00042 | 0x00000000 |
| RBBM_CLOCK_CNTL_GMU_GX | 0x00118 | 0x00000222 |
| RBBM_CLOCK_DELAY_GMU_GX | 0x00119 | 0x00000111 |
| RBBM_CLOCK_HYST_GMU_GX | 0x0011a | 0x00000555 |

#### A702 clock-gating list

| Register | Offset | Value |
|---|---|---|
| RBBM_CLOCK_CNTL_SP0 | 0x000b0 | 0x22222222 |
| RBBM_CLOCK_CNTL2_SP0 | 0x000b4 | 0x02222220 |
| RBBM_CLOCK_DELAY_SP0 | 0x000b8 | 0x00000081 |
| RBBM_CLOCK_HYST_SP0 | 0x000bc | 0x0000f3cf |
| RBBM_CLOCK_CNTL_TP0 | 0x000c0 | 0x22222222 |
| RBBM_CLOCK_CNTL2_TP0 | 0x000c4 | 0x22222222 |
| RBBM_CLOCK_CNTL3_TP0 | 0x000c8 | 0x22222222 |
| RBBM_CLOCK_CNTL4_TP0 | 0x000cc | 0x00022222 |
| RBBM_CLOCK_DELAY_TP0 | 0x000d0 | 0x11111111 |
| RBBM_CLOCK_DELAY2_TP0 | 0x000d4 | 0x11111111 |
| RBBM_CLOCK_DELAY3_TP0 | 0x000d8 | 0x11111111 |
| RBBM_CLOCK_DELAY4_TP0 | 0x000dc | 0x00011111 |
| RBBM_CLOCK_HYST_TP0 | 0x000e0 | 0x77777777 |
| RBBM_CLOCK_HYST2_TP0 | 0x000e4 | 0x77777777 |
| RBBM_CLOCK_HYST3_TP0 | 0x000e8 | 0x77777777 |
| RBBM_CLOCK_HYST4_TP0 | 0x000ec | 0x00077777 |
| RBBM_CLOCK_CNTL_RB0 | 0x000f0 | 0x22222222 |
| RBBM_CLOCK_CNTL2_RB0 | 0x000f4 | 0x01202222 |
| RBBM_CLOCK_CNTL_CCU0 | 0x000f8 | 0x00002220 |
| RBBM_CLOCK_HYST_RB_CCU0 | 0x00100 | 0x00040f00 |
| RBBM_CLOCK_CNTL_RAC | 0x00104 | 0x05522022 |
| RBBM_CLOCK_CNTL2_RAC | 0x00105 | 0x00005555 |
| RBBM_CLOCK_DELAY_RAC | 0x00106 | 0x00000011 |
| RBBM_CLOCK_HYST_RAC | 0x00107 | 0x00445044 |
| RBBM_CLOCK_CNTL_TSE_RAS_RBBM | 0x00108 | 0x04222222 |
| RBBM_CLOCK_MODE_VFD | 0x00111 | 0x00002222 |
| RBBM_CLOCK_MODE_GPC | 0x00114 | 0x02222222 |
| RBBM_CLOCK_DELAY_HLSQ_2 | 0x00117 | 0x00000002 |
| RBBM_CLOCK_MODE_HLSQ | 0x0011b | 0x00002222 |
| RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 0x00109 | 0x00004000 |
| RBBM_CLOCK_DELAY_VFD | 0x00112 | 0x00002222 |
| RBBM_CLOCK_DELAY_GPC | 0x00115 | 0x00000200 |
| RBBM_CLOCK_DELAY_HLSQ | 0x0011c | 0x00000000 |
| RBBM_CLOCK_HYST_TSE_RAS_RBBM | 0x0010a | 0x00000000 |
| RBBM_CLOCK_HYST_VFD | 0x00113 | 0x00000000 |
| RBBM_CLOCK_HYST_GPC | 0x00116 | 0x04104004 |
| RBBM_CLOCK_HYST_HLSQ | 0x0011d | 0x00000000 |
| RBBM_CLOCK_CNTL_UCHE | 0x0010b | 0x22222222 |
| RBBM_CLOCK_HYST_UCHE | 0x00110 | 0x00000004 |
| RBBM_CLOCK_DELAY_UCHE | 0x0010f | 0x00000002 |
| RBBM_ISDB_CNT | 0x00533 | 0x00000182 |
| RBBM_RAC_THRESHOLD_CNT | 0x00044 | 0x00000000 |
| RBBM_SP_HYST_CNT | 0x00042 | 0x00000000 |
| RBBM_CLOCK_CNTL_GMU_GX | 0x00118 | 0x00000222 |
| RBBM_CLOCK_DELAY_GMU_GX | 0x00119 | 0x00000111 |
| RBBM_CLOCK_HYST_GMU_GX | 0x0011a | 0x00000555 |
| RBBM_CLOCK_CNTL_FCHE | 0x00123 | 0x00000222 |
| RBBM_CLOCK_DELAY_FCHE | 0x00124 | 0x00000000 |
| RBBM_CLOCK_HYST_FCHE | 0x00125 | 0x00000000 |
| RBBM_CLOCK_CNTL_GLC | 0x0012b | 0x00222222 |
| RBBM_CLOCK_DELAY_GLC | 0x00129 | 0x00000000 |
| RBBM_CLOCK_HYST_GLC | 0x0012a | 0x00000000 |
| RBBM_CLOCK_CNTL_MHUB | 0x00126 | 0x00000002 |
| RBBM_CLOCK_DELAY_MHUB | 0x00127 | 0x00000000 |
| RBBM_CLOCK_HYST_MHUB | 0x00128 | 0x00000000 |

Non-context registers written once per command buffer start by user space (Mesa "magic" registers, values traced from the vendor
driver). "-" means not written for that chip.

| Register | Offset | A730, A722, A725 | A740, X1-85 | A750 | X1-45 / A735 | A710 | A720 |
|---|---|---|---|---|---|---|---|
| UCHE_CACHE_WAYS | 0x00e17 | 0x00840004 | 0x00040004 | 0x00000000 | 0x00000000 | 0x00040004 | 0x00040004 |
| TPL1_DBG_ECO_CNTL | 0x0b600 | 0x01000000 | 0x11100000 | 0x11100000 | 0x11100000 | 0x01000000 | 0x03000000 |
| TPL1_DBG_ECO_CNTL1 | 0x0b602 | 0x00040724 | 0x00040724 | - | 0x00040724 | 0x00000700 | 0x00000700 |
| SP_CHICKEN_BITS | 0x0ae03 | 0x00001400 | 0x10001400 | 0x10000400 | 0x10001400 | 0x00000400 | 0x00001400 |
| SP_CHICKEN_BITS_1 | 0x0ae08 | 0x00402400 | 0x00400400 | 0x00400000 | 0x00400400 | 0x00400400 | 0x01400400 |
| SP_CHICKEN_BITS_2 | 0x0ae09 | 0x00000000 | 0x00430800 | 0x00431800 | 0x00430800 | 0x00000000 | 0x00000000 |
| SP_CHICKEN_BITS_3 | 0x0ae0a | 0x00000000 | 0x00000000 | 0x00800000 | 0x00000000 | 0x00000000 | 0x00000000 |
| UCHE_UNKNOWN_0E10 | 0x00e10 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| UCHE_UNKNOWN_0E11 | 0x00e11 | 0x00000040 | 0x00000000 | 0x00000080 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_HLSQ_DBG_ECO_CNTL | 0x0ae6c | 0x00008000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_DBG_ECO_CNTL | 0x0ae00 | 0x10000000 | 0x10200000 | 0x10000000 | 0x10000000 | 0x10000000 | 0x11000000 |
| PC_MODE_CNTL | 0x09804 | 0x00001f1f | 0x00001f1f | 0x00003f1f | 0x00001f1f | 0x00001f1f | 0x00001f1f |
| PC_DBG_ECO_CNTL | 0x09e00 | 0x20080000 | 0x00100000 | 0x00100000 | 0x00100000 | 0x20100000 | 0x20100000 |
| PC_UNKNOWN_9E24 | 0x09e24 | 0x21fc7f00 | 0x21585600 | 0x01585600 | 0x01585600 | 0x01fc7f00 | 0x01fc7f00 |
| VFD_DBG_ECO_CNTL | 0x0a600 | 0x00000000 | 0x00008000 | 0x00008000 | 0x00008000 | 0x00000000 | 0x00000000 |
| SP_ISDB_CNTL | 0x0ae06 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_AE6A | 0x0ae6a | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x0ae6b | 0x00000080 | 0x00000080 | 0x00000080 | 0x00000080 | 0x00000080 | 0x00000080 |
| SP_HLSQ_DBG_ECO_CNTL_1 | 0x0ae73 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_HLSQ_MODE_CNTL | 0x0ab02 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_AB01 | 0x0ab01 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000001 | 0x00000001 |
| SP_UNKNOWN_AB22 | 0x0ab22 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_B310 | 0x0b310 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE2 | 0x00ce2 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE2+1 | 0x00ce3 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE4 | 0x00ce4 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE4+1 | 0x00ce5 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE6 | 0x00ce6 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| SP_UNKNOWN_0CE6+1 | 0x00ce7 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| GRAS_ROTATION_CNTL | 0x080a7 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| GRAS_DBG_ECO_CNTL | 0x08600 | 0x00000800 | 0x00004800 | 0x00004800 | 0x00004800 | 0x00000800 | 0x00000800 |
| RB_RBP_CNTL | 0x08e01 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | - | - |
| RB_UNKNOWN_8E79 | 0x08e79 | 0x00000000 | 0x00000000 | - | 0x00000000 | 0x00000000 | 0x00000000 |
| RB_LRZ_CNTL2 | 0x08899 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 | 0x00000000 |
| RB_CCU_DBG_ECO_CNTL | 0x08e06 | 0x02080000 | 0x02080000 | 0x02082000 | 0x02080000 | 0x00080000 | 0x00000000 |
| VPC_DBG_ECO_CNTL | 0x09600 | 0x02000000 | 0x02000000 | 0x02000000 | 0x02000000 | 0x02000000 | 0x02000000 |
| UCHE_UNKNOWN_0E12 | 0x00e12 | 0x03200000 | 0x00000000 | 0x40000000 | 0x00000000 | 0x03200000 | 0x03200000 |
| RB_DBG_ECO_CNTL | 0x08e04 | 0x00000000 | 0x00000000 | 0x00000001 | 0x00000001 | - | - |
| VPC_FLATSHADE_MODE_CNTL | 0x0960a | - | - | 0x00000001 | - | - | - |
| SP_PS_OUTPUT_CONST_CNTL | 0x0aa02 | - | - | 0x00000000 | - | - | - |
| SP_PS_OUTPUT_CONST_MASK | 0x0aa03 | - | - | 0x00000000 | - | - | - |

A740v3 uses the A740 column. A32 uses the A740 column except: TPL1_DBG_ECO_CNTL1 0x00000700, SP_CHICKEN_BITS_2 0x00430820,
UCHE_UNKNOWN_0E11 0x00000080, SP_DBG_ECO_CNTL 0x10000000, and RB_DBG_ECO_CNTL is not written (RB_RBP_CNTL is written last).

A702 writes PC_MODE_CNTL 0xf, PC_POWER_CNTL 0, VFD_POWER_CNTL 0, TPL1_DBG_ECO_CNTL 0x8000, GRAS_DBG_ECO_CNTL 0,
SP_CHICKEN_BITS 0x1400, SP_DBG_ECO_CNTL 0, HLSQ_DBG_ECO_CNTL 0x02000000, VPC_DBG_ECO_CNTL 0, UCHE_UNKNOWN_0E12 0x1,
RB_RBP_CNTL 0x1, RB_DBG_ECO_CNTL 0x100000.

User space adjusts three of these values before writing them: in TPL1_DBG_ECO_CNTL it sets LINEAR_MIPMAP_FALLBACK_IN_BLOCKS when
the chip supports it (all A7xx), in TPL1_DBG_ECO_CNTL1 it sets TP_UBWC_FLAG_HINT (bit 18) only on gen1 and X1-45/A740v3, in
SP_CHICKEN_BITS it sets EOLM_ENABLE on all A7xx, and on A750 it may set INDEPENDENT_ICACHE_MISS in SP_CHICKEN_BITS_2.

### 7.6 Command-buffer start state (user space)

Every command buffer on A7xx starts with:

1. `CP_THREAD_CONTROL` THREAD = BOTH.
2. Events CCU_INVALIDATE_COLOR (0x19), CCU_INVALIDATE_DEPTH (0x18), LRZ cache invalidate, CACHE_INVALIDATE7 (0x33) (through
   `CP_EVENT_WRITE7`), then `CP_WAIT_FOR_IDLE`.
3. `SP_UPDATE_CNTL` with every stage's state, UAV, shared-constant and bindless bits set (bindless mask 0xff on A7xx), then WFI.
4. The static registers: `RB_CCU_CNTL` (GMEM fast clear enable, concurrent resolve mode 2, concurrent unresolve mode FULL), the
   magic registers of section 7.5, GRAS LRZ quality lookup tables, `SP_NC_MODE_CNTL_2 = 0`, `SP_PERFCTR_SHADER_MASK = 0x3f`,
   `SP_MODE_CNTL` (constant demotion on, ISAM mode GL), `VFD_MODE_CNTL` (vertex and instance), `RB_MODE_CNTL = 0x10`,
   `GRAS_MODE_CNTL = 2`, `TPL1_MODE_CNTL`, `SP_REG_PROG_ID_3 = 0xfc`, border-colour bases, a BR-only write of
   `RB_UNKNOWN_8E09 = 7` guarded by `CP_COND_REG_EXEC` in THREAD_MODE with only BR set, the bicubic weight table (same five
   values as in section 7.3), the tessellation buffer sizes, and `SP_PS_CNTL_0 = 0` (clears a stale early-preamble bit).
5. `RB_CCU_CACHE_CNTL` for sysmem mode (section 11.4) and, on A750, the VPC attribute-buffer location.
6. `CP_BV_BR_COUNT_OPS` OP = PIPE_SET_BR_OFFSET with BR_OFFSET = number of visibility streams (how far BV may run ahead).
7. `CP_SET_AMBLE` with TYPE = BIN_PREAMBLE for BR, then `CP_THREAD_CONTROL` BV and a second BIN_PREAMBLE for BV, then BOTH;
   then a PREAMBLE and a POSTAMBLE amble (address 0 to clear them).

## 8. Firmware

### 8.1 SQE (CP) firmware

| Chip | File |
|---|---|
| A702 | `a702_sqe.fw` |
| A722 | `qcom/gen71700_sqe.fw` |
| A730 | `a730_sqe.fw` |
| A740 | `a740_sqe.fw` |
| X1-85 | `gen70500_sqe.fw` |
| X1-45 (0x43030c00) | `gen71500_sqe.fw` |
| A750 | `gen70900_sqe.fw` |

Load procedure: copy the file, without its first 4 bytes, into a GPU buffer that is mapped read-only for the GPU in the kernel
(global) address space, and write its address to `CP_SQE_INSTR_BASE`. The first dword of the file is not fetched by the CP and
carries no information: it is 0 in every A7xx and A702 image in linux-firmware, and neither mainline nor KGSL reads it. The second
dword (the first uploaded one) is the version NOP; KGSL records it as the firmware version (for a value whose low nibble is 0xa it
replaces bits 11:0 with bits 23:12 of file word 3). Its layout and the firmware IDs are in [AdrenoGmu.md](AdrenoGmu.md) section 8.2,
and the header words of every image are in the Vendor companion. A8xx images carry a context-record size table (magic 0x0added in
uploaded word 5); no A7xx image does, so the preemption record size comes from the per-chip table (section 18). The file is
a single image that implements BR, BV and LPAC. Its instruction set (the "afuc" QRisc ISA) is documented by Mesa's
`afuc` tools; the CP-internal register spaces it uses are listed in the Commands companion.

### 8.2 GMU firmware

| Chip | File |
|---|---|
| A722 | `qcom/gen71700_gmu.bin` |
| A730 | `gmu_gen70000.bin` |
| A740 | `gmu_gen70200.bin` |
| X1-85 | `gen70500_gmu.bin` |
| X1-45 | `gen71500_gmu.bin` |
| A750 | `gmu_gen70900.bin` |

The file is a sequence of blocks, each `{u32 addr; u32 size; u32 type; u32 value; u8 data[size]}` (little-endian, 16-byte
header, next block right after the data). For each block with nonzero size:

- `addr` in 0x00000000..0x00003fff (ITCM, 16 KiB): write the data to the GMU registers starting at `GMU_CM3_ITCM_START`
  (0x1b400) + (addr / 4).
- `addr` in 0x10004000..0x10007fff (DTCM, 16 KiB): write to `GMU_CM3_DTCM_START` (0x1c400) + ((addr - 0x10004000) / 4).
- Otherwise the address is a GMU virtual address inside one of the GMU buffers (instruction cache, data cache, dummy; section
  9.3): copy the data into that buffer at addr - buffer base. The reference only logs a block that fits none of them (address,
  size, first data byte) and continues loading; it does not fail the boot.

Block types (KGSL `kgsl_gmu_core.h`; confirmed by reading every A7xx image in linux-firmware, Vendor companion section 7):

| Type | Meaning | `value` |
|---|---|---|
| 0 | Data | unused |
| 1 | Preallocation request: the firmware expects GMU memory at `addr` | size in bytes |
| 2, 3 | Core firmware version, core device version | version |
| 4, 5 | Power firmware version, power device version | version |
| 6 | HFI version | version |
| 7 | Persistent preallocation request (kept across GMU reboots) | size in bytes |

Metadata blocks have size 0 and come before all data blocks. In the shipped images the data blocks' `type` and `value` hold the
filler bytes DE AD BE EF, not 0, so a loader must decide by `size`, not by `type`. Every A7xx image asks for: ITCM 0x0 (0x1dc bytes)
and 0x200, instruction-cache memory at 0x4000, 0x100000, 0x200000 and 0x300000, DTCM 0x10004000, 0x10007000 and 0x10007fdc, and two
persistent 4 KiB blocks at 0x60000000 and 0x60001000. KGSL allocates each requested range that is not in a TCM before loading (its GMU
map: ITCM 0..16 KiB, cached region 16 KiB..16 MiB, DTCM 0x10004000 + 16 KiB, uncached kernel region 0x60000000 + 512 MiB, extended
region 0xc0000000 + 512 MiB); mainline's fixed buffers (section 9.3) cover the same ranges. KGSL copies data blocks into memory
buffers only on the first boot but rewrites the TCM blocks on every boot, and treats a data block that fits no region as a fatal
error. After loading, `GMU_CORE_FW_VERSION`
(0x1d3f8) reports MAJOR[31:28], MINOR[27:16], STEP[15:0].

### 8.3 GMU chip ID

`GMU_GENERAL_10` must hold the chip ID in the GMU's own encoding. It is a per-chip constant where known: A722 0x07110000,
A740 0x07020100, X1-85 0x07050001, A750 0x07090100, X1-45 0x070f0000. A730 has none in the catalog; derive it from the GPU chip ID:
keep bits 31:16, put the minor number (bits 11:8) into bits 15:12 and the patch number (bits 3:0) into bits 11:8, leave bits 7:0
zero. For A730 (0x07030001) this gives 0x07030100.

### 8.4 Zap shader (secure firmware)

A signed firmware run in the secure world that switches the GPU out of secure mode at boot and is needed before the CP may
touch secure state. Files: A730 `a730_zap.mdt`, A740 `a740_zap.mdt`, A750 `gen70900_zap.mbn`, A702 `a702_zap.mbn`; board files
may override the name (`firmware-name`). Load procedure: load the MDT/MBN image into the reserved memory region named by the
`zap-shader` node, then ask the secure monitor (SCM) to authenticate and start it with peripheral ID 13 (GPU). This happens once
per boot; on later resumes the driver only asks the secure monitor to resume it. After the CP init, emit `CP_SET_SECURE_MODE`
with payload 0 to leave secure mode. If the platform has no zap shader (the X1-85, X1-45 and A722 catalog entries name none, and
laptops booted without Qualcomm's secure firmware cannot load one), write `RBBM_SECVID_TRUST_CNTL = 0` instead. A catalog entry without a zap name does not mean the SoC
has no zap shader: the board's `firmware-name` supplies it, and linux-firmware ships `qcom/eliza/gen71700_zap.mbn` (A722, used by
`eliza-mtp.dts`), `qcom/x1e80100/gen70500_zap.mbn` (X1-85) and `qcom/x1p42100/gen71500_zap.mbn` (X1-45). KGSL names a zap shader for
every A7xx target (Vendor companion).

### 8.5 Other firmware (AQE)

There is no PFP or separate LPAC image; the SQE file covers BR, BV and LPAC. A750 has an AQE image, `gen70900_aqe.fw`
(linux-firmware v0.23; `gen71300_aqe.fw` is a link to it), which mainline does not load for any A7xx chip. KGSL loads it on A750
(gen7_9_x) the same way as the SQE image (skip the first 4 bytes, GPU read-only buffer) and writes its address to
`CP_AQE_INSTR_BASE_0` (0x00b70, 64-bit) for AQE0, the coprocessor of BV, and, when LPAC is enabled, also to `CP_AQE_INSTR_BASE_1`
(0x00b72) for AQE1, the coprocessor of LPAC, before starting the SQE. It sets `CP_AQE_APRIV_CNTL` (0x00b78) bit 0 so AQE instruction
fetches are privileged, adds an AQE save area to the preemption record (KGSL dumps 112 KiB of it instead of 96 KiB in snapshots),
and gets AQE faults back from the GMU as distinct error keys. Debug registers: CP_AQE_ROQ_DBG_ADDR/DATA_0/1 (0x00ba8/0x00ba9,
0x00bac/0x00bad), CP_AQE_UCODE_DBG_ADDR/DATA_0/1 (0x00bb0/0x00bb1, 0x00bb4/0x00bb5), CP_AQE_STAT_ADDR/DATA_0/1 (0x00bb8/0x00bb9,
0x00bbc/0x00bbd). What work the AQE engines take over (KGSL only enables them with GMU hardware scheduling) is not documented.

## 9. Memory management

### 9.1 Address spaces

- Kernel (global) address space: mapped through TTBR1 of the GPU SMMU context bank. It starts at the greater of 16 MiB and the
  IOMMU aperture start. It holds the rings, the SQE firmware, memptrs, shadow, preemption records and other privileged buffers.
- Per-process address spaces: mapped through TTBR0 and switched by the CP. They start at 0x100000000 (4 GiB). Their size is the
  SMMU input address size for TTBR0 (typically 2^48 bytes; user space controls the lower 48 bits); without split page tables it
  is 4 GiB.
- The GPU address 0x1fffffffff000 (the UCHE trap base) must never be mapped: writes and reads that hit it are trapped by the
  UCHE (UCHE_TRAP_INTR). User space reads the value through a kernel parameter (section 17).
- GMEM is reachable by the shader at the GPU addresses `UCHE_GMEM_RANGE_MIN`..`MAX` (16 MiB upward on A740-family and A722,
  1 MiB upward on the others that set it); user space sees GMEM_BASE = 0 for this generation (section 17), meaning it addresses
  GMEM by offset.

### 9.2 Page tables

The GPU SMMU is an Arm MMU-500 using the AArch64 (LPAE, 4 KiB granule) format, with split TTBR0/TTBR1 configured by the SMMU
driver for the GPU's context bank (bit 48 of the input address selects TTBR1). The CP reprograms TTBR0 and the ASID for a new
process with `CP_SMMU_TABLE_UPDATE`. The ASID field is 16 bits wide; the context-bank field is written 0. The page-table walker
can use the system cache when the GPUHTW LLC slice is active and the SMMU is not coherent (outer write-back write-allocate
attributes on the walker).

### 9.3 GMU memory

The GMU runs in its own SMMU context (stream 5 on SM8550) with a 2 GiB virtual space (0 to 0x80000000):

| Buffer | Size | GMU address |
|---|---|---|
| Debug | 28 KiB | fixed at 0x60400000 |
| Dummy (scratch) | 16 KiB | fixed at 0x60000000 |
| Instruction cache | 16 MiB - 16 KiB | fixed at 0x00004000 |
| Log | 16 KiB | any free range in 0x60001000..0x80000000 |
| HFI queues | 16 KiB | any free range in 0x60001000..0x80000000 |

The dummy buffer covers the two persistent 4 KiB preallocation requests every A7xx GMU image makes at 0x60000000 and 0x60001000
(section 8.2); what the firmware keeps there is not documented. No A7xx image requests the debug buffer's range; mainline maps it
anyway. The firmware's own instruction-cache blocks are loaded into the 0x4000 buffer (section 8.2). Every buffer is mapped
write-combined on the CPU side and uncached for the GMU.

### 9.4 UBWC configuration

The SoC, not the GPU, defines the UBWC parameters: encoder version, highest bank bit (HBB) of the DDR address map, and which bank
swizzle levels are disabled. Values for the A7xx SoCs: SM8450, SM8550, SM8650, X1E80100 and X1P42100 use UBWC 4.0 with HBB 16;
QCM2290 (A702) has no UBWC and HBB 15; `eliza` (A722) uses UBWC 5.0 with HBB 15 (the table notes that LPDDR4 boards would need 14),
with no swizzle level disabled. KGSL's per-target table agrees: HBB 15 for A722, A720 and A710, 16 for the others (Vendor companion).

Derived values: `hbb = HBB - 13` (must be ≥ 0), `hbb_lo = hbb & 3`, `hbb_hi = hbb >> 2`; `ubwc_mode` = 1 only for UBWC 1.0;
`min_acc_len_64b` = 1 only for UBWC 1.0; `amsbc` = 1 for UBWC ≥ 3.0; `rgb565_pred` = 1 for UBWC ≥ 4.0; `l2dis` = 1 when level-2
swizzling is disabled (never for UBWC 1.0, flag-controlled for ≥ 4.0); `macrotile` = 1 (8-channel) for UBWC ≥ 3.1;
`uavflagprd_inv` = 2 on A7xx.

| Register | Offset | Value |
|---|---|---|
| RB_NC_MODE_CNTL | 0x08e08 | l2dis << 12 \| rgb565_pred << 11 \| hbb_hi << 10 \| amsbc << 4 \| min_acc_len_64b << 3 \| hbb_lo << 1 \| ubwc_mode |
| TPL1_NC_MODE_CNTL | 0x0b604 | l2dis << 6 \| hbb_hi << 4 \| min_acc_len_64b << 3 \| hbb_lo << 1 \| ubwc_mode |
| SP_NC_MODE_CNTL | 0x0ae02 | l2dis << 12 \| hbb_hi << 10 \| uavflagprd_inv << 4 \| min_acc_len_64b << 3 \| hbb_lo << 1 \| ubwc_mode |
| GRAS_NC_MODE_CNTL (per pipe, BR and BV) | 0x08602 | hbb_lo << 5 (field 8:5) |
| UCHE_MODE_CNTL | 0x00e01 | min_acc_len_64b << 23 \| hbb_lo << 21 |
| RBBM_NC_MODE_CNTL | 0x00534 | macrotile |

For UBWC 4.0 with HBB 16 (all supported A7xx except A702): hbb = 3, so RB_NC_MODE_CNTL = 0x0816 (rgb565_pred, amsbc, hbb_lo 3),
TPL1_NC_MODE_CNTL = 0x0006, SP_NC_MODE_CNTL = 0x0026, GRAS_NC_MODE_CNTL = 0x0060, UCHE_MODE_CNTL = 0x00600000,
RBBM_NC_MODE_CNTL = 1.

For UBWC 5.0 with HBB 15 (A722 on `eliza`): hbb = 2, hbb_lo = 2, hbb_hi = 0, so RB_NC_MODE_CNTL = 0x0814, TPL1_NC_MODE_CNTL = 0x0004,
SP_NC_MODE_CNTL = 0x0024, GRAS_NC_MODE_CNTL = 0x0040, UCHE_MODE_CNTL = 0x00400000, RBBM_NC_MODE_CNTL = 1.

KGSL writes the GRAS field (bits 8:5) with the whole `HBB - 13`, not only its low two bits; the values agree for HBB up to 16. It
sets AMSBC unconditionally and the RGB565 predictor only when the board's `qcom,ubwc-mode` says UBWC 4.0, and takes the minimum
access length from `qcom,min-access-length` (default 32 bytes).

### 9.5 System cache (LLC)

When the SoC has an LLCC with a GPU slice: activate the slice and the GPUHTW (page-table walker) slice, then program the GPU's
cache attributes with the GPU slice ID `scid` (5 bits):

- `GBIF_SCACHE_CNTL1` (0x03c02) = scid replicated into bits 29:25, 24:20, 19:15, 14:10, 9:5 and 4:0.
- `GBIF_SCACHE_CNTL0` (0x03c01) = scid << 10 \| BIT(8).

Deactivate the slices on suspend.

## 10. Command submission

### 10.1 Rings and memptrs

Up to four rings (one per priority level) when preemption is enabled, else one. Each ring is 32 KiB; its write pointer is in
dwords. A per-ring "memptrs" structure in kernel memory receives what the CP writes back:

| Offset | Size | Field |
|---|---|---|
| 0x0000 | 4 | `rptr`: BR read pointer (the CP writes it through CP_RB_RPTR_ADDR) |
| 0x0004 | 4 | `fence`: last completed sequence number |
| 0x0008 | 4 | `bv_rptr`: BV read pointer (through CP_BV_RB_RPTR_ADDR) |
| 0x000c | 4 | `bv_fence`: sequence number the BV pipe has finished |
| 0x0010 | 64 x 32 | `stats[64]`: per-submit {cpcycles_start, cpcycles_end, alwayson_start, alwayson_end}, 64-bit each |
| 0x0810 | 8 | `ttbr0`: page table currently installed by the CP |
| 0x0818 | 4 | `context_idr`: context sequence number of the installed page table |
| 0x081c | 4 | `perfcntr_fence` |

With hardware APRIV (all A7xx) the read pointer goes to a separate privileged "shadow" buffer (one dword per ring) instead of
memptrs.rptr; CP_RB_RPTR_ADDR points there.

### 10.2 CP initialization packet

After starting the SQE, the kernel submits on ring 0:

1. `CP_THREAD_CONTROL` with dword 0x08000000 (CONCURRENT_BIN_DISABLE, no thread bits).
2. `CP_ME_INIT` (opcode 0x48) with 7 dwords:

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x0000014b | Enabled fields: bit 0 multiple hardware contexts, bit 1 error detection, bit 3 set default reset state, bit 6 disable save/restore of performance counters, bit 8 register-initialization list |
| 1 | 0x00000003 | Multiple hardware contexts: enable (value of the bit-0 field) |
| 2 | 0x20000000 | Error detection: enable hardware fault detection (value of the bit-1 field) |
| 3 | 0x00000002 | Operation mode (value of the bit-6 field): bit 1 = do not save and restore performance counters across preemption (KGSL `adreno_a6xx.c` sets the same value under that name) |
| 4 | low 32 bits of the power-up list address | Register-initialization list (bit-8 field) |
| 5 | high 32 bits of the power-up list address | |
| 6 | 0x80000000 | Register-initialization list: bit 31 tells the CP that the list has the lock header and a dynamic part of (pipe, register, value) triplets (section 10.5) (KGSL `adreno_gen7.c`) |

A702 uses the A6xx form: 8 dwords 0x2f, 3, 0x20000000, 0, 0, 0, 0, 0.

The enable bits of dword 0 (names from KGSL `adreno_a6xx.c` and `adreno_gen7.c`). Each set bit appends its value dwords, in bit
order:

| Bit | Field | Value dwords |
|---|---|---|
| 0 | Multiple hardware contexts may run at once (clear: serialize them) | 1: the drivers write 3 |
| 1 | Error detection (register-protection mode) | 1: 0x20000000 |
| 2 | Header dump (KGSL: reserved) | 2: address and enable/size, KGSL writes 0, 0 on A6xx; not used on A7xx |
| 3 | Default reset state for the pipes | none |
| 4 | Draw-call filter range | not used by any driver; the dword count is not documented |
| 5 | Microcode workaround mask | 1: KGSL writes 0 on A6xx; not used on A7xx |
| 6 | Operation mode | 1: bit 1 = no performance-counter save/restore across preemption |
| 7 | Register-initialization list without the lock | not used on A6xx or A7xx; the dword count is not documented |
| 8 | Register-initialization list with the lock header | 3: address low, address high, length/flags word (bit 31 = dynamic part holds triplets) |
| 11 | Disable DMS (A7xx; the CP enables DMS by default) | none |

KGSL sends the same 7 dwords as mainline, after the same CP_THREAD_CONTROL 0x08000000, and adds bit 11 (dword 0 = 0x94b) when DMS
is off, which includes every target without the DMS feature (A730, A725, A710, A720, A722). Mainline never sets bit 11, so on
those chips the CP leaves DMS enabled. KGSL targets with the DMS feature that use GMU scheduling also enable HFI feature 27 (DMS)
at HFI start (`adreno_gen7_hwsched_hfi.c`). What DMS does is not documented in any source read.

Then wait for the ring to drain and the GPU to go idle (1 s timeout).

### 10.3 Submission packet sequence

For each submission (one or more indirect buffers) the kernel writes to the ring:

1. `CP_THREAD_CONTROL` = SYNC_THREADS \| BR (0x80000001).
2. Page-table switch if the process changed (section 10.4).
3. If more than one ring: `CP_SET_PSEUDO_REG` and `CP_SET_AMBLE` (section 10.6).
4. Statistics: `CP_REG_TO_MEM` of RBBM_PERFCTR_CP(0) (0x00300) and CP_ALWAYS_ON_CONTEXT (0x00982), each 64-bit (CNT = 2,
   64B flag), to stats[n].cpcycles_start and alwayson_start.
5. `CP_THREAD_CONTROL` = BOTH (3).
6. `CP_SET_MARKER` = 0x101 (IFPC_MODE = DISABLE): the GMU may not collapse GX while the submit runs.
7. If preemption is enabled: `CP_SET_MARKER` = 0x00d (render mode RM6_IB1LIST_START).
8. One `CP_INDIRECT_BUFFER` (opcode 0x3f) per command buffer: address low, address high, size in dwords (bits 19:0). A
   context-restore buffer is skipped if the same context ran last.
9. If preemption is enabled: `CP_SET_MARKER` = 0x00e (RM6_IB1LIST_END).
10. Statistics again (cpcycles_end, alwayson_end).
11. PKT4 `CP_SCRATCH(2)` = sequence number.
12. `CP_THREAD_CONTROL` = BR; `CP_EVENT_WRITE` CCU_INVALIDATE_DEPTH (0x18); `CP_EVENT_WRITE` CCU_INVALIDATE_COLOR (0x19).
13. `CP_THREAD_CONTROL` = BV; `CP_EVENT_WRITE7` with dword 0 = 0x08000031 (event 0x31 CACHE_CLEAN, WRITE_ENABLED), address =
    memptrs.bv_fence, payload = sequence number.
14. `CP_THREAD_CONTROL` = BR; `CP_WAIT_TIMESTAMP` with dword 0 = 0 (32-bit compare, RAM), address = memptrs.bv_fence, value =
    sequence number: BR waits until BV has finished this submission.
15. `CP_EVENT_WRITE7` with dword 0 = 0x88000031 (CACHE_CLEAN, WRITE_ENABLED, IRQ), address = memptrs.fence, payload = sequence
    number. This raises CP_CACHE_FLUSH_TS when the write lands.
16. `CP_THREAD_CONTROL` = BOTH; `CP_SET_MARKER` = 0x100 (IFPC enable).
17. If more than one ring: `CP_CONTEXT_SWITCH_YIELD` with 4 dwords 0, 0, 1, 0, a point where the CP may switch to a pending
    higher-priority ring. Fields (KGSL `adreno_gen7_ringbuffer.c`, `adreno_a5xx_ringbuffer.c`): dwords 0-1 an address the CP
    writes when it yields (0 = no write), dword 2 the value written there, dword 3 = 1 to raise an interrupt when the yield
    completes (A5xx drivers send 1). Both A7xx drivers send 0 in dword 3 and rely on the CP_SW interrupt for completion of a
host-triggered switch (section 10.6). KGSL sends the same
0, 0, 1, 0, preceded by a `CP_MEM_WRITE` of two zero dwords to the ring's preemption scratch slot and by CP_THREAD_CONTROL
BOTH (0x00000003) (`gen7_preemption_post_ibsubmit`).
18. Write the new write pointer to `CP_RB_WPTR` with a fenced write (section 6.2, status bit 0). When the ring being written is
    not the current ring (preemption pending), only record the write pointer; the preemption code writes it.

### 10.4 Page-table switch

Emitted at the start of a submit when the process's TTBR0 differs from what the ring last installed:

1. `CP_WAIT_TIMESTAMP` dword 0 = 0, address = memptrs.fence, value = sequence number - 1: wait until the previous submission has
   completed (so its memory accesses are done before the switch).
2. `CP_THREAD_CONTROL` = SYNC_THREADS \| BOTH.
3. `CP_RESET_CONTEXT_STATE` = CLEAR_ON_CHIP_TS \| CLEAR_RESOURCE_TABLE \| CLEAR_BV_BR_COUNTER \| RESET_GLOBAL_LOCAL_TS (0xf).
4. `CP_THREAD_CONTROL` = SYNC_THREADS \| BOTH.
5. `CP_EVENT_WRITE` 0x26 (LRZ cache flush).
6. `CP_THREAD_CONTROL` = SYNC_THREADS \| BR.
7. Unless system profiling is active: PKT4 `RBBM_PERFCTR_SRAM_INIT_CMD` = 1 (clear counters so a process cannot read another's).
8. `CP_SMMU_TABLE_UPDATE`: TTBR0 low; TTBR0 bits 47:32 \| ASID << 16; CONTEXTIDR 0; CONTEXTBANK 0.
9. `CP_MEM_WRITE` to memptrs.ttbr0: TTBR0 (64-bit) and the context sequence number (memptrs.context_idr).
10. `CP_THREAD_CONTROL` = SYNC_THREADS \| BR.
11. `CP_EVENT_WRITE` 0x31 (on A7xx: CACHE_CLEAN; the kernel names it CACHE_INVALIDATE).
12. Unless system profiling is active: `CP_WAIT_REG_MEM` FUNCTION = WRITE_EQ (3), POLL = register, address =
    RBBM_PERFCTR_SRAM_INIT_STATUS (0x0050f), reference 1, mask 1, delay 0.

There is no `CP_SET_PROTECTED_MODE` toggling on A7xx around the table update (A6xx needs it).

### 10.5 Power-up register list (IFPC and preemption)

When GX powers up after IFPC or a preemption with SKIP_SAVE_RESTORE, the CP restores non-context registers from a list in
kernel memory whose address is given in CP_ME_INIT. Layout (two pages):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | gpu_req |
| 0x04 | 4 | cpu_req |
| 0x08 | 4 | turn |
| 0x0c | 1 | ifpc_list_len: number of (register, value) pairs in the IFPC list |
| 0x0d | 1 | preemption_list_len: number of pairs in the preemption list |
| 0x0e | 2 | dynamic_list_len: number of (pipe, register, value) triplets |
| 0x10 | ... | the lists, as dwords: IFPC pairs, then preemption pairs, then dynamic triplets |

The three lock words implement a CPU/GPU mutual-exclusion lock of Peterson's form (KGSL `kgsl_util.c` `kgsl_hwlock`,
`kgsl_hwunlock`; mainline only zeroes them because it fills the list before the CP starts). To change the list while the CP may
be reading it (KGSL does this when it adds or removes a dynamic entry at run time):

1. Write `cpu_req = 1`, then a write barrier.
2. Write `turn = 0`, then a full barrier.
3. Spin while `gpu_req != 0` and `turn == 0`; give up after 1 s (the lock is not taken, `-EBUSY`).
4. Edit the list.
5. Write barrier, then `cpu_req = 0`.

The CP's half lives in the SQE firmware and is not documented; Peterson's scheme implies it sets `gpu_req` and `turn = 1`. In KGSL's layout the bytes after the lock words are a union:
either the three length fields above, or `list_length` (u16 at 0x0c) and `list_offset` (u16 at 0x0e) for its A6xx form, where
the last list dword is at byte 16 + 4 x (list_length - 1) and the preemption-only part starts at byte 16 + 4 x list_offset
(KGSL `kgsl_util.h`). The kernel fills the list after its own init writes, each entry being the register offset followed by the value just
programmed:

- IFPC list (A750 and X1-85 only): TPL1_BICUBIC_WEIGHTS_TABLE(0..4), RBBM_PERFCTR_CNTL, TPL1_NC_MODE_CNTL, SP_NC_MODE_CNTL,
  CP_DBG_ECO_CNTL, CP_PROTECT_CNTL, CP_PROTECT(0..47).
- Preemption list (all A7xx): UCHE_TRAP_BASE (2 dwords), UCHE_WRITE_THRU_BASE (2), UCHE_GMEM_RANGE_MIN (2),
  UCHE_GMEM_RANGE_MAX (2), UCHE_CACHE_WAYS, UCHE_MODE_CNTL, RB_NC_MODE_CNTL, RB_CMP_DBG_ECO_CNTL,
  RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE (0x08e50), UCHE_GBIF_GX_CONFIG, UCHE_CLIENT_PF, TPL1_DBG_ECO_CNTL1.
- Dynamic list (all A7xx): GRAS_NC_MODE_CNTL for PIPE_BR and PIPE_BV, each triplet `(PIPE(p) << 12, 0x08602, value)` where the
  first dword is a `CP_APERTURE_CNTL_HOST` value and the value was read back with that aperture set.

KGSL's lists differ (all lists in the Vendor companion section 6): its IFPC list is used on every A7xx target with IFPC (not only
A750 and X1-85), holds TPL1_NC_MODE_CNTL, SP_NC_MODE_CNTL (not on the gen7_0_x family or the chips without concurrent binning, which keep it in their preemption list), CP_DBG_ECO_CNTL, CP_PROTECT_CNTL,
CP_LPAC_PROTECT_CNTL and all 48 CP_PROTECT registers, plus the four bicubic tables on A750, SP_CHICKEN_BITS_2 and
SP_LPAC_CHICKEN_BITS_2 on the A740 family with LPAC, and any CoreSight trace registers in use. Its preemption list drops
TPL1_DBG_ECO_CNTL1 and adds SP_NC_MODE_CNTL on the A730 family, and on chips without concurrent binning carries GRAS_NC_MODE_CNTL,
RB_CMP_DBG_ECO_CNTL and SP_NC_MODE_CNTL as plain pairs with no dynamic part. On concurrent-binning chips its dynamic list has
GRAS_NC_MODE_CNTL for BV and BR and RB_CMP_DBG_ECO_CNTL for BR.

Performance-counter selects programmed by the host are appended to the dynamic list as further triplets so that they survive
IFPC.

### 10.6 Preemption

Enabled when the chip has the PREEMPTION quirk (all GMU-based A7xx) and four rings are created. Per ring the kernel allocates:

- A preemption record of exactly `preempt_record_size` bytes (section 18; 4192 KiB when the catalog gives none), privileged.
  No separate counter area is allocated: the header's `counter` field is 0. Header:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | magic = 0xAE399D6E |
| 0x04 | 4 | info |
| 0x08 | 4 | errno |
| 0x0c | 4 | data |
| 0x10 | 4 | cntl = the CP_RB_CNTL value (0x20c) |
| 0x14 | 4 | rptr |
| 0x18 | 4 | wptr |
| 0x1c | 4 | padding |
| 0x20 | 8 | rptr_addr = the ring's read-pointer shadow address |
| 0x28 | 8 | rbase = ring base |
| 0x30 | 8 | counter = 0 (GPU address of counter storage; unused by the reference) |
| 0x38 | 8 | bv_rptr_addr = memptrs.bv_rptr address |

Field behaviour (KGSL `adreno_gen7.h`): `info` is written by the CP (usually non-zero) and must be 0 at init; `errno` is 0 and
the CP stores an error code there if the preemption fails; `data` receives the DATA field of the `CP_CONTEXT_SWITCH_YIELD` or
`CP_SET_MARKER` packet at which the ring was switched out; `cntl`, `rptr`, `wptr`, `rptr_addr`, `rbase` and `bv_rptr_addr` are saved
and restored by the CP and must be initialized; `counter` points to a preemption counter.

The rest of the record is the CP's save area for GMEM and on-chip state. Its internal layout is not documented. KGSL's snapshot
code shows its start: 48 KiB of BR state followed by 48 KiB of BV state, and on A750 a further 16 KiB of AQE state. KGSL also
allocates, per ring, a second record of the same size in secure memory (used while the ring runs in secure mode) and a 4 KiB
performance-counter save area pointed to by the `COUNTER` pseudo register, which mainline leaves 0 because it disables
counter save/restore in CP_ME_INIT dword 3.

- An SMMU info record of 4096 bytes, GPU read-only: magic 0x241350d5 at 0x00, padding, ttbr0 (64-bit) at 0x08, asid at 0x10,
  context_idr at 0x14, context_bank at 0x18. Initialized with the global page table and asid 0xdecafbad.

Hardware init: zero the records and fill their headers; write `CP_CONTEXT_SWITCH_SMMU_INFO = 0`; write
`RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE = 1`.

Preemption start (after CP init, ring 0): `CP_SET_PROTECTED_MODE 0`, then `CP_SET_PSEUDO_REG` (below), then
`CP_CONTEXT_SWITCH_YIELD` 0, 0, 1, 0, then a fenced write of the write pointer.

`CP_SET_PSEUDO_REG` payload (12 dwords, triplets of register id, low, high): SMMU_INFO (0) 0, 0; NON_SECURE_SAVE_ADDR (1) the
record address; NON_PRIV_SAVE_ADDR (3) 0, 0; COUNTER (4) 0, 0. It is followed by `CP_SET_AMBLE` with the postamble address and
dword 2 = DWORDS(postamble length) \| TYPE(KMD_AMBLE_TYPE = 3) << 20. The postamble clears the counters of the preempted process:
`CP_REG_RMW` of RBBM_PERFCTR_SRAM_INIT_CMD (mask 0, or 1) and `CP_WAIT_REG_MEM` EQ on RBBM_PERFCTR_SRAM_INIT_STATUS bit 0. To
disable it while system profiling, overwrite its first dword with a `CP_NOP` covering its length.

Triggering a switch (host, when a higher-priority ring has work):

1. Pick the highest-priority ring whose read pointer differs from its write pointer.
2. Write that ring's SMMU info record (ttbr0, context_idr of its current process) and its record's wptr.
3. `GMU_PWR_COL_PREEMPT_KEEPALIVE = 1`.
4. Fenced 64-bit writes (status bit 1): `CP_CONTEXT_SWITCH_SMMU_INFO` = that ring's SMMU info address,
   `CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR` = that ring's record address.
5. Arm a 10-second watchdog.
6. Fenced write (status bit 1) `CP_CONTEXT_SWITCH_CNTL` = LEVEL(1) \| USES_GMEM \| SKIP_SAVE_RESTORE \| STOP = 0x341.

Completion is signalled by the CP_SW interrupt. In the handler, ignore the interrupt unless a switch is in flight (state
TRIGGERED, moved atomically to PENDING); cancel the watchdog; if `CP_CONTEXT_SWITCH_CNTL.STOP` still reads 1 the switch failed
(mark it faulted, treat as a hang and recover); otherwise make the new ring current, write its saved write pointer (fenced), return
the state to idle, write `GMU_PWR_COL_PREEMPT_KEEPALIVE = 0`, and then run the trigger check again: a request that arrived while
this switch was in flight was skipped and would otherwise wait for the next submission or retirement, which can deadlock.
The trigger check also runs after each CACHE_FLUSH_TS retirement interrupt (section 14.1). If the watchdog fires first, the switch
is treated as a hang (recovery, section 15.9).

### 10.7 GMU hardware scheduling and LPAC (KGSL only)

Mainline always submits through host rings. KGSL on A740, A740v3, A750 and A735 (the hwsched targets in the Vendor companion)
instead hands command buffers to the GMU, which owns the rings, preemption and timestamps (`adreno_gen7_hwsched.c`,
`adreno_hfi.h`):

1. Each context is registered with `H2F_MSG_REGISTER_CONTEXT` (128): context id, flags, page-table base (64-bit), context id
   register value, SMMU context bank.
2. A submission is `H2F_MSG_ISSUE_CMD` (130) on a per-priority dispatch queue: header, context id, flags, timestamp, a profiling
   buffer address (64-bit), the number of IBs, and either the IB list inline (address 64-bit, size dwords per IB) or a GMU address of
   a larger list.
3. The GMU reports retirement with `F2H_MSG_TS_RETIRE` (133) and faults with `F2H_MSG_CONTEXT_BAD` (150); external fences can be
   handed over with `H2F_MSG_HW_FENCE_INFO` (151) and `H2F_MSG_ISSUE_SYNCOBJ` (152).
4. LPAC work goes the same way with `H2F_MSG_ISSUE_LPAC_CMD_RAW` (135) after the host enables HFI feature 24 (LPAC) and gives the
   GMU a non-secure LPAC private save area (memory kind `CSW_LPAC_PRIV_NON_SECURE`). Only contexts created with the LPAC flag go
   there; secure LPAC contexts are refused.

The host side of LPAC that the hardware needs regardless of the scheduler: `CP_LPAC_APRIV_CNTL` (privileged fetches),
`CP_LPAC_PROTECT_CNTL` (the protect table applies to LPAC too), `SP_LPAC_CHICKEN_BITS_2 = BIT(4)` on the A740 family,
`UCHE_DBG_CNTL_1` bit 30, `CP_LPAC_CHICKEN_DBG = 1` where KGSL disables instruction-cache prefetch, and the LPAC interrupt
bits of `CP_INTERRUPT_STATUS`. A host-ring LPAC submission path (`CP_LPAC_RB_BASE` and friends) is declared in the database but no
driver programs it; its start-up sequence is not documented.

## 11. Rendering and compute state

The 3D state (render passes, GMEM, binning, LRZ, draw states) follows [AdrenoA6xx.md](AdrenoA6xx.md); the packet and register
layouts are in the companions. This section covers what A7xx changes.

### 11.1 CP_THREAD_CONTROL

Payload dword: THREAD[1:0] (1 = BR, 2 = BV, 3 = both), CONCURRENT_BIN_DISABLE[27], SYNC_THREADS[31]. Packets after it go to the
selected pipes. SYNC_THREADS makes the pipes wait for each other at this
point before the selected ones go on; KGSL uses it so that BV cannot race ahead of BR. KGSL's uses (`adreno_gen7_ringbuffer.c`):
SYNC | BR after a page-table switch, so BV does not fetch with the new tables while BR is still switching; SYNC | BOTH before a
context reset; SYNC | CONCURRENT_BIN_DISABLE before entering secure mode and SYNC alone after leaving it. The exact hardware
condition (whether BV waits for BR to reach the packet or both drain) is not documented. CONCURRENT_BIN_DISABLE makes BV and BR run in lockstep (the binning
pass completes before rendering starts).

### 11.2 Concurrent binning

In a tiled render pass the BV pipe executes the binning pass (render mode RM6_BIN_VISIBILITY, VSC writing visibility streams) and
the BR pipe executes the per-bin render passes. With concurrent binning BV may run the binning pass of a later render pass while
BR still renders an earlier one, limited by the BR offset set with `CP_BV_BR_COUNT_OPS` PIPE_SET_BR_OFFSET (user space sets it to
the number of visibility-stream buffers it rotates through, so BV never overwrites a stream BR still reads).

Protocol used by user space for each render pass:

1. With THREAD = BOTH, increment the shared timestamp: `CP_MODIFY_TIMESTAMP` OP = ADD_LOCAL, ADD = 1.
2. Decide whether this render pass may bin concurrently and set predicate bit 2 ("CB enabled") with `CP_REG_TEST`
   PRED_UPDATE: dword 0 = PRED_UPDATE \| SKIP_WAIT_FOR_ME, dword 1 = mask, dword 2 = value.
3. Switch to BV and wait until the on-chip "resource list overflow" slot reads 0.
4. Compare the BR and BV on-chip timestamps (`CP_COND_REG_EXEC` REG_COMPARE with ONCHIP_MEM) to decide whether BV is too far
   ahead; if so, fall back.
5. If enabled: BV runs `CP_BV_BR_COUNT_OPS` PIPE_BV_WAIT_FOR_BR, then the binning pass, then writes its timestamp. BR waits with
   `CP_BV_BR_COUNT_OPS` PIPE_BR_WAIT_FOR_BV before rendering the bins.
6. If disabled: `CP_THREAD_CONTROL` = BR \| CONCURRENT_BIN_DISABLE and the binning runs in order.

User space disables concurrent binning for a render pass when transform feedback or primitive-generated or vertex-statistics
queries are active, when hardware binning is not used, when LRZ fast clear is unavailable or only partly covers the target, or
by configuration.

Barriers between BR and BV use on-chip values and `CP_WAIT_REG_MEM` with POLL = ON_CHIP (3), not `CP_WAIT_TIMESTAMP` on BV:
waiting on a timestamp in the BV pipe deadlocks with preemption in released firmware (a firmware bug reported by Mesa).

### 11.3 On-chip memory and timestamps

The CP has 16 dwords of on-chip memory addressable by `CP_EVENT_WRITE7` (WRITE_DST = ONCHIP, ONCHIP_ADDR), `CP_WAIT_TIMESTAMP`
(WAIT_DST = ONCHIP), `CP_MEM_TO_OC_MEM`, `CP_REG_TEST` (SOURCE = OC_MEM) and `CP_COND_REG_EXEC` (ONCHIP_MEM). Slots 0 to 7 are
shared between BR and BV; slots 8 to 15 are private to each pipe. The kernel clears them with `CP_RESET_CONTEXT_STATE`
CLEAR_ON_CHIP_TS at every page-table switch. Mesa's slot assignment (a software convention, not hardware): 0 BR concurrent-binning
timestamp, 1 BV concurrent-binning timestamp, 2 BV determination finished, 3 BV disabled, 4 barrier, 5 resource-list overflow,
6 BR RB_DONE, 7 BV RB_DONE.

Each pipe also keeps a "global" and a "local" timestamp; `CP_MODIFY_TIMESTAMP` adds to or clears them and `CP_EVENT_WRITE7` with
WRITE_SRC = TIMESTAMP_SUM writes global + local; `CP_WAIT_TIMESTAMP` with TS_WAIT_GE_TIMESTAMP_SUM waits for it. KGSL clears both on
every context switch with `CP_RESET_CONTEXT_STATE` (RESET_GLOBAL_LOCAL_TS | CLEAR_BV_BR_COUNTER | CLEAR_RESOURCE_TABLE |
CLEAR_ON_CHIP_TS), as mainline does. Which events advance the global and the local counter is not documented outside Mesa's use
(section 19).

### 11.4 CCU and GMEM carve-outs

`RB_CCU_CNTL` (0x08e07) on A7xx holds only GMEM_FAST_CLEAR_DISABLE[0], CONCURRENT_RESOLVE_MODE[3:2] and
CONCURRENT_UNRESOLVE_MODE[6:5]; it needs a WFI before it takes effect. The per-render-pass part moved to `RB_CCU_CACHE_CNTL`
(0x088e5): DEPTH_OFFSET_HI[0], COLOR_OFFSET_HI[2], DEPTH_CACHE_SIZE[11:10], DEPTH_OFFSET[20:12] (offset >> 12), COLOR_CACHE_SIZE
[22:21], COLOR_OFFSET[31:23] (offset >> 12); offset bits above 21 go into the _HI bits. Cache size enum: 0 FULL, 1 HALF, 2 QUARTER,
3 EIGHTH. Changing it only needs CCU clean and invalidate events, not a WFI.

Carve-outs (both computed from the chip's CCU count):

- Sysmem rendering: depth CCU at GMEM offset 0 with size num_ccu x 256 KiB; color CCU right after it, size num_ccu x 64 KiB; on
  A750 the vertex-attribute buffer after the color CCU, size 0x20000 per CCU (written to `VPC_ATTR_BUF_GMEM_SIZE`,
  `VPC_ATTR_BUF_GMEM_BASE`, `PC_ATTR_BUF_GMEM_SIZE`).
- GMEM rendering: on A750 the attribute buffer at the end of GMEM (num_ccu x 0xc000); then the color CCU below it with an eighth of
  the sysmem color size; the depth CCU below that with an eighth of the sysmem depth size. The space below is free for tiles.
  On the other A7xx the color CCU is at the end of GMEM.

### 11.5 Compute

Compute uses the BR pipe (`CP_EXEC_CS`, `CP_EXEC_CS_INDIRECT`) as on A6xx; LPAC is not used by the open drivers. Shared memory
per workgroup is 32 KiB; the compute local-buffer size is 40 KiB (A7xx). The early-preamble and scalar-ALU features are shader
features (see [Ir3ShaderIsa.md](Ir3ShaderIsa.md)).

## 12. Display

The GPU has no display engine. Scan-out is done by the SoC's display processor, see [DisplayMdpDpu.md](DisplayMdpDpu.md). Buffers
shared with it must use the same UBWC parameters (section 9.4).

## 13. Video and other engines

None in the GPU block. Video decode and encode are separate SoC engines (Venus/Iris), not covered here. The A7xx GPU has no copy
engine; copies are blits (`CP_BLIT`, A2D registers) or compute.

## 14. Interrupts

### 14.1 GPU interrupt (RBBM)

`RBBM_INT_0_STATUS` (0x00201), `RBBM_INT_0_MASK` (0x00038), `RBBM_INT_CLEAR_CMD` (0x00037) share this layout on A7xx:

| Bit | Name | Kernel action |
|---|---|---|
| 0 | RBBM_GPU_IDLE | not enabled |
| 1 | CP_AHB_ERROR | enabled, logged (AHB bus error). Only the AHB_ERROR bit of `CP_INTERRUPT_STATUS` (section 14.2) is ignored on A7xx |
| 4, 5 | CP_IPC_INTR_0, CP_IPC_INTR_1 | not enabled |
| 6 | RBBM_ATB_ASYNCFIFO_OVERFLOW | enabled, logged |
| 7 | RBBM_GPC_ERROR | enabled; no handler (cleared and ignored) |
| 8 | CP_SW | enabled: preemption completion (section 10.6) |
| 9 | CP_HW_ERROR | enabled: decode CP_INTERRUPT_STATUS (section 14.2) |
| 10, 11, 12 | CP_CCU_FLUSH_DEPTH_TS, CP_CCU_FLUSH_COLOR_TS, CP_CCU_RESOLVE_TS | not enabled |
| 13, 14 | CP_IB2, CP_IB1 | not enabled |
| 15 | PM4CPINTERRUPT | enabled; no handler (cleared and ignored) |
| 16 | PM4CPINTERRUPTLPAC | not enabled |
| 17 | CP_RB_DONE_TS | enabled; no handler (cleared and ignored) |
| 18 | CP_WT_DONE_TS | not enabled |
| 20 | CP_CACHE_FLUSH_TS | enabled: a submit's fence was written; retire submissions, then check for preemption |
| 21 | CP_CACHE_FLUSH_TS_LPAC | not enabled |
| 22 | RBBM_ATB_BUS_OVERFLOW | enabled, logged |
| 23 | RBBM_HANG_DETECT | enabled: if `RBBM_STATUS3` SMMU_STALLED_ON_FAULT (bit 24) is set, do nothing (the SMMU fault handler reports it). Otherwise log the CP state, stop the software hang-check timer, write `RBBM_INT_0_MASK = 0` (so recovery is not triggered again) and start recovery (section 15.9) |
| 24 | UCHE_OOB_ACCESS | enabled, logged |
| 25 | UCHE_TRAP_INTR | enabled; no handler (cleared and ignored) |
| 26, 27 | DEBBUS_INTR_0, DEBBUS_INTR_1 | not enabled |
| 28 | TSBWRITEERROR | enabled; no handler (cleared and ignored) |
| 29 | SWFUSEVIOLATION | enabled: read RBBM_SW_FUSE_INT_STATUS, write RBBM_SW_FUSE_INT_MASK = 0; if the status shows RAYTRACING or LPAC use, recover |
| 30, 31 | ISDB_CPU_IRQ, ISDB_UNDER_DEBUG | not enabled |

Mask value written on A7xx: bits 1, 6, 7, 8, 9, 15, 17, 20, 22, 23, 24, 25, 28 and 29, which is 0x33d283c2.

A702 writes the A6xx mask instead (see [AdrenoA6xx.md](AdrenoA6xx.md)).

Handler sequence:

1. `GMU_GMU_PWR_COL_KEEPALIVE = 1` (skipped on A702, which has no GMU).
2. Poll `GMU_AO_AHB_FENCE_CTRL` until 0 (1 µs interval, 100 µs timeout). On timeout, log `GMU_RBBM_INT_UNMASKED_STATUS` and
   leave the handler without reading or clearing the status (go to step 5): the register file may be collapsed.
3. Read `RBBM_INT_0_STATUS`; write the same value to `RBBM_INT_CLEAR_CMD`.
4. Handle the bits in this order: HANG_DETECT, CP_AHB_ERROR, CP_HW_ERROR, ATB_ASYNCFIFO_OVERFLOW, ATB_BUS_OVERFLOW,
   UCHE_OOB_ACCESS, SWFUSEVIOLATION, CP_CACHE_FLUSH_TS (retire completed submissions, then run the preemption trigger check),
   CP_SW (preemption completion). The other enabled bits are only cleared. A debug option of the reference masks everything but
   CP_CACHE_FLUSH_TS to stop an interrupt storm.
5. `GMU_GMU_PWR_COL_KEEPALIVE = 0`.

### 14.2 CP hardware errors

On CP_HW_ERROR read `CP_INTERRUPT_STATUS`:

- OPCODE_ERROR: write `CP_SQE_STAT_ADDR = 1`, read `CP_SQE_STAT_DATA`: the offending opcode.
- UCODE_ERROR: firmware fault.
- HW_FAULT_ERROR: read `CP_HW_FAULT`.
- REGISTER_PROTECTION_ERROR: read `CP_PROTECT_STATUS`: ADDR[17:0] = register, READ[20] = it was a read.
- VSD_PARITY_ERROR, ILLEGAL_INSTR_ERROR: report.
- AHB_ERROR is not reported on A7xx.

### 14.3 SMMU faults

The SMMU context fault gives FSYNR1; bits 7:0 identify the requesting block:

| ID | Block |
|---|---|
| 0 | CP |
| 1, 2, 3, 8 | UCHE (3: client given by UCHE_CLIENT_PF; 8: LPAC; 2 also catches other LPAC clients) |
| 4 | CCU |
| 5 | Flag cache |
| 6 | CDP prefetch |
| 7 | GMU |

For ID 3, `UCHE_CLIENT_PF & 0x7f` indexes: 0 BR_VFD, 1 BR_SP, 2 BR_VSC, 3 BR_VPC, 4 BR_HLSQ, 5 BR_PC, 6 BR_LRZ, 7 BR_TP, 8 BV_VFD,
9 BV_SP, 10 BV_VSC, 11 BV_VPC, 12 BV_HLSQ, 13 BV_PC, 14 BV_LRZ, 15 BV_TP; bit 3 thus selects BV. For ID 8 the same field indexes
LPAC clients: 1 SP, 4 HLSQ, 7 TP. When the fault arrives, `CP_SCRATCH(4..7)` hold values the command stream left for debugging.

### 14.4 GMU interrupts

- `gmu` interrupt: read `GMU_AO_HOST_INTERRUPT_STATUS` and write the value read to `GMU_AO_HOST_INTERRUPT_CLR` first. Then
  WDOG_BITE[0] (GMU watchdog: mark the GMU hung and recover), FENCE_ERR[3] (a fenced access failed: log `GMU_AHB_FENCE_STATUS`),
  HOST_AHB_BUS_ERROR[5] (log).
- `hfi` interrupt: read `GMU_GMU2HOST_INTR_INFO` and write the value to `GMU_GMU2HOST_INTR_CLR`. MSGQ[0] means the message queue
  has data (masked; replies are polled), CM3_FAULT[23] a GMU firmware crash (mark the GMU hung and recover). See
  [AdrenoGmu.md](AdrenoGmu.md).

## 15. Power, clocks, thermal, reset

### 15.1 Power domains and states

CX holds the GMU, RBBM-AO and the interfaces; GX holds the GPU core. States:

- Active: GX on.
- IFPC (X1-85 and A750 by default): the GMU collapses GX between submissions after the IFPC hysteresis (300 µs) when
  `CP_SET_MARKER` IFPC enable is in effect and the GPU is idle. The power-up list restores registers. Host accesses to GX must
  either be fenced writes or happen while holding an OOB GPU_SET.
- Slumber: the whole GPU is off; entered by the host (runtime suspend).
- A702: GX is controlled directly by the host through the GMU wrapper (no IFPC).

### 15.2 OOB requests to the GMU

A7xx GMUs use the "new" OOB bits in `GMU_HOST2GMU_INTR_SET` / `GMU_GMU2HOST_INTR_INFO`:

| Request | Set bit | Ack bit | Clear bit |
|---|---|---|---|
| GPU_SET (keep GX on for host access) | 30 | 31 | 31 |
| PERFCOUNTER (keep GX on for counter reads) | 28 | 30 | 29 |

Set: write `1 << set` to `GMU_HOST2GMU_INTR_SET`, poll `GMU_GMU2HOST_INTR_INFO` for `1 << ack` (100 µs interval, 10 ms timeout),
then write `1 << ack` to `GMU_GMU2HOST_INTR_CLR`. Clear: write `1 << clear` to `GMU_HOST2GMU_INTR_SET`. BOOT_SLUMBER and DCVS
requests do not exist in the new scheme (use HFI).

### 15.3 Clock gating

Enable (and disable with zero values) in this order:

1. GMU: `GPU_GMU_AO_GMU_CGC_MODE_CNTL` = gmu_cgc_mode (per chip, section 18), `GPU_GMU_AO_GMU_CGC_DELAY_CNTL = 0x10111`,
   `GPU_GMU_AO_GMU_CGC_HYST_CNTL = 0x5555`. To disable, write 0 to all three.
2. A750 (no list): `RBBM_CLOCK_CNTL_GLOBAL = 1`; `RBBM_CGC_GLOBAL_LOAD_CMD` = 1 (enable) or 0 (disable); when enabling,
   `RBBM_CGC_P2S_TRIG_CMD = 1` and poll `RBBM_CGC_P2S_STATUS.TXDONE` (1 µs interval, 10 µs timeout); then
   `RBBM_CLOCK_CNTL_GLOBAL = 0`.
3. Chips with a list: if `RBBM_CLOCK_CNTL` already equals the target (0x8aa8aa82 to enable, 0 to disable) do nothing; else write
   every list entry (value, or 0 to disable), then `RBBM_CLOCK_CNTL` = target. A702 uses 0xaaaaaa82 as the enable value.

There is no SPTP clock toggle around this on A7xx.

### 15.4 Frequency and bandwidth (DCVS)

The GMU owns the GX clock and voltage. The host sends at HFI start:

- Performance table: per level the GX frequency and the RPMh votes, and the GMU's own levels (message format in
  [AdrenoGmu.md](AdrenoGmu.md)). Each level carries an arc vote `(primary_level << 16) | (secondary_index << 8) | primary_index`
  (GX rail level from the command database, and its index in the MX rail's level list) and a dependency vote
  `(0x3fff << 14) | (mx_index << 8) | 0xff`, with an optional BX rail index in bits 25:20. How the indexes are computed from the
  RPMh level tables is in [AdrenoGmu.md](AdrenoGmu.md).
- Bandwidth table: commands for the DDR BCMs `SH0`, `MC0`, `ACV` (addresses from the RPMh command database) and the CNOC BCM `CN0`.
  The table is generated (below) only when the chip has a BCM description (A722, A740, X1-85, X1-45, A750; section 18.1) **and**
  the OPP table gives more than one distinct bandwidth level. Otherwise a fixed table is sent:
  - A730: a fixed 12-level table, DDR wait bitmask 7. Level 0 is 0x40000000 for all three BCMs; ACV is 0x60000008 at levels
    1-11. SH0 / MC0 words per level (commit and valid set, vote in the Y field only, X = 0):

    | Level | SH0 | MC0 | Level | SH0 | MC0 |
    |---|---|---|---|---|---|
    | 1 | 0x600002e8 | 0x600003d0 | 7 | 0x600018d2 | 0x60002093 |
    | 2 | 0x6000068d | 0x6000089a | 8 | 0x60001e66 | 0x600027e6 |
    | 3 | 0x600007f2 | 0x60000a6e | 9 | 0x600027c2 | 0x6000342f |
    | 4 | 0x600009e5 | 0x60000cfd | 10 | 0x60002e71 | 0x60003cf5 |
    | 5 | 0x60000b29 | 0x60000ea6 | 11 | 0x600030ae | 0x60003fe5 |
    | 6 | 0x60001698 | 0x60001da8 | | | |

    Which DDR bandwidth each level stands for is not given, and the reference never selects levels 1-11: without GMU bandwidth
    scaling it always sends bandwidth index 0 and votes DDR bandwidth itself, through the interconnect framework, from the OPP.
    The table cannot be decoded into kB/s without the SM8450 command database's `unit` and `width` for SH0 and MC0, which no source
    read gives (section 19). KGSL has no fixed table for any A7xx chip: it always builds the table from the command database.
  - A740 family (A740, X1-85, X1-45, A750) without a generated table: a single level with data 0x40000000 for SH0, MC0 and ACV,
    DDR wait bitmask 0x7.
  - A722 without a generated table falls back to the generic A6xx single "off" table, which uses fixed sdm845 command-database
    addresses (DDR 0x50000, 0x5005c, 0x5000c; three CNOC commands) instead of looking the BCMs up; on A722 these addresses are
    wrong: the RPMh command database assigns BCM addresses per SoC at boot (KGSL never uses fixed addresses; it looks every BCM up
    by name, `adreno_rpmh.c`), so give A722 an OPP table with more than one bandwidth.
  - CNOC (all GMU chips): one BCM `CN0`, two levels: 0x40000000 (off) and 0x60000001 (on), CNOC wait bitmask 1. In the generated
    case these are the BCM commands `CMD(commit=1, valid=0, 0, 0)` and `CMD(commit=1, valid=1, x=0, y=1)`.

  Generated table (one level per distinct OPP peak bandwidth, level 0 = 0 kB/s), for each level and each BCM j in order:
  1. Read the BCM's auxiliary data from the RPMh command database: little-endian `unit` (u32), `width` (u16), `vcd` (u8), one
     reserved byte. The command address is the database address of the BCM name.
  2. `commit` is set when j is the last BCM or BCM j+1 has a different `vcd`.
  3. Normal BCM, bandwidth `bw` in kB/s: if `bw == 0`, the command is `CMD(commit, valid=0, 0, 0)`. Otherwise
     `peak = bw x aux.width / bcm.buswidth x 1000 / aux.unit` (bcm.buswidth: SH0 16, MC0 4), `vote = clamp(peak, 1, 0x3fff)` and the
     command is `CMD(commit, valid=1, x=vote, y=vote)`.
  4. Fixed BCM (ACV): `CMD(commit, valid=1, x=0, y=perfmode)` if `bw >= perfmode_bw`, else `y=0` (perfmode BIT(3) at 16500000 kB/s;
     A750 BIT(2) at 10687500 kB/s). KGSL uses BIT(3) by default and BIT(2) on A750 (DDR 2736 MHz x 4 bytes / 1024 = 10687500 kB/s,
     the same threshold as mainline: the first table level at or above it). On targets without a threshold (every A7xx but A750)
     KGSL votes perfmode BIT(3) at every level from 1 up, where mainline votes it only from 16500000 kB/s (`adreno_gen7_rpmh.c`
     `build_bw_table`).
  5. `CMD(commit, valid, x, y) = commit << 30 | valid << 29 | (x & 0x3fff) << 14 | (y & 0x3fff)`. X is the average-bandwidth (AB)
     vote and Y the peak (IB) vote (KGSL `adreno_rpmh.h`). Mainline puts the peak value in both. KGSL puts the peak in Y and fills X
     only on targets with the GMU_AB feature (A750, A735), where the GMU later sets the average vote itself; elsewhere X = 0, the same form as
     the A730 fixed table above, which carries only Y.
  6. DDR wait bitmask: bit j set when level 0's command for BCM j has the commit bit.
- ACD table (if any OPP has `qcom,opp-acd-level`): enable the ACD feature, send the table, and tell the AOSS over QMP
  (`{class: gpu, res: acd, val: 1}`).

To change frequency: send `GX_BW_PERF_VOTE` (message 30) with ack type, frequency index and bandwidth index. On the A750 family
(7XX_GEN3) the bandwidth word also carries an average-bandwidth vote: `ab = bw x 25 / 100 x 65534 / max_bw` (65534 is the largest
vote, 0xffff - 1; `max_bw` is the highest OPP bandwidth), clamped to 1..65534, placed in bits 31:16, with AB_VOTE_ENABLE (bit 8).

The frequency index is the OPP's position in the performance table. The bandwidth index is nonzero only when the GMU scales
bandwidth (generated table): it is the position of the OPP's peak bandwidth in the table of distinct bandwidths, in the low bits
below AB_VOTE_ENABLE. When
it is 0 (no GMU bandwidth scaling, or a 0 kB/s level), the host also applies the OPP itself, which votes DDR bandwidth through the
interconnect framework. While the GPU is suspended a frequency change is only recorded and applied at the next resume.

### 15.5 Busy and time counters

- Time: on the A750 family read `GMU_CX_AO_COUNTER` high, low, high (repeat if the two high reads differ); on other A7xx read
  `GMU_ALWAYS_ON_COUNTER` the same way. 19.2 MHz.
- Busy cycles: `GMU_CX_GMU_POWER_COUNTER_XOCLK_0` (0x1f844, 64-bit), counting at 19.2 MHz while GX is busy (select programmed in
  section 7.3). Busy µs = ticks x 10 / 192.

GMU power-counter selects (KGSL `adreno_gen7.c`, `adreno_gen7_perfcounter.c`): each XOCLK counter has an 8-bit countable field.

| Register | Bits | Counter |
|---|---|---|
| GMU_CX_GMU_POWER_COUNTER_SELECT_0 (0x1f841) | 7:0, 15:8, 23:16, 31:24 | XOCLK 0, 1, 2, 3 |
| GMU_CX_GMU_POWER_COUNTER_SELECT_1 (0x1f842) | 7:0, 15:8, 23:16, 31:24 | XOCLK 4, 5; GMUCLK 0, 1 (counters at 0x1f850 and 0x1f852, 64-bit) |
| GMU_CX_GMU_POWER_COUNTER_SELECT_2 (0x1f860) | 7:0, 15:8, 23:16, 31:24 | XOCLK 6, 7, 8, 9 |
| GMU_CX_GMU_POWER_COUNTER_SELECT_3 (0x1f87f) | 7:0 | XOCLK 10 |

Countables known from KGSL: 0x20 GPU busy (gated by `GPU_CX_BUSY_MASK`, written 0xff000000), 0x04 IFPC entry count, 0x13, 0x17 and
0x19 time in BCL throttling at 25 %, 58 % and 75 % (KGSL puts them on XOCLK 1-3 for its throttling statistics), and 0x26 total
time in BCL throttling (written to SELECT_1 bits 15:8, XOCLK 5, on the gen7_2_x family with BCL on). At every GMU start KGSL writes
SELECT_1 = 0x04 (IFPC count on XOCLK 4). KGSL reserves XOCLK 0 (busy) and XOCLK 4 (IFPC) for itself; the others are offered to user
space as the `GMU_POWER` counter group. Enable with `GMU_CX_GMU_POWER_COUNTER_ENABLE` (0x1f840) = 1.

### 15.6 Idle detection

The GPU is idle when `RBBM_STATUS & ~CP_AHB_BUSY_CX_MASTER == 0`, `RBBM_INT_0_STATUS` has no HANG_DETECT, and the GMU reports
not busy (`GPU_GMU_AO_GPU_CX_BUSY_STATUS.GPUBUSYIGNAHB` = 0). Wait for both ring read pointers to reach the write pointer first.

### 15.7 Suspend (slumber)

Runtime suspend of a GMU-based chip, in the reference driver's order. "Force off" means the sequence of section 15.9; any failure
marked below jumps there and then continues at step 9.

1. Deactivate the LLCC slices (section 9.5) and stop frequency scaling.
2. If the GMU is known to be hung (a GMU watchdog or CM3 fault was seen), force off and go to step 9.
3. If the GPU was powered but the hardware init of section 7.3 has not run since (so no OOB GPU_SET handshake was done after
   the last wake-up), do a dummy OOB GPU_SET set and clear; the GMU firmware's power state is wrong without it. A set timeout
   means force off.
4. If the PERFCOUNTER OOB is held (system profiling), clear it.
5. Wait (up to 1 s) for the GMU to reach its idle level: `GPU_GMU_CX_GMU_RPMH_POWER_STATE` (0x1f8ec) equals 0 (ACTIVE) on chips
   without IFPC, or 3 (IFPC) on chips with the IFPC quirk, and in the IFPC case GX must also read as off
   (`GMU_SPTPRAC_PWR_CLK_STATUS`, section 5.4). Timeout means the GMU is hung: force off.
6. Halt the bus (section 15.8), with the GX-side halt only if the GPU is being recovered from a hang.
7. Notify slumber: `GMU_CX_GMU_POWER_COUNTER_ENABLE = 0` (so the counter does not keep the GMU busy); send HFI PREPARE_SLUMBER
   (see [AdrenoGmu.md](AdrenoGmu.md)); then, whatever the reply, `GMU_AO_AHB_FENCE_CTRL = 0` (fence in allow mode) and
   `GPU_GMU_CX_GMU_CX_FALNEXT_INTF = 1` (GEMNoC workaround: keeps GEMNoC from collapsing under the power-down sequence, which
   would leave the CX GDSC on). A PREPARE_SLUMBER failure means force off.
8. Poll `GPU_GMU_AO_GPU_CX_BUSY_STATUS` CXGXCPUBUSYIGNAHB (bit 30, defined in the Linux copy of the database) clear (100 µs
   interval, 100 ms timeout). A timeout is only logged (with `GPU_CX_BUSY_STATUS2`); the suspend continues. Then reset the HFI
   queues (read and write indexes to 0; a non-empty queue is logged), disable both GMU interrupt lines and write
   `GMU_AO_HOST_INTERRUPT_MASK = 0xffffffff` and `GMU_GMU2HOST_INTR_MASK = 0xffffffff`, write `GMU_CM3_SYSRESET = 1` (halt the
   GMU core), and stop RPMh: `GMU_RSCC_CONTROL_REQ = 1`; poll RSCC `GPU_RSCC_RSC_STATUS0_DRV0` bit 16 (100 µs interval, 10 ms
   timeout, logged only); `GMU_RSCC_CONTROL_REQ = 0`. RPMh stop is done only if the GMU firmware was started.
9. Remove the host bandwidth vote, release the GX power domain reference (so GX is off even if the GMU did not turn it off),
   disable the GMU clocks and release the CX power domain.
10. Zero each ring's read-pointer shadow and reset the preemption records (zero them and refill the headers, section 10.6).

A702 (no GMU) instead: deactivate LLCC, stop frequency scaling, bus halt with the GX-side step, disable the GPU and wrapper
clocks, release the GX domain, remove the bandwidth vote, release CX, then step 10.

### 15.8 Bus halt

Every wait below polls with a 1 s timeout; a timeout is not reported and the sequence continues.

1. Only when GX is being forced off (recovery, force off): `RBBM_GBIF_HALT = 1` and wait for `RBBM_GBIF_HALT_ACK` bit 0.
2. `GBIF_HALT = 1` (GX clients) and wait for `GBIF_HALT_ACK & 1`.
3. `GBIF_HALT = 2` (all clients) and wait for `GBIF_HALT_ACK & 2`.
4. `GBIF_HALT = 0` (the halt must be cleared explicitly).

### 15.9 Reset and recovery

Force off (used when the GMU is hung, a step of section 15.7 fails, or during recovery):

1. `GMU_GMU_PWR_COL_KEEPALIVE = 0` (the hang interrupt may have left it set).
2. Reset the HFI queues; disable the GMU interrupts and mask them all (as in section 15.7 step 8).
3. `GPU_GMU_CX_GMU_CX_FALNEXT_INTF = 1` (GEMNoC workaround).
4. Wait for outstanding RPMh votes: poll RSCC TCS0, TCS1, TCS2, TCS3 `_DRV0_STATUS` (plus 4 on A722 and the A740 family) until
   bit 0 is set, 100 µs interval, 10 ms timeout each except TCS3 (1 ms). On A722 and the A740 family continue with TCS4..TCS9
   (also +4), 10 ms each except TCS7 and TCS9 (1 ms). Timeouts are ignored.
5. `GMU_AHB_FENCE_STATUS_CLR = 7` (clear the write-dropped flags), `GMU_AO_AHB_FENCE_CTRL = 0`, then a write barrier.
6. `GMU_CM3_SYSRESET = 1`.
7. Bus halt with the GX-side step (section 15.8).
8. Assert the GPU soft reset only: `RBBM_SW_RESET_CMD = 1`, read it back, wait 1 µs, then hold for 100 µs. It is left asserted;
   the next power-up starts from a reset GX.
9. Stop RPMh (as in section 15.7 step 8).

Recovery after a hang (HANG_DETECT, preemption timeout or failure, software hang check, SMMU fault policy, GMU fault):

1. Log the state. If GX is on, halt the SQE: `CP_SQE_CNTL = 3`.
2. Mark the GPU hung so the suspend path halts the GX side of the bus.
3. A702 (GMU wrapper): bus halt with the GX-side step, then `RBBM_SW_RESET_CMD` assert (as above) followed by a deassert (write
   0, read back, wait 1 µs).
4. Suspend through section 15.7 (which forces the GMU off if it is hung) and make sure the CX power domain really collapses: ask
   the power-domain framework for a synchronous power-off and wait up to 1 s for its "off" notification (only logged if it does
   not come).
5. Resume: section 7.2 (mainline decides warm or cold from `CX_MISC_TCM_RET_CNTL`; that a CX collapse resets it to 0, making this a
   cold boot, is not documented and is listed as a hardware test in section 19; KGSL avoids the question by reloading the TCM
   blocks at every boot), section
   7.3, then replay the work still queued on the rings; the submission that hung is completed with an error instead of being
   replayed.

Hang detection uses `RBBM_INTERFACE_HANG_INT_CNTL` in hardware plus a software timer that compares the CP position
(`CP_IB1_BASE`, `CP_IB1_REM_SIZE`, `CP_IB2_BASE`, `CP_IB2_REM_SIZE`, `CP_ROQ_AVAIL_RB.REM`) between ticks. The software check is
skipped when IFPC is enabled because GX may be off.

### 15.10 Thermal

The GPU has no host-visible thermal sensors; temperature limits act through the SoC thermal framework, which caps the maximum
operating point. On A750 the secure init enables temperature-sensor input to the GMU (TSENSE).

### 15.11 RPMh / PDC programming (once per boot)

With the RSCC window (offsets in that window):

1. `GPU_RSCC_RSC_STATUS0_DRV0` (0x0004) = BIT(24).
2. `RSCC_PDC_SLAVE_ID_DRV0` (0x000b) = 1.
3. `RSCC_HIDDEN_TCS_CMD0_DATA` (0x000e) = 0, `_ADDR` = 0; DATA+2 = 0, ADDR+2 = 0; DATA+4 = 0x80000021 on the A740 family and A722,
   0x80000000 otherwise; ADDR+4 = 0.
4. `RSCC_OVERRIDE_START_ADDR` = 0; `RSCC_PDC_SEQ_START_ADDR` (0x0008) = 0x4520; `RSCC_PDC_MATCH_VALUE_LO` (0x0009) = 0x4510;
   `RSCC_PDC_MATCH_VALUE_HI` = 0x4514.
5. RSC sequencer program at `RSCC_SEQ_MEM_0_DRV0` (0x0180 on A730; 0x0154 on A722, A740, X1-85, X1-45 and A750): 0xeaaae5a0, 0xe1a1ebab,
   0xa2e0a581, 0xecac82e2, 0x0020edad.
6. PDC window: `GPU_SEQ_START_ADDR` (0x1148) = 0, `GPU_ENABLE_PDC` (0x1140) = 0x80000001. The PDC sequencer program itself is
   owned by the AOP on A7xx and is not written by the host.

## 16. Quirks and workarounds

| Issue | Chips | Workaround |
|---|---|---|
| Waiting on a timestamp in the BV pipe can deadlock with preemption (firmware bug) | All A7xx | Use on-chip values and `CP_WAIT_REG_MEM` POLL = ON_CHIP for BR/BV barriers |
| Zero-instance draws skip the draw state but the early FS preamble may still run with stale state | gen1-gen3 | Reset `SP_PS_CNTL_0` at command-buffer start |
| Draw state with a constant length not applied to zero-instance draws | All A7xx | Write `SP_VS_CONST_CONFIG` (constlen 8, enabled) at start |
| GEMNoC hang on slumber | All A7xx | `GPU_GMU_CX_GMU_CX_FALNEXT_INTF = 1` before slumber |
| Second-spin A740-family RSCC offsets moved | A722, A740, X1-85, X1-45, A750 (all but A730) | Use the _A740 sequencer address and +4 TCS status offsets |
| NMI in GMU after a snapshot | All GMU | `GMU_CM3_CFG = 0x4052` before each start |
| GMEM range register not honoured | A730, A702 | Do not write `UCHE_GMEM_RANGE_*` |
| Software hang check unreliable with IFPC | X1-85, A750 | Skip the CP progress check when IFPC is on |
| The BR fence alone does not prove BV has finished: BR could commit the timestamp while BV is still processing the submission (KGSL `adreno_gen7_ringbuffer.c`) | All A7xx with BV | BV writes bv_fence, BR waits on it before writing the fence (section 10.3) |
| Counter-select registers must survive IFPC | IFPC chips | Add them to the dynamic power-up list |
| CP_PROTECT slots 45 and 46 | All A7xx | Do not write them |
| Concurrent binning disabled cases | All A7xx | Section 11.2 |
| Vendor bug list QCTDDxxxx | per generation | Compiler/command-stream workarounds; see Mesa |
| A725 needs the command-buffer start IB of QCTDD09112208 | A725, A32 | User space runs a fixed IB on BR and LPAC at command-buffer start (contents in Mesa) |

## 17. Kernel-to-user interface

User-mode drivers (Vulkan and OpenGL) need the following from the kernel. The names are those of the reference (Linux MSM)
interface; an implementation may use its own interface but must provide the same information and services.

Queries:

| Parameter | Value on A7xx |
|---|---|
| GPU_ID | 0 for chips named only by chip ID (all 0x43-core chips); the model number otherwise |
| CHIP_ID | 64-bit: chip ID in bits 31:0, speed bin in bits 47:32 when GPU_ID is 0 |
| GMEM_SIZE | GMEM bytes (section 3.3) |
| GMEM_BASE | 0 |
| MAX_FREQ | highest GPU frequency in Hz |
| TIMESTAMP | always-on counter (19.2 MHz), section 15.5 |
| PRIORITIES | number of rings x scheduler priorities per ring |
| FAULTS, SUSPENDS | counters for robustness and power accounting |
| VA_START, VA_SIZE | per-process address range (0x100000000 and the TTBR0 size) |
| HIGHEST_BANK_BIT, UBWC_SWIZZLE, MACROTILE_MODE | UBWC parameters of section 9.4 (UBWC_SWIZZLE: bit 0 level 1, bit 1 level 2, bit 2 level 3 enabled) |
| RAYTRACING | 1 when ray-tracing hardware is usable (A740; A750 if the software fuse allows) |
| UCHE_TRAP_BASE | 0x1fffffffff000 |
| HAS_PRR | 1 when the SMMU supports partially-resident (sparse) pages |

Services: per-process address spaces (with explicit bind if user space manages the VA), buffer allocation and mapping, submit
queues with a priority and an "allow preemption" flag (user space sets it on A7xx when preemption is supported), command
submission of indirect buffers with fences, waits, and performance-counter reservation. User space builds everything in
sections 7.5, 7.6 and 11; the kernel builds sections 7.3, 10 and 15.

## 18. Implementation checklist

### 18.1 Per-chip table

| Chip ID | Family | SQE / GMU firmware | Zap | GMEM | Quirks | gmu_chipid | gmu_cgc_mode | Clock-gating list | Protect | IFPC list | Preempt record |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x07000200, 0x07000400 (A702) | 6XX_GEN1 | a702_sqe.fw / (none) | a702_zap.mbn | 128 KiB | HW_APRIV | - | 0x00020202 | A702 | A650 | - | - |
| 0x07030001 (A730) | 7XX_GEN1 | a730_sqe.fw / gmu_gen70000.bin | a730_zap.mdt | 2 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION | derived | 0x00020000 | A730 | A7xx | - | 2860 KiB |
| 0x43020100 (A722) | 7XX_GEN1 | qcom/gen71700_sqe.fw / qcom/gen71700_gmu.bin | from DT (`qcom/eliza/gen71700_zap.mbn`) | 1 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION | 0x07110000 | 0x00020000 | A730 | A7xx | - | 1536 KiB |
| 0x43050a01 (A740) | 7XX_GEN2 | a740_sqe.fw / gmu_gen70200.bin | a740_zap.mdt | 3 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION | 0x07020100 | 0x00020202 | A740 | A7xx | - | 4192 KiB |
| 0x43050c01 (X1-85) | 7XX_GEN2 | gen70500_sqe.fw / gen70500_gmu.bin | from DT (`qcom/x1e80100/gen70500_zap.mbn`) | 3 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION, IFPC | 0x07050001 | 0x00020202 | A740 | A7xx | A750 | 4192 KiB |
| 0x43030c00 (X1-45) | 7XX_GEN2 | gen71500_sqe.fw / gen71500_gmu.bin | from DT (`qcom/x1p42100/gen71500_zap.mbn`) | 1.5 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION | 0x070f0000 | 0x00020222 | A740 | A7xx | - | 4192 KiB |
| 0x43051401 (A750) | 7XX_GEN3 | gen70900_sqe.fw / gmu_gen70900.bin | gen70900_zap.mbn | 3 MiB | CACHED_COHERENT, HW_APRIV, PREEMPTION, IFPC | 0x07090100 | 0x00020202 | none (state machine) | A7xx | A750 | 3572 KiB |

Every GMU-based entry uses the A7xx preemption list, the GRAS_NC_MODE_CNTL dynamic list and the GBIF CX list of section 7.2.
Speed bins (fuse value to bin): A702 0→0, 236→1, 178→2, 142→3; X1-85 0→0, 59→1, 7→2, 232→3, 146→4; X1-45 0→0, 294→1, 263→2,
233→3, 141→4; others have a single bin. BCMs: A722, A740, X1-85, X1-45: SH0 (bus width 16), MC0 (4), ACV fixed with perfmode
BIT(3) at 16500000 kB/s; A750 the same with perfmode BIT(2) at 10687500 kB/s; A730 has no BCM description (fixed table, section
15.4). A702 has no GMU: the host sets the operating point (GPU clock and the OPP's interconnect bandwidth) directly. A702's
primitive FIFO threshold (0x0000c000) is the PC_DBG_ECO_CNTL value of section 7.3 step 12.

Chips mainline does not support, from KGSL (`adreno-gpulist.h`; the full lists are in the Vendor companion). These rows use KGSL's
values, which differ from mainline's for the chips both drivers support (section 7.3); a mainline-style driver would start from
the row of the nearest supported chip (A730 for A710, A725; A722 for A720; A740 for A740v3; X1-45 for A735) and apply these
differences:

| Chip | KGSL target | SQE / GMU firmware / zap | GMEM | HBB | Family | gmu_chipid | gmu_cgc_mode | Clock-gating list | Protect (KGSL) | Preempt record | Min. GMU fw |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x07010000 (A710) | gen7_3_0 | a710_sqe.fw / gmu_gen70000.bin / a710_zap.mdt | 512 KiB | 15 | no BV | derived (0x07010000) | 0x00020000 | A730 list without its four BV entries (MODE_BV_GRAS, MODE_BV_GPC, MODE_BV_VFD, MODE_BV_LRZ) | A730 table | 862 KiB | 4.0.0 |
| 0x43020000 (A720) | gen7_14_0 | gen70e00_sqe.fw / gmu_gen70e00.bin / gen70e00_zap.mbn | 1 MiB | 15 | no BV | 0x070e0000 | 0x00020000 | A730 | A730 table | 4192 KiB | - |
| 0x07030002 (A725, inferred) | gen7_4_0 | a730_sqe.fw / gmu_gen70000.bin / a730_zap.mdt | 2 MiB | 16 | with BV | derived (0x07030200) | 0x00020000 | A730 | A730 table | 2860 KiB | 4.0.7 |
| 0x43050b00 (A740v3) | gen7_6_0 | a740v3_sqe.fw / gmu_gen70200.bin / a740v3_zap.mbn | 3 MiB | 16 | with BV, LPAC | 0x07060000 | 0x00020202 | A740 | A740 table | 4192 KiB | 4.1.9 |
| 0x43030b00 / 0x43030e01 (A735, inferred) | gen7_11_0 | gen71100_sqe.fw / gen71100_gmu.bin / gen71100_zap.mbn | 1.5 MiB | 16 | with BV | 0x070b0000 | 0x00020222, WFI_CONFIG 3 | A740, then RBBM_CLOCK_MODE_GPC 0x02222222 | A740 table | 4192 KiB | 4.5.0 |

`a710_*`, `a740v3_*`, `gmu_gen70e00.bin`, `gen70e00_*` and `gen71100_*` are not in linux-firmware at commit 69bc1ab2; they come only
with vendor (Android) images. A725's files are the A730 ones, which linux-firmware has.

### 18.2 Bring-up steps

1. Parse the device tree; identify the chip; refuse unknown chips.
2. Map windows; request interrupts; enable the CX power domain.
3. Load SQE and GMU firmware; prepare the zap shader.
4. Set up the GPU SMMU context with split page tables and the GMU SMMU context.
5. Allocate GMU buffers, HFI queues, rings, memptrs, shadow, power-up list, preemption records.
6. Program RSCC/PDC once (section 15.11).
7. Boot the GMU (section 7.2) and start HFI; send performance, bandwidth, ACD and IFPC settings.
8. Run the GPU init (section 7.3) with the protect table and clock gating.
9. Start the CP, send CP_ME_INIT, load the zap shader and leave secure mode.
10. Start preemption.
11. Implement submission (section 10.3), page-table switching (10.4), fences and retirement (14.1).
12. Implement preemption triggering and completion (10.6).
13. Implement IFPC-safe access: fenced write pointer, keep-alive in interrupts, OOB GPU_SET around host accesses.
14. Implement DCVS over HFI and runtime suspend (15.4, 15.7).
15. Implement fault handling and recovery (14.2, 14.3, 15.9); optional crash dumps (6.4).
16. Expose the user parameters of section 17.

## 19. Open gaps

Sources searched for every item below: Mesa (registers, freedreno, turnip), mainline Linux (`drivers/gpu/drm/msm`, `soc/qcom`,
device trees), Qualcomm KGSL (graphics-kernel `gfx-kernel.lnx.16.0.r15-rel` 7f4e7b27 and `gfx-kernel.lnx.1.0.r3-rel` 25f92a7d),
linux-firmware (WHENCE and image headers), and web searches by chip and SoC name. KGSL closed most of the earlier gaps (see the
sections it is cited in). What remains is grouped by why it remains.

### No public source

- **A32 (0x43050a00) and A753 (0x43051701).** Only Mesa's device table knows them; neither mainline nor KGSL has a target for
  them, and no firmware image names them. Unknown: SoC, GMU chip ID, CGC mode, firmware names, protect and power-up lists, clock
  gating, BCMs, preemption record size. A driver must refuse them (section 1.1).
- **A725 and A735 chip-to-target mapping.** A725 = gen7_4_0 and A735 = gen7_11_0 are inferred from GMEM size, firmware names and
  list families (section 1.4); no source states the chip ID of either KGSL target. A725's SoC is Snapdragon 7+ Gen 2 by product
  listings only. A device tree of a phone with each SoC (`qcom,chipid`) would settle it.
- **`gen71300` and `gen71600` chips.** linux-firmware ships firmware for them (zap shaders under `qcom/nord/`), but no driver
  names the chips (section 1.4).
- **Host-ring LPAC.** The LPAC ring registers are in the database, but no driver brings up LPAC through a host ring, so its start
  sequence (LPAC ME_INIT, ring setup, interrupts) is unknown (section 10.7). A driver without LPAC (mainline) is complete for
  graphics and compute on BR.

### Hardware-internal, not needed by a driver

- **CP save area.** The preemption record's layout after the 64-byte header is not documented; KGSL only tells how much of it is
  BR, BV and AQE state (section 10.6). The driver allocates and zeroes it; the CP alone reads and writes it.
- **AHB fence states.** Only 0 (ALLOW) is documented for `GMU_AO_AHB_FENCE_CTRL`. The encodings of the GMU's drop state(s), and
  whether any register outside `CP_RB_WPTR` and the programmed range is fenced, are unknown. A driver only writes 0, polls for 0
  and makes fenced writes to the documented registers (section 6.2).
- **Pipe-banked registers.** No source marks which registers are banked by `CP_APERTURE_CNTL_HOST`. A driver banks only the
  registers of section 5.1 and the perf-counter selects; other banked state is programmed from the command stream with
  `CP_THREAD_CONTROL`.
- **Global and local timestamps.** What advances the global and the local counter that `CP_EVENT_WRITE7` TIMESTAMP_SUM adds, and
  whether the on-chip memory really has 16 dwords, is known only from Mesa's use (section 11.3). The kernel only resets them.
- **A730 bandwidth table.** Which DDR bandwidth each of the 11 fixed levels stands for needs the SM8450 command database's `unit`
  and `width` for SH0 and MC0, which no source gives. Mainline only ever selects level 0 and votes bandwidth through the
  interconnect framework (section 15.4).
- **AQE.** What work the A750 AQE engines take is not documented; KGSL uses them only through the GMU scheduler and mainline does
  not load the image (section 8.5).
- **DMS.** What the CP's DMS feature does (CP_ME_INIT bit 11 turns it off; KGSL hwsched targets also enable HFI feature 27) is not
  documented; mainline leaves the CP default on every chip.
- **RBBM_STATUS bits.** Only the database defines them; KGSL and mainline test bit 23 (GPU busy ignoring AHB) of
  `GPU_GMU_AO_GPU_CX_BUSY_STATUS` and the whole of `RBBM_STATUS`, which confirms no individual bit.
- **SYNC_THREADS exact condition.** KGSL explains its purpose (BV must not race ahead of BR, section 11.1) but not whether the
  pipes wait for the other to reach the packet or to drain; drivers only need the documented uses.

### Needs a hardware test

These are documented by a source but only running hardware can confirm them for this driver:

- Nothing in this document has been run on an A7xx; every sequence is read from source.
- A722 without concurrent binning (KGSL) versus with BV (mainline): mainline's path has been run on A722; whether KGSL's no-BV
  path is required for A720 and A710 (no mainline support) needs a run on those chips.
- Direct write of `CX_MISC_SW_FUSE_VALUE` without a secure monitor (section 7.2): mainline does it, KGSL never does; whether the
  register accepts a feature that the real fuses do not grant needs a run on a fused-down A750.
- Cold GMU boot after recovery (section 15.9): mainline relies on the CX collapse resetting `CX_MISC_TCM_RET_CNTL`; KGSL reloads
  the TCMs at every boot instead. Check by reading the register after a forced CX collapse.
- KGSL-only init values (section 7.3 table: GBIF QSB 0x00071e20, instruction-cache prefetch off, the A750 GBIF_CX_CONFIG and CGC
  values, UCHE_GBIF_GX_CONFIG bits 18:16, ACV perfmode at every level): mainline runs without them; whether they matter for
  stability or speed needs a comparison run.
- `GPU_GMU_CX_GMU_RPMH_POWER_STATE` (0x1f8ec): KGSL's `gen7_reg.h` confirms the offset and `kgsl_gmu_core.h` the 0 = ACTIVE,
  3 = IFPC, 0xf = SLUMBER encoding on A7xx; its use in section 15.7 is untested.
