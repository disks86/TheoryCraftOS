# Arm Mali Valhall CSF and 5th-generation GPUs (architecture v10 to v15)

This document describes the Arm Mali GPUs that are driven through the **command-stream frontend (CSF)**: an on-GPU microcontroller
(the MCU) that runs Arm firmware, schedules work from ring buffers in memory, and replaces the job-manager (JM) interface of earlier
Mali generations. It covers the MMIO registers, the MCU firmware image and boot, the shared-memory global, group (CSG) and stream (CS)
interfaces, the scheduling a kernel driver must do on top of the firmware, the command-stream instruction set, tiler heaps, the MMU
and its address spaces, power control (including the v14 PWR_CONTROL block), and the Linux panthor/tyr user interface.

Companion files:

- [MaliValhallCsf.Commands.md](MaliValhallCsf.Commands.md): every CS instruction encoding, CS enums and the staging-register maps
  (v10 to v15).
- [MaliValhallCsf.Descriptors.md](MaliValhallCsf.Descriptors.md): every in-memory descriptor (shaders, resources, textures,
  framebuffer, tiler context and heap, draw state) for v10 to v15.

Related documents: [MaliShaderIsa.md](MaliShaderIsa.md) (the shader instruction set), [MaliValhallJm.md](MaliValhallJm.md) (v9
Valhall with the job manager: G57, G77, G68, G78), [MaliBifrost.md](MaliBifrost.md), [MaliMidgard.md](MaliMidgard.md),
[MaliUtgard.md](MaliUtgard.md), and [EthosU.md](EthosU.md) (the Arm NPU, unrelated hardware with a similar MCU-plus-queue style).

## 1. Scope and identification

### Chips

The chips are named from the GPU_ID register (section 5.1). The Linux table in `panthor_hw.c` matches on `arch_major` and
`prod_major`; Mesa's table in `model/pan_model.c` matches on a "product id" `(arch_major << 16) | (arch_minor << 8) | prod_major`,
the GPU variant (`core_variant`, CORE_FEATURES[7:0]), the shader-core count and GPU_FEATURES bits.

| Arch | Name | Linux match (arch_major, prod_major) | Mesa product id (arch.minor.prod) | Notes |
|------|------|------|------|------|
| v10 | Mali-G710 | (10, 2) | 10.8.2 | Valhall CSF, 3rd gen Valhall |
| v10 | Mali-G510 | (10, 3) | not in Mesa table | |
| v10 | Mali-G310 | (10, 4) | 10.12.4, variants 0..4 ("G310v1".."G310v5") | Mesa uses five tile-buffer/rate variants |
| v10 | Mali-G610 | (10, 7) | 10.8.7 | RK3588 (Mesa's main v10 target) |
| v11 | Mali-G715-Immortalis | (11, 2), >= 10 cores and GPU_FEATURES.RAY_INTERSECTION | 11.8.2 variant 4, same condition | |
| v11 | Mali-G715 | (11, 2), >= 7 cores | 11.8.2 variant 4 | |
| v11 | Mali-G615 | (11, 2) with < 7 cores, or (11, 3) | 11.8.3 variant 4 | |
| v12 | Mali-G720-Immortalis | (12, 0), >= 10 cores and ray intersection | 12.8.0 variant 4, same condition | 5th generation ("fifth gen") |
| v12 | Mali-G720 | (12, 0), >= 6 cores | 12.8.0 variant 4 | |
| v12 | Mali-G620 | (12, 0) with < 6 cores, or (12, 1) | not in Mesa table | |
| v13 | Mali-G925-Immortalis | (13, 0), >= 10 cores and ray intersection | 13.8.0 variant 4, same condition | |
| v13 | Mali-G725 | (13, 0), >= 6 cores | 13.8.0 variant 4 | |
| v13 | Mali-G625 | (13, 0) with < 6 cores, or (13, 1) | not in Mesa table | |
| v14 | Mali-G1-Ultra | (14, 0) | 14.8.0 variant 4 | new PWR_CONTROL block |
| v14 | Mali-G1-Premium | (14, 1) | 14.8.1 variant 4 | |
| v14 | Mali-G1-Pro | (14, 3) | 14.8.3 variants 1 and 4 | |
| v15 | Mali-G2-Ultra, G2-Premium, G2-Pro: (15, 0), (15, 1), (15, 3) in the unmerged v15 RFC (section 5.8); no name in Mesa or mainline | not supported by mainline | genxml only | descriptors and CS ISA in Mesa; register map from the RFC only |

Mesa per-model constants (tile-buffer sizes in bytes; colour/depth):

| Model | Colour TB | Z TB | Pixel/texel/FMA rates (per clock per core) |
|-------|----------:|-----:|------|
| G710, G610 | 32768 | 16384 | 4 / 8 / 64 |
| G310v1 | 16384 | 8192 | 2 / 2 / 16 |
| G310v2 | 16384 | 8192 | 2 / 4 / 32 |
| G310v3 | 16384 | 8192 | 4 / 4 / 48 |
| G310v4 | 32768 | 16384 | 4 / 8 / 48 |
| G310v5 | 32768 | 16384 | 4 / 8 / 64 |
| G715-Immortalis | 32768 | 16384 | 4 / 8 / 64 |
| G715, G615 | 32768 | 16384 | 4 / 8 / 128 |
| G720(-Immortalis) | 65536 | 32768 | 4 / 8 / 128 |
| G725, G925-Immortalis | 65536 | 65536 | 4 / 8 / 128 |
| G1-Ultra, G1-Premium, G1-Pro variant 4 | 65536 | 65536 | 4 / 8 / 128 |
| G1-Pro variant 1 | 65536 | 65536 | 4 / 4 / 64 |

All listed models support anisotropic filtering on every revision. G715-Immortalis, G720-Immortalis and G925-Immortalis rows must be
matched before the non-Immortalis row of the same product id (they are more specific).

### Device-tree compatibles

| Compatible | SoC | Notes |
|------------|-----|-------|
| `rockchip,rk3588-mali` (with `arm,mali-valhall-csf`) | Rockchip RK3588 (G610 MP4) | |
| `mediatek,mt8196-mali` (with `arm,mali-valhall-csf`) | MediaTek MT8196 | requires ASN hash {0xB, 0xE, 0x0} (section 16); binding example: `reg = <0x48000000 0x480000>`, SPI 606 (job), 605 (mmu), 604 (gpu); clocks `core` + `stacks`; no `mali-supply`/`sram-supply`; `shader-present` nvmem cell required; one power domain |
| `nxp,imx95-mali` (with `arm,mali-valhall-csf`) | NXP i.MX95 (G310) | listed in the binding only (not in panthor's or tyr's match table; matched through the fallback) |
| `arm,mali-valhall-csf` | generic fallback | the binding requires a SoC compatible in front of it; panthor and tyr match it alone |

There is no PCI form of these GPUs; they are always SoC platform devices.

### Identification registers

Read GPU_ID (0x000) first. `arch_major` selects the generation (10..14 supported by the Linux driver); `arch_major` and `arch_minor`
select the firmware file (section 8); `prod_major` with the core count and GPU_FEATURES selects the marketing name. CSF_ID (0x01C)
reports the CSF hardware and MCU versions; it is informational. A GPU_ID of 0 means the block is not responding (panthor fails the
probe with ENXIO).

v15 and later use a 64-bit GPU ID (Mesa `model/pan_model.h`). The 32-bit `arch_major` field then reads 0xF, and the real fields are
in the 64-bit value: [63:56] arch_major, [55:48] arch_minor, [47:40] arch_rev, [39:32] prod_major, [23:16] ver_major, [15:8]
ver_minor, [7:0] ver_status. Mesa forms its product id from these for arch >= 15. kbase g29p1 reads GPU_ID as one 32-bit register on
every version it supports (v10.8 to v14.8) and has no v15 register map. The MMIO layout comes from Arm's unmerged panthor RFC series
"drm/panthor: Add Mali v15 AM virtualization support" (Karunika Choo, LKML, 28 May 2026, patches 04 and 07, with Boris Brezillon's
and Steven Price's reviews; not in Linux 7.4-rc7): read the 32-bit GPU_ID at 0x000; if its [31:28] equals 0xF (the "compatibility"
value), read the 64-bit GPU_WIDE_ID at the same offset 0x000 (64-bit access) and decode it with the layout above (bits [31:24] are
not named). The register map of v15 is in section 5.8.

kbase (Arm DDK g29p1, `rockchip-linux/kernel` `include/uapi/gpu/arm/valhall/gpu/mali_kbase_gpu_id.h` and
`drivers/gpu/arm/valhall/mali_kbase_gpuprops.c`) uses the same 32-bit field layout and forms two derived values: `arch_id = major <<
16 | minor << 8 | rev` (used for every "from architecture x.y.z" check below) and `product_id = major << 24 | minor << 16 | rev << 8
| prod_major`. Its product codenames, by (arch_major, prod_major): (10, 2) TODX = G710, (10, 3) TGRX = G510, (10, 4) TVAX = G310,
(10, 7) LODX = G610, (11, 2) TTUX, (11, 3) LTUX, (12, 0) TTIX, (12, 1) LTIX, (13, 0) TKRX, (13, 1) LKRX, (14, 0) IDRX, (14, 1) TDRX,
(14, 3) LDRX. The "T" products are the larger configurations and the "L" products the smaller ones of the same generation, which
matches panthor's naming in the table above.

## 2. Sources

All facts come from these files, at Mesa `3a97c266` (27.0.0-devel) and Linux `21eda3ea` (7.4-rc7):

Linux (`drivers/gpu/drm/panthor/`):

- `panthor_gpu_regs.h`, `panthor_mmu_regs.h`, `panthor_pwr_regs.h`, `panthor_fw_regs.h`: register offsets and fields.
- `panthor_hw.c`, `panthor_hw.h`: GPU naming, per-architecture power/reset operations.
- `panthor_device.c`, `panthor_device.h`: probe, reset sequencing, user MMIO mapping, exception names.
- `panthor_gpu.c`: GPU interrupt, soft reset, cache flush, L2 power, coherency, counters.
- `panthor_pwr.c`: the v14 PWR_CONTROL block.
- `panthor_fw.c`, `panthor_fw.h`: firmware file format, MCU boot, global/CSG/CS interface layouts and protocol.
- `panthor_mmu.c`: address spaces, MMU commands, page tables, lock regions, faults.
- `panthor_sched.c`: scheduler, ring buffers, kernel job sequence, tiler OOM, sync objects.
- `panthor_heap.c`: tiler heap chunks and heap contexts.
- `panthor_drv.c`, `panthor_devfreq.c`: ioctls, version history, DT table, priorities, DVFS.
- `include/uapi/drm/panthor_drm.h`: the user interface.
- `Documentation/devicetree/bindings/gpu/arm,mali-valhall-csf.yaml`: DT binding.
- `drivers/iommu/io-pgtable-arm.c`: the ARM LPAE page-table format used for GPU page tables.

Linux (`drivers/gpu/drm/tyr/`, the Rust driver): `regs.rs`, `gpu.rs`, `driver.rs`, `mmu/address_space.rs`, `file.rs`.

Mesa (`src/panfrost/`):

- `genxml/v10.xml` to `genxml/v15.xml`, `genxml/gen_pack.py`: CS instruction and descriptor layouts (companion files).
- `genxml/cs_builder.h`: CS encoding rules, chunk linking, scoreboards and asynchronous operations.
- `model/pan_model.c`, `model/pan_model.h`: model table.
- `lib/pan_props.c`, `lib/pan_desc.c`: feature-register decoding, tiler hierarchy mask selection.
- `gallium/drivers/panfrost/pan_csf.c`: how a user-mode driver drives CSF (tiler heap setup, OOM handler, fragment and compute
  sequences, register conventions).

Arm's own kernel driver (kbase, Valhall DDK release "g29p1-11eac0"), as carried in the Rockchip BSP tree
`github.com/rockchip-linux/kernel` branch `develop-6.1`, directory `drivers/gpu/arm/valhall/` (cited as "kbase" below):

- `hw_access/regmap/mali_kbase_regmap_csf_enums.h`, `mali_kbase_regmap_csf_macros.h`, `mali_kbase_regmap_csf.c`: the register map
  of each architecture version (v10.8, v10.10, v11, v12, v14.8) and register fields.
- `hw_access/mali_kbase_hw_access_regmap.h`, `mali_kbase_gpuprops.c`: L2_FEATURES/L2_CONFIG, AS_LOCKADDR, AS_TRANSCFG and AS_MEMATTR
  fields, GPU_STATUS bits, GPU_FEATURES decoding (bits 2..5).
- `csf/mali_kbase_csf_reset_gpu.c`: the register dump after a hang (the only PWR_OVERRIDE0/1 read).
- `csf/mali_kbase_csf_registers.h`: every field of the global, CSG and CS interfaces, including the ones panthor does not use.
- `csf/mali_kbase_csf_firmware.c`, `mali_kbase_csf_firmware_cfg.c`, `mali_kbase_csf_trace_buffer.c`, `mali_kbase_csf_firmware_log.c`,
  `mali_kbase_csf_firmware_core_dump.c`: the firmware entry types panthor skips, global initialisation, protected-mode entry.
- `csf/mali_kbase_csf.c`, `mali_kbase_csf_scheduler.c`, `mali_kbase_csf_protected_memory.c`: event handling, protected mode.
- `csf/mali_kbase_csf_tiler_heap.c`, `mali_kbase_csf_heap_context_alloc.c`: heap context and chunk reclaim.
- `hwcnt/backend/mali_kbase_hwcnt_backend_csf_if_fw.c`, `mali_kbase_hwcnt_backend_csf.c`, `hwcnt/mali_kbase_hwcnt_gpu.h`:
  performance-counter sampling through the firmware.
- `backend/gpu/mali_kbase_pm_driver.c`, `mali_kbase_pm_backend.c`, `mali_kbase_pm_ca.c`, `mmu/mali_kbase_mmu_hw_direct.c`,
  `mali_kbase_hwconfig_issues.h`, `mali_kbase_defs.h`, `device/mali_kbase_device_hw.c`: power state machines, MMU commands, errata.
- `include/uapi/gpu/arm/valhall/` of the same tree (fetched as a sparse clone into `reference/rockchip-linux-kbase-uapi`):
  `gpu/mali_kbase_gpu_id.h`, `csf/mali_base_csf_kernel.h`.

The Amlogic platform glue of the older Bifrost kbase in the same tree (`drivers/gpu/arm/bifrost/platform/meson/mali_kbase_runtime_pm.c`)
is the only place that writes PWR_KEY/PWR_OVERRIDE1 (section 5.1).

Arm's unmerged panthor RFC series "drm/panthor: Add Mali v15 AM virtualization support" (Karunika Choo, posted to LKML on 28 May
2026; patch 04 "Add 64-bit GPU_ID decoding for v15 GPUs" and patch 07 "Add Mali v15 hardware support", with the review replies of
Boris Brezillon on 8 June 2026 and Steven Price on 11-12 June 2026; read from the lkml.iu.edu archive): the v15 GPU_WIDE_ID access,
DISCOVER block and block base offsets (sections 1 and 5.8). It is not merged and may change.

Firmware images: `linux-firmware` `arm/mali/arch*/mali_csffw.bin` and `WHENCE`. Their containers and entry headers were decoded with
a parsing script (no image was executed); the results are in section 8.

Where kbase and panthor disagree the text gives both and says which one mainline (panthor) follows.

## 3. Hardware overview

```
          AXI/ACE-Lite                                 IRQ lines: job, mmu, gpu
   +---------------------------------------------------------------------------+
   |  GPU_CONTROL (0x0000)    PWR_CONTROL (0x0800, v14)    MCU_CONTROL (0x0700) |
   |  JOB IRQ (0x1000)        MMU + AS0..AS15 (0x2000)     LATEST_FLUSH (0x10000)|
   |  Doorbell pages 0..N (0x80000 + n*0x10000)                                  |
   |                                                                             |
   |   +-------+   shared memory (MCU VA 0x04000000)   +-----------------------+ |
   |   |  MCU  |<--- global / CSG / CS interfaces ---->|  host driver (CPU)    | |
   |   +-------+                                        +-----------------------+ |
   |      | iterators: compute, tiler/IDVS, fragment (per CS)                     |
   |   +-------------+  +--------+  +--------------------+  +---------------+     |
   |   | shader cores|  | tiler  |  | L2 slices (MMU/TLB)|  | AS0 (MCU) ... |     |
   |   +-------------+  +--------+  +--------------------+  +---------------+     |
   +---------------------------------------------------------------------------+
```

- **MCU**: a microcontroller inside the GPU. The host loads its firmware into GPU memory mapped through address space 0 (AS0) and
  starts it with MCU_CONTROL. The firmware owns the hardware iterators and does fine-grained scheduling.
- **CSG slots** (command-stream groups): the firmware exposes `group_num` (3..31) slots. The host binds one software "group" (a
  context: a VM, a set of queues, core masks and a priority) to a slot at a time. Each slot has `stream_num` (8..32) **CS slots**,
  one per queue. Each CS executes 64-bit CS instructions from a ring buffer and has its own register file (`work_regs`, typically
  96 or more 32-bit registers) and scoreboard entries (8 on v10, 16 on v11+).
- **Endpoints**: compute, fragment and tiler (IDVS) iterators that split RUN_* instructions into tasks for shader cores.
- **MMU**: per address space (AS) stage-1 translation with AArch64 LPAE page tables; AS0 is used for the MCU, the others for user
  VMs. The host must multiplex VMs onto the limited ASes (typically 8 or 16 present).
- **Doorbells**: one 64 KiB page each. Writing 1 to a doorbell page wakes the firmware: doorbell 0 is the global interface,
  the others are assigned to queues.
- **Power**: GPU_CONTROL per-domain PWRON/PWROFF registers on v10..v13; the separate PWR_CONTROL block on v14, where the host powers
  up L2 and then **delegates** shader and tiler domains to the firmware. On all versions the firmware powers shader cores itself
  once running.

## 4. Bus resources

| Resource | Value |
|----------|-------|
| MMIO | one region: 2 MiB on RK3588 (`reg = <0xfb000000 0x200000>`), 4.5 MiB in the MT8196 example (`0x480000`); doorbells start at 0x80000, so the region holds `(size - 0x80000) / 0x10000` doorbell pages (24 in 2 MiB) |
| Interrupts | three, named `job` (firmware events), `mmu` (MMU faults), `gpu` (GPU_CONTROL events); level-triggered. RK3588: GIC SPI 92 (job), 93 (mmu), 94 (gpu) |
| Clocks | `core` (required); `coregroup` and `stacks` optional (RK3588 provides all three) |
| Regulators | `mali-supply` (GPU rail); `sram-supply` (optional SRAM rail, RK3588) |
| Power domains | 1 to 5 (`power-domain-names` per SoC); the driver attaches all |
| OPP table | `operating-points-v2`; used for DVFS (section 15) |
| nvmem | optional cell `shader-present`: a 64-bit mask that replaces SHADER_PRESENT (fused-off cores, MT8196) |
| `dma-coherent` | if present the GPU is IO-coherent and must use ACE-Lite (section 7) |
| Resets | none named in the binding (the GPU uses its own soft reset) |

## 5. Register reference

All registers are 32-bit, little-endian, accessed with 32-bit loads and stores. A 64-bit register is a LO/HI pair (LO at the given
offset, HI at +4). Offsets are from the start of the GPU MMIO region. RO = read only, WO = write only, RW = read/write.

### 5.1 GPU_CONTROL (base 0x0000)

