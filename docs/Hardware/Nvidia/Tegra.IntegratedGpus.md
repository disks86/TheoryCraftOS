# NVIDIA Tegra: integrated GPUs from Tegra194 on (GV11B, GA10B, GB10B)

Companion to [Tegra.md](Tegra.md), which covers the Tegra GPUs that nouveau drives (GK20A, GM20B, GP10B, section 3.5 and 7.7 there).
This file covers the integrated GPUs of Tegra194 (Xavier, GV11B, Volta), Tegra234 (Orin, GA10B, Ampere) and Tegra264 (Thor,
GB10B, Blackwell): how the SoC presents them, how they are powered and clocked, the order in which a driver brings them up, the
Tegra-specific parts of their memory system, and their firmware. The register values are in
[Tegra.IntegratedGpuRegisters.md](Tegra.IntegratedGpuRegisters.md); this file says when and why each one is written.

Inside the GPU, GV11B and GA10B are the matching desktop architectures with fewer units. Their engines (FIFO, GR, CE, MMU, the
Falcon and RISC-V microcontrollers) follow [TuringAndLater.md](TuringAndLater.md) and [MemoryAndFifo.md](MemoryAndFifo.md) for
host, channels and page tables, [Falcon.md](Falcon.md) for the microcontrollers, and [ShaderIsa.md](ShaderIsa.md) for the shader
instruction set. GB10B is driven like a discrete Blackwell GPU through the GSP firmware ([GspRm.md](GspRm.md)); section 14
describes only what differs on Tegra264.

## 1. Sources

Neither nouveau nor Mesa drives these GPUs (nouveau stops at GP10B; Mesa's NVK runs on top of nouveau or NVIDIA's kernel driver).
Everything here comes from NVIDIA's own open driver code and device trees, read at these revisions:

