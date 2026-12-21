# Qualcomm Adreno A5xx (A505 to A540)

The fifth Adreno generation: the GPUs of the Snapdragon 4xx/6xx/8xx parts from MSM8937 to MSM8998. It is the first generation with the
type 4 / type 7 packet format, 64-bit GPU addresses, hardware preemption between rings, LRZ (low-resolution Z) and, on A530/A540,
a GPU power management unit (GPMU) with its own firmware. This document describes the hardware as seen by a kernel driver and by
the user-mode command-stream generator. The register, enum, packet and format tables are in generated companion files:

| Companion | Contents |
|---|---|
| [AdrenoA5xx.Registers.md](AdrenoA5xx.Registers.md) | Every register of the A5XX domain with fields, plus the texture, sampler, SSBO and UBO descriptor layouts |
| [AdrenoA5xx.Enums.md](AdrenoA5xx.Enums.md) | All enums used by the register fields (formats, tile modes, compare functions, counters) and the performance counter groups |
| [AdrenoA5xx.Packets.md](AdrenoA5xx.Packets.md) | Type 7 opcodes valid on A5xx, event numbers, and the payload layout of every packet a driver uses |
| [AdrenoA5xx.Formats.md](AdrenoA5xx.Formats.md) | API format to vertex/texture/colour format and swap mapping |

Shared documents: [AdrenoCommandStream.md](AdrenoCommandStream.md) (PM4 packet formats and rules common to all Adreno generations),
[Ir3ShaderIsa.md](Ir3ShaderIsa.md) (the shader instruction set used from A3xx on), [AdrenoA4xx.md](AdrenoA4xx.md) (the previous
generation, from which A5xx inherits `CP_LOAD_STATE4` and the draw packets), [AdrenoA6xx.md](AdrenoA6xx.md) (the next generation,
which replaces the GPMU by the GMU described in [AdrenoGmu.md](AdrenoGmu.md)), and [DisplayMdpDpu.md](DisplayMdpDpu.md) (the display
engine, a separate block on the same SoCs).

## 1. Scope and identification

### Chips

| GPU | SoC (device tree) | Chip ID | GMEM | SP cores | Highest bank bit | Register file (vec4/fiber) | Wave granularity |
|---|---|---|---|---|---|---|---|
| A505 | MSM8937 | 0x05000500 | 136 KiB (128+8) | 1 | 14 | 64 | 1 |
| A506 | MSM8953, SDM450, SDM632 | 0x05000600 | 136 KiB | 1 | 14 | 64 | 1 |
| A508 | SDM630 | 0x05000800 | 136 KiB | 1 | 14 | 64 | 2 |
| A509 | SDM636 | 0x05000900 | 272 KiB (256+16) | 2 | 14 | 96 | 1 |
| A510 | MSM8976 (MSM8956) | 0x05010000 | 256 KiB | 2 | 14 | 64 | 1 |
| A512 | SDM660 | 0x05010200 | 272 KiB | 2 | 14 | 96 | 1 |
| A530 | MSM8996 | 0x05030002, 0x05030004 | 1 MiB | 4 | 15 | 64 | 2 |
| A540 | MSM8998 | 0x05040001 | 1 MiB | 4 | 15 | 96 | 2 |

The SoC column comes from the device trees that instantiate each GPU (A506 in SDM450/SDM632 and A510 in MSM8956 by the SoC families
sharing those device trees; unverified for each part). GMEM sizes are the kernel's; the Mesa table agrees. The "highest bank bit"
column is Mesa's default; the kernel takes the value from the SoC's memory configuration instead (section 9). The register-file
size and wave granularity matter only to the shader compiler's occupancy calculation.

The A510 has two SP cores, but the kernel programs it with the four-SP clock-gating table (section 15).

### Device-tree identification

The GPU node has `compatible = "qcom,adreno-XYZ.W", "qcom,adreno"`. The chip ID is built from the digits:
`chip_id = (X << 24) | (Y << 16) | (Z << 8) | W`, where X is the core (5), Y the major revision, Z the minor revision and W the
patch level. `qcom,adreno-530.2` is 0x05030002. A compatible of the form `qcom,adreno-%08x` gives the chip ID directly, and old
device trees carry a `qcom,chipid` property instead. The patch level `chip_id & 0xff` is passed to the A540 GPMU firmware
(section 8). No register reports the chip ID; the driver must take it from firmware tables.

The kernel matches the chip ID exactly against the table above; an unknown A5xx ID is not probed.

### Speed bins

The fuse cell `speed_bin` (an `nvmem` cell referenced from the GPU node) holds one byte *bin*. The OPP table entries carry
`opp-supported-hw` masks; the driver enables the entries whose mask contains `1 << bin`. Without the cell it uses mask 0x80, which
selects only the entries valid for every bin (MSM8996 marks its two fastest points 624 and 560 MHz with masks 0x09 and 0x0d, the rest
with 0xff; SDM630 marks its fastest point with 0xa2).

## 2. Sources

Written from the trees listed in [README.md](../README.md):

- Linux `drivers/gpu/drm/msm/adreno/`: `a5xx_gpu.c`, `a5xx_gpu.h`, `a5xx_catalog.c`, `a5xx_power.c`, `a5xx_preempt.c`,
  `a5xx_debugfs.c`, `adreno_gpu.c`, `adreno_gpu.h`, `adreno_device.c`; `drivers/gpu/drm/msm/msm_gpu.c`, `msm_gpu.h`,
  `msm_ringbuffer.h`; `drivers/soc/qcom/ubwc_config.c`, `smem_dramc.c`; `include/uapi/drm/msm_drm.h`; device trees
  `arch/arm64/boot/dts/qcom/msm8937.dtsi`, `msm8953.dtsi`, `msm8976.dtsi`, `msm8996.dtsi`, `msm8998.dtsi`, `sdm630.dtsi`,
  `sdm636.dtsi`, `sdm660.dtsi`.
- Mesa `src/freedreno/registers/adreno/`: `a5xx.xml`, `adreno_common.xml`, `adreno_pm4.xml`, `a5xx_perfcntrs.json` (the
  companion tables are generated from these).
- Mesa `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.py`; `src/freedreno/fdl/fd5_layout.c`,
  `freedreno_layout.h`, `freedreno_lrz_layout.c`; `src/freedreno/drm/freedreno_ringbuffer.h`.
- Mesa `src/gallium/drivers/freedreno/a5xx/`: `fd5_emit.c`, `fd5_emit.h`, `fd5_gmem.c`, `fd5_draw.c`, `fd5_draw.h`,
  `fd5_program.c`, `fd5_compute.c`, `fd5_texture.c`, `fd5_image.c`, `fd5_blitter.c`, `fd5_query.c`, `fd5_format.c`,
  `fd5_resource.c`, `fd5_zsa.c`, `fd5_rasterizer.c`, `fd5_blend.c`, `fd5_screen.c`, `fd5_screen.h`, `fd5_context.h`;
  `src/gallium/drivers/freedreno/freedreno_gmem.c`.

## 3. Hardware overview

```
              AHB (CPU register access)                     AXI (memory, through the GPU SMMU)
                       |                                               |
   +-------------------v------------------------+                +-----+-----+
   | RBBM: register bus, interrupts, reset,     |                |   VBIF    |  4 (or 3) XIN ports, QoS, halt
   | clock gating, perf counters, hang detect   |                +-----+-----+
   +----+-----------------------------------+---+                      |
        |                                   |                    +-----+-----+
   +----v------+   ring / IB1 / IB2   +-----v-----+              |   UCHE    |  unified L2 cache, GMEM window
   | CP: PFP   |--------------------->| CP: ME    |              +-----+-----+
   | prefetch  |   ROQ / MEQ queues   | microeng. |                    |
   +-----------+                      +-----+-----+      +-------------+------------------+
                                            |            |             |                  |
          +-------+  +-----+  +-----+  +----v----+  +----+----+  +-----+-----+   +--------+--------+
          |  VSC  |  | PC  |->| VFD |->| HLSQ/SP |->|  VPC    |->| GRAS (TSE,|-->| RB + CCU + GMEM |
          |binning|  |prims|  |fetch|  | shaders |  | varying |  | RAS, LRZ) |   | render backend  |
          +-------+  +-----+  +-----+  +----+----+  +---------+  +-----------+   +-----------------+
                                            |
                                       +----v----+         GPMU (A530/A540): Cortex-M3 microcontroller
                                       | TP/TPL1 |         controlling SP/RB power collapse and limits
                                       | texture |         management (current/voltage/thermal)
                                       +---------+
```

- **RBBM** (registers 0x0000-0x05ff, 0xf000-0xf810): bus interface, the interrupt controller (`RBBM_INT_0_*`), software reset,
  hardware clock gating (`RBBM_CLOCK_*`), all performance counter values (`RBBM_PERFCTR_*`), the always-on counter, hang
  detection and the secure-video (SECVID) trust controls.
- **CP** (0x0800-0x0bff): the command processor, two microcontrollers loaded with firmware: the PFP (prefetch parser) reads the
  ring and indirect buffers and handles state packets, the ME (micro engine) executes draws, events and register writes. They
  are connected by queues (ROQ, MEQ, MERCIU) whose sizes are set at init. The CP also implements preemption, the crash dumper
  and register protection.
- **VSC** (visibility stream compressor): records which primitives touch which bin during the binning pass.
- **PC** (primitive control), **VFD** (vertex fetch/decode), **HLSQ** (shader sequencer, loads shader state and constants),
  **SP** (shader processors running the ir3 ISA), **TP/TPL1** (texture units), **VPC** (varying and stream-out),
  **GRAS** (triangle setup TSE, rasteriser RAS, LRZ), **RB** (render backend: depth, stencil, blend, resolve) with **CCU**
  (colour/depth cache), **GMEM** (on-chip tile memory: 136 KiB to 1 MiB).
- **UCHE**: the unified L2 cache in front of memory for SP, TP and VFD; also maps the GMEM into the GPU virtual address space.
- **VBIF**: the memory bus interface; its XIN ports are halted before power collapse.
- **GPMU** (A530/A540 only, 0x8800-0xb9ff): a microcontroller with instruction RAM (at register 0x8800) and data RAM (0x9800)
  that sequences SP and RB/CCU power domains and runs limits management.

Register blocks are of two kinds. "Non-context" registers (below 0xe000, and 0x2000-0x27ff) are global. Context registers at
0xe000-0xe7ff are the 3D pipeline state; the hardware keeps two copies (hardware contexts 0 and 1), the second visible to the
debug interfaces at 0xe800-0xefff. The CP switches between the two copies so that state for the next draw can be written while
the previous one runs; drivers always write the first copy through PKT4 packets. The 2D blit state at 0x2000-0x23ff has a
second copy at 0x2400-0x27ff in the same way. `CP_ME_INIT` enables the two contexts (section 7).

## 4. Bus resources