| Offset | Name | Width | Access | Fields |
|-------:|------|------:|--------|--------|
| 0x000 | GPU_ID | 32 | RO | [31:28] arch_major, [27:24] arch_minor, [23:20] arch_rev, [19:16] prod_major, [15:12] ver_major, [11:4] ver_minor, [3:0] ver_status |
| 0x004 | L2_FEATURES | 32 | RO | [7:0] log2 line size, [15:8] log2 associativity, [23:16] log2 cache size, [31:24] log2 bus width (bits). kbase names [23:16] the log2 of the largest cache size that can be programmed into L2_CONFIG. v15: L2 slice count minus 1 in [35:32] of the 64-bit form (Mesa) |
| 0x008 | CORE_FEATURES | 32 | RO | [7:0] core variant (Mesa model match). kbase maps it from v10.10 on (not on v10.8) |
| 0x00C | TILER_FEATURES | 32 | RO | [5:0] log2 bin size (bytes), [11:8] max hierarchy levels |
| 0x010 | MEM_FEATURES | 32 | RO | [0] coherent core group, [1] coherent super group, [11:8] L2 slices minus 1 (v10..v14) |
| 0x014 | MMU_FEATURES | 32 | RO | [7:0] VA bits, [15:8] PA bits |
| 0x018 | AS_PRESENT | 32 | RO | bit n = address space n present |
| 0x01C | CSF_ID | 32 | RO | [31:26] CSHW major, [25:20] CSHW minor, [19:16] CSHW rev, [15:10] MCU major, [9:4] MCU minor, [3:0] MCU rev. Not in kbase's v14.8 map |
| 0x020 | GPU_IRQ_RAWSTAT | 32 | RO | GPU interrupt bits (below) before masking |
| 0x024 | GPU_IRQ_CLEAR | 32 | WO | write 1 to clear |
| 0x028 | GPU_IRQ_MASK | 32 | RW | 1 = enabled |
| 0x02C | GPU_IRQ_STATUS | 32 | RO | RAWSTAT & MASK |
| 0x030 | GPU_CMD | 32 | WO | [7:0] command, [31:8] payload (below) |
| 0x034 | GPU_STATUS | 32 | RO | [0] GPU active, [1] power active, [4] page fault, [7] protected mode active, [8] debug enabled |
| 0x03C | GPU_FAULTSTATUS | 32 | RO | [7:0] exception type (section 5.7), [9:8] access type, [10] address valid, [11] JASID valid, [15:12] JASID (kbase), [31:16] source id (kbase) |
| 0x040 | GPU_FAULTADDRESS | 64 | RO | faulting address |
| 0x048 | L2_CONFIG | 32 | RW | [15:12] PBHA_HWU (kbase), [23:16] cache size (log2), [31:24] hash function; bit 24 = ASN_HASH_ENABLE (v11+; kbase calls it the L2 slice hash enable) |
| 0x050 | PWR_KEY | 32 | WO | write 0x2968A819 (panthor's unlock constant) to unlock PWR_OVERRIDE0/1; never written by panthor or by the Valhall kbase |
| 0x054 | PWR_OVERRIDE0 | 32 | RW | power-manager override settings; field layout not given by any source (section 19). The Valhall kbase only reads PWR_OVERRIDE0/1 into its register dump after a GPU hang (`csf/mali_kbase_csf_reset_gpu.c`) |
| 0x058 | PWR_OVERRIDE1 | 32 | RW | power-manager override settings; field layout not given by any source. The only known use: the Amlogic Bifrost (job manager) platform code writes PWR_KEY and then PWR_OVERRIDE1 = 0x00200FFF (low 12 bits all set, 0x20 in [23:16]) at power-up |
| 0x060 | GPU_FEATURES | 64 | RO | v11+ (kbase maps it from v11): bit 2 RAY_INTERSECTION (panthor; kbase regmap macro: RAY_TRACING), bit 3 CROSS_STREAM_SYNC (kbase `mali_kbase_gpuprops.c`), bit 4 NEURAL_ENGINE (kbase, v14), bit 5 RAY_TRAVERSAL (panthor and kbase gpuprops; v14: selects the RTU power subdomain). Other bits are not named for v10..v14 (v15 names more, section 5.8) |
| 0x068 | PRFCNT_FEATURES | 32 | RO | kbase maps it from its v11 register map and says the register exists from architecture 11.x.7: [7:0] counter block size in units of 256 bytes. Without it a block is 64 counters of 4 bytes (256 bytes) |
| 0x088 | TIMESTAMP_OFFSET | 64 | RW | added to the system timestamp |
| 0x090 | CYCLE_COUNT | 64 | RO | GPU cycle counter |
| 0x098 | TIMESTAMP | 64 | RO | GPU timestamp (system counter frequency) |
| 0x0A0 | THREAD_MAX_THREADS | 32 | RO | max threads per core |
| 0x0A4 | THREAD_MAX_WORKGROUP_SIZE | 32 | RO | |
| 0x0A8 | THREAD_MAX_BARRIER_SIZE | 32 | RO | |
| 0x0AC | THREAD_FEATURES | 32 | RO | [21:0] max registers, [23:22] implementation technology (kbase: 0 not specified, 1 silicon, 2 FPGA, 3 software model), [31:24] max task queue |
| 0x0B0 | TEXTURE_FEATURES[0..3] | 4x32 | RO | compressed-format support bitmap; TEXTURE_FEATURES[0] bit 25 = AFRC (Mesa) |
| 0x0C0 | DOORBELL_FEATURES | 32 | RO | v11+ (kbase maps it, never reads it); field layout not given by any source |
| 0x0D0 | GPU_COMMAND_ARG0 | 64 | RW | v12+ (kbase): first argument of FLUSH_PA_RANGE (start physical address) |
| 0x0D8 | GPU_COMMAND_ARG1 | 64 | RW | v12+ (kbase): second argument of FLUSH_PA_RANGE (last physical address, inclusive) |
| 0x100 | SHADER_PRESENT | 64 | RO | shader core mask |
| 0x110 | TILER_PRESENT | 64 | RO | |
| 0x120 | L2_PRESENT | 64 | RO | one bit per core group |
| 0x140 | SHADER_READY | 64 | RO | v10..v13 |
| 0x150 | TILER_READY | 64 | RO | v10..v13 |
| 0x160 | L2_READY | 64 | RO | v10..v13 |
| 0x180 | SHADER_PWRON | 64 | WO | v10..v13; write mask to power on |
| 0x190 | TILER_PWRON | 64 | WO | v10..v13 |
| 0x1A0 | L2_PWRON | 64 | WO | v10..v13 |
| 0x1C0 | SHADER_PWROFF | 64 | WO | v10..v13 |
| 0x1D0 | TILER_PWROFF | 64 | WO | v10..v13 |
| 0x1E0 | L2_PWROFF | 64 | WO | v10..v13 |
| 0x200 | SHADER_PWRTRANS | 64 | RO | v10..v13; 1 = transition in progress |
| 0x210 | TILER_PWRTRANS | 64 | RO | v10..v13 |
| 0x220 | L2_PWRTRANS | 64 | RO | v10..v13 |
| 0x240 | SHADER_PWRACTIVE | 64 | RO | v10..v13 |
| 0x250 | TILER_PWRACTIVE | 64 | RO | v10..v13 |
| 0x260 | L2_PWRACTIVE | 64 | RO | v10..v13 |
| 0x280 | REVIDR | 32 | RO | revision id (reported to user space as gpu_rev) |
| 0x2C0 | ASN_HASH[0..2] | 3x32 | RW | L2 address-hash coefficients (v11+, only when the SoC requires); kbase v14.8 calls them L2C_SLICE_HASH |
| 0x300 | COHERENCY_FEATURES | 32 | RO | bit 0 ACE-Lite supported, bit 1 ACE supported. kbase v12+ calls it AMBA_FEATURES and adds bit 5 shareable-cache support and bit 6 invalidate hint |
| 0x304 | COHERENCY_ENABLE | 32 | RW | selected protocol: 0 ACE-Lite, 1 ACE, 31 none. kbase v12+ calls it AMBA_ENABLE: [4:0] protocol, bit 5 shareable-cache support enable, bit 6 invalidate hint enable |
| 0x310 | THREAD_TLS_ALLOC | 32 | RO | kbase reports it raw to user space (thread-local-storage allocation property); not decoded |
| 0x320 | SYSC_PBHA_OVERRIDE[0..3] | 4x32 | RW | v11+ (kbase): page-based hardware attribute overrides per source id |
| 0x340 | SYSC_ALLOC[0..7] | 8x32 | RW | v11+ (kbase): system-cache allocation policy, 4-bit read and write fields per source id; values 0 L2 decides, 2 never, 3 always, 4 page-table attribute, 5 L2 and page-table attribute |

On v14 panthor reads L2_PRESENT, TILER_PRESENT and SHADER_PRESENT from the PWR_CONTROL block (0x900, 0x940, 0xA00; section 5.3)
instead of 0x100/0x110/0x120, and never touches 0x100..0x260. kbase's v14.8 register map confirms the move: it has no
GPU_CONTROL PRESENT/READY/PWRON/PWROFF/PWRTRANS/PWRACTIVE registers for L2, tiler, shader cores or core stacks, and also drops
CSF_ID, GPU_DBG, SHADER_PWRFEATURES and every AS_FAULTEXTRA. A v14 driver must therefore not touch 0x100..0x260 or 0xE00..0xE40.
GPU_FEATURES (0x060) is read on every version; it exists from v11 (on v10 its value is not used).

Registers kbase maps that panthor does not (all at GPU_CONTROL offsets):

| Offset | Name | From | Fields / use |
|-------:|------|------|--------------|
| 0x188 | SHADER_PWRFEATURES | v12 to v13 | RW; bit 0: power the ray-tracing unit together with the shader cores. kbase writes 1 at global init only in its optional mode where the host, not the firmware, powers the shader cores |
| 0x708 | MCU_FEATURES | v12 | RO; kbase maps it but never reads it |
| 0xE00 | STACK_PRESENT | v10 | 64-bit RO, core-stack mask (v10 to v13; on v14 in PWR_CONTROL) |
| 0xE10 | STACK_READY | v10 | 64-bit RO |
| 0xE20 | STACK_PWRON | v10 | 64-bit WO |
| 0xE30 | STACK_PWROFF | v10 | 64-bit WO |
| 0xE40 | STACK_PWRTRANS | v10 | 64-bit RO |
| 0xEFC | NEURAL_CONTROL | v14.8 | neural-engine control |
| 0xF00 | CSF_CONFIG | v10 | bit 2 FORCE_COHERENCY_FEATURES |
| 0xF04 | SHADER_CONFIG | v10 | bit 16 LS_ALLOW_ATTR_TYPES, bit 17 TLS_HASH_ENABLE, bit 18 LS_ATTR_CHECK_DISABLE, bit 29 VAR_ALGORITHM. kbase reads it after each reset and writes it back; it sets bit 17 or 29 only for older job-manager parts, so on CSF parts the value is written back unchanged |
| 0xF08 | TILER_CONFIG | v10 | bit 0 clock-gate override (kbase sets it only for an old Midgard erratum; read and written back unchanged on CSF) |
| 0xF0C | L2_MMU_CONFIG | v10 | bit 23 allow snoop disparity |
| 0xF10 | NEURAL_CONFIG | v14.8 | neural-engine configuration |
| 0xFE8 | GPU_DBG | v10 to v13 | debug register |
| 0x40000 | IPA_CONTROL block | v10 | power-model counters: COMMAND +0x00, STATUS +0x04, TIMER +0x08, SELECT_CSHW/MEMSYS/TILER/SHADER (64-bit) +0x10/+0x18/+0x20/+0x28, VALUE_CSHW/MEMSYS/TILER/SHADER[0..7] (64-bit) +0x100/+0x140/+0x180/+0x1C0. On v14.8 the block moves to 0x41000 and adds SELECT_NEURAL +0x30 and VALUE_NEURAL[0..7] +0x200 |
| 0x40100 | GOV_FEATURES | v14.8 | core-mask governor features |
| 0x40120 | GOV_CORE_MASK | v14.8 | core-mask governor mask |

kbase register-map versions (each adds to the one before): v10.8 is the base set; v10.10 adds CORE_FEATURES; v11 adds ASN_HASH0..2,
DOORBELL_FEATURES, GPU_FEATURES, PRFCNT_FEATURES, SYSC_ALLOC0..7 and SYSC_PBHA_OVERRIDE0..3, and makes the user LATEST_FLUSH register
read/write in its access table; v12 adds AMBA_ENABLE/AMBA_FEATURES (replacing the COHERENCY names), GPU_COMMAND_ARG0/1, MCU_FEATURES
and SHADER_PWRFEATURES; v14.8 replaces the power registers with the PWR_CONTROL block (section 5.3) and adds the neural-engine and
governor registers above.

L2_FEATURES field names follow tyr's register description (line size, associativity, slice size, bus width; the values are log2
encoded per panthor and Mesa). MEM_FEATURES [11:8] is the L2 slice count minus 1 (Mesa, v10..v14). THREAD_FEATURES [21:0] is the total
register count per core and [31:24] the maximum compute task queue (Mesa uses both).

GPU interrupt bits (GPU_IRQ_*):

| Bit | Name | Meaning |
|----:|------|---------|
| 0 | FAULT | GPU fault; read GPU_FAULTSTATUS/GPU_FAULTADDRESS |
| 1 | PROTECTED_FAULT | fault in protected mode |
| 8 | RESET_COMPLETED | GPU_CMD reset finished |
| 9 | POWER_CHANGED (single) | a power domain changed state (panthor enables 9 and 10 only while its power trace point is on) |
| 10 | POWER_CHANGED_ALL | all pending power transitions finished |
| 17 | CLEAN_CACHES_COMPLETED | cache flush finished |
| 18 | DOORBELL_MIRROR | mirrors the doorbell interrupt line (not used by panthor; kbase unmasks it while the MCU sleeps so that a user doorbell ring wakes the host, which then wakes the MCU) |
| 19 | MCU_STATUS_CHANGED | the MCU needs attention (MCU_STATUS changed). Not used by panthor; kbase keeps it in its always-enabled set (FAULT, PROTECTED_FAULT, MCU_STATUS) and masks it only while it polls MCU_STATUS itself after MCU_CONTROL = 0 |
| 20 | FLUSH_PA_RANGE_COMPLETED | v12+ (kbase): a FLUSH_PA_RANGE command finished |

A write to GPU_IRQ_RAWSTAT sets the written bits (useful to inject an interrupt); only GPU_IRQ_CLEAR clears them (tyr).

GPU_CMD encoding (`value = command | payload << 8`):

| Command | Value | Payload |
|---------|------:|---------|
| NOP | 0 | 0 |
| RESET | 1 | 0 = fast reset (kbase), 1 = soft reset, 2 = hard reset |
| TIME | 3 | kbase: 0 = stop the cycle counter, 1 = start it |
| FLUSH_CACHES | 4 | [3:0] L2 mode, [7:4] LSC (load/store cache) mode, [11:8] other caches mode; mode 0 none, 1 clean, 2 invalidate, 3 clean+invalidate |
| SET_PROTECTED_MODE | 5 | 0 (kbase; on CSF the firmware enters protected mode itself, section 10.11) |
| FINISH_HALT | 6 | 0 (kbase names it "halt CSF"; it never issues it) |
| CLEAR_FAULT | 7 | 0 |
| FLUSH_PA_RANGE | 8 | v12+ (kbase): [1:0] mode (0 none, 1 clean, 2 invalidate, 3 clean+invalidate), bit 4 other caches, bit 5 LSC, bit 6 L2. The range is GPU_COMMAND_ARG0 (first physical byte) to GPU_COMMAND_ARG1 (last physical byte); completion is GPU IRQ bit 20 |

So soft reset is 0x00000101; "clean+invalidate L2 and LSC, nothing else" is 0x00003304; "clean L2 and LSC" is 0x00001104.
kbase's physical-range flush of L2 and LSC is 0x00006308: clear IRQ bit 20, write ARG0 and ARG1 (64-bit each), write the command,
busy-wait for bit 20.

### 5.2 MCU_CONTROL (base 0x0700)

| Offset | Name | Access | Values |
|-------:|------|--------|--------|
| 0x700 | MCU_CONTROL | RW | [1:0] 0 DISABLE, 1 ENABLE, 2 AUTO (start, and let the MCU power itself with the GPU); bit 31 DOORBELL_DISABLE (kbase: set to stop doorbells from waking the MCU, cleared again before a wake-up) |
| 0x704 | MCU_STATUS | RO | 0 DISABLED, 1 ENABLED, 2 HALT, 3 FATAL |

### 5.3 PWR_CONTROL (base 0x0800, v14 only)

Offsets below are absolute.