| Source | Revision | Used for |
|---|---|---|
| OE4T/linux-nvgpu (NVIDIA's nvgpu driver, the L4T GPU driver for GV11B and GA10B) | branch rel-36, commit a4145c7b (2025-09-23) | everything about GV11B and GA10B unless another source is named |
| torvalds/linux | the reference tree of Tegra.md | Tegra194 `gpu@17000000` node (`arch/arm64/boot/dts/nvidia/tegra194.dtsi`), IVC, BPMP |
| OE4T/t23x-public-dts | commit 652190df (2025-12-04) | Tegra234 `gpu@17000000` node (`nv-soc/tegra234-soc-overlay.dtsi`) |
| OE4T/t264-public-dts | l4t/l4t-r38.2.1, commit 33278109 (2025-08-08) | Tegra264 GPU node and its PCI host bridge (`tegra264.dtsi`) |
| OE4T/tegra-public-dts | rel-38, commit 2101ccc (tag jetson_38.4) | the GA10B `fuse-overrides` ids (`include/nvidia-oot/dt-bindings/soc/ga10b-fuse.h`) |
| NVIDIA/open-gpu-kernel-modules | 620.85.02, commit f6913565 (2026-12-01) | GB10B on Tegra264 (`kernel-open/nvidia/nv-tegra-clk.c` and the RM sources), the published GB10B headers |
| linux-firmware | the reference tree of Tegra.md | which GV11B firmware files are published (`nvidia/gv11b/`) |

Files of linux-nvgpu used most (paths under `drivers/gpu/nvgpu/`): `os/linux/module.c`, `os/linux/platform_gv11b_tegra.c`,
`os/linux/platform_ga10b_tegra.c`, `os/linux/platform_gp10b_tegra.c`, `os/linux/nvhost_host1x.c`, `os/linux/firmware.c`,
`os/linux/sim.c`, `common/init/nvgpu_init.c`, `hal/init/hal_gv11b.c`, `hal/init/hal_ga10b.c`, `hal/init/hal_*_litter.c`,
`hal/priv_ring/priv_ring_gm20b_fusa.c`, `hal/mc/mc_intr_ga10b_fusa.c`, `include/nvgpu/cic_mon.h`, `hal/fb/fb_gv11b_fusa.c`,
`hal/fb/fb_ga10b*.c`, `hal/fb/fb_gm20b_fusa.c`, `hal/mssnvlink/mssnvlink_ga10b.c`, `hal/cbc/cbc_gp10b.c`, `hal/cbc/cbc_gv11b.c`,
`hal/cbc/cbc_ga10b*.c`, `hal/ltc/ltc_ga10b*.c`, `hal/sync/syncpt_cmdbuf_gv11b*.c`, `hal/tpc/tpc_gv11b.c`,
`common/acr/acr_sw_gv11b.c`, `common/acr/acr_sw_ga10b.c`, `common/acr/acr_bootstrap.c`, `common/acr/nvgpu_acr_interface_v2.h`,
`common/acr/nvgpu_acr_interface.h`, `common/riscv/riscv.c`, `hal/falcon/falcon_ga10b_fusa.c`, `common/netlist/netlist.c`,
`common/netlist/netlist_priv.h`, `include/nvgpu/netlist_defs.h`, `include/nvgpu/errata.h`, `include/nvgpu/linux/soc_fuse.h`,
`include/nvgpu/posix/soc_fuse.h`, `hal/power_features/cg/*_gating_reglist.c`, `common/pmu/fw/fw.c`, `common/acr/acr_priv.h`,
`os/linux/driver_common.c`, `common/mm/gmmu/page_table.c`.

## 2. Identification

| | Tegra194 | Tegra234 | Tegra264 |
|---|---|---|---|
| GPU | GV11B (Volta) | GA10B (Ampere) | GB10B (Blackwell), see section 14 |
| Device-tree compatible | `nvidia,gv11b` | `nvidia,ga10b` | none: a PCI function (vendor 0x10de, device 0x2b00; OpenRM also lists 0x3400 with the same GB10B callbacks, SoC not named) |
| Virtualised guest compatible | `nvidia,gv11b-vgpu` | `nvidia,ga10b-vgpu` | |
| PMC_BOOT_0 (BAR0 0x0) architecture bits 28:24 / implementation bits 23:20 | 0x15 / 0xB | 0x17 / 0xB | 0x1A / 0xB (OpenRM) |
| nvgpu chip id (architecture << 4 \| implementation) | 0x15B | 0x17B | |
| nvgpu `platform_chip_id`, `soc_name` | TEGRA_194, `tegra19x` | TEGRA_234, `tegra23x` | |
| DMA mask | 38 bits | 39 bits | 40 bits (system physical addresses 41 bits) |
| GPCs × TPCs per GPC × SMs per TPC | 1 × 4 × 2 | 2 × 4 × 2 | three GPC clock domains on device 0x2b00, two on 0x3400 (OpenRM clock table; the TPC counts are not published) |
| FBPs, FBPAs | 1 FBP, 1 FBPA | 2 FBPs, no FBPA | |
| PES per GPC, zcull banks | 2, 4 | 2, 4 | |
| L2 sets × ways per slice | 64 × 16 | 256 × 16 | |
| Host engines, PBDMAs | 4, 3 | 6, 6 | |
| 3D, compute, GPFIFO, copy classes | VOLTA_A, VOLTA_COMPUTE_A, VOLTA_CHANNEL_GPFIFO_A, VOLTA_DMA_COPY_A | AMPERE_B, AMPERE_COMPUTE_B, AMPERE_CHANNEL_GPFIFO_B, AMPERE_DMA_COPY_B | |
| 2D, inline-to-memory classes | FERMI_TWOD_A, KEPLER_INLINE_TO_MEMORY_B | the same | |
| Usermode doorbell aperture | USERMODE block at BAR0 0x810000 (USERMODE_CFG0 class id 0xC361, VOLTA_USERMODE_A) | FUNC block at BAR0 0xB80000; FUNC_CFG0 at +0x30000, doorbell at +0x30090 | |

The unit counts are the `proj` litter values of the hardware headers (Tegra.IntegratedGpuRegisters.md sections 2.21 and 3.25);
a driver must still read the enumerated counts from the priv ring (section 6) and the floor-sweeping fuses, because a part can
have units disabled. The register-space strides that the litter values give are the same on both chips: GPC base 0x500000,
stride 0x8000, broadcast 0x418000; TPC in GPC base 0x4000, stride 0x800, broadcast 0x1800; PPC in GPC 0x3000 (stride 0x200,
broadcast 0x3e00); ROP base 0x410000, stride 0x400, broadcast 0x408800; LTC stride 0x2000, LTS stride 0x200; SM in TPC 0x80
apart (unique base 0x700, broadcast 0x680). GA10B adds ROP in GPC (base 0x3800, stride 0x200, broadcast 0x3c00) and an FBP priv
stride of 0x800.

On GV11B a channel is kicked by writing its token to USERMODE_NOTIFY_CHANNEL_PENDING (0x810090); on GA10B by writing it to the
FUNC doorbell (0xB80000 + 0x30090 = 0xBB0090), as on desktop Ampere ([TuringAndLater.md](TuringAndLater.md)).

## 3. Device-tree resources

### 3.1 Tegra194 (mainline `tegra194.dtsi`)

| Property | Value |
|---|---|
| `reg` 0 | 0x17000000, size 0x1000000: BAR0, the GPU register aperture |
| `reg` 1 | 0x18000000, size 0x1000000: BAR1 |
| `interrupts` | SPI 70 "stall", SPI 71 "nonstall" (level high) |
| `clocks` | "gpu" (GPCCLK), "pwr" (GPU_PWR), "fuse" (FUSE) |
| `resets` | "gpu" (TEGRA194_RESET_GPU) |
| `power-domains` | TEGRA194_POWER_DOMAIN_GPU (BPMP) |
| `interconnects` | 12 memory clients: "dma-mem" (NVL1R), "read-0-hp", "write-0", "read-1", "read-1-hp", "write-1", "read-2", "read-2-hp", "write-2", "read-3", "read-3-hp", "write-3" (the NVLINK clients NVL1-NVL4, each read, read high-priority, write) |
| `dma-coherent` | present |

There is no `iommus` property: the GPU reaches memory through the NVLINK-to-MSS path, which bypasses the SMMU (section 8.1).

### 3.2 Tegra234 (OE4T t23x-public-dts)

| Property | Value |
|---|---|
| `reg` 0, 1 | BAR0 0x17000000 and BAR1 0x18000000, 16 MiB each |
| `reg` 2 | 0x03b41000, size 0x1000: nvgpu treats resource index 2 as the simulator interface and maps it only when running on the functional model (`os/linux/sim.c`); real silicon never touches it (section 16) |
| `interrupts` | SPI 68 "stall0", SPI 70 "stall1", SPI 71 "stall2", SPI 67 "nonstall" (level high) |
| `clocks` | "sysclk" (GPUSYS), "gpc0clk" (GPC0CLK), "gpc1clk" (GPC1CLK) |
| `resets` | TEGRA234_RESET_GPU (unnamed) |
| `power-domains` | TEGRA234_POWER_DOMAIN_GPU |
| `interconnects` | "dma-mem" (NVL1R), "write" (NVL1W) |
| other | `dma-coherent`; `nvidia,bpmp` phandle (used for MRQ_STRAP, section 4.5); `status = "disabled"` in the SoC file, enabled by the board file |

nvgpu takes the interrupts by count, not by name (`os/linux/module.c`): with more than one line, all but the last are stalling
lines and the last is the non-stalling line; a single line is a stalling line. Each line has its own threaded handler. Section
7.2 says which interrupt subtree each GA10B line carries.

### 3.3 Chosen-node and platform properties

| Property | Where | Effect |
|---|---|---|
| `nvidia,tegra-joint_xpu_rail` | `/chosen` | GPU shares its rail with the CPU: rail gating is turned off |
| `fuse-overrides` | GPU node | pairs of u32 {fuse id, value}. The ids nvgpu acts on are named GM20B_FUSE_OPT_TPC_DISABLE (user TPC mask = NOT value), GP10B_FUSE_OPT_ECC_EN (ECC feature override for FECS), GV11B_FUSE_OPT_TPC_DISABLE, GA10B_FUSE_OPT_TPC_DISABLE, GA10B_FUSE_OPT_GPC_DISABLE and GA10B_FUSE_OPT_FBP_DISABLE (the masks of section 4.5); other ids are logged and ignored. An invalid mask fails the probe. The GA10B ids are 0x30C (TPC disable), 0x288 (GPC disable) and 0xB70 (FBP disable) (OE4T tegra-public-dts rel-38 `dt-bindings/soc/ga10b-fuse.h`); the GM20B, GP10B and GV11B ids come from `gm20b-fuse.h`, `gp10b-fuse.h` and `gv11b-fuse.h`, which no tree read here contains (section 16) |

## 4. Platform: power, clocks, memory bandwidth

### 4.1 Platform data (`gk20a_platform` of each chip)

| Item | GV11B | GA10B |
|---|---|---|
| PTIMER source frequency | 31.25 MHz | 31.25 MHz |
| Channel watchdog initial limit | 5000 ms | 5000 ms |
| Rail gating allowed, delay | yes, 500 ms | yes, 500 ms |
| Clock gating SLCG, BLCG, ELCG | all enabled | all enabled |
| ELPG, AELPG, perfmon | enabled | enabled (disabled in NVIDIA's embedded production build) |
| ELPG memory-system mode | off | off |
| Unified memory, honours aperture | yes, yes | yes, yes |
| Secure buffer (WPR) size | 667648 bytes (0xA3000) | 4 MiB |
| Devfreq governor | `nvhost_podgov` | `nvhost_podgov` |
| Static TPC power gating | allowed; valid masks 0x0, 0x1, 0x2, 0x4, 0x8, 0x5, 0x6, 0x9, 0xA | TPC, GPC and FBP power gating supported but off by default (`can_tpc_pg`, `can_gpc_pg`, `can_fbp_pg` false); GPC/FBP masks 0x0, 0x1, 0x2. The TPC mask is 4 bits per GPC (bits 3:0 GPC0, 7:4 GPC1), each nibble 0x0-0xF; 0xFF is rejected; a nibble of 0xF gates that GPC too (then the other GPC's nibble must not also be 0xF) |
| EMC to 3D ratio (per mille) | 500 when built with the Tegra bandwidth manager (`CONFIG_TEGRA_BWMGR`), otherwise the generic default 750 (`os/linux/driver_common.c`) | 500 when built with the interconnect framework (`CONFIG_INTERCONNECT`), otherwise 750 |

### 4.2 Clocks

GV11B takes the GP10B clock list (`platform_gp10b_tegra.c`): "gpu" set to 1 GHz at probe, "pwr" set to 204 MHz, "fuse" left at
its rate. Frequencies come from the BPMP clock framework; the GPU has no driver-programmed PLL (no GPCPLL code for these
chips, unlike GK20A/GM20B in section 15.2 of Tegra.md).

GA10B takes "sysclk", "gpc0clk", "gpc1clk" and "fuse", each set to its maximum rate (the three GPU clocks run at the same rate).
Before it takes a GPC clock, the driver reads the SoC fuse OPT_GPC_DISABLE (FUSE block offset 0x188) and the software GPC
power-gating mask: a GPC disabled in either has its clock skipped (bit 0 GPC0, bit 1 GPC1). The device-tree clock count must
not exceed the table length; zero clocks is an error.

SoC fuse block offsets nvgpu reads through the Tegra fuse driver (`include/nvgpu/linux/soc_fuse.h`): OPT_GPC_DISABLE 0x188,
GCPLEX_CONFIG 0x1C8, RESERVED_CALIB0 0x204, OPT_EMC_DISABLE 0x8C0, PDI0 0x300 and PDI1 0x304 (the per-die identifier). The
GM20B (Tegra210) TPC fuse path also writes FUSEBYPASS 0x24, WRITE_ACCESS_SW 0x30, OPT_GPU_TPC0_DISABLE 0x20C and
OPT_GPU_TPC1_DISABLE 0x23C; nvgpu takes those four offsets from the kernel's Tegra fuse header, and its own copy of them is the
unit-test header `include/nvgpu/posix/soc_fuse.h`. GV11B and GA10B do not use them.

### 4.3 Memory bandwidth (EMC) requests

Both chips ask the memory controller for a bandwidth floor that follows the GPU clock:

1. EMC rate = GPU rate × 4 (the ratio of GP10B bandwidth per clock, 64, to DDR4 bandwidth per clock, 16), saturating on
   overflow.
2. Multiply by the EMC-to-3D ratio of section 4.1 and divide by 1000 (saturating).
3. GA10B: convert the rate to bandwidth with the interconnect helper and set it as the peak bandwidth of the "dma-mem" path
   (average 0). GV11B in rel-36: the same through the older bandwidth manager when it is built in.

On rail gating the floor drops to 0; on rail ungating GV11B asks for the maximum EMC rate and GA10B for the bandwidth of the
maximum system clock.

### 4.4 Rail gating

| Step | GV11B | GA10B |
|---|---|---|
| Gate | EMC floor 0; disable the clocks. The power domain (BPMP) removes the rail when its last user goes | EMC bandwidth 0; disable the clocks |
| Ungate | enable the clocks; EMC floor to maximum | send the static power-gating masks to the BPMP (section 4.5); take the clocks again (floor-sweeping may have changed); enable them; EMC floor for the maximum system clock |
| Query | the power domain's state | the same |

The reset line: nvgpu acquires the GPU reset control and has assert/deassert callbacks for both chips (the GP10B ones), but in
rel-36 nothing calls them on GV11B or GA10B; the BPMP power domain resets the GPU when it powers the partition. See section 16.

### 4.5 Static power gating of floor-swept units

**GV11B (TPC gating through a GPU fuse override).** If the requested TPC mask is one of the valid masks of section 4.1:

1. Read FUSE_STATUS_OPT_TPC_GPC(0) (BAR0 0x021C38). If it is 0, use the requested mask as is. If the requested mask is 0, adopt
   the fused mask. If the requested mask contains every fused bit, use it. Otherwise reject the request: the mask becomes 0
   and power-on fails (a fused-off TPC cannot be turned back on).
2. During GR init, if the status already equals the mask, stop.
3. Write the mask to FUSE_CTRL_OPT_TPC_GPC(0) (0x021838) and poll FUSE_STATUS_OPT_TPC_GPC(0) until it equals the mask.

**GA10B (through the BPMP).** Before the GPU is powered, send one BPMP request per unit with MRQ_STRAP (MRQ 68), command
STRAP_SET (1), and the request structure {u32 command, u32 strap id, u32 value}:

| Strap id | Controls | Value |
|---|---|---|
| 1 | GPC disable fuse (NV_FUSE_CTRL_OPT_GPC) | GPC mask |
| 2 | FBP disable fuse (NV_FUSE_CTRL_OPT_FBP) | FBP mask |
| 3 | TPC disable of GPC0 (NV_FUSE_CTRL_OPT_TPC_GPC(0)) | TPC mask |
| 4 | TPC disable of GPC1 (NV_FUSE_CTRL_OPT_TPC_GPC(1)) | TPC mask |

At most 2 GPCs can be gated. The values are latched only while the GPU is powered off, which is why they are sent before
ungating. The BPMP message format (MRQ 68, request size 12 bytes) is in mainline `include/soc/tegra/bpmp-abi.h`; the strap ids
are nvgpu's own (`platform_ga10b_tegra.c`).

## 5. Power-on sequence

nvgpu runs this sequence on the first open and on every rail ungate (`os/linux/module.c`, `common/init/nvgpu_init.c`):

1. Mark the platform busy (runtime PM get) so the rail comes up.
2. Restore the saved BAR0, BAR1, FUNC and usermode mappings (the driver clears its pointers to them while the GPU is
   rail-gated, so that no code path touches the unpowered registers).
3. Early power-on: read PMC_BOOT_0 and select the HAL (section 2). Then run the early init table in this order:
   1. SLCG for the ACB (the clock-gating list of section 11);
   2. ECC init (allocate the error counters);
   3. the IPA-to-PA translation lock (GA10B: used for buffers imported from other engines);
   4. device enumeration (the TOP device info table, [TuringAndLater.md](TuringAndLater.md));
   5. interrupt setup (section 7) — then, on builds with static power gating: power-gate the requested units, take the PG lock
      and gate GR;
   6. priv ring enable (section 6);
   7. BUS init (section 6.2);
   8. PTIMER (section 6.3);
   9. clock support;
   10. FIFO reset and enable;
   11. FB support (section 8);
   12. LTC support (section 9);
   13. FBP support;
   14. the GR manager (MIG partitions; one partition on Tegra).
4. Initialise the interrupt controller monitor (the software layer that maps units to vectors).
5. Create the user device nodes, enable the IRQ lines.
6. Final power-on table, in this order (`common/init/nvgpu_init.c`; entries a chip does not implement are skipped): page
   directory cache; Falcon software state; PMU early init; SEC2 setup (not present on these chips); ACR init; software quiesce
   support; NVLINK init (none); GR tick frequency (TIMER_GR_TICK_FREQ 0x9480 SELECT = MAX, 0); FB memory unlock; MM support
   (page tables, BAR1/BAR2 instance blocks); FIFO support; read the netlist (section 12.4); allocate GR; enable GR hardware;
   ACR construct and execute (section 12); L2 set-management setup (section 9.1); atomics (section 8.4); LTC and CTRL
   clock-gating lists (section 11); NVENC (none); SEC2 (none); PMU RTOS; ELCG idle filters; GR support (golden context);
   ECC finalize; release the static power-gating lock; PMU pstate software and PMU setup; boot clocks or the clock arbiter;
   thermal support; CBC (section 9.2); GPU characteristics; per-device identifier; debugger mode; CE support; the CE
   application; XVE link speed (none); syncpoint shim memory (section 10); performance-monitor reservations; restore the
   PMU's golden image state; resume the serviceable channels.

On rail gate the reverse happens: GR and FIFO are quiesced, the PMU stops, the mappings are hidden, the IRQs are disabled and
the clocks go off (section 4.4).

## 6. Priv ring, BUS and timer

### 6.1 Priv ring (both chips; `priv_ring_gm20b_fusa.c`)

1. Load the SLCG list of the priv ring (section 11).
2. Enable the PRIV_RING interrupt unit (GV11B: MC bit 30; GA10B: vector 0x9E, section 7.2).
3. Write PRI_RINGMASTER_COMMAND (0x12004C) = ENUMERATE_AND_START_RING (0x4).
4. Poll the register until it reads 0: up to 60 tries, 500 µs apart (30 ms).
5. Check PRI_RINGMASTER_START_RESULTS (0x120050) bit 0 CONNECTIVITY = PASS (1); otherwise fail and report INTR_STATUS0
   (0x120058).
6. Read the unit counts: ENUM_GPC (0x120078), ENUM_FBP (0x120074), ENUM_LTC (0x12006C), count in bits 4:0.

This replaces the GK20A-style ring reset of Tegra.md section 7.8: there is no PMC_ENABLE pulse and no ring-station programming.
Ring interrupts are acknowledged with COMMAND = ACK_INTERRUPT (0x2) and the same poll. GA10B decodes the priv error codes into
classes (client error, local error, falcon memory violation, route error, source enable violation, target mask violation,
host priv error, FECS floor-sweep error, GPC error, local decode error, client "badf50" error, FECS orphan, direct and indirect
access violation, lock and security sensor violation) for its error report; the codes are in the GA10B priv headers.

### 6.2 BUS

| Chip | Write | Value |
|---|---|---|
| GV11B (GK20A code) | BUS_INTR_EN_1 (0x1144) | PRI_SQUASH \| PRI_FECSERR \| PRI_TIMEOUT (bits 1-3), on silicon and FPGA only |
| GA10B | BUS_INTR_EN_0 (0x1140) | PRI_FECSERR, PRI_TIMEOUT, FB_REQ_TIMEOUT, FB_ACK_TIMEOUT, FB_ACK_EXTRA, FB_RDATA_TIMEOUT, FB_RDATA_EXTRA, SW, POSTED_DEADLOCK_TIMEOUT, MPMU, ACCESS_TIMEOUT (bits 2-8, 26-28, 31) |

The BUS interrupt goes through MC bit 28 on GV11B and vector 0x9C on GA10B. BAR1 and BAR2 binding (BUS_BAR1_BLOCK 0x1704,
BUS_BAR2_BLOCK 0x1714, BUS_BIND_STATUS 0x1710) works as on the desktop chips, with the instance block in system memory
(target SYS_MEM_NCOH).

### 6.3 PTIMER

The GPU timer counts nanoseconds from a 31.25 MHz source; TIMER_TIME_0 (0x9400) and TIMER_TIME_1 (0x9410) read as on the
desktop chips (read high, low, high and retry when the high word changed). The PTIMER step of the early init table only loads
the timer's clock-gating list (GA10B); nvgpu writes no timer increment registers on these chips. Later, in the final power-on
table, it sets TIMER_GR_TICK_FREQ (0x9480) SELECT to MAX (0). For CPU/GPU timestamp correlation it reads the PTIMER and a CPU
timestamp back to back, as many times as the caller asks.

## 7. Interrupts

### 7.1 GV11B: MC interrupt tree (GP10B style)

Two trees, index 0 stalling and 1 non-stalling, each with MC_INTR(i) (0x100 + 4i), MC_INTR_EN_SET(i) (0x160 + 4i) and
MC_INTR_EN_CLEAR(i) (0x180 + 4i). Pending bits:

| Bit | Unit |
|---|---|
| 8 (0x100) | PFIFO |
| 9 (0x200) | HUB (MMU faults, access counters) |
| 12 (0x1000) | PGRAPH |
| 13 (0x2000) | PFB |
| 24 (0x1000000) | PMU |
| 25 (0x2000000) | LTC (then MC_INTR_LTC 0x1C0 says which LTC) |
| 28 (0x10000000) | PBUS |
| 30 (0x40000000) | PRIV_RING |

Copy engines report through their engine bits from the device info table. To mask everything, write 0xFFFFFFFF to
MC_INTR_EN_CLEAR of both trees; to unmask, write the saved enable mask to MC_INTR_EN_SET. MC_ENABLE (0x200) and MC_ENABLE_PB
(0x204) reset units as on the desktop chips.

### 7.2 GA10B: CPU interrupt tree in the FUNC block

GA10B replaces the MC trees with the Ampere vector tree. The FUNC block starts at BAR0 0xB80000; offsets below are from
there:

| Register | Offset | Use |
|---|---|---|
| PRIV_CPU_INTR_LEAF(i), i = 0..7 | 0x1000 + 4i | pending bits of 32 vectors each; write 1 to clear |
| PRIV_CPU_INTR_LEAF_EN_SET(i) | 0x1200 + 4i | enable vectors |
| PRIV_CPU_INTR_LEAF_EN_CLEAR(i) | 0x1400 + 4i | disable vectors |
| PRIV_CPU_INTR_TOP(0) | 0x1600 | one bit per subtree with a pending leaf |
| PRIV_CPU_INTR_TOP_EN_SET(0) | 0x1608 | enable subtrees |
| PRIV_CPU_INTR_TOP_EN_CLEAR(0) | 0x1610 | disable subtrees |
| DOORBELL | 0x30090 | the usermode doorbell (channel token) |

Vector v is bit (v mod 32) of leaf v / 32; subtree s owns leaves 2s and 2s+1. Each subtree is wired to its own SoC interrupt:

| Subtree | Leaves | GIC SPI (DT name) | Contents |
|---|---|---|---|
| 0 | 0, 1 | 67 ("nonstall") | engine non-stalling interrupts (leaf 1 unused) |
| 1 | 2, 3 | 68 ("stall0") | replayable MMU faults and the hub access counters (leaf 3 unused) |
| 2 | 4, 5 | 70 ("stall1") | the legacy stalling units: MMU faults other than replayable, PBUS, priv ring, LTC, PMU, PFB (leaf 4); runlist tree 0 (leaf 5) |
| 3 | 6, 7 | 71 ("stall2") | engine stalling interrupts (leaf 6); runlist tree 1 (leaf 7) |

The mapping of subtrees to SPI numbers is stated in the nvgpu interrupt code (`hal/mc/mc_intr_ga10b_fusa.c`) and agrees with the
order of the device-tree lines.

Fixed vectors (`hw_func_ga10b.h`): PFB 0x8D, PMU 0x98, LTC (all) 0x99, GSP 0x9B, PBUS 0x9C, PRIV_RING 0x9E. Programmable vectors
are read back from the unit:

| Unit | Register (BAR0) | Field |
|---|---|---|
| Engine stall base vector | CTRL_LEGACY_ENGINE_STALL_INTR_BASE_VECTORID 0xB66880 | bits 11:0; engine i uses base + its interrupt id |
| Engine non-stall base vector | CTRL_LEGACY_ENGINE_NONSTALL_INTR_BASE_VECTORID 0xB66884 | bits 11:0 |
| MMU info fault, ECC error | FB_MMU_INT_VECTOR_INFO_FAULT 0x100EE0, FB_MMU_INT_VECTOR_ECC_ERROR 0x100EDC | bits 15:0 |
| MMU fault buffers | FB_MMU_INT_VECTOR_FAULT(i) | error vector bits 15:0, notify vector bits 31:16 |
| Runlist trees | RUNLIST_INTR_VECTORID(i), 2 per runlist | vector bits 11:0, GSP enable bit 30, CPU enable bit 31 |
| Copy engine notify | CE_LCE_INTR_NOTIFY_CTRL(i) | vector bits 11:0, GSP bit 30, CPU bit 31 |

Steps:

1. At setup, for each unit compute (subtree, mask) from its vectors. All vectors of one unit must fall in one subtree.
2. To enable a unit: set its subtree bit in TOP_EN_SET, write the low 32 bits of the mask to LEAF_EN_SET(2s) and the high 32
   bits to LEAF_EN_SET(2s + 1). To disable: the same through LEAF_EN_CLEAR.
3. Stalling handler: read TOP; handle subtree 3, then 2, then 1. For each, read the two leaves, for each unit with a pending
   bit clear its leaf bits (write 1) and then call the unit's handler; finally clear any leaf bits no handler claimed.
4. Non-stalling handler: subtree 0, the same way.
5. After servicing a unit whose interrupt is a level rolled up from many sources, write the unit's INTR_RETRIGGER register.
   The leaf latches edges, so a source that is still pending after the clear would otherwise never interrupt again; the
   retrigger briefly drops the unit's output so the leaf sees a new edge.

## 8. Memory system

### 8.1 Path to memory and the IOMMU

The integrated GPUs reach DRAM through NVLINK-attached memory clients of the MSS (the "NVL" interconnect clients of section 3),
not through the SMMU. Both chips set NVGPU_MM_BYPASSES_IOMMU: buffers that are not required to be physically contiguous are
allocated as scattered pages and mapped by their physical addresses in the GPU page tables; with no IOMMU domain, addresses go
through the physical translation. The GPU page tables are therefore the only protection between clients. The device trees
mark the GPU `dma-coherent`; the MSS NVLINK bridge snoops CPU caches (section 8.2).

Big pages (64 KiB) are disabled when the GPU has no IOMMU domain and the CPU page size is below 64 KiB, because scattered 4 KiB
pages cannot back a 64 KiB GPU page.

### 8.2 MSS NVLINK credits and snooping

On silicon the BPMP firmware initialises the NVLINK bridge; the driver does it only on pre-silicon platforms. The values are a
statement of what the bridge needs (`mssnvlink_ga10b.c`, `fb_gv11b_fusa.c`):

| Link | MSS NVLINK base |
|---|---|
| 1-7 | 0x01F20000, 0x01F40000, 0x01F60000, 0x01F80000, 0x01FA0000, 0x01FC0000, 0x01FE0000 |
| 8 | 0x01E00000 |

Each block is 4 KiB. For each link: write 1 to GLOBAL_CREDIT_CONTROL_0 (+0x10) to release the initial credits, then set bits 1:0
(FORCE_COH_SNP, value 3) of MCF_MEMORY_TYPE_CONTROL_0 (+0x40) so that every NVLINK transaction, coherent or not, snoops.

### 8.3 FB unit init

1. FB_NISO_FLUSH_SYSMEM_ADDR (0x100C10) = physical address of a small system-memory flush buffer >> 8 (must fit 32 bits).
2. FB_MMU_DEBUG_WR and FB_MMU_DEBUG_RD = the two MMU debug buffers, address >> the header's alignment shift, aperture
   SYS_MEM_NCOH, VOL false.
3. GA10B: program the MMU interrupt vectors (section 7.2), then enable the FB interrupts. GV11B: enable the FB interrupts.
4. Filesystem state: check the number of active LTCs in FB against the priv ring count (GA10B) or log both (GV11B). If the
   chip is not in privilege-security mode, write 0xFFFFFFFF to FB_PRIV_MMU_PHY_SECURE (0x100CE4) so that every client may use
   physical addressing.

### 8.4 Atomics

Both chips:

1. FB_MMU_CTRL (0x100C80): ATOMIC_CAPABILITY_MODE (bits 25:24) = RMW (2); ATOMIC_CAPABILITY_SYS_NCOH_MODE (bit 27) = L2 (0).
2. HUB system atomic mode = USE_RMW (bit 25 = 1):
   - GV11B: in FB_HSHUB_NUM_ACTIVE_LTCS (0x1FBC20).
   - GA10B: in FB_FBHUB_NUM_ACTIVE_LTCS (0x100800); write the same value to FB_HSHUB_NUM_ACTIVE_LTCS(0) (0x004C20 + 0x2000·i).
     Then read the HSHUB count from the HSHUB PRG_CONFIG register (one HSHUB is expected) and make every HSHUB's
     NUM_ACTIVE_LTCS equal to the FBHUB value.

## 9. L2 cache and compression

### 9.1 L2

- Cache line size = 512 << CBC_PARAM2.CACHE_LINE_SIZE (GA10B) or 512 << CBC_PARAM.CACHE_LINE_SIZE (GV11B); slices per LTC
  from the same register. GA10B has 2 LTCs with 4 slices each.
- Default number of evict-last ways: 16 (LTSS_TSTG_SET_MGMT_0).
- GA10B with post-L2 compression on: set the PLC recompress (plc and rmw) bits of LTSS_TSTG_SET_MGMT_1.
- GA10B erratum 200601972: set DISALLOW_CLEAN_CE_IMM and DISALLOW_CLEAN_FCLR_IMM in LTSS_TSTG_SET_MGMT_3.
- The L2 stream ID register of GP10B (Tegra.md section 7.8) is not written: the GPU does not go through the SMMU.

### 9.2 Compression backing store (CBC)

Compression is enabled only on silicon. GV11B uses the GP10B allocation, GA10B its own; both clear (first boot) or invalidate
(resume) all comptag lines after programming.

**GV11B** (`cbc_gp10b.c`):

1. Comptag lines = (compressible memory in MiB) << 4 (one line per 64 KiB), capped at LTSS_CBC_CTRL3.CLEAR_UPPER_BOUND's init
   value.
2. Size = roundup(lines × CBC_PARAM2.GOBS_PER_COMPTAGLINE_PER_SLICE, cache line); × slices per LTC × LTCs, rounded up to the
   compressible page size; + (LTC count << CBC_BASE alignment shift); rounded up to 64 KiB.
3. Allocate the store, initialise the comptag allocator with the line count.

**GA10B** (`cbc_ga10b*.c`, using the TU104 control and base helpers):

1. Comptag lines = total RAM in MiB << 4 (64 KiB per line), capped at CBC_CTRL3.CLEAR_UPPER_BOUND.
2. Backing size = lines × slices per LTC × LTCs × GOBS_PER_COMPTAGLINE_PER_SLICE (CBC_PARAM2) × 2 bytes, plus the base divisor,
   rounded up to 64 KiB. Allocate it 64 KiB larger from a physically contiguous pool.
3. Base divisor = LTC count << FB_MMU_CBC_BASE alignment shift; top divisor = LTC count << CBC_TOP alignment shift.
4. Program in this order: FB_MMU_CBC_TOP = size / top divisor; FB_MMU_CBC_MAX.COMPTAGLINE = lines; FB_MMU_CBC_BASE =
   roundup(physical address, 64 KiB) / base divisor. On silicon, check that CBC_MAX's SAFE bit reads true.
5. Post-L2 compression is enabled together with compression. One 256-byte ROP tile compresses to 1 byte of compression bits.

## 10. Syncpoints

The GPU waits on and increments host1x syncpoints directly through the syncpoint shim, a region of physical memory where each
syncpoint has its own page (nvgpu `nvhost_host1x.c`):

| SoC | Shim base | Shim size | Bytes per syncpoint |
|---|---|---|---|
| Tegra194 | 0x60000000 | 4 MiB | 4 KiB |
| Tegra234 | 0x60000000 | 64 MiB | 64 KiB |

Syncpoint n is at base + n × page. The driver maps the whole shim once into each channel's GPU address space (read-write for
the kernel's own commands) and gives user space a read-only mapping of one page per syncpoint. Commands in the GPFIFO
(one-word incrementing method headers 0x2001_00xx: opcode 1, count 1, subchannel 0, method dword address 0x17-0x1B, that is
byte offsets 0x5C-0x6C of the host class):

**Wait** (10 words): SEM_ADDR_LO = low 32 bits of the syncpoint's address; SEM_ADDR_HI = bits 39:32; SEM_PAYLOAD_LO =
threshold; SEM_PAYLOAD_HI = 0; SEM_EXECUTE = ACQ_CIRC_GEQ (3) | ACQUIRE_SWITCH_TSG (bit 12).

**Increment** (10 words): the same address; payloads 0; SEM_EXECUTE = RELEASE (1), plus RELEASE_WFI (bit 20) when the increment
must wait for the engine to go idle. A release to the shim page increments the syncpoint by one whatever the payload.

## 11. Clock gating

nvgpu loads production lists of register writes when it enables each gating mode (tables in Tegra.IntegratedGpuRegisters.md
section 4). The units and order:

- SLCG (second-level). GV11B lists: bus, CE2, chiplet, FB, FIFO, GR, LTC, perf, priv ring, PMU, therm, XBAR, HSHUB, ACB. GA10B
  lists: bus, CE2, chiplet, FB, runlist (in place of FIFO), GR, LTC, perf, priv ring, PMU, therm, XBAR, HSHUB, CTRL, GSP, timer,
  and the six ring-station lists (RS_CTRL_FBP, RS_CTRL_GPC, RS_CTRL_SYS, RS_FBP, RS_GPC, RS_SYS). ACB is loaded first (early
  init), the priv ring list at ring enable, the timer list at the PTIMER step, LTC and CTRL in the final power-on table, the
  rest when gating is enabled after GR init.
- BLCG (block-level): bus, CE, FB, FIFO (GA10B: runlist), GR, LTC, PMU, XBAR, HSHUB.
- ELCG (engine-level, GA10B only as a list): CE.

Disabling a mode writes the disable values of the same lists. ELCG and ELPG of GR need the PMU firmware (section 12.3).

## 12. Firmware and secure boot

### 12.1 File names

nvgpu looks for each file in `nvidia/<chip>/`, then `<chip>/`, then the legacy `<soc_name>/` (`tegra19x`, `tegra23x`), where
`<chip>` is the GPU name (`gv11b`, `ga10b`).

| Purpose | GV11B (nvgpu) | GA10B (nvgpu) |
|---|---|---|
| HS ACR | `acr_ucode_prod.bin` (or `acr_ucode_dbg.bin` on debug fuses), loaded with `pmu_bl.bin` on the PMU Falcon | RISC-V images run on the GSP: `acr-gsp.manifest.encrypt.bin.out.bin`, `acr-gsp.text.encrypt.bin`, `acr-gsp.data.encrypt.bin` (debug); `.prod` suffixed for production fuses; `acr-gsp-safety.*` variants for the safety build |
| PMU | `gpmu_ucode_image.bin`, `gpmu_ucode_desc.bin`, `pmu_sig.bin` | `gpmu_ucode_next_image.bin`, `gpmu_ucode_next_desc.bin`, `pmu_pkc_sig.bin` (`..._next_prod_...`, `pmu_pkc_prod_sig.bin` on production) |
| FECS/GPCCS signatures | `fecs_sig.bin`, `gpccs_sig.bin` | `fecs_pkc_sig.bin`, `gpccs_pkc_sig.bin`; `*_pkc_sig_encrypt.bin` when the LS images are encrypted |
| GR netlist (FECS/GPCCS code and data, init lists) | `NETD_img.bin` | `NETC_img.bin`, or the encrypted `NETx_img_{debug,prod}_encrypted.bin` |

linux-firmware publishes GV11B firmware under different, nouveau-style names (`acr/ucode_load.bin`, `gr/fecs_*.bin`,
`gr/gpccs_*.bin`, `gr/sw_*.bin`, `pmu/desc.bin`, `image.bin`, `sig.bin`; no `acr/bl.bin`) and nothing for GA10B. L4T ships the
nvgpu names in its root file system. The GA10B FECS/GPCCS images are encrypted; only the ACR running on the GSP can decrypt
them (section 16).

### 12.2 GV11B: Falcon ACR

The same flow as GM20B/GP10B (Tegra.md section 8.5): the boot loader has carved the WPR out of system memory; the driver builds
the LS blob (FECS, GPCCS, PMU with their signatures) in system memory, loads the HS boot loader and the ACR ucode on the PMU
Falcon with a descriptor pointing at the blob, and the ACR copies and verifies the LS images into the WPR. The recovery blob
size is 0.

### 12.3 GA10B: RISC-V ACR on the GSP

1. Allocate a physically addressed system-memory buffer for the ACR descriptor (once; reused on resume) and fill it. nvgpu has
   two layouts, chosen at build time (`common/acr/acr_sw_ga10b.c`):

   **Normal build** (`CONFIG_NVGPU_NON_FUSA`, which the L4T Linux build sets): `struct flcn2_acr_desc`
   (`common/acr/nvgpu_acr_interface.h`), natural alignment, 96 bytes:

   | Offset | Field |
   |---|---|
   | 0x00 | u32 WPR region id: 0, so that the ACR reads the WPR bounds from the hardware |
   | 0x04 | u32 WPR offset: 0 (offset of the WPR header from the non-WPR base) |
   | 0x08 | u32 number of regions: 1 |
   | 0x0C | region 0 properties, 7 × u32: start address, end address, region id, read mask, write mask, client mask, shadow-memory start address; all 0 (the ACR fills them from the hardware) |
   | 0x28 | region 1 properties, the same 7 × u32 (unused) |
   | 0x44 | u32 non-WPR blob size (bytes of the LS blob) |
   | 0x48 | u64 non-WPR blob start (physical address of the LS blob in system memory) |
   | 0x50 | u64 physical address of a copy of the LS PMU's RISC-V ucode descriptor (`falcon_next_core_ucode_desc`), or 0 when the LS PMU is not used |
   | 0x58 | u32 mode: bits 7:0 emulation mode, bit 8 MIG mode, bit 16 simulation mode |

   **Safety build**: the version 2 wrapper `RM_RISCV_ACR_DESC_WRAPPER` (`common/acr/nvgpu_acr_interface_v2.h`):

   | Offset | Field |
   |---|---|
   | 0x00 | generic header: u16 identifier = 5 (ACR descriptor), u16 version = 1, u32 size = 8 + size of the descriptor |
   | 0x08 | region 0, 48 bytes: u32 region id, u32 start address, u32 end address, 4 bytes of alignment padding, u64 non-WPR blob start, u32 non-WPR blob size, u32 reserved[4], 4 bytes of tail padding |
   | 0x38 | region 1, the same layout |
   | 0x68 | u32 mode, the same bits |
   | 0x6C | u32 reserved[16] |

   (The padding follows from C natural alignment of the u64; the structures are not packed.) On a resume or recovery boot the
   descriptor is only rewritten: the blob size becomes 0 (nothing to reload) unless the LS images are encrypted, which they are
   on GA10B: the ACR decrypts them in place in the WPR, so it must copy and authenticate them again from system memory, and the
   full blob size is kept.
2. Reset the GSP Falcon.
3. MAILBOX0 = low 32 bits of the descriptor's physical address, MAILBOX1 = high 32 bits.
4. RISCV_BCR_CTRL (offset 0x668 of the GSP's RISC-V register block) = 0x11: bit 4 CORE_SELECT = RISC-V and bit 8 BRFETCH = 0,
   so the boot ROM runs the images the driver copies in step 5 instead of fetching them by DMA; bit 0 (VALID) is read-only
   (field names from the published GA102 `dev_riscv_pri.h` in open-gpu-kernel-modules).
5. Copy the code image to IMEM at 0, the data image to DMEM at 0, and the manifest to the end of DMEM (DMEM size − manifest
   size).
6. RISCV_CPUCTL (0x388) = STARTCPU (bit 0). No boot vector is written for the ACR.
7. Poll RISCV_BR_RETCODE (0x65C, RESULT in bits 1:0: 3 PASS, 2 FAIL) every 5 ms for up to 100 ms (10 s on pre-silicon): RESULT = PASS continues, FAIL stops with an
   unrecoverable error.
8. Wait up to 100 ms (10 s pre-silicon) for the ACR to halt and check its mailbox for the result.

The LS images use version 2 descriptors with PKC (public-key) signatures: the signature parameters are an RSA-3072 signature
(384 bytes, padded), an optional key, the algorithm and its version, the engine id mask, the ucode id and the fuse version.

### 12.4 GR netlist image

The netlist file is a container of regions: a header {u32 version, u32 region count}, then per region {u32 region id, u32 data
size, u32 data offset (from the start of the file)}. Region ids:

| Id | Content | Id | Content |
|---|---|---|---|
| 0 | FECS data | 1 | FECS code |
| 2 | GPCCS data | 3 | GPCCS code |
| 4 | SW bundle init (av list) | 5 | SW context load (aiv list) |
| 6 | SW non-context load (av) | 7 | SW method init (av) |
| 8-11 | context registers: SYS, GPC, TPC, ZCULL_GPC | 12-14 | PM context registers: SYS, GPC, TPC |
| 15 | major version | 16 | buffer size |
| 17 | context-switch register base index | 18 | netlist number |
| 19, 20 | context registers PPC, PM PPC | 21-25 | NVPERF: SYS context regs, FBP context regs, GPC context regs, FBP router, GPC router |
| 26, 27 | PM context registers LTC, FBPA | 28 | SW VEID bundle init |
| 29, 30 | NVPERF SYS router, PMA | 31-33 | PM ROP, PM UCGPC, ETPC context registers |
| 34 | SW bundle64 init | 35 | NVPERF PMCAU |
| 36, 38, 40, 42, 44 | compute context registers SYS, GPC, TPC, PPC, ETPC | 37, 39, 41, 43, 45 | graphics context registers SYS, GPC, TPC, PPC, ETPC |
| 48, 50 | SW non-context local / global compute load | 49, 51 | SW non-context local / global graphics load |
| 52-55 | NVPERF control: SYS, FBP, GPC, PMA | 57, 58 | LTS context registers broadcast, unicast |

The av, aiv and method list formats are those of Tegra.md section 8.5. On GA10B the FECS/GPCCS regions are encrypted.

## 13. Errata and quirks the driver applies

| Erratum flag | GV11B | GA10B | What nvgpu does when the flag is set |
|---|---|---|---|
| 2016608 | yes | | disables the runlist while it preempts a channel or TSG on it, and re-enables it afterwards (`common/fifo/preempt.c`) |
| 200391931 | yes | yes | exposes the thermal LDIV slowdown factor as a writable setting (`os/linux/sysfs.c`) |
| SYNCPT_INVALID_ID_0 | yes | yes | treats a syncpoint id of 0 from the allocator as a failed allocation (`common/sync/channel_sync_syncpt.c`, `channel_user_syncpt.c`) |
| 3524791 | yes | yes | the PES and CROP/ROP exception handlers translate the physical unit index to the logical one through the GR configuration's maps before computing register offsets (`hal/gr/intr/gr_intr_gv11b_fusa.c`, `gr_intr_ga10b_fusa.c`) |
| 200075440 | yes | yes | sets the live PES mask for every GPC before floor-sweeping state init (`common/gr/gr.c`) |
| 2557724 | | yes | programs the SM L1-tag surface collector after floor-sweeping state init (`common/gr/gr.c`) |
| 200601972 | | yes | L2 clean-immediate disallow bits (section 9.1) |
| 2969956 | | functional model only | when the FBHUB active-LTC count disagrees with the priv ring's ENUM_LTC, writes the ring's count into FB_FBHUB_NUM_ACTIVE_LTCS (`hal/fb/fb_ga10b_fusa.c`) |
| 200677649 | | yes | set, but no code in rel-36 tests it |
| 3154076 | | yes | set, but no code in rel-36 tests it |
| 3288192 | | under a hypervisor only | drops the L3-allocate attribute from GPU mappings (`common/mm/gmmu/page_table.c`) |

The numbers are NVIDIA bug ids; the flags are set in the errata tables of `hal/init/hal_gv11b.c` and `hal/init/hal_ga10b.c`.
`include/nvgpu/errata.h` gives each flag only a chip and a short area label: 2016608 "FIFO runlist preempt", 200391931 "GR
perf", 3524791 "non-virtualized GPC exceptions", 200075440 "PES mask", 200601972 "LTC TSTG", 2557724 "L1TAG surface cut",
2969956 "FMODEL FB LTCS", 200677649 "UCODE", 3154076 "PROD VAL", 3288192 "L4 SCF not supported", SYNCPT_INVALID_ID_0 "syncpt
ID" (software). The hardware bugs themselves are not described in any public source, so the table records what the driver
does.

## 14. Tegra264 GPU (GB10B)

On Tegra264 the GPU is no longer a platform device. It is a PCI function behind a generic ECAM host bridge in the SoC
(`gpu@0,0` under a `pci-host-ecam-generic` node of the t264 device tree), and NVIDIA's open kernel module drives it as a
GSP-based GPU, like a discrete Blackwell part ([GspRm.md](GspRm.md)). What differs:

| Item | Value | Source |
|---|---|---|
| PCI ids | 10de:2b00 (clock table with gpc0clk-gpc2clk) and 10de:3400 (gpc0clk, gpc1clk); both use the GB10B callbacks. Which SoC carries 0x3400 is not stated | `kernel-open/nvidia/nv-tegra-clk.c` (the Tegra PCI iGPU clock tables) |
| PCI host bridge | `pcie@d0b0000000`, compatible `pci-host-ecam-generic`, ECAM at 0xD0_B0000000 (256 MiB), bus range 0-0xFF, PCI domain 0; INTA-INTD on SPI 0x9B-0x9E (level high); non-prefetchable window 0x20000000 (128 MiB), prefetchable 0xD0_C0000000 (0x7_C0000000 bytes), I/O at 0xD0_84000000 (2 MiB); `iommu-map` RID 0 → SMMU2 stream ids from 0x10000; `msi-map` → ITS from 0x210000; `ats-supported`; `dma-coherent`; disabled in the SoC file. The GPU is `gpu@0,0` under the root port `pci@0,0` | t264-public-dts `tegra264.dtsi` |
| Device-tree clocks | "uprocclk", "sysclk", "gpc0clk", "gpc1clk", "gpc2clk", "nvdclk" | t264-public-dts |
| Interconnects | "gpu-read", "gpu-write", "video-read", "video-write" | t264-public-dts |
| Other | `dma-coherent`; GPU power domain | t264-public-dts |
| Architecture / implementation | 0x1A / 0xB; firmware family GB10Y, files `gsp_ga10x.bin` and `ucodes_ga10x.bin` under `nvidia/<driver version>/` | OpenRM chip tables |
| Frame buffer | none: the GPU uses system memory only ("zero-FB" architecture) | OpenRM |
| DMA | 40-bit DMA, 41-bit system physical addresses | OpenRM |
| XAL | BAR0 base 0x10F000; BAR0 window register 0xD40, bits 24:0 | `dev_nv_xal_ep_zb.h` (Tegra.IntegratedGpuRegisters.md section 5.7) |
| FBHUB | base 0x8A0000; PCIE_FLUSH_SYSMEM_ADDR_LO +0x1D58, HI +0x1D5C | `dev_fbhub_zb.h` |
| GPC floor-sweep | NV_FUSE_STATUS_OPT_GPC, BAR0 0x820C1C | `dev_fuse.h` |
| GSP WPR layout | the GH100 style, with no VGA workspace, no PMU reserved area and no non-WPR heap | OpenRM |
| Timer | the GPU timer offset is set from the OS time | OpenRM |

The open module treats the function as a "Tegra PCI iGPU": it is not a SoC display (that is the separate display device of
[Tegra.Display234.md](Tegra.Display234.md)) and it has a zero-FB architecture. For such a GPU it does not initialise on probe.
Clocks (`nv-tegra-clk.c`):

1. A GPC clock whose bit in NV_FUSE_STATUS_OPT_GPC (BAR0 0x820C1C) is set (floor-swept) is skipped. The first remaining GPC
   clock becomes the master of one devfreq device that the other GPC clocks follow; "nvdclk" is the master of a second one.
   "sysclk" and "uprocclk" are members of both clusters and follow their masters.
2. On a frequency change the driver sets the clock and then the bandwidth of the clock's interconnect path ("gpu-write" for the
   GPC clocks, "video-write" for "nvdclk"): bytes per second = clock rate × 256 (8 MSS ports × 32 bytes) × 400 / 1000, or the
   maximum when the boost type is FMAX.
3. The plain clock boost (`nv_pci_tegra_boost_clocks`) sets only "uprocclk" and "sysclk" to their maximum rate; the devfreq
   boost callbacks lock the GPC and NVD devfreq devices at their maximum (or, for the rated-TDP boost type, the top of their
   allowed range).

The link between "Tegra264" and "GB10B" is not stated in one place: it is deduced from the device tree's clock list matching
the OpenRM clock table of the Tegra PCI iGPU, whose callbacks are named for GB10B, and from the GB10B published headers
(section 16).

## 15. Implementation checklist

1. Probe: map BAR0 and BAR1 (and nothing else on GA10B), take the interrupts by position (section 3.2), the clocks (skipping
   floor-swept GPCs on GA10B), the power domain and the "dma-mem" interconnect path.
2. Static power gating: GV11B TPC mask through the fuse override; GA10B masks through MRQ_STRAP before power-on.
3. Power on: power domain, clocks, EMC floor; read PMC_BOOT_0; run the early init order of section 5.
4. Priv ring enumerate-and-start; BUS interrupt enables; read the unit counts.
5. Interrupts: GV11B MC trees; GA10B vector tree with subtrees 0-3 on the four lines, and retrigger after each unit.
6. Memory: no SMMU; physical addresses in the GPU page tables; system-memory instance blocks; flush buffer and MMU debug
   buffers; atomics in RMW mode; HSHUB/FBHUB active LTC counts; PHY_SECURE when not in privilege-security mode.
7. L2 and CBC as in section 9; skip compression off silicon.
8. Syncpoint shim mapping and the 10-word wait and increment sequences.
9. Firmware: GV11B Falcon ACR; GA10B RISC-V ACR on the GSP with the descriptor of section 12.3; netlist regions; the PMU.
10. Then the desktop Volta/Ampere engine code (FIFO, runlists, GR golden context, CE).
11. Clock gating lists; rail gating with a 500 ms delay.
12. Tegra264: drive the PCI function through the GSP path of [GspRm.md](GspRm.md) with the differences of section 14.

## 16. Open gaps

Each entry is labelled: **needs a hardware test**, **no public source**, **not needed by a driver** or **not attempted**.

- **Who resets the GPU on GV11B and GA10B** (needs a hardware test). nvgpu gets the reset control but no code path calls the
  assert/deassert callbacks for these chips (searched: rel-36 `os/linux/*.c`, `common/`), so the BPMP power domain is assumed to
  reset the partition when it powers it. Settle it on a board: rail-gate, ungate, and check that a register written before the
  gate (for example a FIFO scratch register) reads back as its reset value.
- **The GA10B `reg` 2 resource at 0x03B41000** (not needed by a driver). nvgpu maps resource 2 only as the functional-model
  simulator interface; on silicon nothing uses it (searched: rel-36 `os/linux/module.c`, `os/linux/sim.c`; the t23x device
  trees), so a driver leaves it unmapped. What the page holds on silicon is not documented.
- **GA10B FECS/GPCCS and ACR firmware** (no public source). The images are encrypted and signed for the GSP's ACR; no public
  firmware tree carries them (searched: linux-firmware `nvidia/`, which has GV11B in nouveau naming only and no GA10B) and the
  encryption format is not published. A driver must use the files from an L4T release; it never needs the format, because only
  the ACR decrypts them.
- **Numeric ids of the GM20B, GP10B and GV11B `fuse-overrides` entries** (no public source in the trees read). The GA10B ids are
  in section 3.3. The others are defined in `dt-bindings/soc/gm20b-fuse.h`, `gp10b-fuse.h` and `gv11b-fuse.h` of older L4T
  device-tree trees, which none of the trees read contains (searched: linux-nvgpu, linux-nv-oot r36 and r38, the sparse
  linux-tegra-4.9, t23x-, t264- and tegra-public-dts, mainline, and a web search for the names). nvgpu's unit test
  (`userspace/units/fuse/nvgpu-fuse-gp10b.c`) uses BAR0 0x21228 for GP10B's OPT_ECC_EN fuse, which is a register address, not the device-tree id. The masks can also be set at run
  time through nvgpu's sysfs files, so a driver can do without the ids.
- **Erratum causes** (not needed by a driver). Section 13 records what nvgpu does for each flag and the short labels of
  `errata.h`; the hardware bugs behind them are described only in NVIDIA's private bug database. Errata 200677649 and 3154076
  are set for GA10B but tested nowhere in rel-36 (searched: every `.c` and `.h` file of the tree), so they need no code.
- **GB10B identity of the Tegra264 GPU** (needs a hardware test). Deduced as described in section 14; reading PMC_BOOT_0 on a
  Tegra264 board (expect architecture 0x1A, implementation 0xB) settles it.
- **Which chip PCI device 0x3400 is** (no public source). OpenRM gives it the GB10B callbacks and a two-GPC clock table, but no
  file names the SoC (searched: open-gpu-kernel-modules 620.85.02 `kernel-open/`, `src/`, the t264 device tree).
- **GB10B boot on Tegra264** (not attempted). Section 14 lists what OpenRM changes for GB10B (WPR layout, zero FB, DMA widths,
  clocks). [GspRm.md](GspRm.md) describes the discrete GSP boot, not this zero-FB variant, so the step-by-step boot of the
  Tegra264 GPU (the GB10B firmware archives `kgspGetBinArchiveGspRmBoot_GB10B` and the FMC images, and what replaces the
  frame-buffer setup) still has to be traced in OpenRM's `kernel_gsp_gb10b.c` and the GB10B HAL entries.

### Needs a hardware test

Documented by a source, never run in this form:

- The whole GV11B and GA10B bring-up of sections 4-12 (nothing here has run on a Tegra194 or Tegra234 board).
- The GA10B subtree-to-SPI mapping of section 7.2 (stated in the nvgpu code, consistent with the device tree).
- The MRQ_STRAP static power gating on GA10B (section 4.5).