| Resource | Value |
|---|---|
| MMIO | One region, named `kgsl_3d0_reg_memory` in the device tree: 0x01c00000 (MSM8937/8953/8976), 0x00b00000 (MSM8996), 0x05000000 (MSM8998, SDM630/636/660); size 0x40000 (0x3f000 on MSM8996). Register *n* is at byte offset `n * 4`. |
| Interrupt | One level-high SPI: SPI 33 on MSM8937, MSM8953, MSM8976; SPI 300 on MSM8996, MSM8998, SDM630 (SDM636/660 share the SDM630 node). |
| Clocks | Device-tree names: `core` (GPU core clock, scaled with the OPP table), `iface` (AHB), `rbbmtimer` (always-on timer, set to 19.2 MHz), `mem` and/or `mem_iface`, `alt_mem_iface` (GPU memory interface), `alwayson`, `rbcpr`. The set differs per SoC: MSM8937/MSM8953 list core, iface, mem_iface, alt_mem_iface, rbbmtimer, alwayson; MSM8976 lists core, iface, mem, mem_iface, rbbmtimer, alwayson; MSM8996 lists core, iface, rbbmtimer, mem, mem_iface; MSM8998 and SDM630 list iface, rbbmtimer, mem, mem_iface, rbcpr, core. All named clocks are enabled together. |
| Bus bandwidth | Interconnect path `gfx-mem` (GPU to DDR); voted at the OPP's bandwidth (`opp-peak-kBps`). |
| Power domain | MSM8937/8953/8976: the `OXILI_GX_GDSC` of the GCC; MSM8996: `GPU_GX_GDSC` of the MMCC. MSM8998 and SDM630/636/660: no GDSC in the node; the domain is the RPM voltage rail `RPMPD_VDDMX`, and each OPP carries an `opp-level` (RPM corner) instead of a voltage. On A530/A540 the SP and RB/CCU sub-domains are switched through GPMU registers (section 15). |
| Regulators | Optional supplies `vdd` and `vddcx`. |
| IOMMU | MSM8937, MSM8996, MSM8998, SDM630/636/660: a dedicated ARM SMMU-v2 instance for the GPU (`qcom,<soc>-smmu-v2`; MSM8996's also `qcom,adreno-smmu`). MSM8953 and MSM8976: the Qualcomm "msm-iommu-v2" (`qcom,msm-iommu-v2`, a different programming model). One context bank (stream 0) is used (section 9). |
| Reserved memory | `zap-shader` child node with a `memory-region` (and optionally `firmware-name`) for the secure zap shader. Present in the SoC files of MSM8953, MSM8996 (region `gpu_mem`, 1 MiB at 0x90f00000) and SDM630 (10 MiB at 0xfed00000); other boards add it in their own device tree. |
| Fuses | `nvmem-cells = <speed_bin>`. |
| OPP | `operating-points-v2`; the fastest point is the "fast rate" used at resume, 27 MHz is the parking rate when suspended. |

The `core` clock rate is the GPU frequency; the GPMU (A530/A540) also needs the voltage in mV of the fastest OPP (section 8).

## 5. Register reference

All registers are listed in [AdrenoA5xx.Registers.md](AdrenoA5xx.Registers.md). This section collects those a kernel driver
writes, with the meaning and values used. Offsets are dword indices. "64" means a LO/HI pair at *n*/*n*+1, written low first.

### Command processor

| Offset | Register | Use |
|---|---|---|
| 0x0800 | CP_RB_BASE (64) | GPU address of ring 0. Only ring 0 is programmed directly; other rings are reached through preemption records. |
| 0x0802 | CP_RB_CNTL | `BUFSZ[5:0]` = log2(ring bytes / 8); `BLKSZ[13:8]` = log2(block bytes / 8); `BUF_SWAP[17:16]`; `POLL_EN[20]`; `NO_UPDATE[27]` = do not write the read pointer to memory; `RPTR_WR_EN[31]`. A 32 KiB ring with 32-byte blocks and no rptr write-back is 0x0800020C. |
| 0x0804 | CP_RB_RPTR_ADDR (64) | Address the CP writes the read pointer to when the shadow is enabled. |
| 0x0806 | CP_RB_RPTR | Current read pointer in dwords (read-only). |
| 0x0807 | CP_RB_WPTR | Write pointer in dwords; writing it kicks the CP. |
| 0x0808 / 0x0809 | CP_PFP_STAT_ADDR / DATA | Indexed PFP debug state: write the index to ADDR, each DATA read returns the next entry (36 entries). |
| 0x081a / 0x0b14 | CP_ME_STAT_ADDR / DATA | Same for the ME (29 entries). |
| 0x0817 | CP_CRASH_SCRIPT_BASE (64) | Crash-dumper script address. |
| 0x0819 | CP_CRASH_DUMP_CNTL | Write 1 to run the script; bit 2 reads 1 when done. |
| 0x081f / 0x0820 | CP_ROQ_THRESHOLDS_1 / _2 | Reorder-queue thresholds (values in section 7). |
| 0x0821 / 0x0822 | CP_ROQ_DBG_ADDR / DATA | Indexed ROQ contents (128 x 4 dwords). |
| 0x0823 / 0x0824 | CP_MEQ_DBG_ADDR / DATA | Indexed MEQ contents (64 entries). |
| 0x0825 | CP_MEQ_THRESHOLDS | ME queue threshold. |
| 0x0826 | CP_MERCIU_SIZE | MERCIU queue size. |
| 0x0832 | CP_PFP_ME_CNTL | Write 0 to release the PFP and ME from halt after loading their instruction base. |
| 0x0833 | CP_CHICKEN_DBG | 0x02000000 enables retention flops. |
| 0x0835 | CP_PFP_INSTR_BASE (64) | GPU address of the PFP microcode. |
| 0x0838 | CP_ME_INSTR_BASE (64) | GPU address of the ME (PM4) microcode. |
| 0x083b | CP_CONTEXT_SWITCH_CNTL | Write 1 to start a preemption; the CP clears it when the switch completes. |
| 0x083c | CP_CONTEXT_SWITCH_RESTORE_ADDR (64) | Preemption record of the ring to switch to. |
| 0x083e | CP_CONTEXT_SWITCH_SAVE_ADDR (64) | Preemption record of the running ring (written from the ring, in unprotected mode). |
| 0x0840 | CP_CONTEXT_SWITCH_SMMU_INFO (64) | Address of an SMMU switch descriptor; 0 = do not switch page tables on preemption. |
| 0x0860 | CP_ADDR_MODE_CNTL | 1 = 64-bit addressing (see the list in section 7). |
| 0x0880 + n | CP_PROTECT[0..31] | Register protection ranges (encoding below). |
| 0x08a0 | CP_PROTECT_CNTL | 7 enables protection (meaning of the individual bits unverified). |
| 0x0b18 | CP_INTERRUPT_STATUS | Cause of `CP_HW_ERROR` (section 14). |
| 0x0b1a | CP_HW_FAULT | Hardware fault code. |
| 0x0b1b | CP_AHB_FAULT | CP bus fault: address `[19:0]`, access type `[27:24]`, valid `[31]`. |
| 0x0b1c | CP_PROTECT_STATUS | Protection fault: byte address `[19:0]` (register = value >> 2), write `[24]`. |
| 0x0b1f / 0x0b21 | CP_IB1_BASE (64) / CP_IB1_BUFSZ | Current first-level IB address and dwords remaining. |
| 0x0b22 / 0x0b24 | CP_IB2_BASE (64) / CP_IB2_BUFSZ | Same for the second level. |
| 0x0b78 + n | CP_SCRATCH_REG[0..7] | Scratch registers written by the command stream; the kernel puts the fence in 2, Mesa debug markers in 6 and 7. |
| 0x0bb0 | CP_PERFCTR_CP_SEL_0 | CP counter 0 select; the kernel sets `PERF_CP_ALWAYS_COUNT` (0). |

**CP_PROTECT entry.** `bit 30` trap reads, `bit 29` trap writes, `[28:24]` = log2 of the range length in registers, `[19:0]` =
first register * 4 (a byte address). The range length must be a power of two and the base a multiple of it. A read-only range
sets only bit 29. The register database labels bits `[16:0]` as `BASE_ADDR`; the kernel's encoding uses `[19:0]` as a byte address
(so a register index up to 0x3ffff), which is what the hardware is given (the 0x10000 entry below needs bit 18).

| n | First register | Length | Value | Protects |
|---|---|---|---|---|
| 0 | 0x0004 | 4 | 0x62000010 | RBBM |
| 1 | 0x0008 | 8 | 0x63000020 | RBBM |
| 2 | 0x0010 | 16 | 0x64000040 | RBBM |
| 3 | 0x0020 | 32 | 0x65000080 | RBBM |
| 4 | 0x0040 | 64 | 0x66000100 | RBBM |
| 5 | 0x0080 | 64 | 0x66000200 | RBBM |
| 6 | 0xf800 | 16 | 0x6403e000 | SECVID TSB (content protection) |
| 7 | 0xf400 | 2 | 0x6103d000 | SECVID trust control |
| 8 | 0x0800 | 64 | 0x66002000 | CP |
| 9 | 0x0840 | 8 | 0x63002100 | CP |
| 10 | 0x0880 | 32 | 0x65002200 | CP_PROTECT itself |
| 11 | 0x0aa0 | 1 | 0x60002a80 | CP |
| 12 | 0x0cc0 | 1 | 0x60003300 | RB |
| 13 | 0x0cf0 | 2 | 0x610033c0 | RB |
| 14 | 0x0e68 | 8 | 0x630039a0 | VPC |
| 15 | 0x0e70 | 16 | 0x640039c0 | VPC |
| 16 | 0x0e80 | 16 | 0x64003a00 | UCHE |
| 17 | 0x10000 | 0x8000 | 0x6f040000 | SMMU registers seen through the GPU |

Entries 18 to 31 are left 0 (no protection). A command-stream access to a protected register raises `CP_HW_ERROR` with
`CP_REGISTER_PROTECTION_ERROR`; the kernel's own ring disables protection around such writes with `CP_SET_PROTECTED_MODE 0`.

### RBBM

| Offset | Register | Use |
|---|---|---|
| 0x002f | RBBM_INTERFACE_HANG_INT_CNTL | `bit 30` enables interface hang detection, `[15:0]` the timeout in cycles (0xFFFF). |
| 0x0037 | RBBM_INT_CLEAR_CMD | Write 1s to clear `RBBM_INT_0_STATUS` bits. |
| 0x0038 | RBBM_INT_0_MASK | Interrupt enable, same bit layout as the status (section 14). |
| 0x0043 | RBBM_SW_RESET_CMD | Write 1, read back, write 0: resets the whole GPU core. |
| 0x0045 | RBBM_BLOCK_SW_RESET_CMD | Per-block reset; 0x003C0000 then 0 resets the VBIF-side FIFOs before power collapse. |
| 0x0067 | RBBM_CLOCK_CNTL | Global clock-gating control: 0xAAA8AA00 with gating on, 0 off; 0x55 halts the SP input clock during resume on the small parts. |
| 0x0068-0x00bb | RBBM_CLOCK_CNTL/HYST/DELAY_* | Per-block clock gating (table in section 15). |
| 0x00c8-0x00ca | RBBM_CLOCK_CNTL/DELAY/HYST_GPMU | GPMU clock gating (A540: delay 0x770, hysteresis 0x4). |
| 0x0093 | RBBM_AHB_CNTL0 | 1 enables RBBM error reporting. |
| 0x0094 | RBBM_AHB_CNTL1 | 0xA6FFFFFF enables ME/PFP split-transaction notification and timeouts. |
| 0x0095 | RBBM_AHB_CNTL2 | 0x3F. |
| 0x0096 | RBBM_AHB_CMD | Write `1 << 4` to clear a latched AHB error. |
| 0x009c-0x00a3 | RBBM_INTERFACE_HANG_MASK_CNTL11..18 | Masks of activity signals ignored by hang detection (A530 quirk, section 16). |
| 0x03a0-0x045f | RBBM_PERFCTR_*_n_LO/HI | 64-bit performance counter values; `RBBM_PERFCTR_RBBM_0` (0x03b0) and `RBBM_PERFCTR_SP_0` (0x0428) are used by the kernel. |
| 0x0464 | RBBM_PERFCTR_CNTL | 1 enables the counters. |
| 0x046b | RBBM_PERFCTR_RBBM_SEL_0 | 6 = GPU busy cycles (used for frequency scaling). |
| 0x046f | RBBM_PERFCTR_GPU_BUSY_MASKED | 0xFFFFFFFF: every block contributes to "busy". |
| 0x04d2 | RBBM_ALWAYSON_COUNTER (64) | 19.2 MHz free-running timestamp. |
| 0x04e1 | RBBM_INT_0_STATUS | Pending interrupts. |
| 0x04f0 / 0x04f1 / 0x04f3 | RBBM_AHB_ME/PFP/ETS_SPLIT_STATUS | Diagnostic status for the MS timeout interrupts. |
| 0x04f4 | RBBM_AHB_ERROR_STATUS | AHB error: byte address `[19:0]`, port `[21:20]`, `[27:24]` source, write `[28]`. |
| 0x04f5 | RBBM_STATUS | Busy bits; bit 0 `HI_BUSY`. The GPU is idle when every bit except bit 0 is clear. |
| 0x0530 | RBBM_STATUS3 | Bit 24 = the GPU is stalled on an SMMU fault. |
| 0x0533 | RBBM_ISDB_CNT | 0x182 with clock gating on, 0x180 off. |
| 0x0540-0x0555 | RBBM_PIPESTAT_* (64) | Pipeline statistics counters (vertices, primitives, invocations). |
| 0xf400 | RBBM_SECVID_TRUST_CNTL | 0 = leave secure mode (only writable by the CPU when no zap shader is used). |
| 0xf800 | RBBM_SECVID_TSB_TRUSTED_BASE (64) | Trusted (secure) buffer range base; 0. |
| 0xf802 | RBBM_SECVID_TSB_TRUSTED_SIZE | 0 = no secure range. |
| 0xf803 | RBBM_SECVID_TSB_CNTL | 0. |
| 0xf810 | RBBM_SECVID_TSB_ADDR_MODE_CNTL | 1 = 64-bit. |

### Caches, bus and pipeline control

| Offset | Register | Use |
|---|---|---|
| 0x0c81, 0x0cc5, 0x0d01, 0x0e05, 0x0e41, 0x0e61, 0x0e80, 0x0ec1, 0x0f01, 0x0bc1 | GRAS, RB, PC, HLSQ, VFD, VPC, UCHE, SP, TPL1, VSC `_ADDR_MODE_CNTL` | 1 = 64-bit addresses for that block. |
| 0x0cc4 | RB_DBG_ECO_CNTL | Chicken bits; see sections 7 and 11. |
| 0x0cc6 | RB_MODE_CNTL | Highest-bank-bit field starting at bit 1: `(hbb - 13) << 1`; Mesa also sets 0x40. |
| 0x0cc7 | RB_CCU_CNTL | CCU partition between GMEM and cache (section 11). |
| 0x0d00 | PC_DBG_ECO_CNTL | Primitive-buffer sizes `[21:11]` and `[31:22]` per chip, bit 8 = WFI between two-pass draws. |
| 0x0e04 | HLSQ_DBG_ECO_CNTL | Bit 18 cleared on chips with the LMLOADKILL quirk. |
| 0x0e60 | VPC_DBG_ECO_CNTL | Bit 10 `ALLFLATOPTDIS`, bit 23 for the LMLOADKILL quirk. |
| 0x0e81 | UCHE_MODE_CNTL | `1 << 29` disables the UCHE global filter. |
| 0x0e87 | UCHE_WRITE_THRU_BASE (64) | Set to the trap base. |
| 0x0e89 | UCHE_TRAP_BASE (64) | Accesses at or above this address trap (`UCHE_OOB_ACCESS`); the kernel uses 0x0001ffffffff0000. |
| 0x0e8b / 0x0e8d | UCHE_GMEM_RANGE_MIN / MAX (64) | GPU virtual window onto GMEM: 0x00100000 to 0x00100000 + GMEM size - 1. |
| 0x0e8f | UCHE_DBG_ECO_CNTL_2 | `hbb - 13` (A509, A512, A540). |
| 0x0e91 / 0x0e93 / 0x0e95 | UCHE_CACHE_INVALIDATE_MIN / MAX (64) / UCHE_CACHE_INVALIDATE | Range 0..0 and command 0x12 flush and invalidate the whole UCHE. |
| 0x0e96 | UCHE_CACHE_WAYS | 2 (gives more ways to vertex fetch). |
| 0x0eb1 | UCHE_TRAP_LOG (64) | Address of the access that tripped the trap. |
| 0x0f02 | TPL1_MODE_CNTL | `(hbb - 13) << 7`; Mesa also sets 0x444. |
| 0x3049 | VBIF_ROUND_ROBIN_QOS_ARB | 3. |
| 0x302a | VBIF_GATE_OFF_WRREQ_EN | 9 (A509, A512, A540). |
| 0x3080 / 0x3081 | VBIF_XIN_HALT_CTRL0 / CTRL1 | Halt request / acknowledge, one bit per XIN port. |

### GPMU (A530/A540)

| Offset | Register | Use |
|---|---|---|
| 0x8800 + n | GPMU_INST_RAM_BASE | GPMU instruction RAM, written by the CP from the GPMU firmware. |
| 0x9800 + n | GPMU_DATA_RAM_BASE | GPMU data RAM; the AGC message block lives at 0x9805-0x9830 (section 8). |
| 0xa881 / 0xa88b | GPMU_SP_POWER_CNTL / GPMU_SP_PWR_CLK_STATUS | SP power domain on (0x778000) / status bit 20 = on. |
| 0xa887 / 0xa88d | GPMU_RBCCU_POWER_CNTL / GPMU_RBCCU_PWR_CLK_STATUS | RB/CCU power domain, same encoding. |
| 0xa891 | GPMU_PWR_COL_STAGGER_DELAY | 0x600040. |
| 0xa892 | GPMU_PWR_COL_INTER_FRAME_CTRL | 0x7F. |
| 0xa893 | GPMU_PWR_COL_INTER_FRAME_HYST | 0xA0080. |
| 0xa894 | GPMU_PWR_COL_BINNING_CTRL | 0. |
| 0xa8a3 | GPMU_CLOCK_THROTTLE_CTRL | 0x011 (A530). |
| 0xa8a8 | GPMU_THROTTLE_UNMASK_FORCE_CTRL | 0x30000 (A530). |
| 0xa8c1 | GPMU_WFI_CONFIG | 0x4014 (A530). |
| 0xa8d8 | GPMU_CM3_SYSRESET | Write 0 to release the GPMU's Cortex-M3 from reset. |
| 0xa8e0 | GPMU_GENERAL_0 | Reads 0xBABEFACE when the GPMU firmware is running. |
| 0xa8e1 | GPMU_GENERAL_1 | Non-zero = GPMU firmware init error code (A540). |
| 0xac00 / 0xac01 / 0xac03 / 0xac06 | GPMU_TEMP_SENSOR_ID / _CONFIG / DELTA_TEMP_THRESHOLD / TEMP_THRESHOLD_INTR_EN_MASK | Thermal sensor selection for limits management. |
| 0xac46 | GPMU_BASE_LEAKAGE | Leakage coefficient (0x4E001A). |
| 0xac60 / 0xac62 | GPMU_GPMU_VOLTAGE / _INTR_EN_MASK | Active power level `0x80000000 | level`; voltage interrupt enable. |
| 0xac80 | GPMU_GPMU_PWR_THRESHOLD | `0x80000000 | 6000`. |
| 0xb80c / 0xb80f / 0xb811 | GDPM_CONFIG1 / GDPM_INT_EN / GDPM_INT_MASK | Droop power monitor: 0x00201FF1 / 0x0A / 0. |
| 0xb9a0 | GPMU_BEC_ENABLE | 0x10001FFF. |

### Hang-detection and debug aperture

| Offset | Register | Use |
|---|---|---|
| 0xbc00 | HLSQ_DBG_READ_SEL | Selects which HLSQ/SP/TP state block the aperture shows: `type << 8`. |
| 0xa000 + n | HLSQ_DBG_AHB_READ_APERTURE | Window onto the selected block; read only through the crash dumper (section 15). |

## 6. Access patterns

- All registers are 32-bit and accessed directly over MMIO with naturally aligned 32-bit loads and stores. 64-bit registers are two
  dwords, low first; no atomicity is provided between the halves, so write them with the GPU idle or from the command stream.
- The core must be powered and clocked: every access happens between "power on" and "power off" of section 15. On A530/A540 the
  SP and RB/CCU domains must also be on before touching their registers. Reads of a powered-down block return garbage or hang
  the bus (unverified which).
- Most pipeline state is written from the command stream (PKT4) rather than MMIO, so it is ordered with draws. A kernel driver
  writes MMIO only for global setup, the ring pointers, interrupts, preemption trigger, power and debug.
- Writing protected registers from a command buffer requires `CP_SET_PROTECTED_MODE 0` first, which only the kernel's ring
  should emit (user IBs run with protection on).
- Indexed debug registers (`CP_PFP_STAT_*`, `CP_ME_STAT_*`, `CP_ROQ_DBG_*`, `CP_MEQ_DBG_*`): write the index to ADDR, then read
  DATA. ROQ and MEQ auto-increment (write 0 once, then 512 / 64 consecutive DATA reads); `CP_PFP_STAT_DATA` also advances on each
  read (the opcode-error path reads index 1 by writing 0 and reading twice). Linux reads `CP_ME_STAT` by writing each index
  before each read. Linux reads them on a running GPU; whether the values are coherent then is not documented.
- The HLSQ/SP/TP context state (shader constants, texture state) is not readable over AHB; it is reached through
  `HLSQ_DBG_AHB_READ_APERTURE` and only via the crash dumper, which runs on the GPU.
- Waits use polling with timeouts: the kernel's standard limit is 1000 ms for idle, VBIF halt and ring space, 20 µs for GPMU
  power status (1 µs steps after a 3 µs settle delay), 25 µs for GPMU start (1 µs steps), 10 ms (100 µs steps) for the crash
  dumper.
- Clock gating must be turned off (every clock-gating register of section 15 written with 0) while state is captured, and
  written back with the gating values afterwards.

## 7. Initialization

### Probe

1. Read the chip ID from the device tree (section 1) and look up the chip parameters: GMEM size, firmware names, quirks, zap
   shader name, autosuspend delay (66 ms on A505, 250 ms on the others; shorter delays make the GX GDSC toggle too often).
2. Map the register region, get the interrupt, clocks, regulators and interconnect path.
3. Read the `speed_bin` fuse and restrict the OPP table (section 1). Take the highest remaining OPP as the fast rate.
4. Create the GPU address space (section 9): an IOMMU domain whose usable range starts at max(16 MiB, aperture start).
5. Choose the ring count: 4 rings, except A510, which always gets 1 ring (no preemption). Allocate the rings (32 KiB each) and
   a "memptrs" area per ring (read pointer at +0, fence at +4). With more than one ring, allocate a preemption record per
   ring (section 10); if any allocation fails, fall back to one ring.
6. Load the firmware files (section 8): `a530_pm4.fw` (ME) and `a530_pfp.fw` (PFP), plus the GPMU file on A530/A540. A
   missing file is fatal (the GPU is not brought up). Copy each CP image, without its first dword, into a GPU-read-only,
   write-combined buffer object. Check the PFP image for `CP_WHERE_AM_I` support. If supported, allocate the read-pointer
   shadow (one dword per ring); otherwise free the preemption records and drop to a single ring with no preemption.
7. Enable runtime power management and run the hardware init below.

### Power on

Turn on the GX power domain, enable regulators, set the core clock to the fast rate (through the OPP, which also sets voltage
and bus bandwidth), set `rbbmtimer` to 19.2 MHz, enable all clocks. Then the A5xx-specific part of section 15 ("Resume").

### Hardware init

Every step is required unless marked with a chip condition. "hbb" is the highest bank bit of the SoC's DDR configuration
(14 or 15; section 9). The order is the kernel's.

1. `VBIF_ROUND_ROBIN_QOS_ARB` (0x3049) = 0x3.
2. A509/A512/A540: `VBIF_GATE_OFF_WRREQ_EN` (0x302a) = 0x9.
3. `RBBM_PERFCTR_GPU_BUSY_MASKED` (0x046f) = 0xFFFFFFFF.
4. `RBBM_AHB_CNTL0` (0x0093) = 0x1.
5. A530 (`FAULT_DETECT_MASK` quirk): `RBBM_INTERFACE_HANG_MASK_CNTL11` (0x009c) = 0xF0000000; CNTL12..CNTL18 (0x009d-0x00a3)
   = 0xFFFFFFFF.
6. `RBBM_INTERFACE_HANG_INT_CNTL` (0x002f) = `(1 << 30) | 0xFFFF`.
7. `RBBM_PERFCTR_CNTL` (0x0464) = 1; `CP_PERFCTR_CP_SEL_0` (0x0bb0) = 0 (always count); `RBBM_PERFCTR_RBBM_SEL_0` (0x046b) = 6
   (busy); `SP_PERFCTR_SP_SEL_0` (0x0ed0) = `PERF_SP_ALU_WORKING_CYCLES` (from `a5xx_sp_perfcounter_select`).
8. `UCHE_CACHE_WAYS` (0x0e96) = 2.
9. `UCHE_TRAP_BASE` (0x0e89, 64) = 0x0001ffffffff0000; `UCHE_WRITE_THRU_BASE` (0x0e87, 64) = the same.
10. `UCHE_GMEM_RANGE_MIN` (0x0e8b, 64) = 0x00100000; `UCHE_GMEM_RANGE_MAX` (0x0e8d, 64) = 0x00100000 + GMEM size - 1.
11. CP queue sizes:

    | Chips | CP_MEQ_THRESHOLDS (0x0825) | CP_MERCIU_SIZE (0x0826) | CP_ROQ_THRESHOLDS_2 (0x0820) | CP_ROQ_THRESHOLDS_1 (0x081f) |
    |---|---|---|---|---|
    | A505, A506, A508 | 0x20 | 0x400 | 0x40000030 | 0x20100D0A |
    | A510 | 0x20 | 0x20 | 0x40000030 | 0x20100D0A |
    | A530 | 0x40 | 0x40 | 0x80000060 | 0x40201B16 |
    | A509, A512, A540 | 0x40 | 0x400 | 0x80000060 | 0x40201B16 |

12. `PC_DBG_ECO_CNTL` (0x0d00) = `(a << 11) | (b << 22)` with (a, b) = (0x100, 0x100) on A505/A506/A508, (0x200, 0x200) on
    A509/A510/A512, (0x400, 0x300) on A530/A540. With the `TWO_PASS_USE_WFI` quirk (A505, A506, A530) also set bit 8.
13. A505/A506/A508/A509/A512: set bit 9 of `RB_DBG_ECO_CNTL` (0x0cc4) (read-modify-write): disables the RB sampler datapath DP2
    clock-gating optimisation.
14. `UCHE_MODE_CNTL` (0x0e81) = `1 << 29`.
15. `CP_CHICKEN_DBG` (0x0833) = 0x02000000.
16. `RBBM_AHB_CNTL1` (0x0094) = 0xA6FFFFFF.
17. A510: clear bit 11 of `RB_DBG_ECO_CNTL` (enables the fix for the CCU context-done race; section 16).
18. Enable hardware clock gating (section 15 table).
19. `RBBM_AHB_CNTL2` (0x0095) = 0x3F.
20. `TPL1_MODE_CNTL` (0x0f02) = `(hbb - 13) << 7`; `RB_MODE_CNTL` (0x0cc6) = `(hbb - 13) << 1`; on A509/A512/A540 also
    `UCHE_DBG_ECO_CNTL_2` (0x0e8f) = `hbb - 13`. hbb must be at least 13 (Linux halts the kernel with a BUG otherwise).
    These are plain writes: they replace the whole register.
21. Set bit 10 of `VPC_DBG_ECO_CNTL` (0x0e60).
22. `CP_PROTECT_CNTL` (0x08a0) = 7; `CP_PROTECT[0..17]` as in section 5.
23. `RBBM_SECVID_TSB_CNTL` (0xf803) = 0; `RBBM_SECVID_TSB_TRUSTED_BASE` (0xf800, 64) = 0; `RBBM_SECVID_TSB_TRUSTED_SIZE`
    (0xf802) = 0.
24. Write 1 to every `*_ADDR_MODE_CNTL`: CP 0x0860, VSC 0x0bc1, GRAS 0x0c81, RB 0x0cc5, PC 0x0d01, HLSQ 0x0e05, VFD 0x0e41,
    VPC 0x0e61, UCHE 0x0e80, SP 0x0ec1, TPL1 0x0f01, RBBM_SECVID_TSB 0xf810.
25. With the `LMLOADKILL_DISABLE` quirk (A505, A506, A508, A509, A512, A540): set bit 23 of `VPC_DBG_ECO_CNTL` and clear bit 18 of
    `HLSQ_DBG_ECO_CNTL` (0x0e04).
26. Reset the software ring state: read/write pointers to 0, `memptrs.rptr` = 0.
27. A530/A540: build the GPMU load IB from the GPMU firmware (section 8) if not built yet. (Steps 26 and 27 touch no
    register.)
28. `CP_ME_INSTR_BASE` (0x0838, 64) = ME microcode address; `CP_PFP_INSTR_BASE` (0x0835, 64) = PFP microcode address.
29. `CP_RB_BASE` (0x0800, 64) = ring 0 address. `CP_RB_CNTL` (0x0802) = 0x0800020C (32 KiB, 32-byte blocks, `NO_UPDATE`).
30. If the read-pointer shadow exists: `CP_RB_RPTR_ADDR` (0x0804, 64) = shadow address for ring 0. (`NO_UPDATE` stays set;
    the shadow is written by `CP_WHERE_AM_I` packets, not by the hardware's automatic update.)
31. Preemption records (if more than one ring): for each ring, record `data`, `info`, `wptr`, `rptr` = 0, `rbase` = ring
    address, `rptr_addr` = shadow address of that ring; `CP_CONTEXT_SWITCH_SMMU_INFO` (0x0840, 64) = 0; preemption state NONE.
32. `RBBM_INT_0_MASK` (0x0038) = 0x1190037E (section 14).
33. `CP_PFP_ME_CNTL` (0x0832) = 0: the CP starts fetching.
34. Submit `CP_ME_INIT` on ring 0 and wait for idle (below).
35. A530/A540: power init (section 15: limits management, power collapse, GPMU start). A failure of the GPMU microcode load
    (the ring does not go idle) aborts init.
36. A530: submit `CP_EVENT_WRITE` (1 dword) with event 0x10 (`STAT_EVENT` in the database, which marks the name for A2xx-A4xx
    only) and wait for idle; this starts misbehaving counters.
37. Leave secure mode (section 8, zap shader): with a zap shader, submit `CP_SET_SECURE_MODE` (0x66) with payload 0 and wait
    for idle; when the zap shader is "not present", write `RBBM_SECVID_TRUST_CNTL` (0xf400) = 0 from the CPU; any other zap
    error aborts init.
38. If more than one ring: start preemption on ring 0 (below).

"Wait for idle" means: flush (write `CP_RB_WPTR`), wait until the ring's read pointer equals the write pointer (1 s; the read
pointer is the shadow dword written by `CP_WHERE_AM_I` when the microcode supports it, otherwise `CP_RB_RPTR`), then until
`RBBM_STATUS & ~1` is 0 and `RBBM_INT_0_STATUS` has no `MISC_HANG_DETECT` bit (1 s). Only the current ring can be waited on.
A failure aborts init.

### CP_ME_INIT

Type 7 opcode 0x48, 8 dwords (header 0x70C80008):

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x0000002F | Field-present mask (which bit enables which dword is not documented) |
| 1 | 0x00000003 | Enable multiple hardware contexts |
| 2 | 0x20000000 | Enable error detection |
| 3 | 0 | Header dump disabled |
| 4 | 0 | Header dump disabled |
| 5 | see below | Microcode workaround mask |
| 6 | 0 | Unused |
| 7 | 0 | Unused |

Dword 5: A505/A506/A530 = 0x0000000B (workaround for token-end syncs: the microcode inserts a WFI after every direct-render 3D
draw and after every 2D mode-3 draw); A510 = 0x00000001 (token-end sync workaround only); others 0. The meaning of the
individual bits is not documented.

### Preemption start

With more than one ring, ring 0 is made yieldable at the end of init:

1. `CP_SET_PROTECTED_MODE` 0.
2. PKT4 `CP_CONTEXT_SWITCH_SAVE_ADDR` (0x083e, 2 dwords) = ring 0's preemption record.
3. `CP_SET_PROTECTED_MODE` 1.
4. `CP_PREEMPT_ENABLE_GLOBAL` (0x69) 0; `CP_PREEMPT_ENABLE_LOCAL` (0x6a) 1; `CP_YIELD_ENABLE` (0x1c) 1.
5. `CP_CONTEXT_SWITCH_YIELD` (0x6b): 0, 0, 1, 1 (no address to write; data 1; bit 0 of dword 3 = interrupt on completion).
6. Flush (no `CP_WHERE_AM_I` after a yield) and wait for idle.

## 8. Firmware

### CP microcode

| File | Engine | Used by |
|---|---|---|
| `a530_pm4.fw` | ME | every A5xx |
| `a530_pfp.fw` | PFP | every A5xx |

Files are looked up as `qcom/<name>` first, then `<name>`. Each file starts with a 4-byte header that is not loaded; the rest is
copied verbatim into a buffer object mapped read-only for the GPU, whose address is written to `CP_ME_INSTR_BASE` or
`CP_PFP_INSTR_BASE` before releasing the CP (`CP_PFP_ME_CNTL` = 0). The CP fetches the microcode itself; nothing else validates
it.

**Feature detection.** Let `d[i]` be the *i*-th dword of the PFP file *after* the 4-byte header (so `d[0]` is file dword 1). If
`(d[0] & 0xf) == 0xa` (a patched microcode) and `(d[2] & 0xf) >= 1` (patch level), the microcode implements `CP_WHERE_AM_I`
(0x62), which is required for read-pointer shadowing and therefore for preemption. Older microcode: one ring, no shadow.

### GPMU firmware (A530/A540)

| File | Chip |
|---|---|
| `a530v3_gpmu.fw2` | A530 |
| `a540_gpmu.fw2` | A540 |

Format, as dwords `g[]` from the start of the file:

| Dword | Meaning | Check |
|---|---|---|
| `g[0]` | Number of dwords that follow | `2 <= g[0] < file_size / 4`, file at least 8 bytes |
| `g[1]` | Image ID | Must be 2 (GPMU firmware) |
| `g[2]` | Header length *H* in dwords | |
| `g[3 .. 3+H-1]` | Header (ignored) | |
| `g[3+H] ..` | Microcode, `g[0] - H - 2` dwords | |

The microcode is not written over MMIO. The driver builds an indirect buffer of PKT4 writes: chunks of at most 127 dwords, each
prefixed by a PKT4 header for register `GPMU_INST_RAM_BASE + offset` (0x8800 + offset, offset in dwords) with the chunk length.
The buffer (GPU read-only, write-combined) needs `(n + n / 127 + 1) * 4` bytes for *n* microcode dwords. It is executed during
power init from ring 0 as `CP_SET_PROTECTED_MODE 0`, `CP_INDIRECT_BUFFER_PFE` (0x3f: address low, high, size in dwords),
`CP_SET_PROTECTED_MODE 1`, then flush and wait for idle. If the file fails the checks above, no IB is built and the GPMU load
and start are skipped silently (the GPU runs without GPMU features). If the IB was built but the ring does not go idle, the
hardware init fails. The GPMU is then started (section 15).

### AGC message (limits-management configuration)

Before the GPMU starts, the driver writes a configuration message into the GPMU data RAM. Addresses are register indices:

| Register | Name | Meaning |
|---|---|---|
| 0x9805 | INIT_MSG_MAGIC | Written last with 0xBABEFACE: the message is complete |
| 0x9807 | MSG_STATE | 1 (A530) or 0x80000001 (A540) |
| 0x9808 | MSG_COMMAND | 1 = `POWER_CONFIG_PRODUCTION_ID` |
| 0x980a | MSG_PAYLOAD_SIZE | Payload size in bytes |
| 0x980c + n | MSG_PAYLOAD[n] | Payload dwords |

Payload: `[0]` = maximum power, 5448 (mW, unverified unit); `[1]` = number of voltage levels that follow, 1; `[2]` = voltage
of the fast rate in mV (from the OPP table); `[3]` = fast rate in MHz. A530 sends these 4 dwords (size 16). A540 also sends
`[34]` = LM configuration and `[35]` = level configuration 0xFFFFFCFC (`~0x303`), size 144 bytes. LM configuration bits:
`BCL_DISABLED` = bit 24 (set), GPU version = patch level `<< 17`, `THROTTLE_DISABLE` = `2 << 8` (set); defined but unused:
`ENABLE_GPMU_ADAPTIVE` bit 0, `ISENSE_ENABLE` bit 4, `ENABLE_ERROR` `3 << 4`, `LLM_ENABLED` bit 16. For A540 patch level 1 the
value is 0x01020200.

The protocol after initialisation (power-level changes, AGC state machine) is not used by Linux; frequency changes do not
inform the GPMU (`GPMU_GPMU_VOLTAGE` always selects level 0).

### Zap shader (secure world)

The GPU comes out of reset in "secure" mode, in which some registers and the trusted buffer range are guarded. On production
devices the switch out of secure mode is done by a signed "zap shader" loaded through the secure monitor (TrustZone PAS):

| Chips | Image |
|---|---|
| A506 | `a506_zap.mdt` |
| A508 | `a508_zap.mdt` |
| A509, A512 | `a512_zap.mdt` |
| A530 | `a530_zap.mdt` |
| A540 | `a540_zap.mdt` |
| A505, A510 | none in the table (a device tree may still name one with `firmware-name`) |

Loading (until it succeeds once):

1. The GPU node must have an enabled `zap-shader` child; otherwise there is no zap shader: result "not present", remembered
   for all later inits.
2. The secure monitor must offer the PAS interface (`qcom_scm` peripheral authentication); if not, defer the probe.
3. Take the child's `memory-region` (reserved physical memory); if it cannot be resolved, fail (and remember "not available").
   The image name is the child's `firmware-name` if present (a device-specific signed image, loaded from exactly that path),
   otherwise the table name, looked up under `qcom/` first and then without the prefix. If there is neither (A505, A510
   without `firmware-name`), fail with "no such file": a `zap-shader` node on those chips without `firmware-name` makes the
   hardware init fail.
4. Parse the MDT (ELF headers plus hash segment; the segments are `.b00`, `.b01`, ... files next to it, looked up in the same
   directory as the `.mdt`). The total load size must fit the reserved region, else fail.
5. Map the region write-combined, copy the segments to their physical addresses within it, unmap.
6. Call PAS `auth_and_reset` with peripheral ID 13 (`GPU_PAS_ID`). "Not supported" means this platform does not use zap
   shaders: remember that, so later inits treat the zap shader as "not present" and use `RBBM_SECVID_TRUST_CNTL`. Linux
   still fails the hardware init in which this was first discovered; the next init succeeds.

On later inits (after resume or recovery) the image is still in place: call PAS `set_remote_state(state = 0 "resume", id =
13)` instead, except on A506, whose CPZ retention keeps the zap state across power collapse (nothing to do). A failing resume
call fails the hardware init.

After a successful load or resume, the ring submits `CP_SET_SECURE_MODE` 0. With no zap shader, the CPU writes
`RBBM_SECVID_TRUST_CNTL` = 0; on a device that requires the zap shader, that write is blocked and the GPU faults on the first
secure-guarded access.

## 9. Memory management

### GPU address space

- The GPU accesses memory through its own SMMU-v2 instance (`qcom,adreno-smmu`) with ARM LPAE stage-1 page tables (4 KiB pages;
  page-table format and TLB maintenance belong to the SMMU, not the GPU, and are not described here).
- The kernel uses one address space shared by all processes on A5xx (no per-process page tables, no `CP_SMMU_TABLE_UPDATE` in
  the ring, `CP_CONTEXT_SWITCH_SMMU_INFO` = 0). The usable range starts at max(16 MiB, IOMMU aperture start) and ends at the
  aperture end; the low 16 MiB is left free for the GMEM window and the trap region.
- All blocks run in 64-bit address mode (`*_ADDR_MODE_CNTL` = 1). Addresses in packets are always two dwords, low first.
- GMEM appears in the GPU virtual address space at 0x00100000 (`UCHE_GMEM_RANGE_MIN/MAX`); shaders can read tiles there as
  textures (the frame-buffer-fetch path does this, section 11). Render-backend registers take GMEM offsets relative to GMEM
  start, not this virtual address.
- `UCHE_TRAP_BASE`: any access through UCHE at or above 0x0001ffffffff0000 raises `UCHE_OOB_ACCESS` with the address in
  `UCHE_TRAP_LOG`.
- Kernel-internal buffers: microcode (read-only), ring buffers and memptrs, preemption records (privileged) and preemption
  counter areas (unprivileged), the rptr shadow, GPMU IB, crash-dump buffer (1 MiB).
- On an SMMU fault the GPU stalls; `RBBM_STATUS3` bit 24 shows it. The fault handler reads `CP_SCRATCH_REG[4..7]` for context.

### Highest bank bit

The DDR "highest bank bit" (hbb) of the SoC must be programmed into the RB, TPL1 and (on A509/A512/A540) UCHE so that tiled
surfaces map to banks correctly. The kernel first asks the SoC's shared memory (SMEM) DDR information table for the HBB; if
that has a value in the valid range it is used. Otherwise it takes it from a per-SoC table keyed by the machine compatible:
14 for MSM8937, MSM8953, SDM450, SDM630/632/636/660 and SDA660; 15 for MSM8996, APQ8096 and MSM8998. MSM8956 and MSM8976 (A510)
are in that table as "no UBWC, no HBB", which leaves hbb at 0 unless SMEM supplies it; the A5xx init then stops the kernel
(BUG) because hbb is below 13 (whether A510 systems supply it through SMEM is unverified; Mesa assumes 14). User space reads
it as `MSM_PARAM_HIGHEST_BANK_BIT`.

### Surface layout (as Mesa lays out textures and render targets)

Two tile modes are used: `TILE5_LINEAR` (0) and `TILE5_3` (3, tiled, 4x4 micro-tiles, unverified exact arrangement); `TILE5_2`
(2) is the layout of surfaces inside GMEM. UBWC compression exists in the register set (flag buffers) but Mesa does not enable
it on A5xx; flag-buffer registers are written as 0.

For a surface of `cpp` bytes per pixel (multiplied by the sample count for MSAA):

- Height alignment: 32 rows for `cpp` = 1, otherwise 16 rows.
- Pitch alignment: tiled with `cpp` < 4: 128 pixels, otherwise 64 pixels (`pitchalign` = `log2(cpp) + 7` or `+ 6`, in
  log2 bytes). The value written to descriptors is `pitchalign - 6`.
- Level 0 pitch = `align(width * cpp, 1 << pitchalign)` bytes; level *n* pitch = `align(max(pitch0 >> n, 1), 1 << pitchalign)`.
  Offsets of levels are cumulative in level order (level *n* starts where level *n-1* ended).
- Mip levels narrower than 16 pixels are linear even in a tiled surface.
- Tiled levels have their height aligned to the height alignment; for linear surfaces only the last level is aligned (to 32).
- Array and cube surfaces store all levels of layer 0, then all levels of layer 1 (layer-first), each layer size aligned to
  4096 bytes. 3D textures store level by level; each level's slice size is `align(rows * pitch, 4096)` for levels 0 and 1, and
  for later levels the previous level's slice size unless that was larger than 0xf000 bytes (then recomputed).
- Depth: Z16 (2 bytes), Z24S8 (4 bytes, `DEPTH5_24_8`), Z32F (4 bytes) with an optional separate 8-bit stencil surface.

### LRZ buffer

Low-resolution Z keeps one 16-bit depth value per 8x8 pixel block. For a W x H depth surface with S samples:
`pitch = align(ceil(W / 8), 64)` entries, `height = ceil(H / 8)`; for 4 samples double the pitch, for 2 or 4 samples double the
height. Buffer size = `pitch * height * 2 + 0x1000`; the first 0x1000 bytes are the fast-clear area
(`GRAS_LRZ_FAST_CLEAR_BUFFER_BASE`), the LRZ data starts at +0x1000 (`GRAS_LRZ_BUFFER_BASE`, pitch in `GRAS_LRZ_BUFFER_PITCH`).
Mesa allocates LRZ only for depth formats other than Z32F.

## 10. Command submission

### Packets

A5xx uses only two packet types (details in [AdrenoCommandStream.md](AdrenoCommandStream.md)):

- **Type 4** (register write): `0x40000000 | count | parity(count) << 7 | (reg & 0x3ffff) << 8 | parity(reg) << 27`, followed by
  `count` (1 to 127) dwords written to consecutive registers starting at `reg`.
- **Type 7** (opcode): `0x70000000 | count | parity(count) << 15 | (opcode & 0x7f) << 16 | parity(opcode) << 23`, followed by
  `count` payload dwords.
- `parity(v)` is odd parity over the nibbles: `(0x9669 >> (xor of the eight 4-bit nibbles of v)) & 1`.

The opcodes, events and payload layouts are in [AdrenoA5xx.Packets.md](AdrenoA5xx.Packets.md). Several opcode numbers mean
different things on A5xx than on other generations (for example 0x1c is `CP_YIELD_ENABLE`, 0x3f is `CP_INDIRECT_BUFFER_PFE`,
0x6c `CP_SET_RENDER_MODE`); use only the A5xx table.

### Rings

- Up to 4 rings, each 32 KiB (8192 dwords), in priority order (ring 0 highest). One ring on A510, and on any chip whose
  microcode lacks `CP_WHERE_AM_I`. Only one ring is active in the CP at a time; switching is preemption.
- Pointers are in dwords. The write pointer wraps modulo 8192. Free space = `(rptr + 8192 - 1 - wptr) % 8192`; wait (up to 1 s)
  for space before writing a packet.
- The read pointer of the active ring is `CP_RB_RPTR`; for any ring it is the shadow dword written by `CP_WHERE_AM_I`
  (payload: shadow address low, high), emitted on every synchronous flush and every 32 IBs inside a submission.
- Kicking the ring: store `CP_RB_WPTR` only if the ring is the current one and no preemption is in flight; otherwise the new
  write pointer is picked up when the ring is switched to.

### Submission sequence

Each user submission becomes, on its ring:

| Packet | Payload | Purpose |
|---|---|---|
| `CP_PREEMPT_ENABLE_GLOBAL` (0x69) | 2 | Allow preemption |
| `CP_SET_PROTECTED_MODE` (0x5f) | 0 | Unprotect to write CP context-switch registers |
| PKT4 `CP_CONTEXT_SWITCH_SAVE_ADDR` (0x083e) | record address low, high | Where to save this ring's state if preempted |
| `CP_SET_PROTECTED_MODE` | 1 | |
| `CP_PREEMPT_ENABLE_LOCAL` (0x6a) | 0 | No preemption inside IBs at draw granularity (needs user-space cooperation) |
| `CP_YIELD_ENABLE` (0x1c) | 2 | Allow `CP_CONTEXT_SWITCH_YIELD` inside IB2 |
| `CP_INDIRECT_BUFFER_PFE` (0x3f) per command buffer | address low, high, size in dwords | Run the user IB; after each command-buffer entry, if the count of emitted IBs is a multiple of 32 (including 0, i.e. after a skipped leading entry), also emit `CP_WHERE_AM_I` |
| `CP_SET_RENDER_MODE` (0x6c) | 0, 0, 0, 0, 0 | Mark rendering done so a later preemption does not replay from a checkpoint |
| `CP_YIELD_ENABLE` | 1 | |
| PKT4 `CP_SCRATCH_REG[2]` (0x0b7a) | seqno | Last submitted fence, for debugging |
| `CP_EVENT_WRITE` (0x46) | `CACHE_FLUSH_TS` (4) `| 1 << 31` (IRQ), fence address low, high, seqno | Flush caches, write the fence, raise `CP_CACHE_FLUSH_TS` |
| `CP_CONTEXT_SWITCH_YIELD` (0x6b) | 0, 0, 1, 1 | Yield point; dword 3 bit 0 = interrupt (`CP_SW`) when a preemption completes here |

Command buffers of type "IB target" (called from another IB) are not emitted; "context restore" buffers are emitted only when
the submitting context differs from the ring's last one. A debug mode copies command buffers directly into the ring instead of
calling them, then waits for idle and writes the fence from the CPU.

User IBs may call one more level (`CP_INDIRECT_BUFFER` (0x3f in IB1 means IB2 call) from inside an IB1); the CP keeps separate
`IB1`/`IB2` base and size registers.

### Fences and retire

The fence is the 32-bit seqno written by `CACHE_FLUSH_TS` to the ring's memptrs `fence` dword (+4) after all previous work and
cache flushes are done. The `CP_CACHE_FLUSH_TS` interrupt (bit 20) first tries a preemption, then retires: every submission
with seqno <= memptrs fence is complete. Seqnos increase by one per submission per ring; comparisons are wrap-safe (signed
difference). In the debug "copy into the ring" mode there is no `CACHE_FLUSH_TS`: the driver waits for idle and stores the
seqno into memptrs `fence` from the CPU. At each hardware init a memptrs fence that is ahead of the last submitted seqno (a
corrupted value) is reset to the last submitted seqno.

### Preemption

Each ring has a preemption record of 64 KiB (privileged, GPU-only except its header) plus 64 bytes in the same allocation, and a
separate 64-byte unprivileged counter area. The CPU-visible header:

| Offset | Size | Field | Value |
|---|---|---|---|
| 0x00 | 4 | magic | 0x27C4BAFC |
| 0x04 | 4 | info | 0 (CP-owned) |
| 0x08 | 4 | data | 0 (CP-owned) |
| 0x0c | 4 | cntl | `CP_RB_CNTL` for this ring: 0x0800020C |
| 0x10 | 4 | rptr | 0 at init, saved/restored by the CP |
| 0x14 | 4 | wptr | written by the CPU before switching to this ring |
| 0x18 | 8 | rptr_addr | this ring's shadow address |
| 0x20 | 8 | rbase | this ring's address |
| 0x28 | 8 | counter | address of the 64-byte counter area (performance counters saved at switch) |

The rest of the 64 KiB is CP-internal state.

State machine (CPU side): NONE → START → TRIGGERED → PENDING → NONE, with ABORT (nothing to switch to) and FAULTED (error).

Trigger (after each submission and each fence interrupt):

1. If only one ring, stop. Atomically move NONE → START; if not NONE, a switch is already running.
2. Pick the highest-priority ring that is not empty (its write pointer differs from its read pointer; for the current ring,
   also its fence lags its last submitted seqno).
3. If none, or it is the current ring: state ABORT, write the current ring's `CP_RB_WPTR`, state NONE, stop.
4. Store the chosen ring's write pointer into its record's `wptr`.
5. `CP_CONTEXT_SWITCH_RESTORE_ADDR` (0x083c, 64) = the chosen ring's record.
6. Start a 10 s watchdog. State TRIGGERED. Write barrier. `CP_CONTEXT_SWITCH_CNTL` (0x083b) = 1.

The CP saves the current ring at its next yield point (`CP_CONTEXT_SWITCH_YIELD` or an enabled preemption point), loads the new
ring from its record and raises `CP_SW` (bit 8). Completion:

1. Move TRIGGERED → PENDING (ignore the interrupt otherwise). Cancel the watchdog.
2. Read `CP_CONTEXT_SWITCH_CNTL`; it must be 0. If not, state FAULTED and recover the GPU.
3. The chosen ring becomes current; write its `CP_RB_WPTR`; state NONE; try to trigger again.

If the watchdog fires while the state is still TRIGGERED, state FAULTED and recover. Local (draw-level) preemption is never
enabled. The submission path counts a switch as "in flight" in every state except NONE and ABORT, and then leaves
`CP_RB_WPTR` alone (the ABORT state exists so that a submission racing with step 3 still writes its pointer). Triggers are
serialised by a lock up to step 3. At each hardware init the CPU resets every record's `data`, `info`, `wptr` and `rptr` to 0
and rewrites `rbase` and `rptr_addr`; `magic`, `cntl` and `counter` are written once when the record is allocated. The record
allocation is mapped privileged in the GPU address space, the counter area unprivileged.

## 11. Rendering and compute state

This section describes the state a user-mode driver emits, as Mesa does it. All of it is written with PKT4 and the packets of
section 10 from user IBs. Shader instructions are ir3 ([Ir3ShaderIsa.md](Ir3ShaderIsa.md)).

### Render modes and tiling

`CP_SET_RENDER_MODE` (5 dwords): mode (`render_mode_cmd`: `BYPASS` 1, `BINNING` 2, `GMEM` 3, `BLIT2D` 5, `BLIT2DSCALE` 7,
`END2D` 8), address 0, 0, dword 3 = `GMEM_ENABLE` (bit 4) in GMEM mode or `VSC_ENABLE` (bit 3) in binning mode, 0.

Rendering is either *sysmem* (bypass: draw straight to memory) or *GMEM*: the frame is split into bins that fit in GMEM; each
bin is rendered entirely in GMEM, then resolved to memory.

Bin constraints: width multiple of 64, height multiple of 32, at most 1024 x 1024; GMEM holds every colour buffer
(`bin_w * bin_h * cpp`) and depth/stencil, each base aligned to 16 KiB within GMEM. Up to 16 VSC pipes, each covering a
rectangle of bins (`VSC_PIPE_CONFIG[n]`: X, Y in bins, W, H up to 15).

**GMEM pass (per frame):**

1. Emit the restore state (below), `GRAS_LRZ` flush, `GRAS_CL_CNTL` = 0x80, `CP_SKIP_IB2_ENABLE_GLOBAL` 0,
   `PC_POWER_CNTL` = `VFD_POWER_CNTL` = SP cores - 1, WFI.
2. `RB_CCU_CNTL` = GMEM layout: `DEPTH_CACHE_SIZE` and `COLOR_CACHE_SIZE` = `CCU_CACHE_SIZE_FULL` on A505/A506/A510, else
   `QUARTER`; `DEPTH_OFFSET` = 1024 - 16 * cores; `COLOR_OFFSET` = 1024 - 8 * cores.
3. Depth/stencil and MRT state pointing at GMEM offsets with `TILE5_2` (below).
4. `VPC_SO_OVERRIDE` = 0 (stream-out enabled for the first pass).
5. If hardware binning is used: binning pass (below), then `VPC_SO_OVERRIDE` = `SO_DISABLE`, LRZ flush, draws use
   `USE_VISIBILITY`; otherwise draws use `IGNORE_VISIBILITY`.
6. `CP_SET_RENDER_MODE` GMEM.
7. For each bin: `GRAS_SC_WINDOW_SCISSOR_TL/BR` and `RB_RESOLVE_CNTL_1/2` = bin rectangle; with binning:
   `CP_WAIT_FOR_ME`, `CP_SET_VISIBILITY_OVERRIDE` 0, `CP_SET_BIN_DATA5` (5 dwords: `VSC_SIZE` = pipe W * H, `VSC_N` = bin index
   in the pipe; pipe data address; address of this pipe's size word = size buffer + 4 * pipe); without binning
   `CP_SET_VISIBILITY_OVERRIDE` 1. `RB_WINDOW_OFFSET` = bin origin.
8. Restore (mem2gmem) the buffers whose old contents are needed, render (`RB_CNTL` = bin size), resolve (gmem2mem).
9. End: `CP_SKIP_IB2_ENABLE_GLOBAL` 0, LRZ flush, UCHE flush, `CP_SET_RENDER_MODE` BYPASS.

Mesa uses hardware binning only when the render area starts at (0, 0), every pipe is at most 15 x 15 bins and at most 32 bins,
there are more than 2 bins and at least one draw.

**Binning pass:** `CP_SET_RENDER_MODE` BINNING; `RB_CNTL` = bin size; window scissor and resolve rectangle = whole area;
`VSC_BIN_SIZE` = bin size (`>> 5`) and `VSC_SIZE_ADDRESS` = a 64-byte size buffer (4 bytes per pipe); 0x0bc5, 0x0bc6 = 0;
`VSC_PIPE_CONFIG[0..15]`; `VSC_PIPE_DATA_ADDRESS[0..15]` = one buffer per pipe (Mesa: 128 KiB); `VSC_PIPE_DATA_LENGTH[n]` =
buffer size - 32; MSAA state; `VPC_MODE_CNTL` = `BINNING_PASS`; event `VSC_BINNING_START` (0x2c); `RB_WINDOW_OFFSET` = 0; the
binning IB (same draws with a position-only vertex shader and no fragment shader); event `VSC_BINNING_END` (0x2d);
`CACHE_FLUSH_TS` with a timestamp; WFI; `VPC_MODE_CNTL` = 0. In the binning pass `RB_RENDER_CNTL` and `GRAS_SC_CNTL` carry
`BINNING_PASS` and the colour pipe is disabled.

**Restore (mem2gmem), per buffer:** `RB_MRT[0]` describes the source in memory (for depth/stencil the colour format that matches
the depth layout); `RB_BLIT_FLAG_DST*` = 0; `RB_RESOLVE_CNTL_3` = 0; `RB_BLIT_DST` = GMEM offset; `RB_BLIT_DST_PITCH` =
`bin_w * cpp`; `RB_BLIT_DST_ARRAY_PITCH` = pitch * `bin_h`; `RB_BLIT_CNTL.BUF` = `BLIT_MRT0 + n`, `BLIT_ZS` or `BLIT_S`; event
`CCU_RESOLVE` (0x1e) with a timestamp write. `RB_CNTL` has `BYPASS` set while restoring.

**Resolve (gmem2mem), per buffer:** `RB_BLIT_FLAG_DST*` = 0; `RB_RESOLVE_CNTL_3` = 0x4 | `TILED` (bit 0) if the destination is
tiled; `RB_BLIT_DST` = memory address; pitch and array pitch of the destination; `RB_BLIT_CNTL.BUF`; `RB_CLEAR_CNTL` = 0
(or `MSAA_RESOLVE`); event `CCU_RESOLVE` with timestamp.

**Sysmem pass:** restore state, LRZ flush, `CP_SKIP_IB2_ENABLE_GLOBAL` 0, event `PC_CCU_INVALIDATE_COLOR` (0x19),
`PC/VFD_POWER_CNTL`, WFI, `RB_CCU_CNTL` = `COLOR_OFFSET(32 * cores)` (bypass layout), `RB_CNTL` = `BYPASS`, scissor and resolve
rectangle = whole surface, `RB_WINDOW_OFFSET` = 0, `VPC_SO_OVERRIDE` 0, `CP_SET_VISIBILITY_OVERRIDE` 1, depth/MRT state in
memory. End: `CP_SKIP_IB2_ENABLE_GLOBAL` 0, LRZ flush, events `PC_CCU_FLUSH_COLOR_TS` (0x1d) and `PC_CCU_FLUSH_DEPTH_TS` (0x1c)
with timestamps.

**Render control:** `RB_RENDER_CNTL` (0xe141) = `0x8` for normal draws (0 for blits), plus `BINNING_PASS | DISABLE_COLOR_PIPE`
when binning. `GRAS_SC_CNTL` (0xe0a0) = `0x8`, plus `BINNING_PASS` when binning and `FLUSH_PER_OVERLAP` when the fragment
shader reads the frame buffer.

**UCHE flush:** PKT4 `UCHE_CACHE_INVALIDATE_MIN` (0x0e91) with 5 dwords 0, 0, 0, 0, 0x12, then WFI (`CP_WAIT_FOR_IDLE`, 0x26).
**LRZ flush:** `GRAS_LRZ_CNTL` = `ENABLE`; event `LRZ_FLUSH_INVALIDATE` (0x26); `GRAS_LRZ_CNTL` = 0.

### Restore state (emitted at the start of every batch)

It begins with `CP_SET_RENDER_MODE` BYPASS and a UCHE flush (below), then writes, in this order:

| Register | Value |
|---|---|
| HLSQ_UPDATE_CNTL | 0xfffff |
| PC_RESTART_INDEX | 0xffffffff |
| PC_RASTER_CNTL | 0x12 |
| GRAS_SU_POINT_MINMAX / GRAS_SU_POINT_SIZE | min 1.0, max 4092.0 / 0.5 (unsigned 12.4 fixed point) |
| GRAS_SU_CONSERVATIVE_RAS_CNTL, GRAS_SC_SCREEN_SCISSOR_CNTL, SP_VS/FS_CONFIG_MAX_CONST, 0xe292-0xe293 | 0 |
| RB_MODE_CNTL | 0x40 `| (hbb - 13) << 1` |
| RB_DBG_ECO_CNTL | 0x00100000, plus bit 9 on A505/A506/A508/A509/A512 |
| VFD_MODE_CNTL | 0 |
| PC_MODE_CNTL | 0x1f |
| SP_MODE_CNTL | `SSBO_CONSTS_ENABLE | CONSTANT_DEMOTION_ENABLE | 0x8` |
| SP_DBG_ECO_CNTL | 0x40000800 on A510/A530, else 0x800 |
| HLSQ_DBG_ECO_CNTL | 0 on A540 |
| TPL1_MODE_CNTL | 0x444 `| (hbb - 13) << 7` |
| HLSQ_TIMEOUT_THRESHOLD_0 / _1 | 0x80 / 0 |
| VPC_DBG_ECO_CNTL | `ALLFLATOPTDIS` (bit 10), plus bit 23 on chips with the LMLOADKILL quirk |
| HLSQ_MODE_CNTL | `SSBO_CONSTS_ENABLE` |
| VPC_MODE_CNTL | 0 |
| `CP_SET_DRAW_STATE` | one group: `DISABLE_ALL_GROUPS`, address 0 |
| GRAS_SC_BIN_CNTL | 0 |
| VPC_FS_PRIMITIVEID_CNTL | 0xff |
| VPC_SO_OVERRIDE | `SO_DISABLE` |
| VPC_SO buffer bases and offsets, VPC_SO_FLUSH_BASE, PC_GS/HS_PARAM, TPL1_TP_FS_ROTATION_CNTL, GRAS_CL_ARRAY_SIZE, GRAS_SU_LAYERED, VPC_SO_BUF_CNTL, PC_GS_LAYERED, SP_HS/GS_CTRL_REG0, TPL1_VS/FS_TEX_COUNT, unknown 0xe5ab, 0xe5c2, 0xe5db, 0xe7c0, 0xe7c5, 0xe7ca, 0xe7cf, 0xe7d4, 0xe7d9, RB_CLEAR_CNTL | 0 |

### Shaders

- Stages: VS, HS, DS, GS, FS and CS each have `HLSQ_xS_CONFIG`, `HLSQ_xS_CNTL`, `HLSQ_xS_CONSTLEN`/`INSTRLEN`, `SP_xS_CONFIG`,
  `SP_xS_CTRL_REG0`, `SP_xS_OBJ_START` (64) and private-memory registers. Mesa uses VS and FS (and CS); the others are written
  disabled.
- Constant space is shared: `CONSTOBJECTOFFSET` and `CONSTLEN` are in units of 4 vec4; Mesa places the VS at 0 and the FS after
  it.
- Instruction memory: 64 units of 16 instructions are shared by VS and FS. Shaders that fit are preloaded with
  `CP_LOAD_STATE4` (`ST4_SHADER`, `NUM_UNIT` = length in 16-instruction units, source either inline or indirect at the shader's
  address) and `xS_CTRL_REG0.BUFFER` set; a shader with `INSTRLEN` 0 runs from memory at `SP_xS_OBJ_START`. When VS + FS exceed
  64 units, the FS is kept in the internal memory if it fits, otherwise the VS, otherwise neither. The FS is placed at
  `SHADEROBJOFFSET = 64 - FS length`. Compute shaders longer than 32 units are not preloaded.
- `SP_xS_CTRL_REG0`: `HALFREGFOOTPRINT` = highest half register + 1, `FULLREGFOOTPRINT` = highest full register + 1,
  `BRANCHSTACK`, `THREADSIZE` (`TWO_QUADS` or `FOUR_QUADS` = double wave size), `BUFFER`, bit 1 set (0x2, purpose unknown); the FS
  also sets 0x40000 and `VARYING`, `PIXLODENABLE` when needed.
- Private memory (spills, stack): `SP_xS_PVT_MEM_PARAM` (`MEMSIZEPERITEM` per fiber, `HWSTACKOFFSET` = per-SP size),
  `SP_xS_PVT_MEM_ADDR` (64), `SP_xS_PVT_MEM_SIZE` (`TOTALPVTMEMSIZE` per SP). Mesa sizes it for 1024 fibers per SP.
- Linkage: VS outputs are mapped to varying locations with `SP_VS_OUT_REG[n]` (two outputs per register: register id and
  component mask) and `SP_VS_VPC_DST_REG[n]` (four locations per register); position and point size are appended after the
  FS inputs; `VPC_VAR_DISABLE[0..3]` = inverse of the used-varying mask; `VPC_CNTL_0` = stride in VPC, `VARYING`, 0x10000;
  `VPC_PACK` = number of non-position varyings and point-size location; `SP_PRIMITIVE_CNTL.VSOUT` = output count;
  `VPC_VARYING_INTERP_MODE[0..7]` and `VPC_VARYING_PS_REPL_MODE[0..7]` hold 2 bits per varying location (flat, zero, one; point
  sprite S, T, 1-T).
- FS system values: `HLSQ_CONTROL_0..4_REG` and `RB_RENDER_CONTROL0/1`, `GRAS_CNTL` enable the barycentric inputs and give the
  register ids of face, sample id, sample mask, frag coord. `HLSQ_CONTROL_0_REG` also has 0x880 set and `HLSQ_CONTROL_1_REG`
  `PRIMALLOCTHRESHOLD` = 63. `HLSQ_UPDATE_CNTL` = 0x020fffff after program changes, `VPC_GS_SIV_CNTL` = 0xffff,
  `SP_SP_CNTL` = 0x10.
- FS outputs: `SP_FS_OUTPUT_REG[0..7]` (register id, half precision) and `SP_FS_MRT_REG[n]` (colour format, sint/uint/srgb).
- Vertex fetch: `VFD_FETCH[n]` (base 64-bit, size, stride), `VFD_DECODE[n]` (`IDX` = fetch slot, `FORMAT`, `INSTANCED`, `SWAP`,
  bit 30, `FLOAT` for non-pure-integer formats; then the instance step rate), `VFD_DEST_CNTL[n]` (writemask, register id),
  `VFD_CONTROL_0` (counts), `VFD_CONTROL_1` (vertex id and instance id registers, 0xfc0000), `VFD_CONTROL_2/3` = 0xfcfc,
  `VFD_CONTROL_4` = 0xfc, `VFD_CONTROL_5` = 0.
- Clip/cull: `GRAS_VS_CL_CNTL`, `VPC_CLIP_CNTL`, `PC_CLIP_CNTL` with the clip and cull distance masks.
- Stream-out: `CP_CONTEXT_REG_BUNCH` with `VPC_SO_BUF_CNTL`, the four `VPC_SO_BUFFER_STRIDE` values, `VPC_SO_MAPPING_WPTR`
  (reset) and the `VPC_SO_PROG` entries (two components per entry: enable, buffer, byte offset).

### Constants, textures, samplers, images

`CP_LOAD_STATE4` (opcode 0x30): dword 0 = `DST_OFF` | `STATE_SRC` (direct = payload follows, indirect = address in dwords
1-2) | `STATE_BLOCK` (`a4xx_state_block`: VS/FS/CS shader, texture, constants, SSBO blocks) | `NUM_UNIT`; dword 1 =
`STATE_TYPE` (`ST4_SHADER` 0, `ST4_CONSTANTS` 1, `ST4_UBO` 2) | address low >> 2; dword 2 = address high.

- **Samplers** (block `SBx_TEX`, type `ST4_SHADER`, 4 dwords each, `A5XX_TEX_SAMP`): filters, aniso, wrap modes, LOD bias, min/max
  LOD, compare function, `CUBEMAPSEAMLESSFILTOFF`, `UNNORM_COORDS`, border-colour index `BCOLOR_OFFSET` in dword 2. Without mip
  filtering, Mesa clamps the LOD range to [min(min_lod, 0.125), min(max_lod, 0.125)] so the hardware can still choose between
  minification and magnification.
- **Texture descriptors** (block `SBx_TEX`, type `ST4_CONSTANTS`, 12 dwords each, `A5XX_TEX_CONST`): dword 0 format, swizzle,
  tile mode, sample count, mip levels, sRGB, swap; dword 1 width, height; dword 2 type, pitch, `PITCHALIGN`, `BUFFER`; dword 3
  array pitch (and for 3D the smallest layer size); dwords 4-5 base address (low, high bits OR'ed with `DEPTH`); 6-11 zero.
  Texel buffers: element count split as low 15 bits in `WIDTH`, the rest in `HEIGHT`. Cube maps use depth = layers / 6.
- **Indirect texture tables**: alternatively `TPL1_xS_TEX_CONST` (64) and `TPL1_xS_TEX_SAMP` (64) point at arrays in memory: 12-dword
  descriptors at a 16-dword stride and 4-dword samplers, both 64-byte aligned. Bindless/frame-buffer-fetch shaders
  (`sam.s2en`) read these tables.
- **Border colours**: `TPL1_GFX_BORDER_COLOR_BASE` (0xe706, 64) points at an array of 128-byte entries for the graphics stages
  (VS samplers first, then FS), `TPL1_CS_BORDER_COLOR_BASE` (0xe762, 64) at the compute samplers' array. Each entry holds the
  colour in every format the hardware might need (for pure-integer formats the fp32 slots hold the raw integers and the fp16
  slots the integer clamped to the format's channel range):

  | Offset | Content |
  |---|---|
  | 0x00 | fp32 x 4 |
  | 0x10 | uint16 x 4 |
  | 0x18 | sint16 x 4 |
  | 0x20 | fp16 x 4 |
  | 0x28 | RGB565 (16-bit) |
  | 0x2a | RGB5A1 |
  | 0x2c | RGBA4 |
  | 0x2e | pad |
  | 0x30 | uint8 x 4 |
  | 0x34 | sint8 x 4 |
  | 0x38 | RGB10A2 |
  | 0x3c | Z24 |
  | 0x40 | fp16 x 4 clamped to [0, 1], used for sRGB formats (appears to duplicate 0x20; unverified) |
  | 0x48 | pad to 0x80 |

- **SSBOs and images** (blocks `SB4_SSBO` for FS, `SB4_CS_SSBO` for CS): three loads per slot: type `ST4_SHADER` with
  `A5XX_SSBO_0` (4 dwords: base 0, pitch, array pitch, cpp; visible to the shader as constants at c448 + slot when
  `SSBO_CONSTS_ENABLE`), type `ST4_CONSTANTS` with `A5XX_SSBO_1` (2 dwords: format, swap, 16-bit width; height, depth; buffers
  split the element count at bit 16), type `ST4_UBO` with `A5XX_SSBO_2` (base address, 2 dwords). Images that are also sampled
  get a texture descriptor too.
- **UBOs** read by `ldc` instructions: the graphics stages share block `SB4_UBO` (compute uses `SB4_CS_UBO`). One
  `CP_LOAD_STATE4` of type `ST4_UBO` writes the base addresses (2 dwords per UBO, `NUM_UNIT` = UBO count) at `DST_OFF` 0 for the
  VS and 80 for the FS (0 for CS). A second load of type `ST4_CONSTANTS` writes the sizes: 16-bit counts of vec4s (bytes / 16,
  at most 0xffff), two per dword, units of 4 UBOs, at `DST_OFF` 0 for the VS and 16 for the FS (0 for CS). Loads at or beyond
  the size return 0, so unbound UBOs get size 0. These offsets are those of the vendor driver, copied by Mesa.

### Draws

- `CP_DRAW_INDX_OFFSET` (0x38): dword 0 `PRIM_TYPE[5:0]` (`pc_di_primtype`), `SOURCE_SELECT[7:6]` (`DI_SRC_SEL_DMA` for indexed,
  `AUTO_INDEX` otherwise), `VIS_CULL[9:8]` (`USE_VISIBILITY` in GMEM with binning, `IGNORE_VISIBILITY` otherwise),
  `INDEX_SIZE[11:10]` (`a4xx_index_size`); dword 1 instances; dword 2 index count. Indexed draws add: dword 3 = 0, dwords 4-5
  index buffer address (already offset to the first index), dword 6 = maximum index count of the buffer. 3 or 7 dwords.
- `CP_DRAW_INDIRECT` (0x28, 3 dwords: draw word, args address) and `CP_DRAW_INDX_INDIRECT` (0x29, 6 dwords: draw word, index
  buffer address, `MAX_INDICES`, args address). The argument layouts are the GL ones (count, instances, first, base instance /
  count, instances, first index, base vertex, base instance).
- `CP_DRAW_AUTO` (0x24, 6 dwords): draw word with source `AUTO_XFB`, instances, address of the stream-out byte counter, byte
  offset, stride. Wait with `CP_WAIT_MEM_WRITES` and `CP_WAIT_FOR_ME` first.
- Compute: `HLSQ_CS_NDRANGE_0..6` (kernel dimension, local size - 1, global sizes and offsets), `HLSQ_CS_KERNEL_GROUP_X/Y/Z`
  = 1, then `CP_EXEC_CS` (0x33: 0, groups X, Y, Z) or `CP_EXEC_CS_INDIRECT` (0x41: 0, args address, local size - 1 in X/Y/Z).
  `HLSQ_CS_CNTL_0` gives the registers for the work-group id and local invocation id; `HLSQ_CS_CNTL_1.WORKITEMRASTORDER` linear.
  `HLSQ_UPDATE_CNTL` = 0x1f00000 after loading a compute program. Shared memory is 32 KiB.

### Depth, stencil, LRZ, blending

- Depth/stencil buffer: `RB_DEPTH_BUFFER_INFO` (format), `RB_DEPTH_BUFFER_BASE` (64; GMEM offset or memory address),
  `RB_DEPTH_BUFFER_PITCH`, `RB_DEPTH_BUFFER_ARRAY_PITCH`, `GRAS_SU_DEPTH_BUFFER_INFO` (same format), `RB_DEPTH_FLAG_BUFFER_*` = 0,
  separate stencil through `RB_STENCIL_INFO.SEPARATE_STENCIL`, `RB_STENCIL_BASE`, pitch, array pitch (1 byte per pixel).
- `RB_DEPTH_CNTL`: `Z_ENABLE`, `Z_READ_ENABLE` (set with the test), `Z_WRITE_ENABLE`, `ZFUNC` (`adreno_compare_func`).
  `RB_STENCIL_CONTROL`, `RB_STENCILREFMASK(_BF)`, `RB_ALPHA_CONTROL` (alpha test, 8-bit reference).
- Z test placement (`RB_DEPTH_PLANE_CNTL` / `GRAS_SU_DEPTH_PLANE_CNTL.Z_MODE`, `a5xx_ztest_mode`): early Z unless the shader
  writes depth, kills, or reads frag coord z (then late Z variants).
- **LRZ** (low-resolution Z): `GRAS_LRZ_CNTL` (0xe100) bits `ENABLE` (0), `LRZ_WRITE` (1), `GREATER` (2, for GREATER/GEQUAL
  depth functions), `FC_ENABLE` (3). Enable only for LESS/LEQUAL/GREATER/GEQUAL; enable `LRZ_WRITE` only during the binning pass
  and only if depth writes are on and neither stencil, alpha test, blending, logic ops reading the destination, shader depth
  writes, discard, sample-mask writes nor alpha-to-coverage are in use. After the LRZ buffer is invalidated (other depth
  function, direct depth writes), keep `GRAS_LRZ_CNTL` = 0 until the next depth clear.
- **LRZ clear** (when clearing depth): in the prologue, WFI; `RB_CCU_CNTL` bypass layout; `HLSQ_UPDATE_CNTL` 0x20fffff;
  `GRAS_SU_CNTL` (line mode); `GRAS_CNTL` 0; `GRAS_CL_CNTL` 0x181; `GRAS_LRZ_CNTL` 0; `RB_MRT_BUF_INFO[0]` = `RB5_R16_UNORM`,
  linear, at LRZ buffer + 0x1000 with pitch = LRZ pitch * 2 and array pitch = buffer size; `RB_RENDER_CNTL` 0;
  `RB_DEST_MSAA_CNTL` one sample; `RB_BLIT_CNTL` = `BLIT_MRT0`; `RB_CLEAR_CNTL` = `FAST_CLEAR | MASK(0xf)`;
  `RB_CLEAR_COLOR_DW0` = depth as Z16; `VSC_RESOLVE_CNTL` = LRZ pitch, height (and 0x0cde = 0); `RB_CNTL` = `BYPASS`;
  `RB_RESOLVE_CNTL_1/2` = (0, 0) to (pitch - 1, height - 1); event `CCU_RESOLVE` with timestamp.
- Blending per render target: `RB_MRT[n].CONTROL` (`BLEND`, `BLEND2`, `ROP_ENABLE`, `ROP_CODE`, `COMPONENT_ENABLE`),
  `RB_MRT[n].BLEND_CONTROL` (factors, `a3xx_rb_blend_opcode`), `RB_BLEND_CNTL` (enable mask, independent blend, sample mask),
  `SP_BLEND_CNTL`, `RB_BLEND_RED..ALPHA` constant colour in several formats.
- Render targets: `RB_MRT[n].BUF_INFO` (format, `TILE5_2` in GMEM or the surface's tile mode, swap, sRGB; plus 0x800 in GMEM),
  `PITCH`, `ARRAY_PITCH`, `BASE` (GMEM offset or address); `RB_MRT_FLAG_BUFFER[n]` = 0.
- MSAA: `TPL1_TP_RAS_MSAA_CNTL`/`DEST_MSAA_CNTL`, `RB_RAS_MSAA_CNTL`/`DEST_MSAA_CNTL`, `GRAS_SC_RAS_MSAA_CNTL`/`DEST_MSAA_CNTL`:
  sample count and `MSAA_DISABLE` for one sample. 1, 2 and 4 samples are supported.

### Clears and blits

- Fast clear of colour or depth in GMEM: `RB_BLIT_CNTL.BUF` = target, `RB_CLEAR_CNTL` = `FAST_CLEAR | MASK(components)`,
  `RB_CLEAR_COLOR_DW0..3` = the value packed in the target format, then the `CCU_RESOLVE` event. Mesa does not clear Z32F this way.
- 2D engine (`CP_BLIT`, opcode 0x2c, 5 dwords: op `BLIT_OP_SCALE`, source rectangle, destination rectangle) inside
  `CP_SET_RENDER_MODE BLIT2D` ... `END2D`, with `RB_2D_SRC_*`, `RB_2D_DST_*`, `GRAS_2D_*`, `TPL1_A2D_SRC_TEXTURE_*`,
  `SP_A2D_OUTPUT_INFO`, `RB_2D_BLIT_CNTL`/`GRAS_2D_BLIT_CNTL` (`ROP_COPY`, intermediate format, bit 31), unknown 0x2184 = 9,
  `RB_CNTL` bypass, `GRAS_CL_CNTL` 0x181, `HLSQ_MODE_CNTL` 2, `TPL1_MODE_CNTL` 0x244 | hbb, `SP_MODE_CNTL` constant demotion
  | 0x8. Mesa uses it for same-format copies without scaling or blending; buffers are copied as 1-pixel-high R8 rows of at most
  0x4000 - 0x40 bytes with an array pitch of 128, then WFI.

### Queries

- Occlusion: `RB_SAMPLE_COUNT_CONTROL` = `COPY`, `RB_SAMPLE_COUNT_ADDR` (64, 16-byte aligned) = sample slot, then
  `CP_EVENT_WRITE` `ZPASS_DONE` (0x15) makes the RB write the 64-bit sample count there. Start: do this into the start slot.
  End: `CP_MEM_WRITE` 0xffffffff, 0xffffffff to the end slot, `CP_WAIT_MEM_WRITES`, the same three steps into the end slot,
  then `CP_WAIT_REG_MEM` (6 dwords): dword 0 = 0x14 (`FUNCTION` = `WRITE_NE` 4, `POLL` = `POLL_MEMORY` 1), end-slot address
  (2 dwords), `REF` 0xffffffff, `MASK` 0xffffffff, `DELAY_LOOP_CYCLES` 0x10: by the database's field definitions, wait
  until the slot's low dword is no longer 0xffffffff. Then `CP_MEM_TO_MEM` (`DOUBLE | NEG_C`; destination, source A =
  result, B = end, C = start): result += end - start.
- Time elapsed / timestamp: `CP_EVENT_WRITE` `RB_DONE_TS` (0x16) with `TIMESTAMP` (bit 30) writes the 64-bit always-on counter.
- Primitives generated: WFI, then `CP_REG_TO_MEM` of `RBBM_PIPESTAT_CINVOCATIONS` (`CNT` 2, `IS_64B`) at the start and the
  end; then `CP_MEM_TO_MEM` (`DOUBLE | NEG_C | WAIT_FOR_MEM_WRITES`) adds end - start to the result. The counter counts only
  between `CP_EVENT_WRITE` `START_PRIMITIVE_CTRS` (0x0b) and `STOP_PRIMITIVE_CTRS` (0x0c). In GMEM mode every bin replays the
  draws, so the counters are run only in the first pass (the binning pass, or else the first bin) and sampled in both the
  binning and draw streams.
- Performance counters: write the countable into a group's select register (PKT4), read the 64-bit value with `CP_REG_TO_MEM`
  (`IS_64B`). Groups in [AdrenoA5xx.Enums.md](AdrenoA5xx.Enums.md).

## 12. Display

Not part of the GPU. The display controller on these SoCs (MDP5) is a separate device; see [DisplayMdpDpu.md](DisplayMdpDpu.md).
The GPU renders to linear or tiled buffers in memory; scanout of a GPU buffer requires a format and layout the display accepts
(linear, or UBWC, which Mesa does not produce on A5xx).

## 13. Video and other engines

None in the GPU. Video codecs (Venus) are separate devices on these SoCs.

## 14. Interrupts

One interrupt line. Sources are the bits of `RBBM_INT_0_STATUS` (0x04e1), enabled in `RBBM_INT_0_MASK` (0x0038), cleared by
writing 1s to `RBBM_INT_CLEAR_CMD` (0x0037):

| Bit | Name | Enabled | Handling |
|---|---|---|---|
| 0 | RBBM_GPU_IDLE | no | |
| 1 | RBBM_AHB_ERROR | yes | Read `RBBM_AHB_ERROR_STATUS`, write `RBBM_AHB_CMD` = `1 << 4`, then clear bit 1 |
| 2 | RBBM_TRANSFER_TIMEOUT | yes | Log |
| 3 | RBBM_ME_MS_TIMEOUT | yes | Log `RBBM_AHB_ME_SPLIT_STATUS` |
| 4 | RBBM_PFP_MS_TIMEOUT | yes | Log `RBBM_AHB_PFP_SPLIT_STATUS` |
| 5 | RBBM_ETS_MS_TIMEOUT | yes | Log `RBBM_AHB_ETS_SPLIT_STATUS` |
| 6 | RBBM_ATB_ASYNC_OVERFLOW | yes | Log |
| 7 | RBBM_GPC_ERROR | no | |
| 8 | CP_SW | yes | Preemption complete (section 10) |
| 9 | CP_HW_ERROR | yes | Decode `CP_INTERRUPT_STATUS` (below) |
| 10-12 | CP_CCU_FLUSH_DEPTH_TS, CP_CCU_FLUSH_COLOR_TS, CP_CCU_RESOLVE_TS | no | |
| 13-15 | CP_IB2, CP_IB1, CP_RB | no | |
| 17 | CP_RB_DONE_TS | no | |
| 18 | CP_WT_DONE_TS | no | |
| 20 | CP_CACHE_FLUSH_TS | yes | Fence written: try a preemption, then retire |
| 22 | RBBM_ATB_BUS_OVERFLOW | no | Logged if seen |
| 23 | MISC_HANG_DETECT | yes | Hardware hang detection (below) |
| 24 | UCHE_OOB_ACCESS | yes | Log `UCHE_TRAP_LOG` |
| 25 | UCHE_TRAP_INTR | no | |
| 26-27 | DEBBUS_INTR_0/1 | no | |
| 28 | GPMU_VOLTAGE_DROOP | yes | Log (A530/A540) |
| 29 | GPMU_FIRMWARE | no | |
| 30-31 | ISDB_CPU_IRQ, ISDB_UNDER_DEBUG | no | |

Enabled mask: 0x1190037E.

Handling order:

1. Read `RBBM_INT_0_STATUS`. Immediately write it to `RBBM_INT_CLEAR_CMD` with bit 1 removed: the AHB error must be cleared at its
   source first, or the interrupt storms.
2. Any of bits 1-6: RBBM error handling (AHB error: decode `RBBM_AHB_ERROR_STATUS` (register = `(value & 0xFFFFF) >> 2`,
   ports `[21:20]` and `[27:24]`, bit 28 = write), `RBBM_AHB_CMD` = 0x10, then write bit 1 to `RBBM_INT_CLEAR_CMD`). Bit 22
   (`RBBM_ATB_BUS_OVERFLOW`) is logged here too when it is pending together with one of bits 1-6.
3. Bit 9: CP error. Read `CP_INTERRUPT_STATUS` (0x0b18):
   - bit 0 `CP_OPCODE_ERROR`: write `CP_PFP_STAT_ADDR` = 0, read `CP_PFP_STAT_DATA` twice; the second value is the bad opcode.
   - bit 1 `CP_RESERVED_BIT_ERROR`.
   - bit 2 `CP_HW_FAULT_ERROR`: read `CP_HW_FAULT`.
   - bit 3 `CP_DMA_ERROR`.
   - bit 4 `CP_REGISTER_PROTECTION_ERROR`: read `CP_PROTECT_STATUS`; register = `(value & 0xFFFFF) >> 2`, bit 24 = write.
   - bit 5 `CP_AHB_ERROR`: read `CP_AHB_FAULT`; address `[19:0]`, access type `[27:24]` (2 = timestamp low, 3 = timestamp high,
     4 = PFP read, 5 = PFP write, 8 = ME read, 9 = ME write, 12 = crash-dump read, 13 = crash-dump write), bit 31 = error.
4. Bit 23: hang detected. If `RBBM_STATUS3` bit 24 is set the GPU is stalled on an SMMU fault, which the fault handler reports;
   ignore. Otherwise log `RBBM_STATUS`, ring pointers and IB1/IB2 base and size, stop the hang-check timer and recover.
5. Bit 24: UCHE out-of-bounds; bit 28: GPMU voltage droop.
6. Bit 20: try a preemption, then retire fences.
7. Bit 8: preemption completion.

If error interrupts must be suppressed (a debug option), set the mask to `CP_CACHE_FLUSH_TS | CP_SW` only, from inside the
handler (after step 1), and handle only those two bits.

On an SMMU fault the GPU stalls and the IOMMU fault handler (not an RBBM interrupt) reports it, adding `CP_SCRATCH_REG[4..7]`
and the SMMU's FSYNR1 value (which identifies the GPU block) to the report.

## 15. Power, clocks, thermal, reset

### Clock gating table

Written at init and resume with gating on, and with 0 (every register) to turn gating off. Three variants:

| Register (offset) | Full (A510, A530, A540) | A505/A506/A508 | A509/A512 |
|---|---|---|---|
| RBBM_CLOCK_CNTL_SP0..3 (0x68-0x6b) | 0x02222222 x 4 | SP0 only | SP0, SP1 |
| RBBM_CLOCK_CNTL2_SP0..3 (0x6c-0x6f) | 0x02222220 | SP0 | SP0, SP1 |
| RBBM_CLOCK_HYST_SP0..3 (0x70-0x73) | 0x0000F3CF | SP0 | SP0, SP1 |
| RBBM_CLOCK_DELAY_SP0..3 (0x74-0x77) | 0x00000080 | SP0 | SP0, SP1 |
| RBBM_CLOCK_CNTL_TP0..3 (0x4a-0x4d) | 0x22222222 | TP0 | TP0, TP1 |
| RBBM_CLOCK_CNTL2_TP0..3 (0x4e-0x51) | 0x22222222 | TP0 | TP0, TP1 |
| RBBM_CLOCK_CNTL3_TP0..3 (0x52-0x55) | 0x00002222 | TP0 | TP0, TP1 |
| RBBM_CLOCK_HYST_TP0..3 (0xb0-0xb3) | 0x77777777 | TP0 | TP0, TP1 |
| RBBM_CLOCK_HYST2_TP0..3 (0xb4-0xb7) | 0x77777777 | TP0 | TP0, TP1 |
| RBBM_CLOCK_HYST3_TP0..3 (0xb8-0xbb) | 0x00007777 | TP0 | TP0, TP1 |
| RBBM_CLOCK_DELAY_TP0..3 (0xa4-0xa7) | 0x11111111 | TP0 | TP0, TP1 |
| RBBM_CLOCK_DELAY2_TP0..3 (0xa8-0xab) | 0x11111111 | TP0 | TP0, TP1 |
| RBBM_CLOCK_DELAY3_TP0..3 (0xac-0xaf) | 0x00001111 | TP0 | TP0, TP1 |
| RBBM_CLOCK_CNTL_UCHE (0x5a) | 0x22222222 | same | same |
| RBBM_CLOCK_CNTL2_UCHE (0x5b) | 0x22222222 | same | same |
| RBBM_CLOCK_CNTL3_UCHE (0x5c) | 0x22222222 | same | same |
| RBBM_CLOCK_CNTL4_UCHE (0x5d) | 0x00222222 | same | same |
| RBBM_CLOCK_HYST_UCHE (0x5e) | 0x00444444 | 0x00FFFFF4 | 0x00444444 |
| RBBM_CLOCK_DELAY_UCHE (0x5f) | 0x00000002 | same | same |
| RBBM_CLOCK_CNTL_RB0..3 (0x78-0x7b) | 0x22222222 | RB0 | RB0, RB1 |
| RBBM_CLOCK_CNTL2_RB0..3 (0x7c-0x7f) | 0x00222222 | RB0 | RB0, RB1 |
| RBBM_CLOCK_CNTL_CCU0..3 (0x82-0x85) | 0x00022220 | CCU0 | CCU0, CCU1 |
| RBBM_CLOCK_CNTL_RAC (0x8a) | 0x05522222 | same | same |
| RBBM_CLOCK_CNTL2_RAC (0x8b) | 0x00505555 | same | same |
| RBBM_CLOCK_HYST_RB_CCU0..3 (0x86-0x89) | 0x04040404 | CCU0 | CCU0, CCU1 |
| RBBM_CLOCK_HYST_RAC (0x80) | 0x07444044 | same | same |
| RBBM_CLOCK_DELAY_RB_CCU_L1_0..3 (0x8c-0x8f) | 0x00000002 | L1_0 | L1_0, L1_1 |
| RBBM_CLOCK_DELAY_RAC (0x81) | 0x00010011 | same | same |
| RBBM_CLOCK_CNTL_TSE_RAS_RBBM (0x63) | 0x04222222 | same | same |
| RBBM_CLOCK_MODE_GPC (0x60) | 0x02222222 | same | same |
| RBBM_CLOCK_MODE_VFD (0x91) | 0x00002222 | same | same |
| RBBM_CLOCK_HYST_TSE_RAS_RBBM (0x64) | 0 | same | same |
| RBBM_CLOCK_HYST_GPC (0x62) | 0x04104004 | same | same |
| RBBM_CLOCK_HYST_VFD (0x90) | 0 | same | same |
| RBBM_CLOCK_DELAY_HLSQ (0x66) | 0 | same | same |
| RBBM_CLOCK_DELAY_TSE_RAS_RBBM (0x65) | 0x00004000 | same | same |
| RBBM_CLOCK_DELAY_GPC (0x61) | 0x00000200 | same | same |
| RBBM_CLOCK_DELAY_VFD (0x92) | 0x00002222 | same | same |

The kernel writes them in the order of the table (the small-chip list writes the UCHE registers in the order CNTL2, CNTL3, CNTL4,
CNTL). Then, A540 only: `RBBM_CLOCK_DELAY_GPMU` (0xc9) = 0x770, `RBBM_CLOCK_HYST_GPMU` (0xca) = 0x4 (0 when off). Finally
`RBBM_CLOCK_CNTL` (0x67) = 0xAAA8AA00 (0 when off) and `RBBM_ISDB_CNT` (0x533) = 0x182 (0x180 when off).

### Resume (after the clocks and GX domain are on)

- A505, A506, A508, A509, A510, A512 (no GPMU): `RBBM_CLOCK_CNTL` = 0x55 (halt the SP input clock), enable clock gating
  (table above), then clear bits `[7:0]` of `RBBM_CLOCK_CNTL` (read-modify-write) to restart the SP input clock.
- A530, A540: turn on the RB/CCU domain first to limit voltage droop: `GPMU_RBCCU_POWER_CNTL` (0xa887) = 0x778000, wait 3 µs,
  poll `GPMU_RBCCU_PWR_CLK_STATUS` (0xa88d) bit 20 for up to 20 µs (failure: resume fails). Then `GPMU_SP_POWER_CNTL` (0xa881) =
  0x778000, poll `GPMU_SP_PWR_CLK_STATUS` (0xa88b) bit 20 for up to 20 µs (failure: resume fails as well).

The hardware init of section 7 then runs again in full (microcode, ring, GPMU, zap resume) before the next use of the GPU:
suspend marks the GPU as needing it.

### Suspend

1. Halt the VBIF: `VBIF_XIN_HALT_CTRL0` (0x3080) = mask (0x7 on A505/A506/A508/A510, which have 3 XIN ports; 0xF otherwise); poll
   until `VBIF_XIN_HALT_CTRL1` (0x3081) & mask == mask (1 s); write `VBIF_XIN_HALT_CTRL0` = 0.
2. A510 and A530: `RBBM_BLOCK_SW_RESET_CMD` (0x0045) = 0x003C0000, then 0 (resets the VBIF FIFOs; without it these parts can
   lock up after power collapse).
3. Turn off clocks (core clock parked at 27 MHz), regulators, the GX domain, drop the bandwidth vote.
4. Zero the read-pointer shadows (the hardware state is lost).

Runtime suspend happens after the chip's inactivity period (66 or 250 ms).

### GPMU power init (A530/A540, during hardware init after `CP_ME_INIT`)

1. Limits management setup.
   - A530: write the sequence table below; `GPMU_TEMP_SENSOR_ID` (0xac00) = 0x60007; `GPMU_DELTA_TEMP_THRESHOLD` (0xac03) = 1;
     `GPMU_TEMP_SENSOR_CONFIG` (0xac01) = 1; `GPMU_GPMU_VOLTAGE` (0xac60) = 0x80000000; `GPMU_BASE_LEAKAGE` (0xac46) =
     0x4E001A; `GPMU_GPMU_PWR_THRESHOLD` (0xac80) = 0x80000000 | 6000; `GPMU_BEC_ENABLE` (0xb9a0) = 0x10001FFF;
     `GDPM_CONFIG1` (0xb80c) = 0x00201FF1; the last two once more; then the AGC message (section 8).
   - A540: `GPMU_GPMU_VOLTAGE` = 0x80000000; `GPMU_GPMU_PWR_THRESHOLD` = 0x80000000 | 6000; the AGC message.
   - AGC message write order (both chips): `MSG_STATE`, `MSG_COMMAND`, payload dwords, `MSG_PAYLOAD_SIZE`, and last
     `INIT_MSG_MAGIC`. The voltage payload is 0 if the OPP table has no entry at exactly the fast rate.
2. Power collapse: `GPMU_PWR_COL_INTER_FRAME_CTRL` (0xa892) = 0x7F; `GPMU_PWR_COL_BINNING_CTRL` (0xa894) = 0;
   `GPMU_PWR_COL_INTER_FRAME_HYST` (0xa893) = 0xA0080; `GPMU_PWR_COL_STAGGER_DELAY` (0xa891) = 0x600040.
3. Load the GPMU microcode through the ring (section 8). If no load IB exists (the firmware file failed validation), skip
   steps 3-6 and continue with step 7. If the ring does not go idle, the hardware init fails.
4. A530: `GPMU_WFI_CONFIG` (0xa8c1) = 0x4014.
5. `GPMU_CM3_SYSRESET` (0xa8d8) = 0.
6. Poll `GPMU_GENERAL_0` (0xa8e0) == 0xBABEFACE for up to 25 µs; a timeout is not fatal (no advanced power collapse).
   A540: `GPMU_GENERAL_1` (0xa8e1) non-zero is a firmware init error code (logged, not fatal).
7. A530 only, enable limits management: `GDPM_INT_MASK` (0xb811) = 0; `GDPM_INT_EN` (0xb80f) = 0x0A;
   `GPMU_GPMU_VOLTAGE_INTR_EN_MASK` (0xac62) = 1; `GPMU_TEMP_THRESHOLD_INTR_EN_MASK` (0xac06) = 0x50000;
   `GPMU_THROTTLE_UNMASK_FORCE_CTRL` (0xa8a8) = 0x30000; `GPMU_CLOCK_THROTTLE_CTRL` (0xa8a3) = 0x011.

A530 sequence table (register = value), written in this order:

| Register | Value | Register | Value | Register | Value |
|---|---|---|---|---|---|
| 0xB9A1 | 0x00010303 | 0xB9A2 | 0x13000000 | 0xB9A3 | 0x00460020 |
| 0xB9A4 | 0x10000000 | 0xB9A5 | 0x040A1707 | 0xB9A6 | 0x00010000 |
| 0xB9A7 | 0x0E000904 | 0xB9A8 | 0x10000000 | 0xB9A9 | 0x01165000 |
| 0xB9AA | 0x000E0002 | 0xB9AB | 0x03884141 | 0xB9AC | 0x10000840 |
| 0xB9AD | 0x572A5000 | 0xB9AE | 0x00000003 | 0xB9AF | 0x00000000 |
| 0xB9B0 | 0x10000000 | 0xB828 | 0x6C204010 | 0xB829 | 0x6C204011 |
| 0xB82A | 0x6C204012 | 0xB82B | 0x6C204013 | 0xB82C | 0x6C204014 |
| 0xB90F | 0x00000004 | 0xB910 | 0x00000002 | 0xB911 | 0x00000002 |
| 0xB912 | 0x00000002 | 0xB913 | 0x00000002 | 0xB92F | 0x00000004 |
| 0xB930 | 0x00000005 | 0xB931 | 0x00000005 | 0xB932 | 0x00000005 |
| 0xB933 | 0x00000005 | 0xB96F | 0x00000001 | 0xB970 | 0x00000003 |
| 0xB94F | 0x00000004 | 0xB950 | 0x0000000B | 0xB951 | 0x0000000B |
| 0xB952 | 0x0000000B | 0xB953 | 0x0000000B | 0xB907 | 0x00000019 |
| 0xB927 | 0x00000019 | 0xB947 | 0x00000019 | 0xB967 | 0x00000019 |
| 0xB987 | 0x00000019 | 0xB906 | 0x00220001 | 0xB926 | 0x00220001 |
| 0xB946 | 0x00220001 | 0xB966 | 0x00220001 | 0xB986 | 0x00300000 |
| 0xAC40 | 0x0340FF41 | 0xAC41 | 0x03BEFED0 | 0xAC42 | 0x00331FED |
| 0xAC43 | 0x021FFDD3 | 0xAC44 | 0x5555AAAA | 0xAC45 | 0x5555AAAA |
| 0xB9BA | 0x00000008 | | | | |

(Read row by row. The meaning of these GPMU registers is not documented; most are not in the register database.)

### Frequency scaling

The core clock follows the OPP table (rate, voltage and bus bandwidth). Busy time comes from `RBBM_PERFCTR_RBBM_0` (countable 6),
sampled with the always-on counter. The GPMU is told only the fastest level at init; changing frequency does not update it.
`MSM_PARAM_MAX_FREQ` reports the fast rate.

### Hang detection and recovery

- Hardware: `RBBM_INTERFACE_HANG_INT_CNTL` raises `MISC_HANG_DETECT` when a block interface makes no progress for 0xFFFF
  cycles.
- Software: a 500 ms hang-check timer compares the ring's fence with the last submitted seqno. Before declaring a hang it checks
  progress: if `CP_IB1_BASE`, `CP_IB1_BUFSZ`, `CP_IB2_BASE`, `CP_IB2_BUFSZ` or `RBBM_PERFCTR_SP_0` (ALU cycles) changed since the
  last check, the job gets up to 3 more periods.
- Recovery: log `CP_SCRATCH_REG[0..7]`; optionally capture state (below); `RBBM_SW_RESET_CMD` (0x0043) = 1, read it back (to post
  the write), = 0; then suspend, resume and full hardware init. Jobs after the hung one are resubmitted.
- A debug reset (Linux debugfs `reset`) additionally drops the PM4/PFP files and buffers, so the next hardware init reloads
  the microcode from disk, then runs the same recovery.

### State capture (crash dumper)

The CP can run a "crash dump script" that copies registers into memory, including the HLSQ/SP/TP state that is not readable
over AHB. The script is in a GPU buffer (Mesa/Linux use 1 MiB, script at the start, data from +256 KiB). It is a list of 16-byte
entries of two 64-bit words:

| Entry | Word 0 | Word 1 |
|---|---|---|
| Register write | value | `(reg << 44) | (1 << 21) | 1` |
| Register read | destination address | `(reg << 44) | count` |
| End | 0 | 0 |

Run: `CP_CRASH_SCRIPT_BASE` (0x0817, 64) = script address, `CP_CRASH_DUMP_CNTL` (0x0819) = 1, poll `CP_CRASH_DUMP_CNTL` bit 2
every 100 µs for up to 10 ms. Do not run it when `RBBM_STATUS3` bit 24 shows an SMMU stall. Turn clock gating off first.

To dump an HLSQ aperture block: write `HLSQ_DBG_READ_SEL` (0xbc00) = `type << 8`, then read *count* dwords from
`HLSQ_DBG_AHB_READ_APERTURE` (0xa000). The blocks and the register range each one corresponds to:

| Type | Registers shown | Count | Block |
|---|---|---|---|
| 0x35 | 0x0e00 | 0x32 | HLSQ non-context |
| 0x31 | 0x2080 | 0x1 | HLSQ 2D context 0 |
| 0x33 | 0x2480 | 0x1 | HLSQ 2D context 1 |
| 0x32 | 0xe780 | 0x62 | HLSQ 3D context 0 |
| 0x34 | 0xef80 | 0x62 | HLSQ 3D context 1 |
| 0x3f | 0x0ec0 | 0x40 | SP non-context |
| 0x3d | 0x2040 | 0x1 | SP 2D context 0 |
| 0x3b | 0x2440 | 0x1 | SP 2D context 1 |
| 0x3e | 0xe580 | 0x170 | SP 3D context 0 |
| 0x3c | 0xed80 | 0x170 | SP 3D context 1 |
| 0x3a | 0x0f00 | 0x1c | TP non-context |
| 0x38 | 0x2000 | 0xa | TP 2D context 0 |
| 0x36 | 0x2400 | 0xa | TP 2D context 1 |
| 0x39 | 0xe700 | 0x80 | TP 3D context 0 |
| 0x37 | 0xef00 | 0x80 | TP 3D context 1 |

On A530/A540 the GPMU registers 0xA800, 0xA820-0xA828, 0xA840-0xA87D, 0xA880-0xA88D, 0xA890-0xA8A3, 0xA8D0-0xA8D8,
0xA8E0-0xA8F5 and 0xAC60 are read directly. The kernel reads the following inclusive ranges directly over AHB for its state
dump (the `ExxX` ranges with bit 11 set are the second hardware context); other registers in the gaps are not known to be safe
to read:

| Block | Ranges |
|---|---|
| RBBM | 0x0000-0x0002, 0x0004-0x0020, 0x0022-0x0026, 0x0029-0x002B, 0x002E-0x0035, 0x0038-0x0042, 0x0044, 0x0047-0x0095, 0x0097-0x00BB, 0x03A0-0x0464, 0x0469-0x046F, 0x04D2-0x04D3, 0x04E0-0x0533, 0x0540-0x0555 |
| CP | 0x0800-0x081A, 0x081F-0x0841, 0x0860, 0x0880-0x08A0, 0x0B00-0x0B12, 0x0B15-0x0B28, 0x0B78-0x0B7F, 0x0BB0-0x0BBD |
| VSC | 0x0BC0-0x0BC6, 0x0BD0-0x0C53, 0x0C60-0x0C61 |
| GRAS | 0x0C80-0x0C82, 0x0C84-0x0C85, 0x0C90-0x0C98, 0x0CA0, 0x0CB0-0x0CB2, 0x2180-0x2185, 0x2580-0x2585 |
| RB | 0x0CC1, 0x0CC4-0x0CC7, 0x0CCC, 0x0CD0-0x0CD8, 0x0CE0-0x0CE5, 0x0CE8, 0x0CEC-0x0CF1, 0x0CFB-0x0D0E, 0x2100-0x211E, 0x2140-0x2145, 0x2500-0x251E, 0x2540-0x2545 |
| PC | 0x0D10-0x0D17, 0x0D20-0x0D23, 0x0D30, 0x20C0, 0x24C0 |
| VFD, VPC, UCHE | 0x0E40-0x0E43, 0x0E4A, 0x0E50-0x0E57, 0x0E60-0x0E7C, 0x0E80-0x0E8E, 0x0E90-0x0E96, 0x0EA0-0x0EA8, 0x0EB0-0x0EB2 |
| 3D context 0 | 0xE000-0xE006, 0xE010-0xE09A, 0xE0A0-0xE0A4, 0xE0AA-0xE0EB, 0xE100-0xE105, 0xE140-0xE147, 0xE150-0xE187, 0xE1A0-0xE1A9, 0xE1B0-0xE1B6, 0xE1C0-0xE1C7, 0xE1D0-0xE1D1, 0xE200-0xE201, 0xE210-0xE21C, 0xE240-0xE268, 0xE280, 0xE282-0xE2A3, 0xE2A5-0xE2C2, 0xE380-0xE38F, 0xE3B0, 0xE400-0xE405, 0xE408-0xE4E9, 0xE4F0 |
| 3D context 1 | the same ranges plus 0x800 (0xE800-0xE806 ... 0xECF0) |

## 16. Quirks and workarounds

| Quirk | Chips | Condition | Workaround |
|---|---|---|---|
| TWO_PASS_USE_WFI | A505, A506, A530 | Always | Set bit 8 of `PC_DBG_ECO_CNTL`; `CP_ME_INIT` workaround mask 0xB |
| FAULT_DETECT_MASK | A530 | Always | Mask RB1-RB3 activity out of hang detection (`RBBM_INTERFACE_HANG_MASK_CNTL11..18`) to avoid false hangs |
| LMLOADKILL_DISABLE | A505, A506, A508, A509, A512, A540 | Always | `VPC_DBG_ECO_CNTL` bit 23 set, `HLSQ_DBG_ECO_CNTL` bit 18 cleared (a VPC corner case with local-memory load kill corrupts state) |
| RB sampler DP2 gating | A505, A506, A508, A509, A512 | Always | `RB_DBG_ECO_CNTL` bit 9 set (driver init and Mesa's restore state) |
| CCU context-done race | A510 | Newer A510 revisions | Clear `RB_DBG_ECO_CNTL` bit 11 (enables the hardware fix; the CCU could report context done while it still held a transaction, letting the CP reprogram state under it) |
| A510 microcode mask | A510 | Always | `CP_ME_INIT` dword 5 = 1 |
| Single ring | A510 | Always | Linux creates only one ring (no preemption) on A510 |
| Missing HBB | A510 on MSM8956/MSM8976 | No SMEM DDR HBB | The SoC table has no HBB; Linux stops with a BUG in hardware init (section 9) |
| VBIF FIFO reset | A510, A530 | Before power collapse | `RBBM_BLOCK_SW_RESET_CMD` = 0x003C0000 then 0 |
| 3 XIN ports | A505, A506, A508, A510 | Suspend | VBIF halt mask 0x7 instead of 0xF |
| GDSC bouncing | all but A505 | Runtime PM | Autosuspend delay 250 ms |
| STAT_EVENT | A530 | After `CP_ME_INIT` | Send `CP_EVENT_WRITE` event 0x10 so the performance counters start counting correctly |
| CPZ retention | A506 | Resume | Do not call zap-shader resume |
| Retention flops | all | Init | `CP_CHICKEN_DBG` = 0x02000000 |
| Clock gating during dumps | all | Crash dump | Turn clock gating off while dumping HLSQ/SP/TP state |
| Flat shading optimisation | all | Init | `VPC_DBG_ECO_CNTL.ALLFLATOPTDIS`; integer varyings are made flat in the shader |
| SP debug ECO | A510, A530 | Mesa restore | `SP_DBG_ECO_CNTL` = 0x40000800 |

## 17. Kernel-to-user interface

Linux exposes the GPU through the `msm` DRM driver; for reference when designing ours:

| Ioctl | Number | Purpose |
|---|---|---|
| `DRM_MSM_GET_PARAM` | 0x00 | Query a parameter (below) |
| `DRM_MSM_SET_PARAM` | 0x01 | Set `SYSPROF`, `COMM`, `CMDLINE` |
| `DRM_MSM_GEM_NEW` | 0x02 | Allocate a buffer object (flags `SCANOUT`, `GPU_READONLY`, cache mode `CACHED`/`WC`/`UNCACHED`) |
| `DRM_MSM_GEM_INFO` | 0x03 | Get the mmap offset, the GPU address, set/get a name, set the address (not on A5xx) |
| `DRM_MSM_GEM_CPU_PREP` / `_FINI` | 0x04 / 0x05 | Wait for GPU use of a buffer before CPU access (`READ`, `WRITE`, `NOSYNC`) |
| `DRM_MSM_GEM_SUBMIT` | 0x06 | Submit command buffers (types `BUF`, `IB_TARGET_BUF`, `CTX_RESTORE_BUF`), buffer list with `READ`/`WRITE`/`DUMP` flags, relocations, in/out fences and syncobjs |
| `DRM_MSM_WAIT_FENCE` | 0x07 | Wait for a fence of a submit queue |
| `DRM_MSM_GEM_MADVISE` | 0x08 | Mark a buffer purgeable |
| `DRM_MSM_SUBMITQUEUE_NEW` / `_CLOSE` / `_QUERY` | 0x0a-0x0c | Submit queues with a priority (ring and scheduler priority) |

Parameters (`MSM_PARAM_*`) on A5xx: `GPU_ID` = 505...540; `GMEM_SIZE`; `CHIP_ID` (the chip ID only: the speed bin is
added in bits 32 and up only for GPUs without a `GPU_ID` number, which A5xx always has); `MAX_FREQ` (Hz); `TIMESTAMP` (always-on
counter); `GMEM_BASE` = 0x100000; `PRIORITIES` = rings x scheduler priorities; `PP_PGTABLE` = 0; `FAULTS`; `SUSPENDS`;
`HIGHEST_BANK_BIT`; `UBWC_SWIZZLE`; `MACROTILE_MODE`; `UCHE_TRAP_BASE`. `VA_START`/`VA_SIZE` and `VM_BIND` need per-process
page tables, which A5xx does not have.

## 18. Implementation checklist

1. **Register access and identification.** Map MMIO, power on (GX domain, clocks), read `RBBM_STATUS` and a scratch register
   round trip. Test: values read back; no bus errors.
2. **Static init without the CP.** Steps 1-25 of section 7, clock gating. Test: `RBBM_STATUS` idle; clock-gating registers read
   back.
3. **Microcode and ring.** Load PM4/PFP, program the ring, release the CP, `CP_ME_INIT`. Test: `CP_RB_RPTR` reaches `CP_RB_WPTR`;
   a `CP_EVENT_WRITE CACHE_FLUSH_TS` with IRQ writes the fence and raises bit 20; `CP_SCRATCH_REG` written by PKT4 reads back.
4. **Secure mode.** Zap shader through the secure monitor (or `RBBM_SECVID_TRUST_CNTL` on devices without one). Test: a user IB
   that reads/writes buffers works; no protection or SMMU faults.
5. **Interrupts and errors.** Full mask, error decoding; test with an intentionally bad opcode (expect `CP_OPCODE_ERROR`) and a
   write to a protected register (expect `CP_REGISTER_PROTECTION_ERROR` with the right address).
6. **Memory.** SMMU page tables for the GPU; GMEM window; test a `CP_MEM_WRITE` / `CP_MEM_TO_MEM` copy and a UCHE trap access.
7. **Recovery.** Hang a job on purpose (`CP_WAIT_REG_MEM` on a value that never comes), check hang detection, soft reset and
   that the next job runs.
8. **Power management.** Suspend/resume cycles with work in between; on A530/A540 the GPMU load and `0xBABEFACE`. Watch for
   lock-ups after power collapse (VBIF quirk).
9. **Sysmem rendering.** Restore state, a clear and a triangle in bypass mode; compare pixels.
10. **GMEM rendering.** Bins without hardware binning, then with binning (`VSC`), resolve to linear and tiled surfaces; LRZ.
11. **Textures, shaders, compute.** Sampler/texture descriptors, UBOs, SSBOs, images, compute dispatch; run a conformance suite
    (dEQP GLES 3.x).
12. **Preemption.** Multiple rings with different priorities, verify `CP_SW` completion and that lower rings resume.
13. **Frequency scaling and limits management.** OPP changes under load; on A530 confirm the GPMU interrupts stay quiet.

## 19. Open gaps

- Nothing here was tested on hardware.
- What a register read returns while its block (or the SP/RB power domain on A530/A540) is powered down is not documented.
- The SoC list for A506 (SDM450, SDM632) and A510 (MSM8956) is inferred from shared device trees and SoC tables.
- Mesa's own notes say its A505, A506 and A510 parameters (register file size, wave granularity) were not measured on hardware.
- `CP_PROTECT_CNTL` = 7 and `CP_ME_INIT` dword 0 = 0x2F: the meaning of individual bits is not documented in the sources.
- The register database marks `CP_PROTECT.BASE_ADDR` as bits `[16:0]`, while the kernel encodes a byte address in `[19:0]`;
  the kernel's encoding is what runs on hardware.
- GPMU: the A530 sequence registers (0xB9A1-0xB9BA, 0xB8xx, 0xACxx) have no documented meaning; the AGC message protocol beyond
  the initial configuration, power-level changes and the GPMU firmware internals are unknown. The unit of the "max power" value
  5448 is a guess (mW).
- Zap shader internals and the secure-mode protections it removes are not documented; the PAS interface belongs to the SoC's
  secure monitor.
- The preemption record beyond its 48-byte header is CP-internal; the counter area layout (16 dwords) is not described.
- Many registers are `UNKNOWN_*` in the database (for example 0x0bc5/0x0bc6, 0x0cde, 0x2184, 0xe292, 0xe5ab, 0xe7c0-0xe7dd); the
  document gives only the values that are written to them.
- Register access types (read-only, write-only) are not recorded in the database; section 5 states them only where the use makes
  them clear.
- `TILE5_3` micro-tile arrangement and the address swizzle for tiled surfaces are not described in the sources; UBWC on A5xx
  (flag buffers) is not used by Mesa and is not described.
- The sRGB border-colour encoding (offset 0x40) is unverified. The `CP_WAIT_REG_MEM` dwords of the occlusion query are decoded
  only from the register database's field definitions, not confirmed on hardware.
- Which `SP_DBG_ECO_CNTL` value each chip needs follows Mesa's helper; not cross-checked against vendor sources.
- The SMMU (page-table format, TLB invalidation, fault registers) is outside this document.
- A510 on MSM8956/MSM8976 has no highest-bank-bit value in the kernel's SoC table; unless the SMEM DDR table supplies one, the
  A5xx init stops with a BUG. Whether such systems supply it through SMEM is unverified.
- The MSM8953/MSM8976 GPU sits behind the Qualcomm msm-iommu-v2, not an ARM SMMU-v2; its programming model is not described
  here.
- Shader ISA details are in [Ir3ShaderIsa.md](Ir3ShaderIsa.md); compiler limits (wave sizes, register file per chip) are given
  only as the parameters in section 1.