| Offset | Name | Width | Access | Fields |
|-------:|------|------:|--------|--------|
| 0x800 | PWR_IRQ_RAWSTAT | 32 | RO | bits below |
| 0x804 | PWR_IRQ_CLEAR | 32 | WO | |
| 0x808 | PWR_IRQ_MASK | 32 | RW | |
| 0x80C | PWR_IRQ_STATUS | 32 | RO | |
| 0x820 | PWR_STATUS | 64 | RO | bits below |
| 0x828 | PWR_COMMAND | 32 | WO | [7:0] command, [11:8] domain, [23:16] subdomain (field widths from kbase's PWR_COMMAND masks; panthor only shifts the values to 0, 8 and 16) |
| 0x830 | PWR_CMDARG | 64 | WO | core mask argument for the next command |
| 0x900 | L2_PRESENT | 64 | RO | |
| 0x908 | L2_READY | 64 | RO | |
| 0x910 | L2_PWRTRANS | 64 | RO | |
| 0x918 | L2_PWRACTIVE | 64 | RO | |
| 0x940 | TILER_PRESENT | 64 | RO | |
| 0x948 | TILER_READY | 64 | RO | |
| 0x950 | TILER_PWRTRANS | 64 | RO | |
| 0x958 | TILER_PWRACTIVE | 64 | RO | |
| 0xA00 | SHADER_PRESENT | 64 | RO | |
| 0xA08 | SHADER_READY | 64 | RO | |
| 0xA10 | SHADER_PWRTRANS | 64 | RO | |
| 0xA18 | SHADER_PWRACTIVE | 64 | RO | |
| 0xA40 | NEURAL_PRESENT | 64 | RO | v14.8 neural-engine domain (kbase): PRESENT, READY +8, PWRTRANS +0x10, PWRACTIVE +0x18 (0xA40..0xA58) |
| 0xB80 | BASE_PRESENT | 64 | RO | |
| 0xB88 | BASE_READY | 64 | RO | |
| 0xB90 | BASE_PWRTRANS | 64 | RO | |
| 0xB98 | BASE_PWRACTIVE | 64 | RO | |
| 0xBC0 | STACK_PRESENT | 64 | RO | |
| 0xBC8 | STACK_READY | 64 | RO | |
| 0xBD0 | STACK_PWRTRANS | 64 | RO | |

PWR_IRQ bits: 0 POWER_CHANGED_SINGLE, 1 POWER_CHANGED_ALL, 2 DELEGATION_CHANGED, 3 RESET_COMPLETED, 4 RETRACT_COMPLETED,
5 INSPECT_COMPLETED, 30 COMMAND_NOT_ALLOWED, 31 COMMAND_INVALID. The sources disagree on the last two: panthor uses bits 30 and 31;
kbase's register description gives 30 and 31 too, but its interrupt-mask macros use bits 6 and 7. Mainline (panthor) follows 30/31;
a driver should unmask and clear both pairs until a hardware test settles it (section 19).

PWR_STATUS bits:

| Bit | Name |
|----:|------|
| 0, 1, 8, 14, 15 | ALLOW_L2, ALLOW_TILER, ALLOW_SHADER, ALLOW_BASE, ALLOW_STACK: the host may issue commands to that domain |
| 16, 17, 24, 30, 31 | DELEGATED_L2, _TILER, _SHADER, _BASE, _STACK: the domain is owned by the firmware |
| 9, 25 | ALLOW_NEURAL, DELEGATED_NEURAL (kbase, v14.8 parts with a neural engine) |
| 32 | ALLOW_HARD_RESET (kbase) |
| 33 | ALLOW_SOFT_RESET |
| 34 | ALLOW_FAST_RESET |
| 41 | POWER_PENDING |
| 42 | RESET_PENDING |
| 43 | RETRACT_PENDING |
| 44 | INSPECT_PENDING |

PWR_COMMAND commands: 0x00 NOP (kbase), 0x10 POWER_UP, 0x11 POWER_DOWN, 0x20 DELEGATE, 0x21 RETRACT, 0x30 RESET_HARD (kbase), 0x31
RESET_SOFT, 0x32 RESET_FAST, 0xF0 INSPECT. Domains: 0 L2, 1 TILER, 8 SHADER, 9 NEURAL (kbase), 14 BASE, 15 STACK. Subdomain bit 0 =
RTU (ray-tracing unit), used with the SHADER domain when GPU_FEATURES.RAY_TRAVERSAL is set.

INSPECT (kbase): write PWR_CMDARG = `1 << endpoint`, PWR_COMMAND = 0xF0 | domain << 8, poll PWR_STATUS until INSPECT_PENDING (bit
44) clears, then read the domain status from the low 32 bits of PWR_CMDARG.

### 5.4 Interrupt blocks for job and MMU

| Offset | Name | Notes |
|-------:|------|-------|
| 0x1000 | JOB_IRQ_RAWSTAT | bit 31 = global interface event, bit n (0..30) = CSG slot n event |
| 0x1004 | JOB_IRQ_CLEAR | |
| 0x1008 | JOB_IRQ_MASK | |
| 0x100C | JOB_IRQ_STATUS | |
| 0x2000 | MMU_IRQ_RAWSTAT | bits [15:0] page fault in AS n; bits [31:16] AS n-16 (panthor: command completed; kbase's bit macros: bus error in that AS). Both CSF drivers process only bits [15:0] and leave the upper bits masked, so the difference has no effect on a driver that does the same |
| 0x2004 | MMU_IRQ_CLEAR | |
| 0x2008 | MMU_IRQ_MASK | panthor never unmasks the command-completed bits |
| 0x200C | MMU_IRQ_STATUS | |

### 5.5 MMU address-space registers (base 0x2400 + 0x40 * n, n = 0..15)

| Offset | Name | Width | Access | Fields |
|-------:|------|------:|--------|--------|
| +0x00 | AS_TRANSTAB | 64 | RW | physical address of the top-level page table (16-byte aligned) |
| +0x08 | AS_MEMATTR | 64 | RW | 8 attribute bytes, byte i used for PTE AttrIndx i |
| +0x10 | AS_LOCKADDR | 64 | RW | [5:0] log2(region size) - 1, [9:6] FLUSH_SKIP_LEVELS (from arch 12.0.4, kbase), [63:12] region base |
| +0x18 | AS_COMMAND | 32 | WO | [7:0]: 0 NOP, 1 UPDATE (load TRANSTAB/MEMATTR/TRANSCFG), 2 LOCK (lock the AS_LOCKADDR region), 3 UNLOCK, 4 FLUSH_PT (clean+invalidate the L2, then unlock), 5 FLUSH_MEM (clean+invalidate all GPU caches, then unlock) |
| +0x1C | AS_FAULTSTATUS | 32 | RO | [7:0] exception type, [9:8] access (0 atomic, 1 execute, 2 read, 3 write), [10] decoder fault (vs slave), [31:16] source id |
| +0x20 | AS_FAULTADDRESS | 64 | RO | |
| +0x28 | AS_STATUS | 32 | RO | bit 0 AS_ACTIVE: an externally issued AS command is in progress; bit 1 AS_ACTIVE_INT (kbase name): an internal AS command is active |
| +0x30 | AS_TRANSCFG | 64 | RW | below |
| +0x38 | AS_FAULTEXTRA | 64 | RO | v10 to v13 only (absent from kbase's v14.8 map). The whole register is one value: the secondary fault address of the last fault (kbase reads it with the fault address and reports it as `extra_addr`; tyr calls it "extra fault information"). Neither driver acts on it |

AS_LOCKADDR.FLUSH_SKIP_LEVELS (kbase, arch >= 12.0.4): bit i set tells a following FLUSH_PT/FLUSH_MEM that page-table level i was not
changed inside the lock region, so its cached entries need not be flushed. kbase writes `~dirty_levels & 0xF`, where bit i of
`dirty_levels` is set when an entry at level i was written; 0 (flush all levels) is always safe and is what panthor effectively
uses. kbase's minimum lock region is 4 KiB (`[5:0]` = 11) when the product model is >= 12.0 and 32 KiB (`[5:0]` = 14) before; the
largest is 2^48 bytes. panthor's 32 KiB minimum (9.4) is valid on every version.

AS_TRANSCFG fields:

| Bits | Name | Values |
|-----:|------|--------|
| 3:0 | ADRMODE | 1 UNMAPPED (every access fails with a decode fault), 2 IDENTITY (deprecated), 6 AARCH64_4K, 8 AARCH64_64K |
| 10:6 | INA_BITS | 55 - input VA bits (7 = 48 bits ... 30 = 25 bits; 0 = reset value, invalid). The usable VA width is min(hardware VA bits, 55 - INA_BITS) |
| 18:14 | OUTA_BITS | output address restriction. panthor, tyr and kbase all leave it 0 and none defines its encoding (section 19); write 0 |
| 22 | SL_CONCAT | translation-table (start-level) concatenation enable |
| 25:24 | PTW_MEMATTR | page-table walk attributes: 0 invalid (reset), 1 non-cacheable, 2 write-back |
| 29:28 | PTW_SH | page-table walk shareability: 0 non-shareable, 2 outer, 3 inner |
| 30 | PTW_RA | page-table walk inner read-allocate hint |
| 33 | DISABLE_HIER_AP | disable hierarchical access permissions |
| 34 | DISABLE_AF_FAULT | disable access-flag fault checking |
| 35 | WXN | make every writable page non-executable |
| 36 | XREADABLE | allow execution from readable pages |
| 63:60 | PTW_PBHA | page-based hardware attributes for walks |

AS_MEMATTR byte layout:

| Bits | Field | Values |
|-----:|-------|--------|
| 0 | ALLOC_W | write-allocate (used when ALLOC_SEL = 3) |
| 1 | ALLOC_R | read-allocate (used when ALLOC_SEL = 3) |
| 3:2 | ALLOC_SEL | 2 implementation defined, 3 use bits 0..1 |
| 5:4 | COHERENCY | 0 Midgard inner domain, 1 CPU inner domain, 2 CPU inner domain + shader coherent |
| 7:6 | MEMORY_TYPE | 0 shared, 1 non-cacheable, 2 write-back, 3 fault |

### 5.6 LATEST_FLUSH and doorbells

| Offset | Name | Notes |
|-------:|------|-------|
| 0x10000 | CSF_GPU_LATEST_FLUSH_ID | RO; current cache-flush counter. Exposed to user space as one page (section 17) |
| 0x80000 + 0x10000 * n | DOORBELL n | WO; write 1 to ring. Doorbell 0 = global interface; doorbell n+1 used for CSG slot n's queues by panthor |

Architecturally there are up to 64 doorbell pages (DOORBELL_BLOCK 0..63), but only those inside the SoC's MMIO window are reachable:
a 2 MiB window holds 24. A driver that follows panthor's scheme needs at most 17 (doorbell 0 plus one per CSG slot, slots limited to
16; section 10.3), which is why tyr defines 17.

kbase's rule for the count: `num_doorbells = (MMIO region size - 0x80000) / 0x10000`, taken from the device-tree `reg` size, and the
probe fails if the result is 0 or above 64. It never reads DOORBELL_FEATURES (0x0C0, v11+) for this, so the DT window size is the
authority. A driver should use the same rule and limit the CSG slots it uses to `num_doorbells - 1` when it gives each slot its own
doorbell (no such SoC is known: the RK3588 window gives 24, the MT8196 window 64).

### 5.7 CS-slot exception and fault codes

Used in GPU_FAULTSTATUS[7:0], AS_FAULTSTATUS[7:0], CS `fault`/`fatal` words [7:0] and CSG/GLB fatal reports. Codes > 0x3F are
faults.

| Code | Name | Code | Name |
|-----:|------|-----:|------|
| 0x00 | OK | 0x5A | ADDR_RANGE |
| 0x04 | TERMINATED | 0x5B | IMPRECISE_FAULT |
| 0x05 | KABOOM | 0x60 | OOM |
| 0x06 | EUREKA | 0x68 | CSF_FW_INTERNAL_ERROR |
| 0x08 | ACTIVE | 0x69 | CSF_RES_EVICTION_TIMEOUT |
| 0x0F | CS_RES_TERM | 0x80 | GPU_BUS_FAULT |
| 0x40 | CS_CONFIG_FAULT | 0x88 | GPU_SHAREABILITY_FAULT |
| 0x41 | CS_UNRECOVERABLE | 0x89 | SYS_SHAREABILITY_FAULT |
| 0x44 | CS_ENDPOINT_FAULT | 0x8A | GPU_CACHEABILITY_FAULT |
| 0x48 | CS_BUS_FAULT | 0xC0..0xC4 | TRANSLATION_FAULT level 0..4 |
| 0x49 | CS_INSTR_INVALID | 0xC8..0xCB | PERM_FAULT level 0..3 |
| 0x4A | CS_CALL_STACK_OVERFLOW | 0xD9..0xDB | ACCESS_FLAG level 1..3 |
| 0x4B | CS_INHERIT_FAULT | 0xE0 | ADDR_SIZE_FAULT_IN |
| 0x50 | INSTR_INVALID_PC | 0xE4..0xE7 | ADDR_SIZE_FAULT_OUT level 0..3 |
| 0x51 | INSTR_INVALID_ENC | 0xE8..0xEB | MEM_ATTR_FAULT level 0..3 |
| 0x55 | INSTR_BARRIER_FAULT | 0x61 | NE_DATA_INVALID_FAULT (kbase, neural engine) |
| 0x56 | RT_STACK_OVERFLOW (kbase) | 0x62 | NE_ADDR_RANGE_FAULT (kbase) |
| 0x58 | DATA_INVALID_FAULT | 0x63 | NE_TSU_SPACE_FAULT (kbase) |
| 0x59 | TILE_RANGE_FAULT | 0x64 | NE_TSU_INVALID_ENC (kbase) |
| | | 0x65 | NE_WEIGHT_STREAM_ERROR (kbase) |
| | | 0x70..0x7F | SW_FAULT_0..15: software-defined codes (kbase). kbase uses 0x70..0x72 as the status it reports to user space for kernel-detected group errors |

### 5.8 v15 register layout (unmerged RFC)

No merged driver supports v15. Arm's RFC series "drm/panthor: Add Mali v15 AM virtualization support" (Karunika Choo, LKML, 28 May
2026; patch 04 "Add 64-bit GPU_ID decoding for v15 GPUs", patch 07 "Add Mali v15 hardware support"; reviewed by Boris Brezillon
and Steven Price in June 2026) gives the layout below. It is a proposal under review and may change before it is merged; mainline
(Linux 7.4-rc7) has none of it.

- The register blocks move. A DISCOVER block (read-only feature registers) starts at offset 0. GPU_CONTROL moves to 0x3000,
  MCU_CONTROL to 0x3100, PWR_CONTROL to 0x3800 (the v14 PWR_CONTROL layout of 5.3 relative to that base; the RFC reads L2, TILER and
  SHADER PRESENT from it and reuses the v14 soft-reset and L2 power on/off procedures of 7.4..7.6), and the MMU address spaces to
  0x2800 + 0x80 * n (stride 0x80 instead of 0x40).
- AS_PRESENT is gone; the number of address spaces is MMU_FEATURES [23:16] (AS_COUNT), and the AS mask is derived from it.

DISCOVER block (offsets from 0):

| Offset | Name | Width read by the RFC | Fields |
|-------:|------|------|--------|
| 0x000 | GPU_ID / GPU_WIDE_ID | 32, then 64 | see "Identification registers" in section 1 |
| 0x008 | REVIDR | 64 | revision id (reported as a 64-bit `gpu_rev_wide`) |
| 0x020 | GPU_FEATURES | 64 | bit 0 VARIABLE_RATE_SHADING, bit 1 SIMD_STATE, bit 3 CROSS_STREAM_SYNC, bit 4 NX, bit 5 RAY_TRAVERSAL, bit 6 LD_LEA_TENSOR_INSTRUCTIONS. Bit 4 has a different name than kbase's v14 NEURAL_ENGINE; bit 2 is not named for v15 |
| 0x040 | MCU_FEATURES | 32 | no fields defined |
| 0x050 | PRFCNT_FEATURES | 32 | [7:0] counter block size / 256 |
| 0x060 | DOORBELL_FEATURES | 32 | no fields defined |
| 0x100 | MEM_FEATURES | 32 | fields not restated by the RFC |
| 0x108 | MMU_FEATURES | 32 | [23:16] AS_COUNT (new); other fields not restated by the RFC |
| 0x120 | AMBA_FEATURES | 32 | the COHERENCY_FEATURES of earlier versions |
| 0x128 | L2_FEATURES | 64 | 64-bit form (`l2_features_wide`; Mesa: [35:32] L2 slice count minus 1) |
| 0x200 | TILER_FEATURES | 32 | |
| 0x300 | CORE_FEATURES | 32 | |
| 0x320 | THREAD_FEATURES | 32 | |
| 0x330 | THREAD_MAX_THREADS | 32 | |
| 0x334 | THREAD_NUM_ACTIVE_GRANULARITY | 32 | new; reported to user space |
| 0x360 | TEXTURE_FEATURES | 64 | read as one 64-bit value and split into two 32-bit words |

The RFC says the upper halves of some of these registers carry no information yet, which is why it reads them as 32-bit. It does not
give the registers inside the moved GPU_CONTROL block, the doorbell or LATEST_FLUSH offsets, or a firmware-loader change for the v1.0
container (8.2), so those stay open (section 19).

## 6. Access patterns

- **Direct MMIO** for everything. There is no indirect window or forcewake. The register block must be powered and clocked (runtime
  PM resumed) before access; while the GPU is runtime-suspended the user-visible LATEST_FLUSH page is replaced by a dummy page.
- **64-bit registers** are two 32-bit accesses: write LO then HI. For live counters (CYCLE_COUNT, TIMESTAMP) read HI, LO, HI and
  repeat while the two HI values differ.
- **Polling**: panthor polls AS_STATUS every 10 us, MCU_STATUS every 10 us, power PWRTRANS/READY registers every 100 us (both
  GPU_CONTROL and PWR_CONTROL), and PWR_STATUS delegation bits every 10 us. Timeouts are in the sequences below.
- **Interrupt waits with a re-check**: where panthor waits for an interrupt bit (soft reset, cache flush, v14 reset), on timeout it
  reads the RAWSTAT register once more and treats the bit being set there as success (the interrupt may simply not have been
  delivered yet).
- **Event (toggle) protocol** for firmware interface requests: a request bit or field in `*_input.req` is "pending" while it differs
  from the same bit in `*_output.ack`. To raise an event on bits `mask`: `req = ((ack ^ mask) & mask) | (req & ~mask)`, i.e. set
  each requested bit to the inverse of its ack. The firmware handles it and copies the bit into ack. To acknowledge a
  firmware-raised event (the firmware toggled `ack`), the host copies the ack bits into req. Fields that are configuration (not
  events) are written directly: `req = (req & ~mask) | (value & mask)`.
- **Waiting for acks**: done when `(ack & mask) == (req & mask)`. panthor busy-waits about 10 us, then sleeps until a job IRQ wakes
  it; timeouts 100 ms (global and CSG requests).
- **Ordering**: write the interface memory, issue a write barrier, then ring the doorbell. Firmware interface memory is mapped
  uncached in the host's CPU mapping and in the MCU VM.

## 7. Initialization

### 7.1 Probe sequence (all versions)

panthor's order:

1. Get the clocks (`core` required, `stacks` and `coregroup` optional), attach the power domains, set up the OPP table with the
   `mali` regulator and enable the optional `sram` regulator (it stays on while the device exists).
2. Map the MMIO region, enable the clocks (`core`, `stacks`, `coregroup`, in that order; runtime resume).
3. Read GPU_ID; 0 is a probe failure. Select per-architecture operations from arch_major: 10..13 use GPU_CONTROL power and reset,
   14 uses PWR_CONTROL; anything else fails with EOPNOTSUPP.
4. Read CSF_ID, REVIDR, CORE_FEATURES, L2_FEATURES, TILER_FEATURES, MEM_FEATURES, MMU_FEATURES, THREAD_FEATURES, THREAD_MAX_*,
   COHERENCY_FEATURES, TEXTURE_FEATURES[0..3], AS_PRESENT, GPU_FEATURES (64-bit), and the PRESENT masks (from GPU_CONTROL on
   v10..v13, from PWR_CONTROL on v14). If the nvmem cell `shader-present` exists, replace SHADER_PRESENT with its 64-bit value.
5. v14: unmask PWR_IRQ bits 0..5, 30 and 31 (after clearing them).
6. Unmask the GPU IRQ bits FAULT, PROTECTED_FAULT, RESET_COMPLETED and CLEAN_CACHES_COMPLETED (after clearing them). Set the DMA mask
   to MMU_FEATURES.PA_BITS.
7. Coherency: if the DT says `dma-coherent`, require COHERENCY_FEATURES bit 0 (ACE-Lite) and select protocol 0, else fail the probe;
   without `dma-coherent` select 31 (none). ACE (1) is never selected on CSF parts. The value is written in 7.3.
8. MMU: unmask the page-fault bits [15:0] of MMU_IRQ (the command-completed bits [31:16] stay masked). On a 32-bit host clamp the VA
   width to 32 bits.
9. Firmware: unmask every JOB_IRQ bit, power on the L2 (7.3 or 7.5), create the MCU VM, load the firmware (8.2, 8.3), activate AS0
   with it (9.4), start the MCU and initialise the global interface (8.4).
10. Initialise the scheduler from the firmware interface (section 10.3).
11. Enable runtime PM with 50 ms autosuspend; register DVFS.

panthor issues no soft reset at probe; it relies on the reset state left by power-up and does a soft reset only on suspend and on
recovery (15.2, 15.4). tyr instead does: enable clocks, enable `mali` and `sram` regulators, map MMIO, soft reset (7.2), L2 on
(7.3), MMU, firmware load and MCU boot. Doing the soft reset at probe is the safer choice for a new driver (a bootloader may have left
the GPU running).

### 7.2 Soft reset, v10..v13

1. Write GPU_IRQ_CLEAR = RESET_COMPLETED (bit 8).
2. Write GPU_CMD = 0x00000101 (RESET, soft).
3. Wait for GPU_IRQ_RAWSTAT bit 8 (panthor: interrupt wait, 100 ms; tyr polls every 1 ms up to 100 ms).
4. On timeout the GPU is unusable; panthor reports an error. Clear the bit afterwards.

### 7.3 L2 power on, v10..v13

1. Write COHERENCY_ENABLE with the protocol chosen in 7.1.
2. If the SoC needs an ASN hash: on arch_major < 11 this is not supported (panthor logs an error and skips it); otherwise write
   ASN_HASH[0], [1], [2], then set L2_CONFIG bit 24 (read-modify-write).
3. Wait until `L2_PWRTRANS & mask` (0x220) is 0 (poll every 100 us, 20 ms timeout).
4. Write L2_PWRON (0x1A0, 64-bit) with the mask. panthor uses mask 1 (bit 0 only, even when L2_PRESENT has more bits). kbase writes
   the whole L2_PRESENT mask (`curr_config.l2_present`); mainline follows the first-core-group-only rule. Use L2_PRESENT: it is what
   Arm's driver does, and it is the same value on every known CSF part (one L2 bit; the slices of that L2 are counted separately in
   MEM_FEATURES [11:8]).
5. Poll until the L2 is up. kbase's condition (state KBASE_L2_PEND_ON) is `L2_PWRTRANS == 0` and `L2_READY == L2_PRESENT`, re-read
   on every power interrupt or poll. panthor polls L2_READY (0x160) every 100 us for 20 ms, but its condition is written as "READY is
   a subset of the mask", which is already true while READY is 0, so in effect it does not wait. tyr polls every 1 ms up to 100 ms
   and skips step 3. Use kbase's condition.

Shader and tiler cores are left to the firmware: it powers them as needed. kbase additionally has an optional mode (build
configuration, not the default) in which the host powers core stacks, then shader cores, through STACK_PWRON (0xE20) and
SHADER_PWRON and tells the firmware the ready masks through the CSG core-attribute update; in that mode the host also powers the tiler
with TILER_PWRON, which powers the L2 with it. Panthor does not use it.

### 7.4 Soft reset, v14

1. Require PWR_STATUS bit 33 (ALLOW_SOFT_RESET); otherwise fail.
2. Write PWR_IRQ_CLEAR = RESET_COMPLETED (bit 3).
3. Write PWR_COMMAND = 0x31 (RESET_SOFT, domain 0).
4. Wait for PWR_IRQ_RAWSTAT bit 3, timeout 500 ms.

### 7.5 L2 power on and delegation, v14

Domain power transition (POWER_UP or POWER_DOWN of domain `d` with core mask `m`), used below:

1. Wait until the domain's PWRTRANS register is 0 (all 64 bits; poll every 100 us, 2 s timeout).
2. If `READY & m` already equals the target (`m` for POWER_UP, 0 for POWER_DOWN), stop.
3. Write PWR_CMDARG = `m` (64-bit; panthor skips this write when `m` is 0), then PWR_COMMAND = `cmd | d << 8 | sub << 16`, where
   `sub` = 1 (RTU) for the SHADER domain when GPU_FEATURES.RAY_TRAVERSAL (bit 5) is set, else 0.
4. Poll the domain's READY register until `READY & m` equals the target (100 us, 2 s).

The register block of each domain is PRESENT, READY (+8), PWRTRANS (+0x10), PWRACTIVE (+0x18) at the domain base (L2 0x900, TILER
0x940, SHADER 0xA00, BASE 0xB80, STACK 0xBC0).

L2 power on:

1. Require PWR_STATUS.ALLOW_L2 (bit 0); otherwise fail.
2. POWER_UP (0x10) the L2 domain (0) with `m` = L2_PRESENT.
3. Delegate SHADER (domain 8), then TILER (domain 1). If delegating TILER fails, retract SHADER again (7.6) and fail.

Delegating domain `d` (never the L2):

1. If PWR_STATUS.DELEGATED(d) (bit `16 + d`) is already set, stop.
2. Require PWR_STATUS.ALLOW(d) (bit `d`); otherwise fail (EPERM).
3. Wait for the domain's PWRTRANS = 0 (100 us, 2 s).
4. Write PWR_COMMAND = 0x20 | d << 8 (DELEGATE; no PWR_CMDARG write, subdomain 0).
5. Poll PWR_STATUS every 10 us (2 s timeout) until DELEGATED(d) = 1 and ALLOW(d) = 0.

After delegation the firmware powers shader cores and tiler itself.

### 7.6 Teardown / L2 power off

v10..v13: panthor powers off only the L2; shader and tiler power is left to the firmware. kbase's power state machine (the default
mode, where the firmware controls core power) does the same: it halts the MCU (GLB halt request, wait for MCU_STATUS = HALT), writes
MCU_CONTROL = 0 and waits for MCU_STATUS = DISABLED, and only then writes L2_PWROFF = L2_PRESENT; it never writes SHADER_PWROFF or
TILER_PWROFF in this mode. Its source states that powering off the L2 also powers off the tiler. For the shader cores kbase relies on the
halted firmware having powered them down (it does not check SHADER_READY); no source states that rule outright, so it is listed
under "Needs a hardware test" in section 19. In kbase's optional host-controlled mode the order is: halt the MCU, SHADER_PWROFF (ready mask), wait,
core-stack power-off (STACK_PWROFF), wait, disable the MCU, then L2 power-off.

1. Wait until `L2_PWRTRANS & L2_PRESENT` is 0 (100 us poll, 20 ms timeout).
2. Write L2_PWROFF (0x1E0, 64-bit) = L2_PRESENT.
3. Wait again until `L2_PWRTRANS & L2_PRESENT` is 0 (100 us, 20 ms). kbase first polls; if that times out it unmasks
   POWER_CHANGED_ALL and waits for the interrupt, and it also waits for both L2_PWRTRANS and L2_READY to read 0.

Erratum TITANHW_2922 (kbase: tTUx r0p1 and later revisions listed, tTIx r0p0, tKRx r0p0): MCU_CONTROL = 0 must be written only after
the L2 has finished powering off, not before. On those parts swap the MCU-disable step to after step 3.

v14:

1. Require PWR_STATUS.ALLOW_L2; otherwise skip the power-off.
2. For TILER, then SHADER ("force off", because a hung MCU may not have powered its delegated domains down):
   - Read the domain's READY; if 0, nothing to do.
   - Retract: busy-poll PWR_STATUS until RETRACT_PENDING (bit 43) is 0 (2 ms timeout); if the domain is not delegated, skip to the
     power-down; else write PWR_COMMAND = 0x21 | d << 8 (RETRACT, no CMDARG) and poll PWR_STATUS every 10 us (2 s timeout) until
     ALLOW(d) = 1 and DELEGATED(d) = 0.
   - POWER_DOWN (0x11) the domain with `m` = the READY value read above (transition procedure of 7.5).
   - Any failure aborts the whole power-off (the L2 stays on).
3. POWER_DOWN the L2 with `m` = L2_PRESENT.

## 8. Firmware

### 8.1 File name

`arm/mali/arch<arch_major>.<arch_minor>/mali_csffw.bin`, from GPU_ID[31:28] and [27:24]. Files expected by the kernel
(MODULE_FIRMWARE): `arch10.8`, `arch10.10`, `arch10.12`, `arch11.8`, `arch12.8`, `arch13.8`, `arch14.8`. The files are
distributed in linux-firmware. The three v10 files (`arch10.8`, `arch10.10`, `arch10.12`) are byte-identical (same MD5,
cd95e83312eec65ff523025b52badb4a, in linux-firmware), so which v10 product reports which `arch_minor` does not matter for loading:
any v10 part gets the same image. (Mesa's G310 product id is 10.12.4, so G310 reads `arch10.12`; kbase's register map treats 10.10
as the first revision with CORE_FEATURES.) linux-firmware also ships `arch15.8` and `arch15.14`, which use a new container version
(8.2) that no driver in the sources loads.

### 8.2 Container format

All fields little-endian.

File header (20 bytes):

| Offset | Size | Field | Rule |
|-------:|-----:|-------|------|
| 0x00 | 4 | magic | 0xC3F13A6E |
| 0x04 | 1 | minor | |
| 0x05 | 1 | major | must be 0 |
| 0x06 | 2 | padding | |
| 0x08 | 4 | version_hash | |
| 0x0C | 4 | padding | |
| 0x10 | 4 | size | total image size; must be <= file size |

Entries follow from offset 20 to `size`. Each starts with a 32-bit entry header:

| Bits | Field |
|-----:|-------|
| 7:0 | type: 0 IFACE (memory section), 1 CONFIG, 2 FUTF_TEST, 3 TRACE_BUFFER, 4 TIMELINE_METADATA, 6 BUILD_INFO_METADATA; kbase adds 7 FUNC_CALL_LIST, 8 PAGE_FAULT_CNT, 9 CORE_DUMP. Type 5 occurs in the v0.3/v0.4 images but is known to neither driver |
| 15:8 | entry size in bytes, including this header; must be a multiple of 4; entries start 4-byte aligned |
| 30 | UPDATE: for CONFIG, the value may be changed at run time with GLB FWCFG_UPDATE; for TRACE_BUFFER, the enable bits may be changed at run time the same way |
| 31 | OPTIONAL: an unknown optional entry may be skipped; an unknown non-optional entry is an error |

kbase g29p1 accepts only header version 0.3 exactly; panthor accepts any minor with major 0. The shipped images are v0.3
(arch10.x to arch13.8) and v0.4 (arch14.8), so the linux-firmware arch14.8 image loads in panthor but would be refused by this kbase
release. The v0.4 image uses the same entry layouts as v0.3 (it decodes with the v0.3 rules below); no source lists what changed.
Follow panthor: accept major 0, any minor.

IFACE entry body (after the header):

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 4 | flags |
| 4 | 4 | va_start (MCU VA, page aligned) |
| 8 | 4 | va_end (exclusive, page aligned) |
| 12 | 4 | data_start (file offset) |
| 16 | 4 | data_end (file offset, <= file size) |
| 20 | rest | panthor: section name, not NUL-terminated, length = entry size - 24. kbase: a NUL-terminated name, then a u32 `virtual_exe_start` that starts on the byte right after the NUL (not padded to a 4-byte boundary; with an empty name it is at body offset 21), the address at which the MCU executes the section when it differs from `va_start` |

The two readings agree on every shipped image: each IFACE entry is 32 bytes, with an empty name (one NUL byte), the u32 execution
address in the four bytes after it (body offset 21, unaligned) and three bytes of padding. The execution address equals `va_start`
except for the 0x00C00000 section (execution address 0). Neither driver acts on the
execution address (the MCU's own memory map is fixed by the firmware), so treating the bytes as an opaque name is safe.

IFACE flags: bit 0 RD, bit 1 WR, bit 2 EX, bits [4:3] cache mode (0 none, 1 cached, 2 uncached coherent, 3 cached coherent), bit 5
PROT (protected-mode section; panthor skips it), bit 30 SHARED (host must map it too), bit 31 ZERO (zero-fill the part past the
data). Any other flag bit set is an error. Checks: `va_end >= va_start` (an empty section is skipped), both page aligned;
`data_end >= data_start`; `data_end <= file size`; `data_end - data_start <= va_end - va_start`. Without ZERO the part past the data
is left as allocated. A section with no data and without ZERO is not written at all. PROT sections are skipped (with a warning), so a
driver without protected mode never maps them.

Entry walk rules: after reading an entry header the read offset must be 4-byte aligned and the entry size a multiple of 4; an entry
must not run past `size`. Entries are read until the offset reaches the header's `size`.

BUILD_INFO_METADATA body: meta_start u32 (file offset), meta_size u32. The data is text starting with `git_sha: ` and ending in a
NUL; it is informational. A malformed build-info entry (range outside the file, size not larger than the 9-byte prefix, wrong
prefix, missing NUL) is ignored, not an error.

panthor ignores every other entry type. A driver can do the same and still run the GPU; the entries below add logging, tracing,
configuration and debugging. Their layouts come from kbase (`mali_kbase_csf_firmware.c`, `_cfg.c`, `_trace_buffer.c`, `_log.c`,
`_core_dump.c`) and were checked against the shipped images. All addresses are MCU VAs; all words u32.

CONFIG (type 1): `address` (the firmware variable), `min`, `max`, then a NUL-terminated name. The host reads the current value from
the firmware's memory at `address` (through the section that contains it) and may write a new value within `[min, max]` straight
into that memory. If the entry's UPDATE bit is set the new value takes effect after a GLB FWCFG_UPDATE request (toggle bit 9, ring
doorbell 0, wait for the ack); otherwise the firmware reads it only at boot, so kbase applies it with a silent firmware reload. Names in
the shipped images: `Log verbosity` (0..3, UPDATE set) and `WA_CFG0` (0..0xFFFFFFFF, no UPDATE). kbase writes `WA_CFG0` at load
time from the optional DT property `quirks-ext` (older name `quirks_ext`): a list of u32 workaround bits defined by Arm per product;
no source lists them. Leave it at its image value unless the platform's DT gives one.

FUTF_TEST (type 2): firmware unit-test fixtures; used only by Arm's test builds (GLB debug arguments 0xFE0..0xFEC name the fixture
and test). Not present in the shipped images.

TRACE_BUFFER (type 3): `type`, `size_address`, `insert_address`, `extract_address`, `data_address`, `trace_enable_address`,
`trace_enable_bit_count`, then a NUL-terminated name (body offset 0x1C). The firmware variables at the five addresses receive the
buffer description; the host:

1. Allocates the data buffer (a number of pages chosen by the host per buffer name) in the MCU VM, plus one shared page
   for all buffers' extract offsets (GPU read/write) and one for their insert offsets (GPU write); each buffer gets its own
   cache-line-sized slot in those pages, so producer and consumer never share a line.
2. Writes into the firmware's memory: at `size_address` the data size in bytes, at `insert_address` and `extract_address` the MCU
   VAs of this buffer's slots, at `data_address` the MCU VA of the data buffer, and at `trace_enable_address` the enable bitmap
   (`(trace_enable_bit_count + 31) / 32` words; kbase sets them from a module parameter).
3. Reads: `insert` and `extract` are byte offsets that wrap at the buffer size; the bytes from `extract` up to `insert` are new. After
   copying them out the host writes the new extract offset back to its slot.

Buffer names and kbase's default sizes in pages: `fwutf` (test results), `firmware trace` (v0 images only), `fwlog` (firmware text
log, 4), `benchmark` (2), `timeline` (128; the timeline stream described by TIMELINE_METADATA), `debug monitor in` and
`debug monitor out` (debugger channel), `gpu_metrics` (32). Changing a buffer's enable bits needs the entry's UPDATE bit and a FWCFG_UPDATE request.

TIMELINE_METADATA (type 4): `data_start` (file offset), `data_size`, then a NUL-terminated name (`timeline_header` in every image).
kbase keeps the data and gives it, unchanged, to its timeline reader as the description of the `timeline` buffer's stream; it is
not needed to run the GPU.

FUNC_CALL_LIST (type 7): `list_start`, `list_end` (MCU VAs inside a loaded section), then a name (`log`). Between the two addresses
lie pairs of u32 (call site, callee). kbase uses them to turn function-call logging on and off: to enable, it rewrites each call
site in the loaded image as an ARMv7 Thumb-2 BL to the callee (the MCU is a Thumb core); to disable, it writes the double Thumb NOP
0xBF00BF00. Only for debugging.

PAGE_FAULT_CNT (type 8): one u32, the MCU VA of a firmware counter of handled page faults (read-only diagnostic).

CORE_DUMP (type 9): `version` ([15:8] major, [7:0] minor; kbase accepts 0.1), then the MCU VA of a register save area: a status word
(bit 0 = dump valid) followed by r0..r12, sp, lr and pc. The host requests a dump with GLB_DEBUG_REQ bit 23 DEBUG_RUN and [31:24]
RUN_MODE = 1 (CORE_DUMP), rings doorbell 0, waits for GLB_DEBUG_ACK, then reads the save area. Debug only.

Type 5 (20-byte entry, OPTIONAL set, in every v0 image; body words 0x34C, 0x28, 1, 0x100 in arch10.x) is not interpreted by any
source; skip it.

The firmware images in linux-firmware, decoded (all v0 images have the same section layout; VAs are MCU VAs):

| VA range | Flags | Meaning |
|----------|------:|---------|
| 0x00400000..0x00410000 | 0x00000009 | RD, cached: data copied from the image |
| 0x00410000..0x00420000 | 0x00000009 | RD, cached: firmware variables that the CONFIG and TRACE_BUFFER entries point into |
| 0x00420000..0x00420000 | 0x00000009 | empty (arch14.8 only; skipped) |
| 0x00000000..0x00010000 | 0x00000009 | RD, cached: an alias of the 0x00400000 data (same file range) |
| 0x00800000..0x00820000 | 0x0000000D | RD, EX, cached: code |
| 0x02000000..0x02040000 | 0x8000000B | RD, WR, cached, ZERO: data and bss |
| 0x01000000..0x01040000 | 0x80000009 | RD, cached, ZERO: a read-only alias of the same file range |
| 0x03000000..0x03040000 | 0x0000002B | RD, WR, cached, PROT: protected-mode memory, no data (skipped without protected memory) |
| 0x00C00000..0x00C10000 | 0x00000009 | RD, cached (arch12.8 and later; execution address 0) |
| 0x04000000..0x04010000 | 0xC000001B | RD, WR, cached-coherent, SHARED, ZERO: the interface section (8.5); its file data is all zero |

Header `version_hash` values: 0x01050000 (arch10.x), 0x02080000 (arch11.8), 0x030D0000 (arch12.8, arch13.8), 0x04060000 (arch14.8).
The BUILD_INFO text is `git_sha: ` and 40 hex digits.

Container v1.0 (arch15.8 and arch15.14 only). No source describes it, and no driver in the sources loads it (both require major 0).
What the images show:

- 16-byte header: magic 0xC3F13A6E; at 0x04 minor 0, at 0x05 major 1, at 0x06 the half-word 0x8000; at 0x08 and 0x0C the value
  0x384, which is the offset where the entry list ends (the entries start at 0x10). There is no `version_hash`.
- The entry header keeps the v0 encoding (type [7:0], size [15:8], bit 30 UPDATE, bit 31 OPTIONAL), but IFACE entries are 28 bytes
  with no name: flags, va_start, va_end, data_start, data_end, execution address.
- IFACE flags use two new bits: bit 28 is set on every large new section, and bit 29 on every v0-style section and on the new sections
  at 0x10000000, 0x30000000 and 0x70000000 but not on those at 0x18000000, 0x50000000 and 0x60000000; their meaning is not known.
  In v1.0 the execution address is an aligned u32 at body offset 20 (no name field).
  Sections are 16 KiB granular. New zero-data sections exist at 0x10000000..0x18000000, 0x18000000..0x2C040000,
  0x30000000..0x38000000, 0x50000000..0x60000000, 0x60000000..0x70000000 and 0x70000000..0x78000000 (some with PROT, one SHARED
  without ZERO), i.e. several hundred MiB of MCU VA space.
- CONFIG, TRACE_BUFFER, TIMELINE_METADATA, FUNC_CALL_LIST, PAGE_FAULT_CNT and CORE_DUMP entries keep their v0 bodies; there is no
  BUILD_INFO, no type 5 and no `firmware trace` buffer.

A v15 driver needs the meaning of the new flag bits and of the big sections (whether they must be backed, or only reserved) before it
can load these images (section 19).

### 8.3 Loading

1. Request the file; validate the header.
2. Walk the entries; for each IFACE section allocate `va_end - va_start` bytes of GPU memory, map it in the MCU VM (AS0) at
   `va_start` with: read-only if WR is clear, no-execute if EX is clear, and uncached for every cache mode except 1 (CACHED);
   panthor also maps the two "coherent" modes (2, 3) non-cacheable, which is always safe but forgoes IO coherency. A section with
   `va_end == va_start` is skipped. Copy `data_start..data_end` to the start; zero the rest (ZERO flag) and clean the CPU caches for
   the section before the MCU runs. Sections with SHARED are also mapped into the host's kernel address space.
3. The section at MCU VA 0x04000000 must exist and have SHARED; it holds the interface structures (8.5). Fail otherwise.
4. On a fast reset (MCU halted cleanly) no section is reloaded: the halted firmware keeps its state. On a slow reset all sections,
   read-only ones included, are copied again from the saved file data and cleaned to memory, to recover from corruption. A driver
   must therefore keep the section data from the file for the life of the device.

The MCU VM is a 4 GiB VA space (its page tables are built like a user VM's, 9.1). Kernel buffers that the firmware addresses through
the MCU VM (ring-buffer pointer pages, CSG suspend buffers) are placed automatically in free space inside 0x04000000..0x08000000 of
the MCU VM (the 64 MiB range that starts with the shared interface section). Buffers the CS reads through the group's VM (ring
buffers, sync objects, tiler heap chunks and heap contexts) are placed in the kernel range of that user VM (9.3, 9.6).

### 8.4 Boot and the global interface

1. Activate AS0 with the MCU VM (section 9.4).
2. Write JOB_IRQ_CLEAR = 0xFFFFFFFF and JOB_IRQ_MASK = 0xFFFFFFFF (all events).
3. Write MCU_CONTROL = 2 (AUTO).
4. Wait for JOB_IRQ bit 31 (global interface ready), timeout 1 s (on timeout check JOB_IRQ_STATUS bit 31 once more; MCU_STATUS then
   tells why: 0 disabled, 2 halt, 3 fatal). panthor accepts the IRQ alone; tyr polls every 1 ms for up to 100 ms until MCU_STATUS =
   1 (ENABLED) and JOB_IRQ_RAWSTAT bit 31 are both seen, then clears bit 31. Checking both is the safer rule.
5. Read the global control block (8.5) at MCU VA 0x04000000 (only at first boot; after a reset the layout is reused). `version`
   must be non-zero (0 means the firmware did not boot). Every `input_va`/`output_va` (global, each CSG, each CS) must point inside
   the shared section with room for the whole block. Check `group_num` in 3..31 and each CSG's `stream_num` in 8..32. Every CSG
   control block must equal CSG 0's in `features`, `suspend_size`, `protm_suspend_size` and `stream_num`, and every CS control block
   must equal CS 0 of CSG 0 in `features`. Any mismatch fails the probe.
6. Initialise the global input (offsets in 8.6):
   - `core_en_mask` = SHADER_PRESENT.
   - `poweroff_timer` = timer(10000 us); `idle_timer` = timer(800 us); `progress_timer` = (5 * 500 * 1024 * 1024) >> 10 = 1280000
     (GPU cycles / 1024; a raw count, no timer-source bit).
   - `ack_irq_mask` = CFG_ALLOC_EN | PING | CFG_PROGRESS_TIMER | CFG_POWEROFF_TIMER | IDLE_EN | IDLE, plus the STATE field mask if
     the interface version >= 4.1.0.
   - Configuration update of req: set IDLE_EN and COUNTER_EN (mask IDLE_EN | COUNTER_EN).
   - Toggle CFG_ALLOC_EN | CFG_POWEROFF_TIMER | CFG_PROGRESS_TIMER.
7. Ring doorbell 0. panthor does not wait for these acks here (the first PING round trip below proves the interface works); a
   driver may wait for them with the 100 ms rule of section 6.
8. Start a watchdog: 12 s after boot, and 12 s after each successful round trip, toggle PING, ring doorbell 0, and wait 100 ms for
   the ack. A missing ack schedules a full reset (15.4). The watchdog is stopped before any reset or suspend.

Timer encoding (poweroff_timer, idle_timer): bits [30:0] value, bit 31 = 1 if the value counts GPU cycles (no system timer).
`value = ceil(us * rate / (1000000 << 10))`, where `rate` is the system (arch) timer frequency if available, otherwise the core
clock rate with bit 31 set. The result is clamped to 0x7FFFFFFF; if neither rate is known the value is 0x7FFFFFFF with bit 31
set (0xFFFFFFFF). With a 24 MHz system counter, idle_timer = ceil(800 * 24e6 / 1024e6) = 19 and poweroff_timer = 235.

Interface version format: [31:24] major, [23:16] minor, [15:0] patch.

### 8.5 Shared-section layout (MCU VA 0x04000000)

Global control block (offset 0, u32 each):

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | version | interface version |
| 0x04 | features | kbase: bit 4 = iterator trace supported (GLB req bit 11, CSG `iter_trace_config`) |
| 0x08 | input_va | MCU VA of the global input block (host writes) |
| 0x0C | output_va | MCU VA of the global output block (firmware writes) |
| 0x10 | group_num | number of CSG slots |
| 0x14 | group_stride | stride between CSG control blocks |
| 0x18 | perfcnt_size | kbase: [15:0] hardware counter bytes / 256, [31:16] firmware counter bytes / 256 (10.12) |
| 0x1C | instr_features | only valid if version >= 1.1.0 (instrumentation) |
| 0x20 | prfcnt_features | kbase: [3:0] counter metadata bytes / 256 (10.12) |

CSG control block i at offset `0x1000 + i * group_stride`:

| Offset | Field |
|-------:|-------|
| 0x00 | features |
| 0x04 | input_va |
| 0x08 | output_va |
| 0x0C | suspend_size (bytes of normal-mode suspend buffer) |
| 0x10 | protm_suspend_size |
| 0x14 | stream_num |
| 0x18 | stream_stride |

CS control block j of CSG i at offset `0x1000 + i * group_stride + 0x40 + j * stream_stride`:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | features | [7:0] work registers - 1, [15:8] scoreboard count, bit 16 COMPUTE, bit 17 FRAGMENT, bit 18 TILER, bit 19 NEURAL (kbase, v14.8) |
| 0x04 | input_va | |
| 0x08 | output_va | |

The `input_va`/`output_va` values are MCU VAs inside the shared section; convert by subtracting 0x04000000 and adding the host
mapping. The last 4 work registers are not preserved across calls into the kernel ring code (`unpreserved_cs_reg_count` = 4).

### 8.6 Global interface (GLB)

GLB input:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | req | bits below |
| 0x04 | ack_irq_mask | which ack changes raise JOB IRQ bit 31 |
| 0x08 | doorbell_req | bit n toggled = CSG slot n has a request (ring doorbell 0 afterwards) |
| 0x10 | progress_timer | |
| 0x14 | poweroff_timer | |
| 0x18 | core_en_mask | 64-bit shader core enable mask |
| 0x24 | perfcnt_as | |
| 0x28 | perfcnt_base | 64-bit |
| 0x30 | perfcnt_extract | |
| 0x40 | perfcnt_config | |
| 0x44 | perfcnt_csg_select | |
| 0x48 | perfcnt_fw_enable | |
| 0x4C | perfcnt_csg_enable | |
| 0x50 | perfcnt_csf_enable | |
| 0x54 | perfcnt_shader_enable | |
| 0x58 | perfcnt_tiler_enable | |
| 0x5C | perfcnt_mmu_l2_enable | |
| 0x60 | perfcnt_neural_enable | kbase, parts with a neural engine (v14.8) |
| 0x80 | idle_timer | |
| 0x84 | idle_timer_config | kbase: bit 0 NO_MODIFIER (the idle_timer count is used as is instead of in units of 1024), bit 9 SLEEP_ON_IDLE (firmware puts the MCU to sleep by itself when idle; from arch 11.8.10, kbase) |
| 0x88 | poweroff_timer_config | kbase: bit 0 NO_MODIFIER, as above for poweroff_timer |
| 0x90 | eviction_timer | kbase: CSG suspend timeout; [30:0] count, bit 31 source (0 system timestamp, 1 GPU cycle counter). Applied with req bit 16 |
| 0x94 | eviction_timer_config | kbase: bit 0 NO_MODIFIER |
| 0xFE0..0xFEC | debug_arg_in[0..3] | kbase debug interface: arguments of a debug request |
| 0xFF8 | debug_ack_irq_mask | |
| 0xFFC | debug_req | bit 4 FW_AS_WRITE, bit 5 FW_AS_READ, bit 23 DEBUG_RUN (event), [31:24] RUN_MODE (1 = core dump, 8.2) |

Offsets 0x0C, 0x20, 0x34..0x3F, 0x64..0x7F, 0x8C and 0x98..0xFDF are reserved. The performance-counter fields are described in
section 10.12 (from kbase; panthor does not use them). panthor's NO_MODIFIER-less timer encoding (8.4) is the same as kbase's with
the config words left 0.

GLB req/ack bits:

| Bit | Name | Kind |
|----:|------|------|
| 0 | HALT | config, written as a level (interface < 4.1.0); its ack is not waited on (completion is seen in MCU_STATUS) |
| 1 | CFG_PROGRESS_TIMER | event |
| 2 | CFG_ALLOC_EN | event |
| 3 | CFG_POWEROFF_TIMER | event |
| 4 | PROTM_ENTER | event |
| 5 | PERFCNT_ENABLE | config |
| 6 | PERFCNT_SAMPLE | event |
| 7 | COUNTER_ENABLE | config (cycle counter / timestamp source enabled) |
| 8 | PING | event |
| 9 | FWCFG_UPDATE | event |
| 10 | IDLE_ENABLE | config |
| 11 | ITER_TRACE_ENABLE | config (kbase; only if GLB `features` bit 4 says iterator tracing is supported): enable the per-CSG iterator trace (CSG `iter_trace_config`) |
| 12 | SLEEP (kbase, older interfaces) | event: ask the MCU to sleep |
| 14:12 | STATE (interface >= 4.1.0) | config: 0 ACTIVE, 1 HALT, 2 SLEEP, 3 SUSPEND |
| 15 | YIELD_ENABLE | config (kbase name; not used by kbase itself) |
| 16 | CFG_EVICTION_TIMER | event (kbase): apply eviction_timer |
| 20 | INACTIVE_COMPUTE | firmware event |
| 21 | INACTIVE_FRAGMENT | firmware event |
| 22 | INACTIVE_TILER | firmware event |
| 23 | PROTM_EXIT | firmware event |
| 24 | PERFCNT_THRESHOLD | firmware event |
| 25 | PERFCNT_OVERFLOW | firmware event |
| 26 | IDLE | firmware event: all groups idle |
| 27 | FATAL (ack only, kbase) | firmware sets it, as a level, when it hit an unrecoverable error; read GLB output `fatal_status`/`fatal_info`, then reset the GPU |
| 30 | DEBUG_CSF_REQ | firmware event: the firmware has a debug request for the host |
| 31 | DEBUG_HOST_REQ | host event: a debug request in debug_req is pending |

Host request bits are [10:0] (plus STATE); firmware event bits are [26:20].

kbase's global initialisation (compare panthor's in 8.4): if the host powers the shader cores itself (optional mode) write
SHADER_PWRFEATURES = 1 on v12/v13; set `core_en_mask` and toggle CFG_ALLOC_EN; set poweroff_timer (and its config word) and toggle
CFG_POWEROFF_TIMER; set progress_timer (timeout divided by 1024) and toggle CFG_PROGRESS_TIMER; set idle_timer_config SLEEP_ON_IDLE
when the firmware may sleep by itself; set eviction_timer and toggle CFG_EVICTION_TIMER; write ack_irq_mask = CFG_ALLOC_EN, PING,
CFG_PROGRESS_TIMER, CFG_POWEROFF_TIMER, IDLE_ENABLE, PROTM_ENTER, PROTM_EXIT, FWCFG_UPDATE, CFG_EVICTION_TIMER, ITER_TRACE_ENABLE,
FATAL, DEBUG_CSF_REQ, IDLE_EVENT, plus STATE when it uses the GLB STATE field, keeping the performance-counter bits as they were;
ring doorbell 0 and wait for all the CFG acks.

GLB output:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | ack | |
| 0x08 | doorbell_ack | |
| 0x10 | halt_status | panthor: 0 OK, 0x4E panic, 0x4F watchdog. kbase names the same word FATAL_STATUS: 0 OK, 1 firmware assert, 2 unexpected exception, 3 hang (watchdog), 4 power-delegation error, 5 unexpected GLB request, 6 no cores available, 7 DMA controller failure. The two value sets differ; panthor only logs the value. Treat any non-zero value as fatal and log it raw |
| 0x14 | perfcnt_status | |
| 0x18 | perfcnt_insert | index of the next counter sample the firmware will write (10.12) |
| 0x20 | fatal_info | 64-bit (kbase): extra information for FATAL |
| 0xFE0..0xFEC | debug_arg_out[0..3] | kbase: results of a debug request |
| 0xFFC | debug_ack | |

### 8.7 Halt, stop and fast reset

- **Halt**: interface >= 4.1.0: set STATE = 1 (HALT) as a configuration update; older: set HALT (bit 0) to 1 as a configuration
  update (it is written as a level, not toggled). Ring doorbell 0. Poll every 10 us for up to 1 s until MCU_STATUS = 2 (HALT) and,
  on 4.1+, GLB ack STATE = 1. Success makes the next restart a fast one.
- **Stop**: after a halt (or without one when recovering from a hang), mask the JOB IRQ, write MCU_CONTROL = 0 and poll MCU_STATUS
  until 0, every 10 us, up to 100 ms (a timeout is only logged).
- **Fast restart** (the halt succeeded): activate AS0 again, set STATE = 0 (ACTIVE) in GLB req (older interfaces: clear HALT), then
  8.4 steps 2..4 and 6..8. Sections are not reloaded. If this fails, fall back to a slow restart.
- **Slow restart**: activate AS0, reload every section (8.3 step 4), then 8.4 steps 2..4 and 6..8.
- **Full reset**: everything in 15.4.

## 9. Memory management

### 9.1 Page-table format

Stage-1 AArch64 LPAE ("ARM_64_LPAE_S1"), 4 KiB granule, 4 levels for 48-bit VAs, page sizes 4 KiB and 2 MiB (MMU_INFO
page_size_bitmap = 0x201000). AS_TRANSTAB = physical address of the level-0 table. AS_TRANSCFG.INA_BITS = 55 - VA bits.

| PTE bits | Meaning |
|---------:|---------|
| 1:0 | 3 = table (levels 0..2) or page (level 3); 1 = block (2 MiB at level 2); 0 = invalid |
| 4:2 | AttrIndx: 1 = cached (write-back), 0 = non-cacheable |
| 6 | AP[1] unprivileged (set for all GPU mappings) |
| 7 | AP[2] read-only |
| 9:8 | SH: 3 inner shareable (cached mappings), 2 outer shareable (uncached mappings) |
| 10 | AF (always set) |
| 11 | nG (not global; set) |
| 47:12 | output address |
| 54:53 | XN: 3 = no execute |

Host MAIR (used to derive AS_MEMATTR): index 0 = 0x44 (normal non-cacheable), index 1 = 0xFF (write-back RW-allocate), index 2 =
0x04 (device), index 3 = 0xF4 (write-back outer, non-cacheable inner).

MAIR to MEMATTR conversion, per byte (outer = bits 7:4, inner = bits 3:0): if `(outer & 3) == 0` or `(outer & 4) == 0` or
`(inner & 4) == 0`, MEMATTR = MEMORY_TYPE 1 (non-cacheable) | COHERENCY 0 | ALLOC_SEL 3 with no alloc bits = 0x4C. Otherwise
MEMORY_TYPE 2 (write-back) | ALLOC_SEL 3 | ALLOC_W = inner bit 0 | ALLOC_R = inner bit 1, with COHERENCY 0 (Midgard inner) on
non-coherent systems or 1 (CPU inner) on coherent systems. (Without coherency Mali allows only its internal shareable mode for
write-back memory, so the inner-shareable PTE attribute must map to the Midgard inner domain.)

With the MAIR above (bytes 4..7 are 0) the result is AS_MEMATTR = 0x4C4C4C4C_8C4C8F4C on a non-coherent system and
0x4C4C4C4C_9C4C9F4C on an ACE-Lite coherent one. tyr computes the same value.

### 9.2 Address spaces

- AS_PRESENT gives the number of ASes. AS0 is reserved for the MCU VM. All other ASes are a pool for user VMs.
- A VM gets an AS when a group using it is placed in a CSG slot (the lowest free AS number above 0). When the VM's last resident group
  leaves, the VM keeps its AS but goes to the tail of an LRU list; another VM that needs an AS and finds none free takes the AS of the
  LRU head (AS disable, 9.4, then enable for the new VM). An AS that is in use by a resident group is never taken. The scheduler
  never picks more distinct VMs per tick than there are user ASes (10.6), so a free or idle AS always exists.
- After a reset or resume every AS assignment is forgotten; VMs get an AS again when next used.
- The scheduler writes the AS number into the CSG `config` field.

### 9.3 VA layout

- MCU VM: 4 GiB; the firmware sections are at their image VAs; the kernel auto-VA range is 0x04000000..0x08000000.
- User VM: full range = 2^va_bits. `user_va_range` at VM_CREATE: if non-zero it is used; else the CPU task size if that is smaller
  than the full range; else half the full range if the full range exceeds 4 GiB; else the full range minus 256 MiB. It is then
  capped at full range - 256 MiB (a larger explicit request fails with EINVAL). The kernel range is the largest power of two that
  fits in `full - user`, placed at the top of the VA space; it holds kernel objects (ring buffers, sync objects, heap contexts,
  heap chunks, profiling slots; the suspend buffers are in the MCU VM, 9.6). Kernel auto-VA may use the whole kernel range.
  VM_CREATE returns the start of the kernel range as `user_va_range`. At most 32 VMs per open file. Kernel auto-VA aligns
  to 2 MiB when the size is >= 2 MiB, else 4 KiB.

### 9.4 MMU command handshake and AS sequences

Command handshake (`as_send_cmd`):

1. Poll AS_STATUS bit 0 until 0 (every 10 us, 100 ms timeout; tyr 50 us / 10 ms).
2. Write AS_COMMAND.
3. Poll AS_STATUS bit 0 again until 0 (same timeout). panthor waits after every command.
4. A timeout means the MMU is stuck: schedule a full GPU reset (15.4).

AS enable (activate VM on AS n):

1. If AS n had an unhandled fault, write MMU_IRQ_CLEAR bit n. Unmask MMU_IRQ bit n (page fault for AS n).
2. Write AS_TRANSTAB (64-bit), AS_MEMATTR (64-bit), AS_TRANSCFG (64-bit), each as LO then HI. panthor's TRANSCFG = ADRMODE 6
   (AARCH64_4K) | INA_BITS(55 - va_bits) | PTW_MEMATTR 2 (WB) | PTW_RA, plus PTW_SH 2 (outer shareable) if the system is coherent.
   Example for 48-bit VAs, non-coherent: 0x0000_0000_4200_01C6.
3. Send UPDATE.

AS disable:

1. Mask MMU_IRQ bit n.
2. If a lock region is active, send UNLOCK.
3. Write AS_TRANSTAB = 0, AS_MEMATTR = 0, AS_TRANSCFG = 1 (UNMAPPED); send UPDATE.
4. Flush GPU caches: GPU_CMD = 0x3304 (L2 and LSC clean+invalidate), wait for CLEAN_CACHES_COMPLETED. This must follow the UPDATE so
   that no page-table walk can refill the caches with the VM's data before its memory is freed. (tyr instead sends FLUSH_MEM before
   step 3.)

Page-table update (map or unmap a VA range on an active AS):

1. Compute the lock region: `width = max(fls64(start ^ (end - 1)), 15) - 1` (i.e. at least 32 KiB, rounded to a power of two that
   covers the range from an aligned base); `base = start & ~((1 << width) - 1)` (bits below `width + 1` are ignored by the
   hardware, which locks the naturally aligned block of `2^(width + 1)` bytes). Write AS_LOCKADDR = `base | width`. If a lock is
   already held for the VM, widen the new range to cover the old one first.
2. Send LOCK. The GPU stalls accesses inside the region.
3. Write the page-table entries in memory (with CPU cache maintenance if the GPU is not coherent).
4. Flush caches with GPU_CMD = 0x3304 and wait.
5. Send UNLOCK. If the flush or the unlock fails, schedule a full reset.

Steps 4 and 5 can be replaced by one AS_COMMAND FLUSH_PT, which cleans and invalidates the L2 and then unlocks; tyr does this (it
uses the same minimum 32 KiB lock region: 8 page-table entries of 8 bytes fill one 64-byte line). panthor uses the GPU_CMD flush
because it also cleans the load/store caches.

If the AS of the VM is not active, no lock is needed: the page tables are simply written (and cleaned to memory) and are loaded by
the next UPDATE.

### 9.5 MMU faults

On an MMU IRQ for AS n:

Handle only bits [15:0] of the status; for each AS n set (lowest first):

1. Read AS_FAULTSTATUS and AS_FAULTADDRESS (decode: exception type [7:0] per 5.7, access type [9:8], bit 10 decoder fault versus
   slave fault, source id [31:16]).
2. Remember AS n as faulty, write MMU_IRQ_CLEAR bit n (the command-completed bits are always masked and never cleared).
3. Mark the VM as having an unhandled fault and disable the AS (9.4); this stops every access through it.
4. After the loop, run a scheduler tick at once. At the start of the tick every resident group whose VM has an unhandled fault gets
   all its queues marked fatal, so the tick terminates it (it reports DRM_PANTHOR_GROUP_STATE_FATAL_FAULT and its jobs fail).

Re-activating the VM later clears the fault flag and the pending IRQ bit and enables the AS again. panthor never grows memory on a
fault (tiler heaps grow through the OOM protocol instead, 10.10).

### 9.6 Buffer placement

| Buffer | VM | Size | Mapping |
|--------|----|------|---------|
| Ring buffer (one per queue) | group's user VM, kernel range | 4 KiB..64 KiB, power of two | uncached, no-exec |
| Ring input/output pointer page (one per queue) | MCU VM | 8 KiB, zeroed | uncached, no-exec |
| Sync objects (one 16-byte object per queue, contiguous) | group's user VM | 16 * queue count | uncached, no-exec |
| CSG suspend buffer (one per group) | MCU VM | CSG `suspend_size` | cached, no-exec |
| CSG protected-mode suspend buffer (one per group) | MCU VM | CSG `protm_suspend_size` | cached, no-exec |
| Tiler heap chunks | heap's user VM | `chunk_size` | cached, no-exec |
| Heap context pool (one per VM) | user VM | 128 * stride, rounded up to 4 KiB | cached, no-exec |
| Profiling slots (optional) | group's user VM | per job slot: 32 bytes (u64 cycles-before at 0, cycles-after at 8, timestamp-before at 16, timestamp-after at 24) | uncached, no-exec |
| Firmware sections | MCU VM at the image VA | `va_end - va_start` | per IFACE flags (8.3) |

"cached" means a write-back mapping (PTE AttrIndx 1, inner shareable); "uncached" means AttrIndx 0 (non-cacheable, outer
shareable). Every kernel buffer is mapped read/write for the GPU.

## 10. Command submission

### 10.1 Model

A user context creates a **group**: one VM, 1..`stream_num` **queues** (each a ring buffer and a CS slot when resident), core masks
and maximum core counts per endpoint, and a priority. The kernel owns the ring buffers. User space writes its command stream into its
own buffers and submits a `{stream_addr, stream_size, latest_flush}` per queue; the kernel appends a short sequence to the ring that
flushes caches, CALLs the user stream and signals a sync object.

### 10.2 CSG and CS interfaces

CSG input (offsets in the CSG input block):

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | req | bits below |
| 0x04 | ack_irq_mask | which ack changes raise JOB IRQ bit n |
| 0x08 | doorbell_req | bit j toggled = CS j has a request |
| 0x0C | cs_irq_ack | bit j: host's copy of cs_irq_req (acknowledges CS j events) |
| 0x18 | allow_neural | 64-bit neural-engine mask (kbase, v14.8 parts with a neural engine) |
| 0x20 | allow_compute | 64-bit shader core mask for compute |
| 0x28 | allow_fragment | 64-bit shader core mask for fragment |
| 0x30 | allow_other | 32-bit tiler mask |
| 0x34 | endpoint_req | [7:0] max compute cores, [15:8] max fragment cores, [19:16] max tiler, bit 20 exclusive compute, bit 21 exclusive fragment, [31:28] CSG priority |
| 0x38 | endpoint_req2 | 64-bit form of endpoint_req: the low 32 bits as above, plus [39:32] max neural engines, [47:40] compute priority threshold (0..0xFF), [51:48] compute priority ratio (0..0xF) (kbase). Used instead of `endpoint_req` on newer firmware (below) |
| 0x40 | suspend_buf | 64-bit GPU VA |
| 0x48 | protm_suspend_buf | 64-bit GPU VA |
| 0x50 | config | [3:0] address space number |
| 0x54 | iter_trace_config | kbase writes a per-group identifier here when iterator tracing is enabled (GLB req bit 11) |
| 0x58 | endpoint_task_limit | kbase, arch >= 14.8.4 only: endpoint task limit configuration (kbase leaves the default) |
| 0x60 | dvs_buf | 64-bit (kbase): deferred vertex shading buffer; [11:0] size, [63:12] pointer (4 KiB aligned) |

Which endpoint-request word to use: kbase writes the 64-bit form at 0x38 when the GPU is arch >= 14.8.4, and otherwise writes the
low word at 0x34 and the high word at 0x38 (an unaligned 64-bit field whose high word is zero on parts without a neural engine).
panthor writes the 64-bit form at 0x38 when the global interface version is >= 4.0.0, else only the 32-bit word at 0x34. The two rules
can differ only for a firmware whose interface version and GPU revision fall on different sides of the two thresholds; mainline
follows the interface-version rule, which tests what the firmware actually implements.
The upper fields are 0 unless a neural engine is present or the host wants to tune compute priority; 0 is the firmware default.

CSG req/ack bits:

| Bits | Name | Kind |
|-----:|------|------|
| 2:0 | STATE | config: 0 TERMINATE, 1 START, 2 SUSPEND, 3 RESUME |
| 4 | ENDPOINT_CONFIG | event: endpoint_req changed |
| 5 | STATUS_UPDATE | event: refresh the status_* outputs |
| 28 | SYNC_UPDATE | firmware event: a sync object was updated by a CS in this group |
| 29 | IDLE | firmware event: group idle |
| 30 | DOORBELL | |
| 31 | PROGRESS_TIMER_EVENT | firmware event: a CS made no progress within progress_timer |

CSG output:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | ack | |
| 0x08 | doorbell_ack | |
| 0x0C | cs_irq_req | bit j differs from cs_irq_ack = CS j has an event |
| 0x10 | status_endpoint_current | endpoints currently allocated: [7:0] compute, [15:8] fragment, [19:16] tiler, [31:24] neural (kbase) |
| 0x14 | status_endpoint_req | endpoints requested: same fields, plus bit 20 exclusive compute, bit 21 exclusive fragment, bit 22 exclusive neural (kbase) |
| 0x18 | status_state | bit 0 IDLE |
| 0x1C | resource_dep / progress_timer_state | panthor calls it resource_dep and does not read it; kbase calls the old meaning deprecated and reads it as PROGRESS_TIMER_STATE after a PROGRESS_TIMER_EVENT: the endpoint that made no progress, 0 compute, 1 fragment, 2 tiler, 3 neural |

CS input:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | req | bits below |
| 0x04 | config | [3:0] CS priority, [15:8] doorbell id |
| 0x0C | ack_irq_mask | |
| 0x10 | ringbuf_base | 64-bit GPU VA |
| 0x18 | ringbuf_size | bytes |
| 0x20 | heap_start | 64-bit; host writes a new tiler heap chunk here on TILER_OOM |
| 0x28 | heap_end | 64-bit |
| 0x30 | ringbuf_input | 64-bit GPU VA of the ring input page (insert, extract) |
| 0x38 | ringbuf_output | 64-bit GPU VA of the ring output page (extract, active) |
| 0x40 | instr_config | kbase: [3:0] address space (JASID) of the instrumentation buffer, [7:4] event size, [23:16] event state; 0 disables instrumentation |
| 0x44 | instrbuf_size | |
| 0x48 | instrbuf_base | 64-bit |
| 0x50 | instrbuf_offset_ptr | 64-bit |

CS req/ack bits:

| Bits | Name | Kind |
|-----:|------|------|
| 2:0 | STATE | config: 0 STOP, 1 START |
| 4 | EXTRACT_EVENT | event |
| 8 | IDLE_SYNC_WAIT | config: count a CS blocked on SYNC_WAIT as idle |
| 9 | IDLE_PROTM_PENDING | config |
| 10 | IDLE_EMPTY | config: count a CS with an empty ring as idle |
| 11 | IDLE_RESOURCE_REQ | config |
| 12 | IDLE_SHARED_SB_DEC | config (kbase): count a CS waiting on a shared scoreboard decrement as idle |
| 26 | TILER_OOM | firmware event: tiler heap exhausted |
| 27 | PROTM_PENDING | firmware event |
| 30 | FATAL | firmware event: unrecoverable CS error |
| 31 | FAULT | firmware event: recoverable fault |

CS output:

| Offset | Field | Notes |
|-------:|-------|-------|
| 0x00 | ack | |
| 0x40 | status_cmd_ptr | 64-bit GPU VA of the current instruction |
| 0x48 | status_wait | [15:0] scoreboard mask, [19:16] SB source (0 none, 8 WAIT instruction), [27:24] sync condition (0 LE, 1 GT, 5 GE (kbase)), bit 28 PROGRESS, bit 29 PROTM, bit 30 SYNC_64B, bit 31 SYNC wait |
| 0x4C | status_req_resource | resources the CS is requesting (kbase): bit 0 compute, bit 1 fragment, bit 2 tiler, bit 3 IDVS, bit 4 neural |
| 0x50 | status_wait_sync_ptr | 64-bit address being waited on |
| 0x58 | status_wait_sync_value | low 32 bits of the reference value |
| 0x5C | status_scoreboards | [15:0] bit n = scoreboard entry n is non-zero (kbase) |
| 0x60 | status_blocked_reason | [3:0]: 0 unblocked, 1 SB wait, 2 progress wait, 3 sync wait, 4 deferred, 5 resource, 6 flush |
| 0x64 | status_wait_sync_value_hi | high 32 bits (64-bit waits) |
| 0x80 | fault | [7:0] exception type, [31:8] exception data |
| 0x84 | fatal | same layout |
| 0x88 | fault_info | 64-bit (usually the faulting address) |
| 0x90 | fatal_info | 64-bit |
| 0xA0, 0xA4, 0xA8 | fault_trace_id0, fault_trace_id1, fault_trace_task | kbase: trace identifiers of the work that caused the last fault (logged only) |
| 0xB0, 0xB4, 0xB8 | fatal_trace_id0, fatal_trace_id1, fatal_trace_task | kbase: the same for the last fatal error |
| 0xC0 | heap_vt_start | count of VERTEX_TILER_STARTED heap operations |
| 0xC4 | heap_vt_end | count of VERTEX_TILER_COMPLETED |
| 0xCC | heap_frag_end | count of FRAGMENT_COMPLETED |
| 0xD0 | heap_address | 64-bit GPU VA of the heap context in use |

Ring-buffer pointer pages (one 8 KiB buffer per queue):

| Offset | Field | Writer |
|-------:|-------|--------|
| 0x0000 | insert (u64): byte offset (monotonic, not wrapped) one past the last instruction written | host |
| 0x0008 | extract (u64): host's copy of the extract point at submit | host |
| 0x1000 | extract (u64): byte offset of the next instruction the CS will read | firmware |
| 0x1008 | active (u32) | firmware |

The ring index wraps by `offset & (ringbuf_size - 1)`.

### 10.3 Scheduler initialisation

- CSG slot count = min(group_num, 31, 16): 31 because JOB_IRQ bit 31 is the global interface, 16 because each resident group must
  get a distinct CSG priority 0..15 (two groups of equal priority that share resources can deadlock the firmware scheduler).
- CS slot count = stream_num; scoreboard count = CS features [15:8]; register count = CS features [7:0] + 1.
- AS count for user VMs = popcount(AS_PRESENT & ~1). At least one is required.
- Doorbell for CSG slot n's queues: n + 1.

### 10.4 Programming a CS slot

1. In the ring pointer page set the host extract copy (0x0008) = the firmware extract (0x1000); insert must not be below it.
2. Write `ringbuf_base` (GPU VA in the group's VM), `ringbuf_size`, `ringbuf_input` and `ringbuf_output` (MCU VAs of the two halves
   of the pointer page).
3. Write `config` = queue priority (0..15) | (doorbell id << 8).
4. Write `ack_irq_mask` = 0xFFFFFFFF.
5. Configuration update of req: value IDLE_SYNC_WAIT | IDLE_EMPTY | STATE_START, mask IDLE_SYNC_WAIT | IDLE_EMPTY | STATE mask.
6. If insert != extract, restart the queue's job timeout (10.6). The CSG doorbell toggle in the group start makes the firmware look at
   the ring.

### 10.5 Starting, suspending and terminating a group

CSG requests are issued in batches. For a set of slots, each with a (value, mask) for its CSG `req`:

1. For each slot, write `req = (req & ~mask) | (value & mask)`. (For STATE the value is the new state; for an event bit such as
   ENDPOINT_CONFIG or STATUS_UPDATE the value is `ack ^ bit`, which is the toggle rule of section 6.)
2. Toggle the slots' bits in GLB `doorbell_req` (against GLB `doorbell_ack`) and ring doorbell 0 once.
3. For each slot wait for `(ack & mask) == (req & mask)` (100 ms). The STATE field counts as acknowledged only when all three of its
   bits match. Then: if ENDPOINT_CONFIG was acked, read back the CSG priority from `endpoint_req`; if STATE was acked, update the
   group state from ack STATE (START/RESUME = active, SUSPEND = suspended, TERMINATE = terminated, anything else = unknown, which
   schedules a reset); if STATUS_UPDATE was acked, read each CS's status (below).
4. A slot whose request is still not acked is "timed out"; the caller decides (a tick schedules a full reset).

When a group goes from active to suspended or terminated, write STATE = STOP into each of its CS `req` (configuration update, no
wait). When it becomes suspended, read each CS's state: `status_blocked_reason` = UNBLOCKED with ring insert == output extract and
`status_scoreboards` == 0 means the queue is idle; SYNC_WAIT means it is blocked on a sync object, and the host saves
`status_wait_sync_ptr`, the reference (`status_wait_sync_value`, with `_hi` as the upper half when `status_wait` bit 30 is set), and
the condition (`status_wait` [27:24]: 0 LE, 1 GT) for 10.6.

Start/resume of a group on CSG slot n:

1. Give the group's VM an AS (9.2); doorbell id for all its queues = n + 1.
2. Program every CS of the group (10.4).
3. Write `allow_compute`, `allow_fragment`, `allow_other` = the group's core masks.
4. Write `endpoint_req` (or `endpoint_req2`) = max_compute | max_fragment << 8 | max_tiler << 16 | slot_priority << 28.
5. Write `config` = AS number; `suspend_buf`, `protm_suspend_buf` = the group's suspend buffer MCU VAs (0 if none); `ack_irq_mask`
   = 0xFFFFFFFF.
6. Toggle CSG `doorbell_req` bits for all queues of the group.
7. Batch request: STATE = START (first time) or RESUME (after a suspend), together with a toggle of ENDPOINT_CONFIG.

Suspend: batch request STATE = SUSPEND. The firmware saves the group into `suspend_buf`. If some slots time out, batch request
TERMINATE for them (those groups are marked timed out; a group that was otherwise runnable is also marked innocent); slots that
still do not answer are treated as terminated. After the successful suspends, flush caches once with GPU_CMD 0x1104 (L2 and LSC clean)
and then check each suspended group's sync objects for completed jobs; if the flush fails, the suspended groups are treated as
terminated. Finally unbind every group from its slot (its VM becomes idle, its doorbell ids are cleared).

Terminate: batch request STATE = TERMINATE; the group's work is lost. The host then fails every in-flight job of the group (error
EINVAL for queues marked fatal, ETIMEDOUT if the group timed out, ECANCELED otherwise) and writes each queue's sync object with
`status` = 0xFFFFFFFF and `seqno` = the last sequence number issued, so anything waiting on it is released.

### 10.6 Scheduling algorithm (host side)

panthor's policy, which any driver must approximate because the firmware only arbitrates between resident slots:

- Groups are kept in per-priority run lists (LOW, MEDIUM, HIGH, REALTIME) and idle lists.
- A **tick** runs every 10 ms while more runnable groups exist than slots (or on events). It picks groups by priority, round-robin
  within a priority, fills the slots, assigns CSG priorities 15, 14, ... in pick order, evicts groups that were not picked
  (suspend), and starts new ones. REALTIME groups preempt lower ones immediately.

  The tick in detail:

  1. For every resident slot batch-request STATUS_UPDATE (refreshes idle/blocked state; a timeout schedules a reset). A group whose
     VM has an unhandled MMU fault gets all its queues marked fatal.
  2. If called early (before the 10 ms period ran out, e.g. for an event), first keep the resident groups that are not idle, and
     add runnable REALTIME groups.
  3. For priorities from REALTIME down to LOW, until the slots are full: take the resident groups of that priority except the one
     that currently has the highest CSG priority, then the runnable groups of that priority, then that first resident group last
     (this rotates the groups of equal priority). Skip groups that cannot run (destroyed, fatal, timed out, terminated) and idle
     groups. A group is skipped if its VM is new and all user ASes are already used by the picked groups.
  4. If slots remain, fill them with idle groups (resident first, then the idle lists), highest priority first.
  5. Apply, phase 1: for each resident group not picked, batch-request SUSPEND (or TERMINATE if it cannot run); for each picked
     resident group whose CSG priority changes, update `endpoint_req` [31:28] and toggle ENDPOINT_CONFIG. Wait. Unbind the evicted
     groups.
  6. Apply, phase 2: bind each picked non-resident group to the lowest free slot, program it (10.5) with the next CSG priority
     (15 for the first pick, decreasing), and batch-request START or RESUME plus ENDPOINT_CONFIG.
  7. If every picked group is idle, report the GPU idle (DVFS, runtime-PM reference dropped); else busy. Re-arm the tick for 10 ms
     after this one unless nothing needs rotation (no two non-idle groups competed for the same priority level).
- Groups whose queues are all idle (empty ring, or blocked on a sync wait that cannot yet be satisfied) are moved to the idle lists.
  A group blocked on SYNC_WAIT is re-checked when any SYNC_UPDATE arrives: when it was evicted the host saved
  `status_wait_sync_ptr`, the reference value (`status_wait_sync_value`, plus `_hi` if SYNC_64B) and the condition, and it now reads
  the sync object's seqno itself: the queue is runnable again when `seqno > ref` (GT) or `seqno <= ref` (LE).
- Each queue has a 5 s job timeout, restarted whenever a job of the queue completes and paused while the queue is not resident or has
  nothing in flight. When it expires the group is marked timed out; if it is resident a tick runs at once and terminates it,
  otherwise it is terminated directly (`DRM_PANTHOR_GROUP_STATE_TIMEDOUT`).
- When the global IDLE event fires, the host acks it and runs a tick (it may power down the GPU when nothing is runnable).

### 10.7 Event handling (JOB IRQ)

On JOB IRQ: read JOB_IRQ_STATUS, write the same value to JOB_IRQ_CLEAR. If the MCU is not booted yet, only note bit 31. Otherwise:

Every IRQ wakes the threads waiting for GLB/CSG acks (section 6); those waiters compare req and ack themselves.

Global (bit 31): read GLB req and ack; event bits are `(req ^ ack) & 0x07F00000`. Only IDLE is acted on: acknowledge it (copy the
ack bit into req) and run a tick.

For each CSG bit n set (lowest first):

1. Read CSG `req`, `ack`, `cs_irq_req` (output) and `cs_irq_ack` (input). If `req == ack` and `cs_irq_req == cs_irq_ack` there is
   nothing to do.
2. Write `cs_irq_ack = cs_irq_req` (acknowledges the per-CS interrupt summary).
3. Acknowledge SYNC_UPDATE, IDLE and PROGRESS_TIMER_EVENT by copying those ack bits into req.
4. IDLE: run a tick. PROGRESS_TIMER_EVENT: a CS made no progress; mark the group timed out and run a tick at once (the tick
   terminates it; user space sees DRM_PANTHOR_GROUP_STATE_TIMEDOUT).
5. For each CS j whose bit differs between `cs_irq_req` and the old `cs_irq_ack`, with `events = (cs req ^ cs ack) & 0xCC000000`:
   - FATAL: read `fatal`/`fatal_info`; mark queue j of the group fatal. If the exception type is CS_UNRECOVERABLE (0x41) schedule a
     full GPU reset (and cancel the pending tick); otherwise run a tick at once (it terminates the group).
   - FAULT: read `fault`/`fault_info`. Jobs whose ring range contains the CS's current extract pointer are completed with an error
     (EINVAL). The CS itself continues to the next ERROR_BARRIER, propagating the error to sync objects.
   - TILER_OOM: queue the OOM work (10.10); it is acknowledged there, not here.
   - Acknowledge FATAL and FAULT by copying their ack bits into the CS req.
   - If FAULT or TILER_OOM was seen, remember CS j for a doorbell.
6. SYNC_UPDATE: check every queue of the group for completed jobs (sync object `seqno` >= the job's sequence number) and run the
   sync-wait re-evaluation (10.6).
7. Toggle the remembered CS bits in CSG `doorbell_req`; then always toggle GLB `doorbell_req` bit n and ring doorbell 0.

### 10.8 Kernel ring sequence per job

Registers: `X = cs_reg_count - 4` (first unpreserved register). All values below are CS instructions (Commands companion).
The sequence is padded with NOPs to a multiple of 64 bytes (8 instructions). With profiling disabled it is:

| # | Instruction | Effect |
|--:|-------------|--------|
| 1 | MOVE32 r(X+2) = latest_flush | flush id from the submit |
| 2 | FLUSH_CACHE2 L2 clean+invalidate, LSC clean+invalidate, other invalidate, flush id r(X+2), wait mask 0, signal slot 0 (low 16 bits 0x0233) | flush reduction: the CS may skip the flush when a flush already happened after `latest_flush` was sampled; the exact comparison is not given by any source (section 19), and correctness never depends on it because a stale or small ID only causes an extra flush |
| 3 | MOVE48 r(X..X+1) = stream_addr | |
| 4 | MOVE32 r(X+2) = stream_size | |
| 5 | WAIT scoreboard mask 0x0001 | wait for the flush (slot 0) |
| 6 | CALL address r(X), length r(X+2) | run the user stream |
| 7 | MOVE48 r(X..X+1) = address of the queue's sync object | |
| 8 | MOVE48 r(X+2..X+3) = 1 | |
| 9 | WAIT all scoreboards (mask = (1 << sb_count) - 1) | |
| 10 | SYNC_ADD64 system scope, error propagate, value r(X+2), address r(X), signal none | seqno += 1 |
| 11 | ERROR_BARRIER | clear the error state for the next job |

With profiling, pairs of instructions are inserted: MOVE48 r(X..X+1) = slot address + 0 and STORE_STATE (state 1, cycle count,
address register X) between steps 2 and 3; MOVE48 r(X+2..X+3) = slot address + 16 and STORE_STATE (state 0, timestamp, address
register X+2) after them; and the same two pairs with offsets 8 and 24 between steps 6 and 7. The STORE_STATE words are
`(40 << 56) | (reg << 40) | (state << 32)` (no wait mask, no signal slot, offset 0). The longest sequence is 19 instructions, padded to
24 (three 64-byte lines), which is why panthor reserves 24 instructions per job. The slot index cycles through
`ceil(ringbuf_size / (8 * smallest profiled job length))` slots.

The fixed words (X = first unpreserved register): step 1 `(2 << 56) | ((X+2) << 48) | latest_flush`; step 2
`(36 << 56) | ((X+2) << 40) | 0x233`; step 5 `(3 << 56) | (1 << 16)`; step 6 `(32 << 56) | (X << 40) | ((X+2) << 32)`; step 9
`(3 << 56) | (sb_mask << 16)`; step 10 `(51 << 56) | (X << 40) | ((X+2) << 32) | 1`; step 11 `47 << 56`. MOVE48 is
`(1 << 56) | (reg << 48) | value48`, MOVE32 `(2 << 56) | (reg << 48) | value32`.

Submit:

1. Check `stream_addr` 64-byte aligned and `stream_size` a multiple of 8; `stream_size` and `stream_addr` must be both zero or both
   non-zero; `latest_flush` bits [30:24] zero. A submit with size 0 only orders sync operations: nothing is written to the ring and
   its completion is that of the queue's previous job.
2. Copy the sequence into the ring at `insert & (size - 1)`, wrapping at the end of the ring; the ring must have room (`insert -
   extract <= size - seq_size`; panthor accounts this with a credit of one per instruction and a limit of `size / 8`).
3. Write barrier; set input page `extract` = output page `extract`; set input `insert` += seq_size.
4. If the group is resident, ring the queue's doorbell (write 1 to doorbell CSG_slot + 1) and restart the queue's timeout, otherwise
   move the group to its run list and ask for a tick: at once for a REALTIME group, when a resident group may be idle, or when a CSG
   slot is free; otherwise at the end of the current 10 ms period.
5. Completion: the queue's sync object `seqno` reaches the job's sequence number (sequence numbers start at 1 and increase by 1 per
   non-empty job). Errors: sync object `status` non-zero.

Sync object layout (64-bit): `seqno` u64 at 0, `status` u32 at 8, pad u32 at 12. 32-bit form: `seqno` u32 at 0, `status` u32 at 4.

### 10.9 CS instruction set

Every instruction is 64 bits: opcode in bits [63:56], operands below. Full encodings per version are in
[MaliValhallCsf.Commands.md](MaliValhallCsf.Commands.md). A CS has `cs_reg_count` 32-bit registers (r0..), 64-bit operands use an
even/odd pair. Rules a code generator must follow:

- **Scoreboards**: asynchronous instructions take a `wait mask` (scoreboard entries that must drain before the instruction starts)
  and a `signal slot` (entry incremented while it runs). An instruction must not wait on the slot it signals. 8 entries on v10, 16 on
  v11+. On v10 SET_SB_ENTRY selects which entry tracks endpoint (RUN_*) tasks and which tracks other work (loads/stores); on v11+
  SET_STATE(_IMM32) selects them individually, and async instructions also have a defer mode (immediate, or deferred until a
  previously selected state).
- Always asynchronous: FLUSH_CACHE2, FINISH_TILING, LOAD_MULTIPLE, STORE_MULTIPLE, RUN_*. Asynchronous when given a wait mask:
  FINISH_FRAGMENT, SYNC_ADD/SET, STORE_STATE, TRACE_POINT, HEAP_OPERATION, SHARED_SB_INC.
- A register written by LOAD_MULTIPLE must not be read, and a register used by STORE_MULTIPLE must not be overwritten, until its
  scoreboard entry is waited on.
- RUN_* instructions read their staging registers when issued; all loads into them must be complete first.
- BRANCH: signed 16-bit offset in instructions relative to the next instruction, condition on a 32-bit register (LEQUAL 0,
  GREATER 1, EQUAL 2, NEQUAL 3, LESS 4, GEQUAL 5, ALWAYS 6; signed compare against zero). 64-bit conditions are built from two
  branches.
- CALL/JUMP take a 64-bit address register and a 32-bit length register (bytes). CALL returns at the end of the callee buffer;
  the call stack depth is limited (CS_CALL_STACK_OVERFLOW fault).
- Long streams are split into chunks linked by MOVE48 (address), MOVE32 (length) and JUMP; Mesa's builder uses registers
  nr_regs - 2 (address pair, with nr_regs - 1) and nr_regs - 3 (length) for this.
- A user stream must not keep values in the last `unpreserved_cs_reg_count` (4) registers across a submit: the kernel ring sequence
  (10.8) overwrites them. Mesa treats max(unpreserved count, 4) registers at the top as reserved for the kernel.
- SET_EXCEPTION_HANDLER installs a CS function called on an exception; type 2 = TILER_OOM (10.10).
- FLUSH_CACHE2 modes: L2 and LSC: 0 none, 1 clean, 3 clean+invalidate; other: 0 none, 2 invalidate.
- SYNC_* scope: 0 system, 2 CSG. SYNC_WAIT conditions: LEQUAL (the wait ends when `*addr <= ref`) and GREATER (the wait ends when
  `*addr > ref`); only these two are valid. `error reject` makes the wait fail if the sync object has an error.
- STORE_STATE states: 0 timestamp, 1 cycle count, 2 disjoint count, 3 error status.
- HEAP_OPERATION: 0 vertex/tiler started, 1 vertex/tiler completed, 3 fragment completed (they update the counters the kernel uses
  for OOM decisions).

v10 opcodes:

| Op | Name | Op | Name |
|---:|------|---:|------|
| 0 | NOP | 32 | CALL |
| 1 | MOVE48 | 33 | JUMP |
| 2 | MOVE32 | 34 | REQ_RESOURCE |
| 3 | WAIT | 36 | FLUSH_CACHE2 |
| 4 | RUN_COMPUTE | 37 | SYNC_ADD32 |
| 5 | RUN_TILING | 38 | SYNC_SET32 |
| 6 | RUN_IDVS | 39 | SYNC_WAIT32 |
| 7 | RUN_FRAGMENT | 40 | STORE_STATE |
| 8 | RUN_FULLSCREEN | 41 | PROT_REGION |
| 9 | FINISH_TILING | 42 | PROGRESS_STORE |
| 11 | FINISH_FRAGMENT | 43 | PROGRESS_LOAD |
| 16 | ADD_IMMEDIATE32 | 44 | RUN_COMPUTE_INDIRECT |
| 17 | ADD_IMMEDIATE64 | 47 | ERROR_BARRIER |
| 18 | COMPARE_SELECT32 (UMIN32) | 48 | HEAP_SET |
| 20 | LOAD_MULTIPLE | 49 | HEAP_OPERATION |
| 21 | STORE_MULTIPLE | 50 | TRACE_POINT |
| 22 | BRANCH | 51 | SYNC_ADD64 |
| 23 | SET_SB_ENTRY | 52 | SYNC_SET64 |
| 24 | PROGRESS_WAIT | 53 | SYNC_WAIT64 |
| 25 | SET_EXCEPTION_HANDLER | | |

Later versions add: v11 LOGIC_OP32, NEXT_SB_ENTRY, SET_STATE and SET_STATE_IMM32, SHARED_SB_INC/DEC, MOVE_REG32 and bit operations,
and drop RUN_TILING; v12 RUN_IDVS2 (replaces RUN_IDVS); v13 arithmetic families, BFEXT/BFINS and shifts; v14 RUN_FRAGMENT2 and ENOP.
Exact numbers are in the companion file.

### 10.10 Tiler heaps and the OOM protocol

A tiler heap is a linked list of chunks the tiler writes polygon lists into.

Chunk: `chunk_size` bytes (128 KiB .. 8 MiB, multiple of 4 KiB), 4 KiB aligned. The first 64 bytes are a header:

| Offset | Field |
|-------:|-------|
| 0x00 | next (u64): `(next_chunk_va & ~0xFFF) | (chunk_size >> 12)`; 0 for the last chunk |
| 0x08 | 14 x u32 must be zero |

Heap context: 32 bytes, zero-initialised, owned by the firmware/tiler. kbase documents one field: the u64 at offset 0 is the head of
the heap's free-chunk list, in the chunk-header encoding (`(chunk_va & ~0xFFF) | (chunk_size >> 12)`, 0 = empty); the chunks on that
list are linked through their own headers. kbase's memory-pressure reclaim walks this list, frees chunks from its head (keeping at least a minimum count) and writes the new head back. Offsets 8..31 are private to the
firmware: no source describes them, and a driver must only zero them at creation. Allocated in a per-VM pool: one
buffer of `128 * stride` bytes rounded up to 4 KiB, `stride = align(32, L2 line size)` where the line size is
`1 << L2_FEATURES[7:0]`. Heap `id` (0..127) uses the context at `pool_va + id * stride`; the kernel finds the heap from the context
VA the firmware reports (`heap_address`) as `(heap_address - pool_va) / stride`. The CS points at it with HEAP_SET.

Creating a heap (kernel): require `initial_chunk_count` >= 1 and <= `max_chunks`, and `chunk_size` a multiple of 4 KiB (the CPU page
size in panthor) in 128 KiB..8 MiB. Allocate `initial_chunk_count` chunks with zeroed headers and link them through the headers (each
new chunk is placed in front, its `next` pointing at the previous first chunk), zero the heap context, return the heap context VA and
the first chunk VA. `target_in_flight` is the number of render passes allowed in flight before the kernel stops growing the heap.

User-space setup (Mesa): write a TILER_HEAP descriptor (Descriptors companion) with `size` = chunk size, `base` = first chunk VA,
`bottom` = base + 64, `top` = base + chunk size (kbase reads the same 32 bytes as: u32 word 0, u32 size, u64 pointer at 8, u64 low
pointer at 16, u64 high pointer at 24; the tiler keeps the chunk it is currently filling in `pointer`, in the chunk-header encoding,
and kbase's reclaim may also free chunks linked behind it when user space passed the descriptor's VA at heap creation); point TILER_CONTEXT.heap at it; run HEAP_SET with the heap context VA once per queue;
install a TILER_OOM exception handler with SET_EXCEPTION_HANDLER.

Per render pass: HEAP_OPERATION vertex/tiler started before the first draw, vertex/tiler completed after FINISH_TILING, then
RUN_FRAGMENT, then FINISH_FRAGMENT with the `completed top/bottom` chunk range from the tiler context (offset 40) to return the used
chunks to the heap's free list, with "increment fragment completed".

OOM handling (CS event TILER_OOM on CS j):

1. Read `heap_vt_start`, `heap_vt_end`, `heap_frag_end` and `heap_address` from the CS output.
2. `in_flight = vt_start - frag_end`; `pending = vt_end - frag_end`. If `frag_end > vt_end` or `vt_end >= vt_start` the counters are
   inconsistent: treat as a fault.
3. If `in_flight <= target_in_flight` and the chunk count is below `max_chunks`, allocate a new chunk with a zeroed header (`next` =
   0; the firmware links it) and add it to the heap's list; else (or if the allocation fails for lack of memory) give no chunk, value 0
   (the firmware then waits for fragment work to free chunks or runs the user's OOM exception handler, which performs
   an incremental render). Any other failure (bad counters, unknown heap context, no heap pool) marks queue j fatal and runs a tick,
   without acknowledging the event.
4. Write CS `heap_start` = `heap_end` = `(chunk_va & ~0xFFF) | (chunk_size >> 12)` (the same encoding as a chunk header's `next`),
   or 0 when no chunk is given.
5. Acknowledge TILER_OOM (copy ack bit to req), toggle CS j in CSG `doorbell_req`, toggle GLB `doorbell_req` bit n, ring doorbell 0.
6. If the group was evicted from its slot while the chunk was being allocated, skip steps 4..5 and free the new chunk again.

Mesa's OOM handler (user stream, called by the firmware when no chunk is given): it renders the partial frame with a
"first" or "middle" incremental-render FBD, increments a counter in its OOM context, runs FINISH_FRAGMENT on the completed chunk range,
zeroes the completed-chunk fields in the tiler context (offsets 0, 40, 48) and flushes caches. The final fragment pass then uses the
"last" FBD if the counter is non-zero.

### 10.11 Protected mode

panthor does not implement protected mode (it skips PROT firmware sections and never acknowledges PROTM_PENDING). kbase does; its
procedure is below. Protected mode is optional: a driver without it must leave CS PROTM_PENDING unacknowledged, and a stream that
reaches a PROT_REGION instruction then stalls until the group is terminated.

Requirements:

- A protected-memory allocator provided by the platform (the secure world). kbase finds it through the DT phandle property
  `protected-memory-allocator` on the GPU node; without it protected mode is unsupported. The host cannot read or write protected
  memory; it only obtains physical pages from the allocator and maps them.
- Firmware IFACE sections with the PROT flag (bit 5; in the shipped images the 256 KiB section at MCU VA 0x03000000, RD, WR, cached,
  no data) are backed with protected pages and mapped in the MCU VM like the other sections.
- Each group that may use protected mode gets a protected suspend buffer of the CSG `protm_suspend_size`, from protected memory,
  mapped in the MCU VM; its MCU VA goes into CSG input `protm_suspend_buf` (0x48) whenever the group is put on a slot.

Entering (kbase `scheduler_group_check_protm_enter`):

1. A CS that reaches a protected region raises PROTM_PENDING (CS ack bit 27 toggled). The host records it per group.
2. At a scheduling point, only if the GPU is not already in (or entering or leaving) protected mode, only for the highest-priority
   group that is running on its slot, and only if its address space is enabled: acknowledge PROTM_PENDING on each pending CS of that
   group (copy CS ack bit 27 into CS req). Do not acknowledge PROTM_PENDING after step 3 has been sent: the firmware samples those ack
   bits when it receives PROTM_ENTER, and a later ack might never be acted on.
3. Stop issuing MMU commands (kbase holds a lock against them for the whole transition, so that no lock region is held when the GPU
   switches), toggle GLB req bit 4 PROTM_ENTER and ring doorbell 0.
4. Wait for the GLB ack of PROTM_ENTER (normal ack timeout), then poll GPU_STATUS bit 7 (PROTECTED_MODE_ACTIVE) every 10 us for up
   to 50 ms, stopping early if the firmware has already left protected mode (step 6). A timeout of either wait means a full reset
   (15.4).
5. While the GPU is in protected mode the host-visible performance and IPA counters stop counting (kbase marks them as such).

Leaving:

6. When the protected work is done, or when the host sends any request that needs the firmware (kbase sends PING to force it), the
   firmware leaves protected mode and raises GLB PROTM_EXIT (ack bit 23 toggled). Acknowledge it by copying ack bit 23 into req, and
   resume normal scheduling. kbase forces an exit with a PING when a group has stayed in protected mode longer than its protected
   progress timeout; if no PROTM_EXIT follows, it resets the GPU.
7. A GPU reset always leaves protected mode: kbase's "leave protected mode" operation at the GPU level is a soft reset, and it
   checks GPU_STATUS bit 7 is clear after every reset. GPU_CMD SET_PROTECTED_MODE (5) is a job-manager-era command; on CSF the
   firmware performs the switch.

### 10.12 Performance counters

panthor does not use the counter interface; kbase's sampling protocol (`hwcnt/backend/mali_kbase_hwcnt_backend_csf_if_fw.c`,
`mali_kbase_hwcnt_backend_csf.c`) is:

Sizes, read once after boot:

- Block size: PRFCNT_FEATURES (GPU_CONTROL 0x068, v11+) [7:0] * 256 bytes; without that register 256 bytes (64 values of 4 bytes).
- From the global control block: hardware bytes = `perfcnt_size[15:0] * 256`, firmware bytes = `perfcnt_size[31:16] * 256`,
  metadata bytes = `prfcnt_features[3:0] * 256` (8.5). Firmware bytes must be 0, one block (global firmware block only), or
  `(1 + group_num)` blocks (global block plus one per CSG slot); anything else is unsupported.
- One sample = metadata + firmware + hardware bytes.

Ring buffer: `count` samples, `count` a power of two and at most 255 (it goes into an 8-bit field); kbase maps it in the MCU VM at
VA 0x1_0000_0000, GPU write-only, no-exec, non-cacheable, and reads it from the CPU.

Enabling (all GLB input fields; then ring doorbell 0 and wait for the PRFCNT_ENABLE ack):

1. `perfcnt_as` (0x24) = the address space the buffer is mapped in (0 = MCU VM); `perfcnt_base` (0x28) = buffer VA;
   `perfcnt_extract` (0x30) = 0.
2. Counter enable bitmaps, one bit per group of 4 counter values of a block (bit n enables values 4n..4n+3; kbase builds the 32-bit
   word from its 128-bit per-value map):
   `perfcnt_csf_enable` (0x50, front end), `perfcnt_shader_enable` (0x54), `perfcnt_tiler_enable` (0x58), `perfcnt_mmu_l2_enable`
   (0x5C), `perfcnt_fw_enable` (0x48), `perfcnt_csg_enable` (0x4C), and on neural-engine parts `perfcnt_neural_enable` (0x60).
   `perfcnt_csg_select` (0x44) = mask of CSG slots to count (kbase: all, `(1 << group_num) - 1`).
3. `perfcnt_config` (0x40) = `count` in [7:0], counter set in [9:8] (0 primary, 1 secondary, 2 tertiary), bit 10 = 1 (write the
   metadata blocks).
4. Set ack_irq_mask bits 5 (ENABLE), 6 (SAMPLE), 24 (THRESHOLD) and 25 (OVERFLOW); set GLB req bit 5 PRFCNT_ENABLE to 1 (a config
   bit, written as a level).

Disabling: clear req bit 5 (level), ring doorbell 0, wait for its ack, and clear the four ack_irq_mask bits.

Sampling: toggle GLB req bit 6 PRFCNT_SAMPLE and ring doorbell 0. When its ack arrives the firmware has written a new sample.
`perfcnt_extract` (GLB input 0x30, host) and `perfcnt_insert` (GLB output 0x18, firmware) are free-running u32 sample indices; the
samples `extract .. insert - 1` are ready, sample `i` is at byte `(i & (count - 1)) * sample_size`. After reading them the host
writes the new `perfcnt_extract`. The firmware raises THRESHOLD (bit 24) when the buffer is filling up and OVERFLOW (bit 25) when samples
were lost; acknowledge both by copying the ack bit into req, consume the samples on THRESHOLD, and treat OVERFLOW as lost data (kbase
treats it as a recoverable error). Counter values are cleared at each
sample, so a sample holds the counts since the previous one.

Sample layout, in blocks of the block size, in this order: metadata blocks; firmware blocks (global, then one per CSG slot); one
front-end (CSF) block; one tiler block; one memory-system block per L2 slice (MEM_FEATURES [11:8] + 1); one shader-core block per
bit position up to the highest set bit of SHADER_PRESENT (absent cores keep their slots); on v14.8 parts with a neural engine, one
neural block per shader-core position. Each block starts with 4 header words: words 0 and 1 are a 64-bit GPU timestamp (kbase reads
the sample time from the first block after the metadata), word 2 is the enable mask the block was sampled with, word 3 is not named; the
counters follow as u32 values. The meaning of each counter is product-specific and outside this document.

## 11. Rendering and compute state

The descriptors are in [MaliValhallCsf.Descriptors.md](MaliValhallCsf.Descriptors.md). On CSF the job descriptors of JM Valhall are
gone: the RUN_* instructions take their parameters from **staging registers** (SR) in the CS register file. SR numbers per version
are in the Commands companion (enums COMPUTE SR, IDVS SR, FRAGMENT SR, FULLSCREEN SR).

v10 compute SRs: r0..r6 SRT (resource table) pointers 0..3 (64-bit, step 2), r8..r14 FAU (push constants) 0..3, r16..r22 SPD (shader
program descriptor) 0..3, r24..r30 TSD (thread storage) 0..3, r32 global attribute offset, r33 workgroup size, r34..r36 job offset
x/y/z, r37..r39 job size x/y/z. RUN_COMPUTE selects which of the four SRT/FAU/SPD/TSD sets to use and gives the task increment and
axis.

FAU register value: `push_constant_va | (count << 56)`, count in 64-bit units.

Fragment (v10..v13): r40 FBD pointer, r42 bounding box min (`y << 16 | x`), r43 bounding box max (inclusive), r44 TEM pointer, r46 TEM
row stride. v14 moved fragment state to SRs loaded from the FBD (frame size, sample positions, flags, Z clear, tiler descriptor, RTD,
DBD, frame argument, frame shader DCD) and uses RUN_FRAGMENT2.

Draws use RUN_IDVS (v10/v11) or RUN_IDVS2 (v12+) with IDVS SRs for the tiler context, scissor, viewport, depth clamps, index buffer,
counts and offsets, blend descriptors, ZSD, varying size and DCD words. On v12+ the vertex and fragment resource selectors moved: Mesa
places fragment SRT/FAU/SPD at offset +2 registers (+4 on v10/v11).

Tiler context (v10, 32 words, 64-byte aligned): polygon list pointer, hierarchy mask (13 bits), sample pattern, first provoking
vertex, FB width/height minus 1, layer count/offset, heap descriptor pointer, geometry buffer and size, completed top/bottom (words
10..13), private state (words 24..31). Hierarchy mask choice (Mesa): on v12+ use 0 (hardware chooses) if the bin pointers fit the
budget (chunk size - 64); otherwise start from a spread mask for `max_levels` < 8 ({0, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE}) or
all levels, shift it so the coarsest level covers the frame, clear levels finer than the tile size, and clear more fine levels until
the bin pointer size (8 bytes per bin before v12, 16 from v12; bins counted per enabled level, rounded up to multiples of 8) fits.

## 14. Interrupts

| Line | Status register | Handling |
|------|-----------------|----------|
| gpu | GPU_IRQ_STATUS (0x2C); on v14 also PWR_IRQ_STATUS (0x80C) | Enabled GPU bits: FAULT, PROTECTED_FAULT, RESET_COMPLETED, CLEAN_CACHES_COMPLETED. FAULT: read GPU_FAULTSTATUS/ADDRESS and log; the others wake waiters. On v14 the PWR block has its own IRQ registers but shares the `gpu` line (both handlers are registered on it as a shared interrupt); enabled PWR bits: 0..5, 30, 31 |
| job | JOB_IRQ_STATUS (0x100C) | firmware events (10.7) |
| mmu | MMU_IRQ_STATUS (0x200C) | page faults (9.5) |

Each block's IRQ registers are RAWSTAT +0x0, CLEAR +0x4, MASK +0x8, STATUS +0xC (STATUS = RAWSTAT & MASK).

Panthor's handler pattern for each line: in the hard IRQ, if the block is suspended or STATUS is 0 return "not mine"; else write
MASK = 0 and defer to a thread. The thread loops: read `RAWSTAT & enabled mask`; stop when 0; write CLEAR with those bits (the GPU,
JOB and PWR handlers clear first, then process; the MMU handler clears per AS while processing, 9.5); process. Then restore MASK.
Polling RAWSTAT in the loop picks up events that arrive while MASK is 0. To suspend a line write MASK = 0 and wait for running
handlers; to resume write CLEAR = enabled mask, then MASK = enabled mask (events from before the resume are dropped).

## 15. Power, clocks, thermal, reset

### 15.1 DVFS

devfreq with the `simple_ondemand` governor: up threshold 45 %, down differential 5 %, polling 50 ms. Busy time = time with any job
or group resident. Changing OPP: set the `core` clock rate and regulator voltages per the OPP table.

### 15.2 Runtime suspend and resume

Suspend (after 50 ms idle), panthor's order:

1. Unmap the user LATEST_FLUSH mapping; while suspended a user access gets a dummy page whose first word reads 1 (a value that
   always forces a full flush, so a stale flush ID is harmless).
2. Suspend the scheduler: stop the tick, suspend all resident groups (10.5; escalate to TERMINATE for slots that do not answer),
   flush caches (GPU_CMD 0x1104) and unbind every group from its slot.
3. Firmware: stop the watchdog, halt the MCU (8.7, with halt; a clean halt makes the next start fast), stop it (MCU_CONTROL = 0),
   mask the JOB IRQ.
4. MMU: mask the MMU IRQ, disable every active AS (9.4).
5. GPU: mask the GPU IRQ. If the halt was clean, power off L2 (7.6); else soft reset (7.2/7.4).
6. v14: mask the PWR IRQ.
7. Disable clocks (`coregroup`, `stacks`, `core`).

If a step fails the device is left suspended and a full reset is scheduled for the resume.

Resume:

1. Enable clocks (`core`, `stacks`, `coregroup`).
2. v14: unmask the PWR IRQ.
3. GPU: unmask the GPU IRQ and power on L2 (7.3/7.5); no soft reset.
4. MMU: forget all AS assignments (VMs get one again when used), unmask the MMU IRQ.
5. Firmware: fast restart if the MCU halted cleanly and no reset is pending, else slow restart (8.7). If the fast one fails, run
   the slow one.
6. Scheduler: run a tick at once; it restarts groups (RESUME from the suspend buffers).
7. Restore the LATEST_FLUSH mapping (faulted in again on the next access).

If the firmware cannot be restarted, the device stays off (the scheduler is stopped) and resume fails.

### 15.3 Hang detection

- Firmware watchdog: PING every 12 s with a 100 ms ack timeout.
- Job timeout 5 s per queue.
- PROGRESS_TIMER_EVENT from the firmware (no progress in 1280000 * 1024 cycles).
- Timeouts on any CSG/GLB ack (100 ms), MMU command (100 ms), cache flush (100 ms) or MCU halt (1 s).

Any of these schedules a full reset (15.4).

### 15.4 Full GPU reset

1. Scheduler pre-reset: stop the tick, suspend all resident groups (10.5). A group whose suspend timed out is marked timed out and,
   if it could otherwise still run, innocent (it was a victim of the hang). Groups that suspended keep their state for a RESUME.
   Unbind all groups from their slots.
2. Firmware pre-reset: stop the watchdog, mask the JOB IRQ, write MCU_CONTROL = 0 and wait for MCU_STATUS = 0 (10 us poll, 100 ms).
   No halt is attempted on a hang, so the restart is always slow.
3. MMU pre-reset: mask the MMU IRQ only (no AS disable; the soft reset clears the MMU).
4. Soft reset (7.2/7.4), then L2 power on (7.3/7.5).
5. MMU post-reset: forget all AS assignments, unmask the MMU IRQ. AS0 and user VMs are enabled again when first used.
6. Firmware post-reset: slow restart (8.7): activate AS0, reload every section, boot (8.4).
7. Scheduler post-reset: groups that cannot run any more are terminated (their jobs fail with ETIMEDOUT or ECANCELED, their sync
   objects get status ~0); the others go back to the run lists and resume from their suspend buffers at the next tick.

User space sees `DRM_PANTHOR_GROUP_STATE_TIMEDOUT` for timed-out groups, plus `INNOCENT` (driver 1.3+) for those caught in another
group's hang; a group is never marked "guilty" explicitly.

panthor never issues a hard reset (GPU_CMD 0x201). If the firmware cannot be restarted after the soft reset, the device is made
unusable (no more resets are attempted). A reset requested while the device is suspended or suspending is deferred: the resume does a
slow boot instead.

### 15.5 Cache flush from the host

1. Only one flush at a time.
2. Clear CLEAN_CACHES_COMPLETED (bit 17) in GPU_IRQ_CLEAR.
3. Write GPU_CMD = 4 | (l2 | lsc << 4 | other << 8) << 8.
4. Wait for bit 17 (100 ms). On timeout, check RAWSTAT once more before declaring a failure.

## 16. Quirks and workarounds

| Condition | Workaround |
|-----------|------------|
| MediaTek MT8196 (`mediatek,mt8196-mali`) | Program ASN_HASH[0..2] = 0xB, 0xE, 0x0 and set L2_CONFIG bit 24 before powering L2 (arch >= 11) |
| Fused shader cores (nvmem `shader-present`) | Use the nvmem mask instead of SHADER_PRESENT everywhere (core_en_mask, group masks, user-visible info) |
| Firmware scheduler deadlock with equal CSG priorities | Give every resident CSG a distinct priority; limits slots to 16 |
| JOB IRQ bit 31 reserved for the global interface | Use at most 31 CSG slots |
| Interface version >= 4.1.0 | HALT via GLB STATE field instead of the HALT bit; add STATE to ack_irq_mask |
| `dma-coherent` without ACE-Lite support | Refuse coherency (probe error) |
| `latest_flush` from user space | Bits [30:24] must be 0 (reserved); reject otherwise |
| arch_major not 10..14 | Not supported (v15 hardware has no kernel support at these commits) |
| G715 / G720 / G725 marketing names | Depend on core count and GPU_FEATURES bit 2, not only on GPU_ID |
| Erratum GPU2019_3901 (kbase: TODX, TGRX, TVAX, TTUX; all revisions) | Before an AS FLUSH_MEM while the L2 is on: send LOCK and wait for it, flush the LSC with GPU_CMD (LSC clean+invalidate, 0x3004) and wait, wait (up to 50 ms) for SHADER_PWRTRANS to read 0, then send FLUSH_PT instead of FLUSH_MEM. Shader cores powering down could otherwise drop the LSC flush for unmapped pages. kbase also blocks MMU commands while it changes the shader core mask on these parts. panthor's GPU_CMD flush (9.4) includes the LSC but does not wait for SHADER_PWRTRANS; follow kbase on these parts |
| Erratum TURSEHW_2716 (kbase: TTUX and later, TTIX, TKRX, TDRX) | Before letting the MCU wake from sleep (re-enabling MCU doorbells), poll AS0 AS_STATUS bit 1 (AS_ACTIVE_INT) until 0; if it stays set, reset the GPU |
| Erratum TITANHW_2922 (kbase: TTUX r0p1 and later revisions listed, TTIX r0p0, TKRX r0p0) | Write MCU_CONTROL = 0 only after the L2 has powered off (7.6) |
| Erratum TITANHW_2938 (kbase: TODX..TTIX) | When the GPU sleep feature is used: after a FLUSH_MEM issued while the L2 is powering down, poll L2_PWRTRANS until 0 |
| Erratum TURSEHW_1997 (kbase: TTUX r0p0 and r0p1) | Do not use GPU sleep (MCU sleep while the host keeps the L2 on) |
| Firmware sleep-on-idle (kbase) | Only from arch 11.8.10 (arch_major > 11, or 11 with minor >= 8 and rev >= 10): idle_timer_config bit 9 |
| MCU fault on AS0 (kbase) | A page fault in AS0 is a firmware bug: kbase reports it and resets the GPU without processing other faults |

## 17. Kernel-to-user interface (panthor, driver version 1.9)

Tyr (Rust) currently implements only DEV_QUERY with the panthor structures; everything below is panthor.

Ioctls (DRM_COMMAND_BASE + n, all read/write):

| n | Ioctl | Structure (fields in order) |
|--:|-------|-----------------------------|
| 0 | DEV_QUERY | type u32, size u32, pointer u64 |
| 1 | VM_CREATE | flags u32 (0), id u32 (out), user_va_range u64 (in/out) |
| 2 | VM_DESTROY | id u32, pad u32 |
| 3 | VM_BIND | vm_id u32, flags u32 (bit 0 ASYNC), ops obj_array of vm_bind_op |
| 4 | VM_GET_STATE | vm_id u32, state u32 (0 usable, 1 unusable) |
| 5 | BO_CREATE | size u64 (in/out), flags u32 (bit 0 NO_MMAP, bit 1 WB_MMAP), exclusive_vm_id u32, handle u32 (out), pad u32 |
| 6 | BO_MMAP_OFFSET | handle u32, pad u32, offset u64 (out) |
| 7 | GROUP_CREATE | queues obj_array of queue_create, max_compute_cores u8, max_fragment_cores u8, max_tiler_cores u8, priority u8, pad u32, compute_core_mask u64, fragment_core_mask u64, tiler_core_mask u64, vm_id u32, group_handle u32 (out) |
| 8 | GROUP_DESTROY | group_handle u32, pad u32 |
| 9 | GROUP_SUBMIT | group_handle u32, pad u32, queue_submits obj_array of queue_submit |
| 10 | GROUP_GET_STATE | group_handle u32, state u32 (bit 0 TIMEDOUT, bit 1 FATAL_FAULT, bit 2 INNOCENT), fatal_queues u32, pad u32 |
| 11 | TILER_HEAP_CREATE | vm_id u32, initial_chunk_count u32, chunk_size u32, max_chunks u32, target_in_flight u32, handle u32 (out), tiler_heap_ctx_gpu_va u64 (out), first_heap_chunk_gpu_va u64 (out) |
| 12 | TILER_HEAP_DESTROY | handle u32, pad u32 |
| 13 | BO_SET_LABEL | handle u32, pad u32, label u64 (user pointer to a string) |
| 14 | SET_USER_MMIO_OFFSET | offset u64 |
| 15 | BO_SYNC | ops obj_array of {handle u32, type u32 (0 flush, 1 flush+invalidate), offset u64, size u64} |
| 16 | BO_QUERY_INFO | handle u32, extra_flags u32 (out; bit 0 IMPORTED), create_flags u32 (out), pad u32 |

Common structures:

- `obj_array`: stride u32, count u32, array u64 (user pointer). The kernel accepts a stride smaller or larger than its structure
  (missing fields zero, extra fields must be zero).
- `sync_op`: flags u32 ([7:0] handle type: 0 syncobj, 1 timeline syncobj; bit 31 = signal, 0 = wait), handle u32,
  timeline_value u64.
- `vm_bind_op`: flags u32 (bit 0 MAP_READONLY, 1 MAP_NOEXEC, 2 MAP_UNCACHED, 3 MAP_SPARSE (1.9); [31:28] type: 0 MAP, 1 UNMAP,
  2 SYNC_ONLY), bo_handle u32, bo_offset u64, va u64, size u64, syncs obj_array of sync_op.
- `queue_create`: priority u8 (0..15), pad[3], ringbuf_size u32 (4 KiB..64 KiB, power of two).
- `queue_submit`: queue_index u32, stream_size u32, stream_addr u64, latest_flush u32, pad u32, syncs obj_array of sync_op.

DEV_QUERY types:

| Type | Structure |
|-----:|-----------|
| 0 GPU_INFO | gpu_id, gpu_rev, csf_id, l2_features, tiler_features, mem_features, mmu_features, thread_features, max_threads, thread_max_workgroup_size, thread_max_barrier_size, coherency_features, texture_features[4], as_present, selected_coherency (u32 each); shader_present, l2_present, tiler_present (u64); core_features u32, pad u32; gpu_features u64 |
| 1 CSIF_INFO | csg_slot_count, cs_slot_count, cs_reg_count, scoreboard_slot_count, unpreserved_cs_reg_count, pad (u32) |
| 2 TIMESTAMP_INFO | timestamp_frequency u64, current_timestamp u64, timestamp_offset u64, flags u32, duration_nsec u32, cycle_count u64, cpu_timestamp_sec u64, cpu_timestamp_nsec u64. Flags select what to sample: bit 0 GPU timestamp, [3:1] CPU clock (0 none, 1 monotonic, 2 monotonic raw), bit 4 GPU offset, bit 5 cycle count, bit 6 frequency, bit 7 duration |
| 3 GROUP_PRIORITIES_INFO | allowed_mask u8 (bit per priority), pad[3] |
| 4 MMU_INFO | page_size_bitmap u64 |

Priorities: LOW 0, MEDIUM 1, HIGH 2, REALTIME 3. Above MEDIUM needs CAP_SYS_NICE or DRM master.

GROUP_CREATE checks: core masks must be subsets of SHADER_PRESENT / TILER_PRESENT; popcount(mask) >= max cores for each; queue count
<= cs_slot_count; up to 128 groups per file.

User MMIO: mmap offset `1 << 56` (64-bit processes; `1 << 43` for 32-bit, or the value set with SET_USER_MMIO_OFFSET) maps the
LATEST_FLUSH_ID page read-only, uncached. User space reads it before building a submit and passes it as `latest_flush`.

Version history: 1.0 initial; 1.1 TIMESTAMP_INFO; 1.2 group priorities and REALTIME; 1.3 INNOCENT state; 1.4 BO_SET_LABEL; 1.5
SET_USER_MMIO_OFFSET; 1.6 COUNTER_EN (cycle counter enable for user timestamps); 1.7 WB_MMAP, BO_SYNC, BO_QUERY_INFO and
`selected_coherency`; 1.8 more TIMESTAMP_INFO flags; 1.9 MMU_INFO and MAP_SPARSE.

## 18. Implementation checklist

1. Map MMIO, read and decode GPU_ID; print the chip name (section 1). Test: name matches the board.
2. Soft reset and L2 power on (7.2/7.3, or 7.4/7.5 for v14). Test: RESET_COMPLETED arrives, L2_READY matches.
3. Cache flush command (15.5). Test: CLEAN_CACHES_COMPLETED arrives.
4. Page-table builder (9.1) and AS enable/disable/lock (9.4). Test: AS_STATUS goes idle after UPDATE; a deliberate access to an
   unmapped VA from a later job raises an MMU fault with the right address.
5. Firmware parser (8.2) with truncation and bit-flip host tests. Map sections into AS0.
6. MCU boot (8.4). Test: JOB IRQ bit 31 within 1 s, `version` non-zero, group_num/stream_num in range; PING round trip.
7. Kernel ring for one queue with only NOPs and a SYNC_ADD64 (10.8). Test: seqno increments; ring extract advances.
8. Group start/suspend/resume/terminate on one slot (10.5). Test: acks, suspend buffer use, resume continues the ring.
9. JOB IRQ event handling (10.7) with fault injection (CS_INSTR_INVALID by submitting an invalid opcode). Test: FAULT/FATAL reported,
   ERROR_BARRIER propagates the error to the sync object.
10. Compute: a RUN_COMPUTE writing a buffer (shader from [MaliShaderIsa.md](MaliShaderIsa.md)). Test: buffer contents.
11. Tiler heap and OOM (10.10): a draw with a heap of one small chunk. Test: TILER_OOM arrives and the frame completes.
12. Multi-group scheduling with priorities and AS eviction (10.6, 9.2); timeouts and full reset (15.3, 15.4).
13. Runtime PM and DVFS (15.1, 15.2). Test: suspend/resume with a queue mid-stream.
14. v14 only: PWR_CONTROL delegation and retract (7.5, 7.6).
15. Optional: performance counters (10.12). Test: enable, sample twice around a compute job, and see the shader-core cycle counters
    grow only in the second sample.
16. Optional: firmware log through the `fwlog` trace buffer and the `Log verbosity` CONFIG entry (8.2). Test: raise the verbosity and
    see the insert offset advance.
17. Optional, needs a platform protected-memory allocator: protected mode (10.11). Test: a stream with a protected region completes and
    GLB PROTM_EXIT arrives.

## 19. Open gaps

Gaps that no source answers. Each says what is unknown, what was searched (panthor, tyr, Mesa genxml/model/gallium, kbase g29p1
including its uapi headers and the Bifrost tree, the linux-firmware images, and the other reference trees for the register names),
and the experiment that would settle it.

- **v15 (arch 15) kernel support** (no public source). The 64-bit GPU_ID access and the DISCOVER block and block base offsets are
  now known from Arm's unmerged RFC (1, 5.8). Still unknown: the register offsets inside the moved GPU_CONTROL block (0x3000) and
  the doorbell and LATEST_FLUSH placement on v15, and the firmware container v1.0 (8.2: the header word at 0x08, IFACE flag bits
  28 and 29, and whether the multi-hundred-MiB zero sections must be backed or only reserved). kbase g29p1 stops at v14.8 and the
  RFC does not touch the firmware loader. Experiment: once the RFC or a later kbase release is public in full, compare; on a v15
  board, load arch15.8 with only the flag-28 sections left unbacked and watch MCU_STATUS and the MCU's AS0 faults.
- **PWR_OVERRIDE0/1 field layout** (hardware internal, not needed by a driver: panthor and the Valhall kbase never write them). Only "power manager override settings" (kbase register list) and one platform write (5.1).
  Experiment: none safe without Arm documentation; leave both registers untouched.
- **AS_TRANSCFG OUTA_BITS encoding** (not needed by a driver: every driver writes 0, the reset value). No driver writes a non-zero value or defines the field. Experiment: set OUTA_BITS to small
  values on an AS whose page tables map a page above 2^32 and see at which value accesses fault with ADDR_SIZE_FAULT_OUT.
- **DOORBELL_FEATURES (0x0C0, v11+; DISCOVER 0x060 on v15) layout** (not needed by a driver: the doorbell count comes from the DT window, 5.6). Mapped by kbase and named by the v15 RFC, read by nobody. Experiment: read it on v11..v14 boards and compare with
  the DT window's doorbell count.
- **GPU_FEATURES bits other than 2, 3, 4, 5 on v10..v14** (no public source; the v15 RFC names bits 0, 1 and 6 for v15 only, 5.8). No v10..v14 driver reads them. Experiment: read the register on several parts and correlate.
- **Heap context bytes 8..31** (hardware internal, not needed by a driver: it only zeroes them). Only word 0 (free-list head) is described (10.10); the rest is firmware-private.
- **Type-5 firmware entry** (8.2; not needed by a driver) in the v0 images: known to no driver; skipped safely because its OPTIONAL bit is set.
- **`WA_CFG0` bits** (8.2; no public source, and not needed: the image default is used unless a DT supplies a value): the per-product workaround bits a platform may pass through `quirks-ext` are not listed anywhere.
- **FLUSH_CACHE2 flush-reduction rule** (10.8; hardware internal, not needed by a driver, which only passes the value through): the comparison the CS makes between the flush ID operand and LATEST_FLUSH is not given
  by any source (Mesa, panthor and kbase only pass the value through; the JM documents describe the same idea for JS_FLUSH_ID_NEXT,
  see [MaliValhallJm.md](MaliValhallJm.md)). Experiment: submit two jobs with the same old `latest_flush`, the second after a host
  cache flush, and check with a GPU-written then CPU-read buffer whether the second job's flush ran.
- **G510, G620 and G625 tile-buffer sizes and rates** (no public source; user-space only, not needed by the kernel driver). Mesa's model table has no entries and kbase carries no such table.
  Experiment: none needed for the kernel; user space can pick the smallest known values (G310v1 row) until measured.
- **Display and video:** these GPUs have none (sections 12 and 13 omitted). Not a gap.

### Needs a hardware test

Facts that a source documents but that only a run on real hardware can confirm. Nothing in this document has been tested on
hardware yet.

- PWR_IRQ COMMAND_NOT_ALLOWED / COMMAND_INVALID position (5.3): bits 30/31 (panthor, kbase register description) or 6/7 (kbase
  interrupt mask). Test: issue a POWER_UP for a delegated domain on v14 and see which RAWSTAT bit sets.
- The v10..v13 power-off order (7.6): kbase and panthor power off only the L2 after the MCU halt, relying on the firmware to have
  turned the shader cores off. Test: halt the MCU, read SHADER_READY and TILER_READY before writing L2_PWROFF.
- The L2 power-up wait (7.3): kbase waits for `L2_PWRTRANS == 0 && L2_READY == L2_PRESENT`; panthor effectively does not wait. Test:
  read L2_READY immediately after L2_PWRON and after the wait.
- Powering all of L2_PRESENT (kbase) versus bit 0 only (panthor) (7.3) on a part whose L2_PRESENT has more than one bit, if one exists.
- AS_FAULTEXTRA (5.5): the secondary fault address per kbase. Test: provoke a fault on an access that crosses a page boundary and
  compare with AS_FAULTADDRESS.
- MMU_IRQ bits [31:16] (5.4): command-completed (panthor) or bus error (kbase). Test: unmask one bit, send an AS UPDATE, and see
  whether it fires.
- Doorbell count rule (5.6): kbase derives it from the DT window. Test: ring the last doorbell of the window on each SoC.
- The protected-mode sequence (10.11) and the counter sampling protocol (10.12): taken from kbase only; protected mode also needs a
  platform protected-memory allocator.
- The firmware entry layouts decoded from the images (8.2), and the claim that CONFIG writes and trace-buffer setup work with the
  addresses shown there.
- The errata workarounds in section 16 (kbase only).
- The v15 layout of section 5.8 (from an unmerged RFC): the GPU_WIDE_ID access, the DISCOVER offsets and the block bases. Test: on a
  v15 board read 0x000 as 32 and 64 bits and the DISCOVER registers, and check that 0x3000/0x3100/0x3800 respond as GPU_CONTROL,
  MCU_CONTROL and PWR_CONTROL.
