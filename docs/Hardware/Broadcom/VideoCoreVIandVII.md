# Broadcom VideoCore VI and VII 3D (V3D 3.3, 4.1, 4.2 and 7.1)

The 3D engine ("V3D") of the Broadcom BCM2711 (Raspberry Pi 4, 400 and Compute Module 4, V3D 4.2), the BCM2712 (Raspberry
Pi 5, V3D 7.1) and the BCM7268 and BCM7278 set-top-box chips (V3D 3.3 and 4.1). It is a tile-based renderer like its VideoCore IV
predecessor (a binning pass that sorts primitives into per-tile lists and a rendering pass that walks the tiles), with 16-lane
SIMD shader processors (QPUs), texture units (TMUs) that also serve general memory loads, stores and atomics, a compute
dispatcher (CSD), a texture formatting unit (TFU) for format conversion and mipmap generation, and, unlike V3D 2.x, an MMU
with its own 4 GiB virtual address space. The Linux driver is `v3d`; Mesa's drivers are `v3d` (OpenGL) and `v3dv` (Vulkan).

Companion files:

- [VideoCoreVIandVII.Packets.md](VideoCoreVIandVII.Packets.md): every control list packet, in-memory structure (shader
  records, texture and sampler state, TMU configuration) and enumeration for V3D 4.2 and 7.1, generated from Mesa's packet
  description.
- [VideoCoreVIandVII.Qpu.md](VideoCoreVIandVII.Qpu.md): the QPU instruction set of V3D 4.2 and 7.1: encoding, signals,
  conditions, magic registers, the opcode tables and the scheduling restrictions.
- [VideoCoreVIandVII.Tables.md](VideoCoreVIandVII.Tables.md): the performance counter sources of V3D 4.2 and 7.1.

Related documents (not part of this one):

- [VideoCoreIV.md](VideoCoreIV.md): V3D 2.x (Raspberry Pi 0-3). Its section 8 describes the firmware mailbox property
  protocol and its section 15 the PM block power domain sequence, both of which also apply here.
- [Vc4Display.md](Vc4Display.md): the display side (HVS, pixel valves, HDMI) of BCM2711 and BCM2712, driven by the Linux `vc4`
  driver. V3D on these chips has no display hardware; it shares no registers with the display.

Conventions: register offsets are in hexadecimal from the start of the named register window. "4.x" means 4.1 and 4.2, "v < 71"
means every version before 7.1. Versions are written as Linux and Mesa write them, major times ten plus minor (33, 41, 42, 71).

---

## 1. Scope and identification

### Chips

| SoC | Product | V3D | Linux generation | Mesa support | Notes |
|-----|---------|-----|------------------|--------------|-------|
| BCM7268 | set-top box | 3.3 | `V3D_GEN_33` | removed in 2024 (MR 25851) | has the GCA block (L3 cache) and a bridge block for reset |
| BCM7278 | set-top box | 4.1 | `V3D_GEN_41` | removed in 2024 | bridge block for reset |
| BCM2711 | Raspberry Pi 4 B, 400, CM4 | 4.2 | `V3D_GEN_42` | supported | one interrupt line shared by hub and core |
| BCM2712 | Raspberry Pi 5, CM5, 500 | 7.1 | `V3D_GEN_71` | supported | adds the SMS power/reset sequencer, 8 render targets |

The Linux driver warns at probe that 3.3 and 4.1 support is deprecated and due for removal, because no user space drives them
any longer. Mesa's `v3d_get_device_info` accepts only 4.2 and 7.1. This document therefore describes 4.2 and 7.1 completely and
3.3/4.1 only as far as the kernel driver shows them (registers, reset, interrupts); their control list and QPU encodings are an
open gap.

The kernel driver supports exactly one core. It warns if the hub reports more than one (`NCORES` > 1) and never programs a second
core; the register map reserves room for up to three core windows.

### Device-tree compatibles

| Compatible | Version | Register windows (`reg-names`) |
|------------|---------|--------------------------------|
| `brcm,2711-v3d` | 4.2 | `hub`, `core0` |
| `brcm,2712-v3d` | 7.1 | `hub`, `core0`, `sms` |
| `brcm,7268-v3d` | 3.3 | `hub`, `core0`, `gca`, `bridge` |
| `brcm,7278-v3d` | 4.1 | `hub`, `core0`, `bridge` |

Other properties: `interrupts` (one or two; the first is the hub interrupt, the optional second the core interrupt),
`clocks` (optional, one clock), `resets` (optional), `power-domains` (optional). `gca` is required below 4.1 and `sms` from 7.1;
`bridge` is mapped only when there is no `resets` property.

The Raspberry Pi device trees:

| SoC | Node | Windows | Interrupts | Power domain | Reset | Clock |
|-----|------|---------|------------|--------------|-------|-------|
| BCM2711 | `gpu@7ec00000` | hub 0x7ec00000 size 0x4000, core0 0x7ec04000 size 0x4000 (VideoCore bus addresses; the `scb` bus maps 0x7c000000 to ARM 0xfc000000, so the hub is at ARM 0xfec00000) | GIC SPI 74 (shared) | `<&pm BCM2835_POWER_DOMAIN_GRAFX_V3D>` (1) | `<&pm BCM2835_RESET_V3D>` (0) | firmware clock 5 |
| BCM2712 | `gpu@1002000000` | hub 0x10_02000000 size 0x4000, core0 0x10_02008000 size 0x6000, sms 0x10_02030800 size 0x700 (ARM physical, identity-mapped `axi` bus) | GIC SPI 250 (hub), GIC SPI 249 (core) | same | same | firmware clock 5 |

The binding's example for BCM7268 places hub at 0xf1200000, core0 at 0xf1208000, gca at 0xf1204100 and bridge at 0xf1204000, with
interrupts 78 (hub) and 77 (core).

### Identification registers

All in the hub window unless stated:

| Register | Field | Meaning |
|----------|-------|---------|
| HUB_IDENT1 (0x00c) | TVER (3:0) | Major version (3, 4, 7) |
| | REV (7:4) | Minor version (3, 1, 2, 1) |
| | NCORES (11:8) | Number of cores |
| | NHOSTS (15:12) | Number of hosts (unverified meaning) |
| | WITH_L3C (16), WITH_TFU (17), WITH_TSY (18), WITH_MSO (19) | Presence of the L3 cache, the TFU, the thread synchroniser and MSO (unverified meaning) |
| HUB_IDENT2 (0x010) | L3C_NKB (7:0) | L3 cache size in KiB |
| | WITH_MMU (8) | MMU present |
| HUB_IDENT3 (0x014) | IPIDX (7:0) | IP index (unverified meaning) |
| | IPREV (15:8) | Revision within the version (the third number of "7.1.6"); Linux keeps it as `rev` |
| | bits 23:16 | Compatibility revision; Mesa reads it as `compat_rev` (not named in Linux's header) |
| CORE IDENT0 (core 0x000) | VER (31:24) | Major version |
| CORE IDENT1 (core 0x004) | REV (3:0) | Minor version |
| | NSLC (7:4) | Number of QPU slices |
| | QUPS (11:8) | QPUs per slice |
| | NTMU (15:12) | TMUs per slice |
| | NSEM (23:16) | Number of semaphores |
| | VPM_SIZE (31:28) | VPM size: Linux's header calls the unit 1 KiB, Mesa multiplies by 8 KiB (see section 11 and Open gaps) |
| CORE IDENT2 (core 0x008) | BCG_INT (28) | Shown by Linux for v <= 42 (unverified meaning) |

Linux computes the version as TVER * 10 + REV from HUB_IDENT1 and warns if it differs from the compatible's version. Mesa
computes it from the core registers (IDENT0 VER * 10 + IDENT1 REV) and takes `rev` from HUB_IDENT3 bits 15:8 and `compat_rev`
from bits 23:16. A full version is written major.minor.rev, for example 7.1.6. Mesa's simulator builds against register
descriptions numbered 4.2.14.0 and 7.1.7.0, which suggests revisions 14 and 7 of those parts (unverified for shipping chips).

Revision-dependent behaviour used by the drivers:

| Condition | Effect |
|-----------|--------|
| 7.1, rev >= 6 | CSD CFG4 takes the number of batches, not batches minus 1 (section 11.7) |
| 7.1, rev >= 7, or rev 6 with compat_rev >= 4 | QPU float unpack "max0" available |
| 4.5.7 and later | QPU unpack "sat"/"nsat" available (no shipping part is known to be 4.5) |
| 7.1, rev >= 10 (BCM2712 D0, 7.1.10) | GL Shader State Record "Draw Index" variant and the draw index uniform |
| 4.3.18 and later | GFXH-1461 fixed (section 16) |
| v <= 42 | the shader record needs default attribute values |

### Capabilities that differ between 4.2 and 7.1

| Item | 4.2 | 7.1 |
|------|-----|-----|
| Render targets | 4 | 8 |
| Maximum framebuffer and clip size | 4096 | 7680 |
| Tile sizes | chosen from the RT count, bpp, MSAA | chosen from the total colour bpp; log2 width/height set explicitly in the config packets |
| Accumulators in the QPU | r0-r5 | none (rf0 takes r5's role) |
| SFU | magic register writes | add-ALU opcodes |
| Clipper XY granularity | 256 | 64 |
| CLE readahead | 256 bytes | 1024 bytes |
| TFU registers | hub 0x400 | hub 0x700, adds IOC (output configuration) |
| CSD registers | core 0x904.. | core 0x930.., adds CFG7 |
| GMP registers | core 0x800 | hub 0x600 |
| SMS block | no | yes |
| Performance counter select width | 7 bits | 8 bits |

---

## 2. Sources

All paths are relative to the tree roots given in [README.md](../README.md) (Mesa 3a97c266, Linux 21eda3ea).

Linux:

- `drivers/gpu/drm/v3d/v3d_regs.h`: register offsets and fields.
- `drivers/gpu/drm/v3d/v3d_drv.c`, `v3d_drv.h`: probe, identification, GET_PARAM, SMS state values.
- `drivers/gpu/drm/v3d/v3d_power.c`: runtime suspend and resume, SMS power-on and power-off.
- `drivers/gpu/drm/v3d/v3d_gem.c`: reset, cache maintenance, SMS reset, GCA and bridge sequences, AXI idling, hardware
  init, page table allocation.
- `drivers/gpu/drm/v3d/v3d_mmu.c`: page table format and MMU programming.
- `drivers/gpu/drm/v3d/v3d_bo.c`: buffer objects and their address-space placement.
- `drivers/gpu/drm/v3d/v3d_irq.c`: interrupt handling, binner overflow memory, MMU fault decoding.
- `drivers/gpu/drm/v3d/v3d_sched.c`: job queues, job start sequences, timeouts, CPU jobs.
- `drivers/gpu/drm/v3d/v3d_submit.c`: submission ioctls and their validation.
- `drivers/gpu/drm/v3d/v3d_perfmon.c`: performance counters.
- `drivers/gpu/drm/v3d/v3d_debugfs.c`, `v3d_sysfs.c`: debug interfaces.
- `include/uapi/drm/v3d_drm.h`: the user interface.
- `Documentation/devicetree/bindings/gpu/brcm,bcm-v3d.yaml`: the binding.
- `drivers/pmdomain/bcm/bcm2835-power.c`, `drivers/mfd/bcm2835-pm.c`: the PM block power domain and reset, and how its
  register windows are found (and `include/dt-bindings/soc/bcm2835-pm.h`).
- `arch/arm/boot/dts/broadcom/bcm2711.dtsi`, `bcm2711-rpi.dtsi`, `arch/arm64/boot/dts/broadcom/bcm2712.dtsi`,
  `bcm2712-rpi-5-b-base.dtsi`: the Raspberry Pi device nodes.

Mesa:

- `src/broadcom/cle/v3d_packet.xml`, `gen_pack_header.py`: control list packets and structures (the Packets companion).
- `src/broadcom/qpu/qpu_instr.h`, `qpu_instr.c`, `qpu_pack.c`: QPU encoding (the Qpu companion).
- `src/broadcom/common/v3d_device_info.c/.h`, `v3d_limits.h`, `v3d_util.c/.h`, `v3d_tiling.c/.h`, `v3d_tfu.h`, `v3d_csd.h`:
  version detection, limits, tile-size choice, tile allocation sizing, image layouts, TFU and CSD field definitions.
- `src/broadcom/compiler/qpu_validate.c`, `qpu_schedule.c`, `nir_to_vir.c`, `v3d_tex.c`, `vir.c`: instruction restrictions,
  shader payloads, TMU and TLB access, VPM configuration.
- `src/broadcom/simulator/v3dx_simulator.c`: a compact view of the register-level job submission (cache flushes, TFU, CSD,
  CL) as done against Broadcom's simulator.
- `src/gallium/drivers/v3d/v3dx_rcl.c`, `v3dx_draw.c`, `v3dx_job.c`, `v3d_job.c`, `v3d_resource.c`, `v3d_screen.h`,
  `v3dx_tfu.c`, `v3d_program.c`: control list construction, resource layout, TFU jobs, compute dispatch.
- `src/broadcom/vulkan/v3dv_pass.c`, `v3dvx_cmd_buffer.c`, `v3dvx_meta_common.c`: the Vulkan driver's errata
  workarounds (GFXH-930, 1461, 1602, 1689, 1742, 1918).
- `include/drm-uapi/v3d_drm.h`: Mesa's copy of the uAPI, one parameter ahead of the Linux tree used (section 17).

---

## 3. Hardware overview

```
                 +------------------------------- hub -------------------------------+
   AXI master <--+  MMU (TLB, page-table walker)   GMP   L3C/GCA (3.3)   TFU   SMS (7.1)|
                 +--------------------------------------+-----------------------------+
                                                        |
                 +---------------------------- core 0 --+-----------------------------+
                 |  CLE: control thread 0 (binning) and control thread 1 (rendering)  |
                 |  PTB: primitive tile binner (writes tile lists into tile alloc)    |
                 |  VCD/VPM: vertex fetch and vertex memory     CSD: compute dispatch |
                 |  PSE/FEP: setup and front end    TLB: tile buffer (colour, depth)  |
                 |  Slices (NSLC): QUPS QPUs each, instruction cache (ICC),           |
                 |    uniform cache (UCC), TMUs with L1 texture cache (TDCCS, TVCCS)  |
                 |  L2T: texture/general-memory level 2 cache                         |
                 +---------------------------------------------------------------------+
```

- The hub is shared by all cores: identification, the MMU, the GMP (a memory protection unit; Linux leaves it in its
  "allow everything" state), the TFU, the L3 cache controller on 3.3 (GCA), the SMS power sequencer on 7.1, and the hub
  interrupt (MMU faults, TFU completion).
- A core has two control list executors (CLE threads): thread 0 runs the binning control list (BCL), thread 1 the rendering
  control list (RCL). The binner (PTB) runs vertex/coordinate shaders, clips and bins primitives, and appends per-tile
  primitive lists to the tile allocation buffer. The renderer then walks the tiles, loads the tile buffer (TLB) from memory,
  replays each tile's list through vertex and fragment shading, and stores the tile back.
- The CSD launches compute shader workgroups directly on the QPUs, without the CLE.
- Memory accesses from all clients (CLE, PTB, PSE, TLB, L2T, TFU, CSD, GMP, MMU walker) go through the MMU, which translates
  the 32-bit GPU virtual address to a physical address of up to 30 + PA_WIDTH bits. There is no other address translation and
  no IOMMU in front of V3D on these SoCs in the sources.
- Caches: per-slice instruction (ICC) and uniform (UCC) caches and TMU L1 caches (TDCCS data, TVCCS vertex), the shared L2T
  (texture and general memory, the only cache holding dirty data written by shaders, through the TMU write combiner), and on
  3.3 the GCA L3 cache. None is coherent with the CPU; the driver invalidates them before each job and cleans the L2T after
  jobs that write through the TMU (section 10.5).

---

## 4. Bus resources

| Resource | 3.3 | 4.1 | 4.2 | 7.1 |
|----------|-----|-----|-----|-----|
| Hub window | yes | yes | 16 KiB | 16 KiB |
| Core 0 window | yes | yes | 16 KiB | 24 KiB |
| GCA window | yes | - | - | - |
| Bridge window | if no reset controller | if no reset controller | - | - |
| SMS window | - | - | - | 0x700 bytes |
| Interrupts | hub + core | hub + core | one shared line | hub + core |
| Clock | optional | optional | firmware clock 5 | firmware clock 5 |
| Reset | bridge | bridge | PM block reset 0 | PM block reset 0 |
| Power domain | - | - | PM GRAFX_V3D | PM GRAFX_V3D |

### DMA addressing

- The GPU sees memory only through its MMU (section 9). The physical address width the MMU can emit is
  30 + MMU_DEBUG_INFO.PA_WIDTH bits; Linux sets the device's DMA mask to that and the maximum segment size to unlimited.
- The page table itself and the 4 KiB scratch page are given to the hardware by physical address shifted right by 12, and
  PTEs hold 24-bit page frame numbers, so all memory the GPU maps must lie below 2^36 bytes (64 GiB).

### Power domain and reset on the Raspberry Pi

The PM block (Linux `bcm2835-power`) provides both the power domain `BCM2835_POWER_DOMAIN_GRAFX_V3D` and the reset
`BCM2835_RESET_V3D`.

| SoC | PM node | Windows |
|-----|---------|---------|
| BCM2711 | `watchdog@7e100000` | pm 0x7e100000 size 0x114, asb 0x7e00a000 size 0x24, rpivid_asb 0x7ec11000 size 0x20 |
| BCM2712 | `watchdog@7d200000` (ARM 0x10_7d200000) | pm 0x7d200000 size 0x604; no ASB window |

PM registers are written with the password 0x5a000000 ORed into bits 31:24 of every write. The GRAFX domain register is PM_GRAFX
at 0x10c (0x304 on BCM2712); bit 6 of it is V3DRSTN, the V3D reset (1 = running). The AXI slave bridge (ASB) registers for V3D
are ASB_V3D_S_CTRL at 0x08 and ASB_V3D_M_CTRL at 0x0c, with REQ_STOP in bit 0 and ACK in bit 1; on BCM2711 the V3D ASB registers
are in the `rpivid_asb` window, and the ASB block's identity register at 0x20 must read 0x62726467 (the ASCII letters "brdg")
before it is used. BCM2712 has no ASB window; Linux passes no ASB registers for it, so its domain sequence skips the bridge
steps. On BCM2711 the power switch itself is handled by the firmware, so the driver's domain-on sequence skips the GRAFX
power-up part and performs only the V3D sub-domain steps (section 15).

---

## 5. Register reference

Registers are 32 bits wide and accessed with 32-bit loads and stores. "RW" means the driver reads and writes it, "W" that the
driver only writes it, "R" only reads it; the hardware access mode beyond what the driver does is not documented in the sources.

### 5.1 Hub registers (hub window)

| Offset | Name | Access | Fields and use |
|--------|------|--------|----------------|
| 0x000 | AXICFG | W | MAX_LEN (3:0): maximum AXI burst length. Written 0xf after a bridge reset on bridge major revision 2 (GFXH-1383, section 16) |
| 0x004 | UIFCFG | R | UIF configuration; exposed to user space as a parameter; layout not documented (Mesa assumes 8 banks, 4 KiB pages and XOR value 0x10, section 9.5). Linux reads 0x004 on every version, but Mesa's 7.1 simulator answers this parameter from HUB IDENT0 instead, which suggests UIFCFG is not at 0x004 on 7.1 (unverified). Neither Mesa driver reads the parameter |
| 0x008 | IDENT0 | R | Read by debugfs only; layout not documented |
| 0x00c | IDENT1 | R | Section 1 |
| 0x010 | IDENT2 | R | Section 1 |
| 0x014 | IDENT3 | R | Section 1 |
| 0x050 | INT_STS | R | Pending hub interrupts (section 14) |
| 0x054 | INT_SET | W | Raise interrupts (not used by Linux) |
| 0x058 | INT_CLR | W | Write 1 to clear |
| 0x05c | INT_MSK_STS | R | Current mask (1 = masked) |
| 0x060 | INT_MSK_SET | W | Write 1 to mask |
| 0x064 | INT_MSK_CLR | W | Write 1 to unmask |

Hub interrupt bits: TFUF (0) TFU FIFO (unverified meaning; never enabled), TFUC (1) TFU job complete, MSO (2), MMU_CAP (3)
address cap exceeded, MMU_PTI (4) invalid PTE, MMU_WRV (5) write to a read-only page, GMPV (6) GMP violation on 7.1 only.

### 5.2 TFU registers (hub window)

| Register | v < 71 | 7.1 | Fields |
|----------|--------|-----|--------|
| CS | 0x400 | 0x700 | TFURST (31) reset; CVTCT (23:16) count of completed conversions (polled by Mesa's simulator path); NFREE (13:8) free FIFO entries; BUSY (0) |
| SU | 0x404 | 0x704 | FINTTHR (13:8) interrupt threshold, CRCCHAIN (4), CRC (3), THROTTLE (1:0) (not written by Linux) |
| ICFG | 0x408 | 0x708 | Input configuration; IOC (0) interrupt on completion. Writing ICFG starts the job |
| IIA | 0x40c | 0x70c | Input image address (GPU virtual) |
| ICA | 0x410 | 0x710 | Input chroma address (planar YUV) |
| IIS | 0x414 | 0x714 | Input image stride |
| IUA | 0x418 | 0x718 | Input second chroma address |
| IOC | - | 0x71c | Output configuration (7.1) |
| IOA | 0x41c | 0x720 | Output address, plus format bits on 4.x |
| IOS | 0x420 | 0x724 | Output size: height (31:16), width (15:0) |
| COEF0 | 0x424 | 0x728 | Colour conversion coefficient 0; on 4.x bit 31 USECOEF enables COEF1-3 |
| COEF1-3 | 0x428-0x430 | 0x72c-0x734 | Coefficients 1-3 |
| CRC | 0x434 (4.x) | - | Output CRC (not used) |
| CCOL0-3 | - | not in the Linux tree | Constant colour for the 7.1 constant-colour input format (Mesa simulator only, offsets unknown) |

Field layouts of ICFG, IOA and IOC are in section 11.8.

### 5.3 MMU registers (hub window)

| Offset | Name | Fields and use |
|--------|------|----------------|
| 0x1000 | MMUC_CONTROL | MMU cache (the page-table walker's cache) control: ENABLE (0), FLUSH (1) start a flush, FLUSHING (2) flush in progress, CLEAR (3 on v < 71, 11 on 7.1) |
| 0x1200 | MMU_CTL | ENABLE (0); TLB_STATS_ENABLE (1); TLB_CLEAR (2) start a TLB clear; TLB_STATS_CLEAR (3); TLB_CLEARING (7) clear in progress; WRITE_VIOLATION group: EXCEPTION (9), INT (10), ABORT (11), status (12); PT_INVALID group: ENABLE (16), EXCEPTION (17), INT (18), ABORT (19), status (20); CAP_EXCEEDED group: EXCEPTION (24), INT (25), ABORT (26), status (27). Writing the register back with its own value clears the latched fault |
| 0x1204 | MMU_PT_PA_BASE | Physical address of the page table, shifted right by 12 |
| 0x1208 | MMU_HIT | TLB hit counter |
| 0x120c | MMU_MISSES | TLB miss counter |
| 0x1210 | MMU_STALLS | Stall counter |
| 0x1214 | MMU_ADDR_CAP | ENABLE (31); MPAGE (11:0) highest allowed address, in units of 1 MiB (unverified unit; Linux does not use it) |
| 0x1218 | MMU_SHOOT_DOWN | SHOOTING (29) busy, SHOOT (28) start, PAGE (27:0) page to invalidate (not used by Linux) |
| 0x121c | MMU_BYPASS_START | Start of a range that bypasses translation (not used) |
| 0x1220 | MMU_BYPASS_END | End of that range |
| 0x122c | MMU_VIO_ID | AXI ID of the client that faulted (section 14) |
| 0x1230 | MMU_ILLEGAL_ADDR | ENABLE (31); bits below: page frame of the page that faulting accesses are redirected to |
| 0x1234 | MMU_VIO_ADDR | Faulting virtual address, shifted right by (va_width - 32) |
| 0x1238 | MMU_DEBUG_INFO | VERSION (3:0), VA_WIDTH (7:4): virtual address bits = 30 + VA_WIDTH, PA_WIDTH (11:8): physical address bits = 30 + PA_WIDTH |

### 5.4 GCA registers (V3D 3.3, gca window)

| Offset | Name | Fields and use |
|--------|------|----------------|
| 0x00c | CACHE_CTRL | FLUSH (0): set to invalidate the L3 cache; on parts before 3.3 the bit must be cleared again afterwards |
| 0x0b0 | SAFE_SHUTDOWN | EN (0): request a safe shutdown before reset |
| 0x0b4 | SAFE_SHUTDOWN_ACK | Reads 3 (both acknowledge bits) when the shutdown is safe |

### 5.5 Bridge registers (V3D 3.3 and 4.1 without a reset controller, bridge window)

| Offset | Name | Fields and use |
|--------|------|----------------|
| 0x000 | REVISION | MAJOR (15:8), MINOR (7:0) |
| 0x008 | SW_INIT_0 | V3D_CLK_108_SW_INIT (0): reset for bridge major revision 2 (BCM7268) |
| 0x00c | SW_INIT_1 | V3D_CLK_108_SW_INIT (0): reset for bridge major revision 7 (BCM7278) |

### 5.6 SMS registers (V3D 7.1, sms window)

Two control/status registers with the same layout: REE_CS at 0x000 (the normal-world view) and TEE_CS at 0x400 (the secure-world
view, which Linux also writes).

| Bits | Field | Meaning |
|------|-------|---------|
| 31 | INTERRUPT | (unverified meaning) |
| 30 | POWER_OFF | Request power off |
| 29 | CLEAR_POWER_OFF | Request power on |
| 28 | LOCK | (unverified) |
| 27 | CLEAR_LOCK | (unverified) |
| 26 / 25 | SVP_MODE_EXIT / CLEAR_SVP_MODE_EXIT | Secure video path mode control (unverified) |
| 24 / 23 | SVP_MODE_ENTER / CLEAR_SVP_MODE_ENTER | (unverified) |
| 22 | THEIR_MODE_EXIT | (unverified) |
| 21 | THEIR_MODE_ENTER | (unverified) |
| 20 / 19 | OUR_MODE_EXIT / CLEAR_OUR_MODE_EXIT | (unverified) |
| 16:10 | SEQ_PC | Sequencer program counter |
| 9:8 | HUBCORE_STATUS | (unverified) |
| 7:6 | NEW_MODE | (unverified) |
| 5:4 | OLD_MODE | (unverified) |
| 3:0 | STATE | 0x0 idle, 0xa isolating for reset, 0xb resetting, 0xc isolating for power off, 0xd powered off. Writing 0x4 to this field of REE_CS requests a reset |

### 5.7 Core control registers (core window)

| Offset | Name | Access | Fields and use |
|--------|------|--------|----------------|
| 0x000 | IDENT0 | R | Section 1 |
| 0x004 | IDENT1 | R | Section 1 |
| 0x008 | IDENT2 | R | Section 1 |
| 0x018 | MISCCFG | W | OVRTMUOUT (0): set at init on v < 41; QRMAXCNT (3:1) (unverified meaning, not written) |
| 0x020 | L2CACTL | W | L2C cache for parts before 3.3 only: L2CENA (0), L2CDIS (1), L2CCLR (2). Not present on supported parts |
| 0x024 | SLCACTL | W | Slice cache invalidation: ICC (3:0) instruction caches, UCC (11:8) uniform caches, TDCCS (19:16) TMU data caches, TVCCS (27:24) TMU vertex caches; one bit per slice, write 1 to invalidate. Linux writes 0x0f0f0f0f |
| 0x030 | L2TCACTL | RW | L2TFLS (0) start an L2T flush / busy; L2TFLM (2:1) flush mode: 0 flush (invalidate everything), 1 clear (drop dirty lines without writing back), 2 clean (write back dirty lines, keep them); TMUWCF (8) flush the TMU write combiner / busy |
| 0x034 | L2TFLSTA | W | Start address of the L2T flush range (0 = everything) |
| 0x038 | L2TFLEND | W | End address of the flush range (written 0xffffffff at init) |
| 0x050 | INT_STS | R | Pending core interrupts (section 14) |
| 0x054 | INT_SET | W | Raise |
| 0x058 | INT_CLR | W | Write 1 to clear |
| 0x05c | INT_MSK_STS | R | Mask state |
| 0x060 | INT_MSK_SET | W | Mask |
| 0x064 | INT_MSK_CLR | W | Unmask |

Core interrupt bits:

| Bit (v < 71) | Bit (7.1) | Name | Meaning |
|--------------|-----------|------|---------|
| 0 | 0 | FRDONE | Render (control thread 1) frame done |
| 1 | 1 | FLDONE | Bin (control thread 0) flush done: the binning list finished. From 4.1 it is held back while an out-of-memory condition is pending |
| 2 | 2 | OUTOMEM | The binner needs more tile allocation memory (edge-triggered) |
| 3 | 3 | SPILLUSE | (unverified meaning, never enabled) |
| 4 | 4 | TRFB | (unverified, never enabled) |
| 5 | - | GMPV | GMP violation (v < 71; on 7.1 it is a hub interrupt) |
| 6 | 5 | PCTR | Performance counter interrupt (never enabled) |
| 7 | 6 | CSDDONE | Compute dispatch done |
| 27:16 | 27:16 | QPU | Per-QPU interrupts (never enabled) |

### 5.8 Control list executor (core window)

| Offset | Name | Fields and use |
|--------|------|----------------|
| 0x100 / 0x104 | CT0CS / CT1CS | Control and status of thread 0 / 1 (fields not documented in the sources; debug use only) |
| 0x108 / 0x10c | CT0EA / CT1EA | Current end address |
| 0x110 / 0x114 | CT0CA / CT1CA | Current address: the hang detector compares it between timeouts |
| 0x118 / 0x11c | CT0RA / CT1RA | Return address (sub-list) |
| 0x120 / 0x124 | CT0LC / CT1LC | List counter (unverified meaning) |
| 0x128 / 0x12c | CT0PC / CT1PC | Primitive counter (unverified meaning) |
| 0x130 | PCS | Pipeline control and status (unverified) |
| 0x134 | BFC | Binning flush count: Mesa's simulator path polls field BMFCT (layout unknown) for bin completion |
| 0x138 | RFC | Render frame count: field RMFCT is polled for render completion (layout unknown) |
| 0x13c | TFBC | Transform feedback buffer count (unverified) |
| 0x140 | TFIT | (unverified) |
| 0x144 | CT1CFG | Render thread configuration (unverified) |
| 0x148 | CT1TILECT | Render tile count (unverified) |
| 0x14c | CT1TSKIP | (unverified) |
| 0x150 | CT1PTCT | (unverified) |
| 0x154 / 0x158 | CT0SYNC / CT1SYNC | (unverified) |
| 0x15c | CT0QTS | Tile state data array address for the next bin job; bit 1 ENABLE marks the value valid. Written as address OR ENABLE |
| 0x160 / 0x164 | CT0QBA / CT1QBA | Queued list start address for thread 0 / 1 |
| 0x168 / 0x16c | CT0QEA / CT1QEA | Queued list end address: writing it queues the list and starts the thread |
| 0x170 | CT0QMA | Tile allocation memory address for the next bin job |
| 0x174 | CT0QMS | Tile allocation memory size in bytes |
| 0x178 | CT1QCFG | Queued render-thread configuration, not written by Linux (it is left at its reset value). ETFILT (7): skip tiles that received no primitives entirely; ETPROC (6): together with ETFILT, write only the clear colour to tiles without primitives (both meanings from Linux's header). MCDIS (0) and ETSFLUSH (1): meanings unverified |

The registers named "Q" are a one-deep queue in front of the running list: the driver programs the queued address registers and
the write to CTnQEA hands the list over.

### 5.9 Primitive tile binner (core window)

| Offset | Name | Fields and use |
|--------|------|----------------|
| 0x300 | BPCA | Current pool address (unverified) |
| 0x304 | BPCS | Current pool size remaining (unverified) |
| 0x308 | BPOA | Overflow pool address: written with a new block when OUTOMEM fires |
| 0x30c | BPOS | Overflow pool size in bytes; written 0 before each bin job, and the size of the new block after BPOA |
| 0x310 | BXCF | CLIPDISA (0) disable clipping, RWORDERDISA (1) disable read/write ordering (not written by Linux) |

### 5.10 Performance counters (core window)

| Offset | 3.3 | 4.x and 7.1 |
|--------|-----|-------------|
| 0x650 | - | PCTR_EN: one enable bit per counter |
| 0x654 | - | PCTR_CLR: write 1 to zero a counter |
| 0x658 | OVERFLOW | OVERFLOW: write 1 to clear a counter's overflow |
| 0x660-0x67c | PCTRS15 at 0x660 | PCTR_SRC_0_3 ... PCTR_SRC_28_31: four source selects per register, bytes 0-3; the select is bits 6:0 of each byte on 4.x and the whole byte on 7.1 |
| 0x670 | PCTR_CLR | - |
| 0x674 | PCTR_EN (bit 31 ENABLE) | - |
| 0x684.. | PCTRS0-14 (source selects, one per register) | - |
| 0x680 + 4n | PCTR n value (n = 0..31) | PCTR n value |

The source numbers are listed in [VideoCoreVIandVII.Tables.md](VideoCoreVIandVII.Tables.md). The clock cycle source is 32 on 4.2
and 0 on 7.1. Linux exposes counters only from 4.2 on (3.3 and 4.1 report 0 counters). The 3.3 column comes from register
names in Linux's header that no code uses (unverified).

Use: write the source registers (counter n's source in byte n mod 4 of SRC register n / 4), then PCTR_EN = mask,
PCTR_CLR = mask, OVERFLOW = mask, where mask has one bit per counter in use. To read, add PCTR n to a 64-bit software
total and write PCTR_CLR = mask; to stop, PCTR_EN = 0. The hardware counters are 32 bits wide, so read them often
enough (Linux reads them at the end of every job).

### 5.11 GMP (memory protection)

| Register | v < 71 (core window) | 7.1 (hub window) | Fields |
|----------|----------------------|------------------|--------|
| STATUS | 0x800 | 0x600 | VIO (0) violation, INVPROT (1), CNTOVF (2), CFG_BUSY (3), RD_ACTIVE (4), WR_ACTIVE (5), RD_COUNT (22:16) outstanding reads, WR_COUNT (30:24) outstanding writes, GMPRST (31) |
| CFG | 0x804 | 0x604 | PROT_ENABLE (0), STOP_REQ (1) stop issuing AXI transactions, LBURSTEN (3); PGCRSEN is named but its bit is not given |
| VIO_ADDR | 0x808 | 0x608 | Address of the violation |
| VIO_TYPE | 0x80c | - | Violation type |
| TABLE_ADDR | 0x810 | - | Protection table address |
| CLEAR_LOAD | 0x814 | - | Write to load the table, clearing old state |
| PRESERVE_LOAD | 0x818 | - | Load preserving state |
| VALID_LINES | 0x820 | - | (unverified) |

Linux uses only STOP_REQ and the counters, to quiesce AXI before suspend. Mesa's simulator path enables protection
(CFG = PROT_ENABLE), writes TABLE_ADDR and CLEAR_LOAD = ~0 and waits for CFG_BUSY to clear before each job; the table format is
not documented, so the GMP is left unprogrammed here (Open gaps). Linux's notes state the intended use: masking, at
128 KiB granularity, which parts of the shared GPU address space a given client's jobs may touch (unverified, never
implemented), and that the TFU's accesses do not pass through the GMP.

### 5.12 Compute shader dispatch (core window)

| Register | v < 71 | 7.1 | Fields |
|----------|--------|-----|--------|
| STATUS | 0x900 | 0x900 | HAVE_QUEUED (0), HAVE_CURRENT (1), NUM_ACTIVE (3:2), NUM_COMPLETED (11:4) count of completed dispatches (wraps) |
| QUEUED_CFG0 | 0x904 | 0x930 | NUM_WGS_X (31:16), WG_X_OFFSET (15:0). Writing CFG0 queues the dispatch |
| QUEUED_CFG1 | 0x908 | 0x934 | NUM_WGS_Y (31:16), WG_Y_OFFSET (15:0) |
| QUEUED_CFG2 | 0x90c | 0x938 | NUM_WGS_Z (31:16), WG_Z_OFFSET (15:0) |
| QUEUED_CFG3 | 0x910 | 0x93c | WG_SIZE (7:0), WGS_PER_SG (11:8) (0 means 16), BATCHES_PER_SG_M1 (19:12), MAX_SG_ID (25:20), OVERLAP_WITH_PREV (26) |
| QUEUED_CFG4 | 0x914 | 0x940 | Number of 16-lane batches minus 1 (7.1 rev 6 and later: the number itself) |
| QUEUED_CFG5 | 0x918 | 0x944 | Shader code address; THREADING (0) 4 threads, SINGLE_SEG (1), PROPAGATE_NANS (2) |
| QUEUED_CFG6 | 0x91c | 0x948 | Uniform stream address (4-byte aligned) |
| QUEUED_CFG7 | - | 0x94c | Not documented; Linux and Mesa write 0 before CFG0 |
| CURRENT_CFG0-6 | 0x920-0x938 | 0x958-0x970 | The running dispatch's configuration; CURRENT_CFG4 counts down and the hang detector compares it |
| CURRENT_CFG7 | - | 0x974 | |
| CURRENT_ID0 | 0x93c | 0x978 | L_IDX (7:0), WG_IN_SG (11:8), WG_X (31:16) of the dispatch in progress |
| CURRENT_ID1 | 0x940 | 0x97c | WG_Y (15:0), WG_Z (31:16) |

### 5.13 Error and debug registers (core window)

| Offset | Name | Fields |
|--------|------|--------|
| 0xf04 | ERR_FDBGO | Front-end debug (unverified) |
| 0xf08 | ERR_FDBGB | (unverified) |
| 0xf0c | ERR_FDBGR | (unverified) |
| 0xf10 | ERR_FDBGS | Front-end stall/valid status: EZTEST_IP_QSTALL (0), EZTEST_IP_PRSTALL (1), EZTEST_IP_VLFSTALL (2), EZTEST_QSTALL (3), EZTEST_VLF_OKNOVALID (4), EZTEST_QREADY (5), EZTEST_PASS (6), EZTEST_ANYQVALID (7), QXYF_FIFO_OP_LAST (11), QXYF_FIFO_OP_VALID (12), EZREQ_FIFO_OP_VALID (13), XYNRM_IP_STALL (14), DEPTHO_FIFO_IP_STALL (16), INTERPZ_IP_STALL (17) |
| 0xf20 | ERR_STAT | Error status, logged on a hang: VPAEABB (0), VPAERGS (1), VPAEBRGL (2), VPAERRGL (3), VPMEWR (4), VPMERR (5), VPMERNA (6), VPMEWNA (7), VPMEFNA (8), VPMEAS (9), VDWE (10), VCDE (11), VCDI (12), VCMRE (13), VCMBE (14), L2CARE (15) (VPA/VPM/VCD/VCM errors; individual meanings unverified) |

---

## 6. Access patterns

- Every register is a plain 32-bit MMIO word in one of the windows; there is no indexed or mailbox access to V3D itself.
- The hub and core windows are only accessible while the device is powered and clocked (section 15). Linux takes a runtime PM
  reference around every register access from ioctls (GET_PARAM reading identification registers, debugfs) and every job.
- Interrupt status registers are write-1-to-clear. The mask registers use separate set and clear addresses, so mask changes
  need no read-modify-write.
- MMU_CTL contains write-1-to-start bits (TLB_CLEAR) and latched fault status bits; Linux uses read-modify-write to start a TLB
  clear and writes the register back with its own value to acknowledge a fault.
- L2TCACTL must be written with care: writing 0 to a busy bit or changing the mode while a flush is in flight corrupts the flush
  in progress (GFXH-1897). Always wait for the previous flush to finish before writing it again (section 10.5).
- Control list and CSD starts are "queue" writes: the job begins on the write of the last register (CTnQEA, CSD QUEUED_CFG0,
  TFU ICFG), so all other registers of the job must be written before it.
- The PM block and ASB registers are outside V3D (section 4) and use the 0x5a000000 password on every write.
- On the Raspberry Pi, V3D's clock is owned by the VideoCore firmware and set through the mailbox property interface (firmware
  clock id 5; see [VideoCoreIV.md](VideoCoreIV.md), section 8).

---

## 7. Initialization

### 7.1 Probe

The order the Linux driver uses, which a new driver can follow as is:

1. Map the `hub` and `core0` windows. On 7.1 also map `sms`; below 4.1 also map `gca`.
2. Get the optional reset line. If there is none, map the `bridge` window (3.3 and 4.1 set-top-box parts). Get the
   optional clock.
3. Set up the interrupt handlers (section 14) without enabling sources yet, and the performance monitor state.
4. Allocate a 4 KiB page for the MMU's illegal-address redirect (the "scratch page"), physically contiguous and below the
   36-bit PTE limit.
5. Allocate the 4 MiB page table (one 32-bit PTE for each 4 KiB page of the 4 GiB GPU address space), physically
   contiguous, write-combined, zeroed. Set up the virtual address allocator over pages 1 to 1048575; page 0 is never
   handed out, because several hardware fields treat address 0 as "disabled" (for example the Occlusion Query Counter
   address), and so an access to GPU address 0 always faults (and lands on the scratch page).
6. Power the device up: enable runtime power management and resume it. Resume (section 15) switches the clock on,
   brings the SMS out of power-off on 7.1, writes the invariant hardware state, loads the page table and enables
   interrupts.
7. Read MMU_DEBUG_INFO: set the DMA mask to 30 + PA_WIDTH bits and note va_width = 30 + VA_WIDTH (used to decode
   MMU_VIO_ADDR).
8. Read HUB_IDENT1 and compute the version TVER * 10 + REV; compare it with the version the compatible implies.
9. Read NCORES from HUB_IDENT1 (only core 0 is driven) and IPREV from HUB_IDENT3.
10. Set the runtime-suspend delay (Linux uses 50 ms of idleness), register the device, then let it autosuspend.

Linux programs the core interrupt registers in a loop over the number of cores, but it reads NCORES only in step 9,
after the first resume in step 6 has already run that loop with a core count of 0. The core interrupt mask is
therefore first programmed on the next resume (or a GPU reset). A new driver should read HUB_IDENT1.NCORES (or simply
assume core 0) before it enables interrupts.

### 7.2 Invariant hardware state

Written at resume and after every reset, because a reset or power-off loses it:

| Step | Register | Value | Why |
|------|----------|-------|-----|
| 1 | MISCCFG (v < 41 only) | OVRTMUOUT | The TMU output type comes from the sampler's configuration instead of a default chosen by the texture type |
| 2 | L2TFLSTA | 0 | L2T flushes always cover the whole address space |
| 3 | L2TFLEND | 0xffffffff | |

### 7.3 MMU bring-up

After every resume and reset (the MMU registers do not survive either):

1. MMU_PT_PA_BASE = page table physical address >> 12.
2. MMU_CTL = ENABLE | PT_INVALID_ENABLE | PT_INVALID_ABORT | PT_INVALID_INT | WRITE_VIOLATION_ABORT |
   WRITE_VIOLATION_INT | CAP_EXCEEDED_ABORT | CAP_EXCEEDED_INT.
3. MMU_ILLEGAL_ADDR = (scratch page physical address >> 12) | ENABLE (bit 31).
4. MMUC_CONTROL = ENABLE.
5. Flush the MMU caches and the TLB (section 9.3).

The "abort" bits make the faulting client's transaction complete without touching memory (reads see the scratch page);
the "int" bits raise the hub interrupt. Linux does not set the EXCEPTION bits (their effect is not documented).

### 7.4 Interrupts

Clear any pending status in both blocks, then mask everything except the sources the driver handles (section 14):
INT_MSK_SET = ~sources, INT_MSK_CLR = sources, for the core block and the hub block.

### 7.5 Nothing else

There is no firmware to load into V3D, no microcode, no ring buffer to set up and no context to create. After 7.1-7.4
the device accepts jobs (section 10). V3D's own clock rate is set by whoever owns the clock (on the Raspberry Pi, the
VideoCore firmware, section 8).

---

## 8. Firmware

V3D runs no firmware of its own: control lists and shaders are fetched by fixed-function hardware, and QPU code is
supplied by the driver per job.

On the Raspberry Pi the VideoCore firmware still owns:

- the V3D clock. The device tree gives V3D firmware clock 5 (the firmware's V3D clock id) through the
  `raspberrypi,firmware-clocks` provider, which uses the mailbox property interface: get/set clock rate, get max/min
  rate, enable/disable. The message format and the tags are those described in [VideoCoreIV.md](VideoCoreIV.md),
  section 8 ("Mailbox property protocol"). The actual rates on the Pi 4 and Pi 5 are set by the firmware's
  configuration and are not in the sources (Open gaps); Linux's `measure_clock` debugfs file measures it (section 17.6).
- on BCM2711, the GRAFX power island switch. The PM block driver skips its own power-switch sequence on that chip and
  only handles the V3D reset and the AXI bridge (section 15).

The PM block on BCM2711 is also driven through the clock id 5 provider for the domain's clock: before the V3D domain is
brought up the PM driver briefly enables the V3D clock so that the reset can propagate (section 15).

---

## 9. Memory management

### 9.1 Address spaces

- The GPU sees a single 32-bit (4 GiB) virtual address space, shared by all clients and all processes. Linux does not
  give each process its own page table: every buffer object is mapped once, at creation, at a unique GPU address, and
  stays mapped until it is freed. Isolation between processes therefore rests on the kernel only accepting jobs that
  name the buffers they use; addresses inside control lists and shaders are not checked (which is why the submit
  ioctls require DRM_AUTH, section 17).
- Every GPU access is translated, including the MMU's own page-table walks (which use physical addresses from
  MMU_PT_PA_BASE) and the TFU and CSD.
- MMU_DEBUG_INFO reports the virtual address width (30 + VA_WIDTH bits) and the physical width (30 + PA_WIDTH bits).
  The page table format limits both to 32 and 36 bits respectively (section 9.2).

### 9.2 Page table

- One level, 1M entries of 32 bits (4 MiB), physically contiguous; entry n maps GPU virtual page n (address n << 12).
- PTE format:

| Bits | Field | Meaning |
|------|-------|---------|
| 31 | SUPERPAGE | Entry belongs to a 1 MiB page |
| 30 | BIGPAGE | Entry belongs to a 64 KiB page |
| 29 | WRITEABLE | Writes allowed; a write to a page without it is a write violation |
| 28 | VALID | Entry valid; an access to an invalid entry is a PT_INVALID fault |
| 27:24 | - | Zero |
| 23:0 | PFN | Physical page frame number (physical address >> 12) |

- Big and super pages: the virtual page number and the PFN must both be aligned to the page size (16 or 256 entries),
  and every one of the 16 or 256 entries must be written, each with the size bit set and its own PFN (base PFN + i).
  The MMU can then use one TLB entry for the whole range. Linux uses them only when the buffer's memory is backed by
  huge pages (transparent huge pages enabled and the `super_pages` module parameter set), and then places buffers of
  1 MiB or more at 1 MiB-aligned GPU addresses and buffers of 64 KiB or more at 64 KiB-aligned addresses.
- An unmapped entry is 0 (not valid). Linux clears entries when a buffer is freed and flushes (section 9.3).
- The page table is written by the CPU with ordinary stores to write-combined memory; the MMU flush in 9.3 makes the
  hardware reread it. Linux does not add an explicit barrier beyond the uncached MMIO writes that follow (the MMIO
  write ordering of the CPU architecture is relied on).

### 9.3 MMU cache and TLB flush

After any change to the page table, and after loading MMU_PT_PA_BASE:

1. MMUC_CONTROL = FLUSH | ENABLE. Poll until FLUSHING (bit 2) reads 0; Linux gives up after 100 ms and reports an
   error.
2. MMU_CTL = MMU_CTL | TLB_CLEAR. Poll until TLB_CLEARING (bit 7) reads 0, again with a 100 ms limit.

Linux flushes everything every time; the single-page MMU_SHOOT_DOWN register is not used (its exact use is an open
gap). A flush is safe while jobs run: Linux flushes from the binner out-of-memory handler while a bin job is active.
When the device is powered down, Linux only updates the page table in memory and skips the flush; the resume path
reloads MMU_PT_PA_BASE and flushes anyway (section 7.3).

### 9.4 Buffer objects

- Linux allocates buffer objects from shmem (system memory, any physical pages), maps them in the GPU address space at
  creation and pins them. The GPU address is returned at creation (`create_bo.offset`) and can be queried later
  (`get_bo_offset`).
- Sizes are rounded up to the CPU page size (4 KiB on most Raspberry Pi 4 kernels; a Raspberry Pi 5 kernel built with
  16 KiB pages rounds to 16 KiB); the MMU itself always works in 4 KiB pages. The GPU address range is reserved for
  the buffer's whole lifetime, so an address is never reused while a buffer exists.
- When huge-page backing is available, Linux aligns the GPU address of buffers of 1 MiB or more to 1 MiB and of
  64 KiB or more to 64 KiB (so that super and big pages can be used, section 9.2); otherwise it aligns to 4 KiB.
- The CPU maps buffers write-combined through the DRM mmap offset (`mmap_bo`). There is no CPU cache maintenance call,
  because the CPU mapping bypasses the CPU caches; the GPU caches are handled per job (section 10.5).
- Buffers imported through dma-buf are mapped the same way (their pages are listed by the exporter).

### 9.5 Image layouts

Textures, render targets and TFU images use one of these layouts ("tiling" or memory formats). The layout is chosen by
the driver per mipmap level; the hardware is told it in the Texture Shader State (Packets companion), in the tile
load/store packets (`Memory Format` enumeration) and in the TFU's input and output format fields.

Terms:

- A **utile** is a 64-byte block of pixels, stored row-major inside. Its size in pixels depends on the bytes per
  pixel (cpp):

| cpp | Utile width x height |
|-----|----------------------|
| 1 | 8 x 8 |
| 2 | 8 x 4 |
| 4 | 4 x 4 |
| 8 | 4 x 2 |
| 16 | 2 x 2 |

- A **UIF block** (also "microblock" or "UB") is 2 x 2 utiles, 256 bytes: the top-left utile at +0, top-right at +64,
  bottom-left at +128, bottom-right at +192.
- A **UIF block row** is 4 UIF blocks (1024 bytes). The UIF memory model has 8 banks of 4 KiB pages; its page cache is
  8 x 4 KiB = 32 KiB, which is 32 UIF block rows.

Layouts:

| Layout | Memory format value | Address of pixel (x, y) |
|--------|---------------------|-------------------------|
| Raster | 0 | y * stride + x * cpp |
| Linear tile (LT) | 1 | Utiles in raster order, 64 bytes each. Mesa only uses LT when the level is at most one utile wide or one utile high, where the utile index is simply x / utile_w + y / utile_h |
| UB-linear, 1 column | 2 | UIF blocks in raster order, one block per row: 256 * (y / ub_h) + offset inside the block |
| UB-linear, 2 columns | 3 | UIF blocks in raster order, two per row: 256 * ((y / ub_h) * 2 + x / ub_w) + offset inside the block |
| UIF, no XOR | 4 | See below |
| UIF, XOR | 5 | See below |

UIF: let mb_x = x / ub_w, mb_y = y / ub_h and mb_h = (padded height in pixels) / ub_h. The image is cut into columns
four UIF blocks wide; each column is stored top to bottom, and inside a column the four blocks of a block row are
consecutive. The block index is

    block = (mb_x / 4) * (4 * mb_h) + (mb_x mod 4) + 4 * mb_y

With XOR, before computing the index, mb_y is XORed with 16 for blocks in odd columns ((mb_x / 4) odd). This moves odd
columns half a page cache away from even ones so that neighbouring columns use different banks. The byte offset is
256 * block plus the utile offset inside the block plus the pixel offset inside the utile.

How Mesa lays out a mipmapped image, which a compatible driver should copy (the TFU and the TMU expect it):

1. Mipmap levels are placed from the smallest at the lowest address to level 0 at the highest.
2. Levels 0 and 1 use the minified size of the image; levels 2 and above use the minified size of a power-of-two
   padded image, where the padding is computed at level 1 (for a level 0 width of 9 the level 1 padded width is 4, not
   8): pot = 2 * block * next_power_of_two(ceil(minify(dim, 1) / block)), with block the format's block width or
   height (1 for uncompressed formats), and level i >= 2 uses minify(pot, i). The depth of a 3D texture is padded the
   same way from level 1 on. 4x MSAA images are twice as wide and high. Sizes are then counted in format blocks.
3. Per level, for tiled images: if the level fits in one utile width or height, LT, aligned to utiles; else if it is at
   most one UIF block wide, UB-linear 1 column; else if at most two blocks wide, UB-linear 2 columns; else UIF, with the
   width aligned to 4 UIF blocks and the height to 1 UIF block plus a padding (below). Level 0 of a shared (scanout or
   exported) image and every MSAA image is always UIF.
4. UIF height padding (in UIF block rows): let r = height in block rows mod 32. If r is 0, no pad. If r < 6, no pad when
   the whole level has fewer than 32 block rows, else pad by 6 - r. If r > 26, pad by 32 - r. Otherwise no pad. A level
   whose padded height is a multiple of 32 block rows uses UIF XOR; any other UIF level uses UIF no-XOR. The pad (in UIF
   blocks) is what the Texture Shader State and the load/store packets call the "padded height" or "height in UB".
5. When level 1 is more than 4 UIF blocks wide and more than 26 UIF block rows high, its total size (all depth
   slices) is rounded up to 4 KiB before level 0 is placed after it. The hardware assumes this page alignment
   whenever level 1 or a smaller level may be UIF XOR, and the smaller levels keep it because their sizes are powers of
   two.
6. The whole level chain is then moved up so that level 0 starts on a 4 KiB boundary.
7. Array layers and cube faces follow each other at a stride of the whole level chain rounded up to 64 bytes; 3D
   textures use the level-0 slice size as the stride between depth slices.
8. Raster 1D images are padded to a 64-byte stride. Raster levels have stride width * cpp.

Sand (column) formats are produced by the video decoder (not part of V3D) and read by the TFU only: a sand-128 or
sand-256 image is stored in vertical stripes 128 or 256 bytes wide; the TFU input stride must be a multiple of 8 and
at most 0x7fff, and the address 1 KiB aligned (section 11.8).

### 9.6 Memory the driver allocates per job

| Buffer | Size | Purpose |
|--------|------|---------|
| Tile allocation (tile alloc) | see below | Bin output: per-tile primitive lists, written by the PTB and read by the render job |
| Tile state | layers * tiles_x * tiles_y * 256 bytes | PTB working state per tile |
| Overflow blocks | 256 KiB each | Given to the PTB when the tile allocation runs out (section 10.3) |
| Control lists | any | BCL, RCL, generic tile list, shader records, uniform streams; aligned as each packet requires |

Mesa's tile allocation size: let s = layers * tiles_x * tiles_y * 128 (the initial 128-byte block of every tile list).
The size is align(s, 4096) + 8192 (the PTB takes its first two 4 KiB chunks without reporting out-of-memory, so the
buffer must cover them) + min(s * draws / 2, 512 KiB) (a pool for the rest of the lists, so that the kernel's
out-of-memory path is rarely needed), all rounded to the page size. The initial block size (128 bytes, enum 1) and the
continuation block size (64 bytes, enum 0) must be the same in the Tile Binning Mode Cfg packet and in the RCL's Tile
List Initial Block Size packet; the block size in bytes is 64 << enum.

---

## 10. Command submission

### 10.1 Engines and queues

V3D has four hardware engines that take work, each with one queued job slot. Linux adds a fifth queue on the CPU:

| Queue | Engine | Started by the write of | Done signal |
|-------|--------|-------------------------|-------------|
| BIN (0) | CLE thread 0 | CT0QEA | core FLDONE |
| RENDER (1) | CLE thread 1 | CT1QEA | core FRDONE |
| TFU (2) | TFU | TFU ICFG | hub TFUC |
| CSD (3) | CSD | CSD QUEUED_CFG0 | core CSDDONE |
| CACHE_CLEAN (4) | the driver (CPU) | - | synchronous L2T clean |
| CPU (5) | the driver (CPU) | - | synchronous |

Linux runs one job at a time per queue and never uses the hardware's second (queued) slot: it programs a job only when
the previous one on the same queue has signalled completion. Jobs on different queues run concurrently, so a bin job of
frame N + 1 overlaps the render job of frame N, and TFU and CSD work overlaps both. Dependencies between jobs are
expressed with fences: a render job always waits for its own bin job; the user supplies sync objects for the rest.

The counters are global to the core, so Linux serialises around performance monitors (section 17.4): a job that
carries its own monitor waits until every job in flight on every queue has finished, and every job submitted while
such a job is in flight waits for it. Jobs counted by a global monitor are not serialised. The CSD and CACHE_CLEAN
queues exist only from 4.1 on.

### 10.2 Bin and render jobs (control lists)

Bin job start (core window):

1. PTB_BPOS = 0 (no overflow memory yet).
2. Invalidate caches (section 10.5).
3. Start the performance monitor if the job has one.
4. If the job has a tile allocation buffer: CT0QMA = its GPU address, CT0QMS = its size in bytes.
5. If the job has a tile state buffer: CT0QTS = its GPU address | ENABLE (bit 1).
6. CT0QBA = BCL start address.
7. CT0QEA = BCL end address (one past the last byte). This starts thread 0.

Render job start:

1. Invalidate caches.
2. Start the performance monitor if any.
3. CT1QBA = RCL start, CT1QEA = RCL end. This starts thread 1.

Notes:

- From 4.1 the tile allocation and tile state addresses are given through CT0QMA/QMS/QTS; Mesa (which supports 4.2 and
  7.1 only) always passes them, and the Tile Binning Mode Cfg packet no longer has address fields.
- The CLE reads ahead of the current address (256 bytes on 4.2, 1024 bytes on 7.1, Mesa's `cle_readahead`). Mesa keeps
  that many bytes (plus room for a Branch packet) unused at the end of every control list buffer, so the read-ahead
  never leaves the buffer.
- The end address tells the CLE where to stop; the list itself also ends with a packet the hardware acts on (the BCL
  with Flush, the RCL with End of Rendering).
- The bin job is finished when FLDONE fires (thread 0 executed the final Flush and the PTB wrote all tile lists). The
  render job is finished at FRDONE.

### 10.3 Binner out of memory

The PTB allocates tile list blocks from the tile allocation buffer. When it runs low it raises OUTOMEM (an edge, not a
level: it does not repeat until memory is added). The driver then:

1. Allocates a new buffer (Linux: 256 KiB), maps it in the GPU address space and flushes the MMU.
2. Writes PTB_BPOA = its GPU address, then PTB_BPOS = its size in bytes.
3. Keeps the buffer alive until the render job that consumes this bin job's tile lists has finished (Linux attaches it to
   the render job).

Linux does this from a work item, not in the interrupt handler, and may lose a race: the hardware raises OUTOMEM slightly
before it is really out of memory, so the bin job can finish before the memory arrives; the driver then simply drops
the buffer. From 4.1, FLDONE is not raised while an out-of-memory condition is pending, so a bin job cannot complete
with lists cut short.

### 10.4 TFU jobs

TFU job start (hub window, v < 71 offsets 0x4xx, 7.1 offsets 0x7xx):

1. IIA, IIS, ICA, IUA, IOA, then IOC on 7.1, IOS, COEF0.
2. COEF1, COEF2, COEF3 if the version is 7.1 or COEF0 has USECOEF (bit 31) set.
3. ICFG = configuration | IOC (bit 0, interrupt on completion). This write starts the conversion.

Completion is the hub TFUC interrupt. (Mesa's simulator path instead polls TFU_CS.CVTCT until the count changes from
the value read before the job.) Linux does not invalidate any cache before a TFU job and does not start a performance
monitor for it. The register fields are described in section 11.8.

### 10.5 Cache maintenance

Before every bin, render and CSD job, invalidate the read caches from the outside in (so an outer cache cannot refill an
inner one with stale data while the inner one is being invalidated):

1. Below 4.1: GCA_CACHE_CTRL |= FLUSH (L3). Parts before 3.3 also clear the bit again.
2. Parts before 3.3 only: L2CACTL = L2CCLR | L2CENA.
3. L2TCACTL = L2TFLS | L2TFLM = 0 (flush: write back and invalidate). No wait: L2T accesses stall until the flush ends.
4. SLCACTL = 0x0f0f0f0f (invalidate the instruction, uniform, TMU data and TMU vertex caches of slices 0-3).

After a job whose shaders wrote memory through the TMU (stores, atomics, image writes), clean the L2T so that the
writes reach memory before anyone else reads them (Linux's CACHE_CLEAN queue: after every CSD job, and after a render job
when the submission sets FLUSH_CACHE):

1. Below 7.1 (GFXH-1897): wait until L2TFLS reads 0, so no flush is in progress.
2. L2TCACTL = TMUWCF (flush the TMU write combiner); wait until TMUWCF reads 0.
3. L2TCACTL = L2TFLS | L2TFLM = 2 (clean); wait until L2TFLS reads 0.

Each wait has a 100 ms limit in Linux. The clean and the invalidate in step 3 above are serialised by a lock so that an
invalidate never starts while a clean is being waited for. Linux cleans only in the two cases above, which implies that
tile buffer stores and TFU output reach memory without passing through the L2T (unverified).

The control-list cache flush packets are not used (Packets companion, "Cache flush packets").

### 10.6 Compute (CSD) jobs

CSD job start (core window):

1. If any of the workgroup counts (CFG0-2 bits 31:16) is 0, do nothing and report the job complete (the hardware
   would read 0 as 65536).
2. Invalidate caches; start the performance monitor if any.
3. Write QUEUED_CFG1 to QUEUED_CFG6 in that order.
4. On 7.1, QUEUED_CFG7 = 0.
5. QUEUED_CFG0. This write queues and starts the dispatch.

Completion is CSDDONE. A cache clean (10.5) follows every CSD job in Linux. How to fill CFG0-6 is in section 11.7.

### 10.7 Hang detection

Linux arms a 500 ms timer per job. When it expires:

- bin and render jobs: read CTnCA and CTnRA of the thread; if either changed since the last expiry, the job is making
  progress and the timer is rearmed;
- CSD jobs: read CURRENT_CFG4 (remaining batches); if it changed, rearm;
- TFU jobs: no progress check;
- otherwise stop all queues, stop the job's performance monitor without capturing, reset the GPU (section 15.4),
  increment the global and the submitting client's reset counters, and resubmit the pending jobs of every queue. The
  job that timed out is marked guilty and is cancelled instead of being run again (its fence completes with an error).

### 10.8 Order of a typical frame

1. User space builds the BCL, the RCL and the generic tile list, shader records and uniform streams in GPU buffers
   (sections 11.1-11.4).
2. It allocates the tile allocation and tile state buffers.
3. It submits one bin+render pair with `SUBMIT_CL`.
4. The kernel runs the bin job (10.2), handles OUTOMEM (10.3), and when FLDONE arrives, starts the render job; at FRDONE
   it signals the out fence, and if FLUSH_CACHE was set, runs a cache clean first.

---

## 11. Rendering and compute state

All packet and structure layouts are in [VideoCoreVIandVII.Packets.md](VideoCoreVIandVII.Packets.md); the shader
instruction set is in [VideoCoreVIandVII.Qpu.md](VideoCoreVIandVII.Qpu.md). This section describes how they fit
together, following what Mesa emits.

### 11.1 Pipeline

1. **Binning** (thread 0). Each draw runs the *coordinate shader* (a copy of the vertex shader reduced to position
   output) for the vertices, clips and culls the primitives, and the PTB appends each surviving primitive to the list of
   every tile it touches, together with the state packets and shader-record pointers needed to draw it later.
2. **Rendering** (thread 1). For each tile: load the tile buffer from memory (or clear it), walk the tile's primitive
   list running the full vertex shader, then the fragment shader for every covered pixel, blend into the tile buffer,
   then store the tile buffer to memory.

Optional geometry and tessellation stages run in both passes (the binning-pass variants are separate compiled
shaders). Transform feedback is written during binning.

### 11.2 Tile size and the tile buffer

The tile size depends on how much tile buffer memory the render targets need.

V3D 4.2: start at index 0 of the table 64x64, 64x32, 32x32, 32x16, 16x16, 16x8, 8x8. Add 1 for 2 render targets, 2 for 3
or 4 (and 3 above 4, which 4.2 cannot have). Add 2 for 4x MSAA, or 1 for double-buffer mode (the two cannot be combined).
Add the maximum internal bpp enum of all render targets (0 = 32 bpp, 1 = 64 bpp, 2 = 128 bpp). The tile size is the
entry at the resulting index. The hardware computes the same size from the Tile Binning Mode Cfg and Tile Rendering Mode
Cfg fields (number of render targets, MSAA, double-buffer, maximum bpp), so the driver must use the same rule to know the
tile count.

V3D 7.1: the driver chooses and states the size (log2 tile width and height fields, 8 = 0, 16 = 1, 32 = 2, 64 = 3; the
width log2 must equal the height log2 or exceed it by one). The 7.1 tile buffer has 16 KiB for colour, 16 KiB for
depth and an 8 KiB auxiliary depth buffer; when the depth tile fits in the auxiliary buffer the hardware gives the main
depth memory to colour. Mesa therefore takes the first entry of the same table for which either (depth bytes per pixel
times pixels <= 8 KiB and total colour bytes per pixel times pixels <= 32 KiB) or (depth <= 16 KiB and colour <= 16
KiB), where colour bytes per pixel is the sum over render targets of their internal bytes per pixel (times 4 with
MSAA) and depth bytes per pixel is 4 (16 with MSAA). Double-buffer mode moves one entry further.

On 7.1 each render target's place in the tile buffer is explicit: Render Target Part1 gives a base address (in 128-bit
units within the tile buffer) and a stride (in 128-bit units, covering two pixel rows) of tile_width * bpp_words / 2,
where bpp_words is 1, 2 or 4 for internal bpp 32, 64 or 128; Mesa packs targets one after another, adding
tile_height * stride / 8 to the base for each.

Clear colours are four 32-bit words c0-c3 (the render target's internal format) split over the packets:

| Version | Part1 | Part2 (64 and 128 bpp) | Part3 (128 bpp) |
|---------|-------|------------------------|-----------------|
| 4.2 | low 32 bits = c0, next 24 bits = c1 bits 23:0 | mid-low 32 bits = c1 bits 31:24 + c2 bits 23:0 << 8, mid-high 24 bits = c2 bits 31:24 + c3 bits 15:0 << 8 | high 16 bits = c3 bits 31:16 |
| 7.1 | low 32 bits = c0 | 40 bits = c1 + (c2 bits 7:0) << 32 | 56 bits = c2 bits 31:8 + c3 << 24 |

On 4.2 Part3 also carries "UIF padded height in UIF blocks" for a UIF render target whose padded height exceeds the
frame height (rounded up to UIF blocks) by 15 blocks or more; Mesa then emits Part3 even for 32 and 64 bpp targets,
with the full padded height in that field.

Tiles per frame: tiles_x = ceil(width / tile_width), tiles_y = ceil(height / tile_height).

### 11.3 Binning control list

Mesa's BCL, in order:

1. Number of Layers (only for layered framebuffers; must come before the binning mode).
2. Tile Binning Mode Cfg: framebuffer width and height; on 4.2 number of render targets, 4x MSAA, double-buffer and the
   maximum bpp; on 7.1 log2 tile width and height; on both the tile allocation initial block size (enum 1, 128 bytes)
   and block size (enum 0, 64 bytes).
3. Flush VCD Cache.
4. Occlusion Query Counter with address 0 (disables any query left from another job).
5. Start Tile Binning (required after any prefix state, before the binning list proper).
6. For each draw: the state packets that changed (Cfg Bits, Clip Window, Clipper XY Scaling, Clipper Z Scale and Offset,
   Clipper Z min/max, Viewport Offset, Point Size, Line Width, Depth Offset, Stencil Cfg, Blend Cfg/Enables/Constant
   Colour, Colour Write Masks, Flat-shade, Non-perspective and Centroid flags, Sample State, Occlusion Query Counter,
   Transform Feedback Specs and Buffers); VCM Cache Size; GL Shader State (or the GS/TS variants) pointing at the shader
   state record; Base Vertex Base Instance; Index Buffer Setup; then the primitive packet (Vertex Array Prims, Indexed
   Prim List, the instanced or indirect variants).
7. Epilogue: Primitive Counts Feedback (when transform feedback or a primitives-generated query is active), Transform
   Feedback Specs with enable cleared (SWVC5-718: so the TF block finishes before the next job's binning mode packet
   resets it), then Flush.

Viewport parameters: Clipper XY Scaling holds half the viewport width and height in 1/256 pixel (4.2) or 1/64 pixel (7.1);
Viewport Offset holds the centre as a fine part (unsigned pixels) and a coarse part in 64-pixel units (signed), so that
negative centres are expressible; Clipper Z Scale and Offset maps clip Z to window Z (7.1 has a no-guard-band variant
that Mesa uses when the Z scale is below 0.01, because the guard band clips wrongly with a tiny scale).

### 11.4 Rendering control list

Mesa's RCL, in order:

1. Tile Rendering Mode Cfg (Common): width, height, number of render targets, MSAA, double-buffer, maximum bpp (4.2),
   log2 tile size (7.1), internal depth type, early Z enable and direction, early depth/stencil clear.
2. Per render target: on 4.2, Clear Colors Part1 (and Part2 and Part3 for 64/128 bpp, Part3 also carrying the UIF padded
   height when the target needs it); on 7.1, Render Target Part1 (clear colour low bits, internal bpp, internal type and
   clamp, stride, tile-buffer base) and Part2/Part3 for wider clear colours.
3. On 4.2, Tile Rendering Mode Cfg (Color) with the internal bpp, type and clamp of render targets 0-3.
4. Tile Rendering Mode Cfg (ZS Clear Values).
5. Tile List Initial Block Size: auto-chained lists enabled, size enum 1 (must match the binning mode packet).
6. For each layer:
   1. Multicore Rendering Tile List Set Base: tile allocation address + layer * tiles_x * tiles_y * 128 (where the PTB
      placed this layer's lists).
   2. Multicore Rendering Supertile Cfg: number of bin tile lists 1; frame width and height in tiles; supertile width and
      height in tiles; frame width and height in supertiles. Supertiles are groups of tiles rendered together. The
      hardware allows at most 256 supertiles, and neither dimension may be 256 or more (so 1 x 256 is invalid): grow the
      supertile (alternately in width and height) until the frame fits.
   3. Two dummy tiles (GFXH-1742, section 16): Tile Coordinates (0, 0), End of Loads, Store Tile Buffer General with
      buffer NONE, Clear Tile Buffers (4.2) or Clear Render Targets (7.1) for the first (and the second too when
      double-buffering more than one tile), End of Tile Marker; then the same again without the explicit coordinates.
   4. Flush VCD Cache.
   5. Start Address of Generic Tile List, pointing at a sub-list in another buffer: Tile Coordinates Implicit; Load Tile
      Buffer General for every buffer to load; End of Loads; Prim List Format (triangles); Set InstanceID 0; Branch to
      Implicit Tile List (runs this tile's primitive list from the tile allocation buffer); Store Tile Buffer General for
      every buffer to store; Clear Tile Buffers / Clear Render Targets if the next tile must start cleared; End of Tile
      Marker; Return from Sub-list. The hardware runs this list once per tile.
   6. Supertile Coordinates for every supertile that contains drawn pixels (in any order; Mesa uses raster order and
      skips supertiles outside the scissor).
7. End of Rendering.

Loads and stores give the buffer (a render target, Z, stencil, or both), the memory address, the memory format and image
format, the padded height in UIF blocks or the raster stride, R/B swap, the MSAA decimation (all samples, sample 0, or a
4x resolve for stores), and for loads whether alpha is forced to 1.

### 11.5 Shader state

- The **GL Shader State** packet (BCL) points at a **GL Shader State Record** followed by one **Attribute Record** per
  vertex attribute (the packet carries the attribute count). On 7.1 rev 10 and later, the Draw Index variant of the
  record exists and Mesa always uses it there. Geometry and tessellation variants point at a sequence of a Geometry
  Shader State Record, Tessellation/Geometry Common Params and two Shader Params records before the GL record.
- The record holds, for the coordinate, vertex and fragment shaders: the code address (8-byte aligned), the uniform
  stream address, 4-way threadability, "start in final thread section" (single segment), VPM input and output segment
  sizes and the minimum segments that must be in play; and global flags: clipping enable, point size in vertex data,
  fragment shader writes Z (also required when it discards or writes the sample mask), early-Z disable, sample-rate
  shading, real pixel centre W, primitive ID use, scoreboard wait on the first thread switch, implicit point/line
  varyings, the number of varyings, vertex ID and instance ID use; on 4.2 the "propagate NaNs" bits, the "separate input
  and output VPM blocks" flags and the address of the default attribute values (one vec4 per attribute, used for
  components an attribute does not supply).
- A **uniform stream** is an array of 32-bit words the shader reads in order with `ldunif` (and `ldunifa` from an
  address set in UNIFA). It holds constants, texture and sampler state addresses, viewport scale factors, and so on,
  as the compiler laid them out.
- Texture access: the shader writes a TMU configuration (P0 = Texture Shader State address plus a return-words mask,
  P1 = Sampler State address plus flags, optionally P2) then coordinates; texture and sampler state are 32-byte
  structures in memory (Packets companion). The QPU companion describes the register sequence.

### 11.6 VPM

The VPM is per-core memory that holds vertex shader inputs and outputs between the fixed-function stages and the QPUs.
Its size is IDENT1.VPM_SIZE times 8 KiB according to Mesa (Linux's header comments say 1 KiB units; Open gaps). It is
divided into sectors of 16 lanes x 4 bytes x 8 rows = 512 bytes. Segment sizes in the shader record are in sectors.

Mesa's rules (without geometry shaders): input segment size = ceil(input words / 8) where the inputs are the attribute
components plus vertex ID, base instance and instance ID when read; output segment size = ceil(output words / 8); Mesa
uses shared (not separate) input and output segments, so it sets output size = max(output, input) and input = 0 (on 4.2
with the "separate" flag cleared and input size 1; on 7.1 input size 0 means shared). "Minimum input segments in play" is
1 and "minimum output segments in addition to the VCM" is 0. The VCM cache size (VCM Cache Size packet, in 16-vertex
batches) is clamped to 2-4 (GFXH-1744) from the number of output segments that fit in half the VPM. With geometry shaders
Mesa computes the segment counts so that the VS and GS outputs both fit, lowering the GS SIMD width (16, 8, 4 or 1)
until they do.

Vertex output layout in the VPM (words per vertex): coordinate shaders write clip X, Y, Z, W, then screen X and Y; vertex
shaders write screen X and Y, then Z (window), then 1/Wc; then the point size if per-vertex point size is enabled; then
the varyings the fragment shader reads. Screen X and Y are signed fixed point: clip X (Y) times the viewport scale in
1/256 (4.2) or 1/64 (7.1) pixel, times 1/W, converted to an integer (4.2 floors, because the hardware rounds again to
1/64 internally; 7.1 rounds to nearest even).

### 11.7 Compute dispatch configuration

For a dispatch of (nx, ny, nz) workgroups of local size (lx, ly, lz):

- CFG0 = nx << 16 | base_x, CFG1 = ny << 16 | base_y, CFG2 = nz << 16 | base_z (bases are the workgroup offsets for
  dispatch-base, usually 0).
- wg_size = lx * ly * lz (at most 256). Workgroups are packed into supergroups (up to 16 workgroups sharing one set of
  batches) when the size is not a multiple of 16, to avoid idle lanes; Mesa picks the supergroup size that minimises
  wasted lanes subject to the shared memory limit. With wgs_per_sg workgroups per supergroup:
  batches_per_sg = ceil(wgs_per_sg * wg_size / 16).
- CFG3 = wg_size | (wgs_per_sg & 0xf) << 8 | (batches_per_sg - 1) << 12. Mesa leaves MAX_SG_ID and OVERLAP_WITH_PREV 0.
- Mesa's supergroup choice: 1 if the shader cannot use supergroups or wg_size is a multiple of 16; otherwise try 1 to 16
  workgroups per supergroup (never more than the total number of workgroups; with barriers, at most as many as keep a
  supergroup within half of qpu_count * threads batches, so two supergroups can run while one waits) and take the first
  that leaves no idle lane in its last batch, else the one with the fewest idle lanes.
- CFG4 = total batches - 1 (7.1 rev 6 and later: total batches), where total batches = batches_per_sg * (number of whole
  supergroups) + ceil(remaining workgroups * wg_size / 16).
- CFG5 = shader code address | 4-thread flag (bit 0) | single segment (bit 1) | propagate NaNs (bit 2, 4.2 only).
- CFG6 = uniform stream address.
- Shared memory for the workgroup is a buffer the driver allocates (size per workgroup times the number of workgroups
  in flight, Mesa uses the total number of workgroups) and passes through the uniforms.

The shader receives payload words at entry (QPU companion): X and Y workgroup IDs in the first, Z, the workgroup's
index within its supergroup and the local invocation index in the second.

### 11.8 TFU configuration

The TFU reads an image (raster, sand, linear tile, UB-linear, UIF, YUV planes with ICA/IUA; on 7.1 also a constant
colour), converts its format, and writes it, optionally generating mipmap levels below it in the same pass. V3D 4.2
can only write tiled output (LT, UB-linear or UIF); 7.1 can also write raster output, but mipmap generation needs a
tiled output on both.

| Register | V3D 4.2 field layout | V3D 7.1 field layout |
|----------|----------------------|----------------------|
| ICFG | IOC 0, NUMMM (number of mipmaps to generate) shift 5, TTYPE (texture type, same values as the Texture Data Formats enumeration) shift 9, FORMAT (input) shift 18: raster 0, sand-128 1, sand-256 2, LT 11, UB-linear 1 12, UB-linear 2 13, UIF no-XOR 14, UIF XOR 15; OPAD (output padding in UIF blocks) shift 22 | IOC 0, ICFMT (constant colour format: 8-bit 1, 10-10-10-2 3) shift 8, OTYPE (output texture type) shift 16, IFORMAT (input) shift 23: raster 0, sand 1, constant colour 2, LT 3, UB-linear 1 4, UB-linear 2 5, UIF no-XOR 6, UIF XOR 7; SVTWID (sand column width, 0 = 128) shift 26; SVSWIZ (sand swizzle, 15 = none) shift 28 |
| IIA | input address | input address |
| IIS | input stride: pixels for raster, UIF block rows of the padded height for UIF | same |
| ICA, IUA | chroma plane addresses | same |
| IOA | output address with DIMTW (bit 0) and FORMAT shift 3: LT 3, UB-linear 1 4, UB-linear 2 5, UIF no-XOR 6, UIF XOR 7 | output address |
| IOC | - | DIMTW 0, NUMMM shift 4, FORMAT shift 12 (raster 0, LT 3 ... UIF XOR 7), STRIDE (UIF: padded height in UIF blocks; raster: stride in pixels) shift 16 |
| IOS | height in bits 31:16, width in bits 15:0 | same |
| COEF0-3 | YUV to RGB coefficients, used only with USECOEF | always written |

Field values as Mesa programs them:

- IOS: the output (base level) width and height in pixels, doubled for 4x MSAA images. Maximum 16384 each.
- IIS: for a raster input, the stride in pixels; for a UIF input, the padded height in UIF blocks; 0 for LT and
  UB-linear inputs. For a sand input (7.1), the sand column stride as the video decoder's buffer description gives
  it (its unit is unverified), which must be a multiple of 8 and at most 0x7fff, with the input address 1 KiB aligned.
- NUMMM: the number of mipmap levels to generate below the base level (last level - base level). DIMTW (IOA bit 0 on
  4.2, IOC bit 0 on 7.1) is set whenever NUMMM is not 0; the TFU then derives the layout of each smaller level itself
  (section 9.5), so the levels must have been laid out by those rules.
- TTYPE / OTYPE: the Texture Data Formats value of the output. For a plain copy Mesa replaces the format by one of the
  same texel size (R8 unorm, R16 float, R32 float, RGBA16 float, RGBA32 float for 1, 2, 4, 8, 16 bytes per texel).
- 4.2 OPAD: for a UIF output, (padded height - height rounded up to UIF blocks) / UIF block height, that is the extra
  UIF blocks below the image; 0 otherwise.
- 7.1 IOC STRIDE: for a UIF output, the whole padded height in UIF blocks (not the extra pad); for a raster output, the
  stride in pixels; 0 for LT and UB-linear outputs.
- 7.1 sand input (video frames from the HEVC decoder): IFORMAT 1, SVTWID 0 (128-byte columns), SVSWIZ 15 (no swizzle);
  8-bit luma or chroma planes use ICFMT 1 and an R8 or RG8 output type; 10-bit planes (P030) use ICFMT 3 and the
  R10X6 or RG10X6 output type, the only types the TFU accepts for 10-bit sand.
- 7.1 constant colour (buffer fill): IFORMAT 2, output raster, the colour in the CCOL0-3 words. Mesa fills a buffer of
  n pixels as rows: rows are at most 256 pixels and 1024 bytes wide once n exceeds 1024 pixels (a single row
  otherwise), preferring a row width between 64 and 255 that divides n, height = min(n / width, 16384), and repeats
  with further jobs until n pixels are written. This needs SUPPORTS_TFU_CCOL (section 17).

The TFU reads 64 bytes past the end of the input (`V3D_TFU_READAHEAD_SIZE`), so the input buffer must be that much
larger. Mipmaps go below the given output address in the layout order of section 9.5.

---

## 12. Display

V3D has no display output, no scanout engine and no overlay planes. On BCM2711 and BCM2712 the display pipeline (HVS,
pixel valves, HDMI, DSI, DPI) is a separate block driven by Linux's `vc4` driver in KMS-only mode; see
[Vc4Display.md](Vc4Display.md). V3D renders into buffers that the display then reads; the two share only memory and
dma-buf fences.

Buffers that the display scans out must be in a layout the HVS accepts: raster, or the Broadcom UIF modifier
(`DRM_FORMAT_MOD_BROADCOM_UIF`) for UIF level 0, or the sand modifiers for video. Mesa lays out shared images with a UIF
level 0 (section 9.5) and exports the modifier.

---

## 13. Video and other engines

V3D contains only the 3D pipeline, the CSD and the TFU. The video decoders of these SoCs (the HEVC decoder on BCM2711
and BCM2712, the legacy H.264 block on BCM2711, the ISP) are separate blocks outside V3D and are not covered here. The
TFU is the only V3D engine that deals with video data: it converts sand-format (column) YUV frames from the decoder
into textures (section 11.8).

---

## 14. Interrupts

### 14.1 Lines

- 3.3, 4.1 and 7.1: two lines, hub and core. The device tree lists the hub first.
- 4.2 (BCM2711): one line shared by hub and core (GIC SPI 74). The handler must check both blocks.

### 14.2 Sources the driver enables

| Block | Sources |
|-------|---------|
| Core | OUTOMEM, FLDONE, FRDONE, CSDDONE, and GMPV on v < 71 |
| Hub | MMU_WRV, MMU_PTI, MMU_CAP, TFUC, and GMPV on 7.1 |

### 14.3 Handling

Core handler:

1. Read core INT_STS and write the value to INT_CLR.
2. OUTOMEM: schedule the overflow memory work (section 10.3).
3. FLDONE: complete the active bin job. FRDONE: complete the active render job. CSDDONE: complete the active CSD job.
   For each, stop the job's performance monitor (capturing the counts) and signal its fence.
4. GMPV (v < 71): log; it should not occur with the GMP in its default permissive state.
5. With a shared line, if none of these bits was set, run the hub handler.

Hub handler:

1. Read hub INT_STS and write the value to INT_CLR.
2. TFUC: complete the active TFU job.
3. Any MMU bit: read MMU_VIO_ID (the AXI ID of the faulting client) and MMU_VIO_ADDR (address >> (va_width - 32)); write
   MMU_CTL back with its own value to clear the fault; log. The client is identified from the AXI ID:

| Client | 4.1 and 4.2 (ID & 0xff) | 7.1 (ID & 0x7f) |
|--------|-------------------------|-----------------|
| L2T (texture/memory cache) | 0x00-0x1f | 0x00-0x2f |
| CLE (control lists) | 0x80-0x87 | 0x30-0x37 |
| PTB (binner) | 0x20 | 0x38 |
| PSE (primitive setup) | 0x40 | 0x39 |
| CSD | - | 0x3a |
| TLB (tile buffer loads/stores) | 0x60-0x7f | 0x40-0x5f |
| TFU | 0xa0 | 0x7c-0x7d |
| MMU (walker) | 0xc0-0xdf | 0x60-0x6f |
| GMP | 0xe0 | 0x7f |

4. GMPV (7.1): log.

Because MMU faults are configured to abort, a faulting job keeps running (reading the scratch page); it is not stopped,
and if it then hangs the timeout path resets the GPU.

---

## 15. Power, clocks, thermal, reset

### 15.1 Power domain (Raspberry Pi)

The V3D domain (`BCM2835_POWER_DOMAIN_GRAFX_V3D`) is a child of the GRAFX domain in the PM block. The PM block's
register access rules and the full GRAFX power-switch sequence (inrush current steps, POWOK, isolation, memory repair)
are those of [VideoCoreIV.md](VideoCoreIV.md), section 15 ("Power domain through the PM block (non-firmware path)").
Differences here:

- BCM2711: the GRAFX switch is owned by the firmware, so the PM driver skips it; the V3D ASB registers are in the
  `rpivid_asb` window.
- BCM2712: the V3D sub-domain bits (V3DRSTN) are in PM_GRAFX_2712 (0x304) and there are no ASB registers. The PM
  node gives the domain no clock, so the clock steps below do nothing. Linux skips the GRAFX switch sequence only when
  the `rpivid_asb` window exists (BCM2711), so on BCM2712 it does run that sequence on PM_GRAFX at 0x10c for the
  parent domain (it returns at once if POWUP is already set, as when the firmware powered it). Whether 0x10c actually
  controls the BCM2712 GRAFX island is not stated (unverified). Linux's reset-status query also reads V3DRSTN from
  0x10c on both chips, which on BCM2712 is not the register the sub-domain writes (a quirk; only debugging uses it).

V3D sub-domain power on:

1. Enable the domain clock (the V3D clock), wait 1 us (32 clocks for the reset to propagate), disable it again.
2. PM_GRAFX |= V3DRSTN (bit 6, with the password): release the V3D reset.
3. Enable the clock again.
4. Where the chip has ASB registers: clear REQ_STOP in ASB_V3D_M_CTRL (read-modify-write with the password), wait until
   ACK reads 0 (100 us); then the same for ASB_V3D_S_CTRL. On failure undo in reverse (set the master's REQ_STOP again,
   disable the clock, clear V3DRSTN). ASB registers also have EMPTY (bit 2) and FULL (bit 3) status bits, which the
   sequence does not use.

V3D sub-domain power off:

1. Where present: set REQ_STOP in ASB_V3D_S_CTRL and wait until ACK reads 1 (100 us); then the same in ASB_V3D_M_CTRL
   (if the master fails, re-enable the slave and give up).
2. Disable the clock.
3. PM_GRAFX &= ~V3DRSTN.

The PM block's V3D reset line (`BCM2835_RESET_V3D`) is a power-off followed by a power-on of this sub-domain; it only
works while the parent domain is on.

### 15.2 SMS (V3D 7.1)

The SMS sequences V3D's own power and reset internally:

- Power on (resume): TEE_CS = CLEAR_POWER_OFF; poll TEE_CS.STATE until IDLE (0), 100 ms; then the SMS reset below.
- SMS reset: REE_CS = STATE field 4 (the reset request); poll REE_CS until STATE is neither 0xa (isolating for reset)
  nor 0xb (resetting), 100 ms.
- Power off (suspend): TEE_CS = POWER_OFF; poll TEE_CS.STATE until 0xd (powered off), 100 ms.

### 15.3 Runtime suspend and resume

Suspend (after 50 ms idle in Linux):

1. Stop and capture the global performance monitor.
2. Mask all interrupts (core and hub INT_MSK_SET = ~0) and clear pending ones.
3. Clean the caches (section 10.5).
4. Idle the AXI master through the GMP: GMP_CFG = STOP_REQ; poll GMP_STATUS until RD_COUNT, WR_COUNT and CFG_BUSY are all
   0 (100 ms). On 7.1 the GMP registers are in the hub window, below 7.1 in the core window.
5. Below 4.1: idle the GCA (GCA_SAFE_SHUTDOWN = EN; poll GCA_SAFE_SHUTDOWN_ACK until both low bits are set, 100 ms).
6. 7.1: SMS power off. If it fails, clear STOP_REQ again, re-enable interrupts and stay on.
7. Disable the clock. The runtime PM core then powers the domain off.

Resume:

1. Enable the clock (the domain is powered on first by the runtime PM core).
2. 7.1: SMS power on and reset.
3. Invariant state (section 7.2), MMU (section 7.3), interrupts (section 7.4).
4. Restart the global performance monitor if one is set.

### 15.4 GPU reset (hang recovery)

1. Log ERR_STAT.
2. Mask interrupts.
3. Below 4.1: idle the GCA.
4. 7.1: SMS reset.
5. Reset V3D: through the reset controller when the device tree has one (Raspberry Pi: the PM block's V3D reset); else
   through the bridge: on bridge major revision 2 write SW_INIT_0 = V3D_CLK_108_SW_INIT then 0, then write HUB_AXICFG =
   0xf (GFXH-1383); on major revision 7 write SW_INIT_1 = V3D_CLK_108_SW_INIT then 0.
6. Invariant state, MMU page table and flush, interrupts, global performance monitor.

Linux does not idle the AXI master before a reset (the code for it is disabled), and increments a global and a
per-client reset counter that user space can read (section 17).

### 15.5 Clocks and thermal

- V3D has one functional clock. Linux enables it at resume and disables it at suspend; it never changes the rate. On the
  Raspberry Pi it is the firmware's clock 5, so the rate is the firmware's choice (Open gaps).
- `measure_clock` (debugfs) measures it: select the cycle-count source for counter 0 (4.2: source 32, 7.1: source 0),
  PCTR_CLR = 1, PCTR_EN = 1, wait one second, read PCTR0.
- There is no thermal sensor or throttling control in V3D; on the Raspberry Pi the firmware throttles clocks based on the
  SoC temperature.

---

## 16. Quirks and workarounds

| ID | Versions | Problem | Workaround |
|----|----------|---------|------------|
| GFXH-1383 | 3.3 (bridge revision 2) | The bridge's SW_INIT reset can write stray data to offset 0 of the unit | After the reset write HUB_AXICFG = 0xf (its power-on value) |
| GFXH-1897 | below 7.1 | Writing 0 to a busy bit of L2TCACTL (TMUWCF, L2TFLS) clears it while the flush runs; changing L2TFLM alters a flush that has not reached the arbiter | Wait for L2TFLS to clear before every write to L2TCACTL in the clean path |
| GFXH-1888 | 4.x | A memory access can pass a pending L2T flush if a register flush is issued while a control-list flush runs | Never use the control-list flush packets |
| GFXH-1895 | 4.x | Overlapping write-combiner flushes from two sources can complete to the wrong requester | Same: flush only from the kernel |
| GFXH-1742 | 3.x, 4.x (Mesa applies it on 7.1 too) | Race between the RCL changing the tile buffer's internal type/size and QPUs spawned with the old one | Emit two dummy tiles (one store each) at the start of every RCL layer (section 11.4) |
| GFXH-1461 | 4.2 (fixed in 4.3.18) | When depth is cleared but stencil is loaded (or the reverse), the clear can be lost | On 4.2, when a combined depth/stencil buffer has only one of its two aspects cleared, do not clear it in the tile buffer: Mesa's GL driver drops the depth/stencil clear from the tile-buffer clears (it is then done with a draw), and Mesa's Vulkan driver clears it with a draw call |
| GFXH-1689 | 4.2 | The "clear buffer being stored" bit of Store Tile Buffer General does not work for depth/stencil; the Z/S bit of Clear Tile Buffers does not work either, but its "all render targets" bit also clears Z/S | Never use the store's clear bit for depth/stencil; Mesa clears with Clear Tile Buffers, setting both bits (Z/S off when the early depth/stencil clear of the rendering mode packet is used) |
| GFXH-1918 | 4.2 | Early Z with odd framebuffer widths or heights, or with 16-bit depth loads under MSAA, gives wrong results | Disable early Z in those cases |
| GFXH-930 / GFXH-1602 | 4.x | The coordinate and vertex shaders must read at least one attribute | Add a dummy attribute; when only built-ins are read, keep the first attribute |
| GFXH-1559 | 4.2 | Transform feedback output spec | The first Transform Feedback Output Data Spec must not have "first shaded vertex value to output" equal to 8 (Mesa asserts it; the reason is not given) |
| GFXH-1744 | 4.x, 7.1 | VCM cache size 1 is unreliable | Use 2 to 4 batches |
| GFXH-1625 | 4.2 | `tmuwt` as the last instruction of a shader | The compiler never ends a shader with it |
| GFXH-1684 | 4.2 | VS/GS must wait for VPM writes before ending | `vpmwt` at the end of vertex and geometry shaders |
| SWVC5-718 | 4.x, 7.1 | The TF block may still be working when the next binning mode packet resets it | Disable TF specs at the end of every BCL |
| (none) | 4.2 | XY coordinates are taken in 1/256 pixel but rounded to 1/64 internally | The shader floors to 1/256 (section 11.6) |
| (none) | 4.1+ | OUTOMEM is edge-signalled and arrives early; FLDONE is held while it is pending | Handle the race in 10.3 |
| (none) | all | A CSD workgroup count of 0 means 65536 | Do not start such a dispatch |
| (none) | 7.1 | A supertile frame configuration of 1 x 256 or 256 x 1 is not allowed even though 256 supertiles are | Grow the supertile size |
| (none) | Linux | After a failed SMS power-off, Linux clears STOP_REQ with a hub-window write of GMP_CFG; on v < 71 GMP_CFG is a core register, so the write misses (latent, 7.1 is the only version with SMS, so the path is never reached below 7.1) | A new driver should use the right window |
| (none) | Linux | The core interrupt mask is not programmed by the first resume at probe, because the core count is read after it (section 7.1) | Read NCORES before enabling interrupts |
| (none) | Linux, BCM2712 | The PM reset-status query reads V3DRSTN at 0x10c, not at 0x304 (section 15.1) | Read the register the sub-domain writes |
| (none) | Mesa simulator | The TFU's CCOL registers exist on 7.1 for the constant-colour input format, but Linux at the commit used neither has them in its uAPI nor writes them | Treat the constant-colour input as unavailable unless the kernel says otherwise (SUPPORTS_TFU_CCOL, section 17) |

The "detail" items in this table come from Mesa's comments; Broadcom has not published the errata themselves.

---

## 17. Kernel-to-user interface

The Linux interface (`include/uapi/drm/v3d_drm.h`) is the reference: a new driver that offers it can run Mesa's `v3d`
and `v3dv` unchanged. Ioctl numbers are DRM_COMMAND_BASE + the value below. All structures are naturally aligned with
explicit padding; pointers are carried as u64.

### 17.1 Ioctls

| Nr | Name | Auth | Purpose |
|----|------|------|---------|
| 0x00 | SUBMIT_CL | yes | Submit a bin and/or render job |
| 0x01 | WAIT_BO | no | Wait for a buffer to be idle |
| 0x02 | CREATE_BO | no | Allocate a buffer object |
| 0x03 | MMAP_BO | no | Get the fake offset to mmap a buffer |
| 0x04 | GET_PARAM | no | Query a parameter |
| 0x05 | GET_BO_OFFSET | no | Get a buffer's GPU address |
| 0x06 | SUBMIT_TFU | yes | Submit a TFU job |
| 0x07 | SUBMIT_CSD | yes | Submit a compute job |
| 0x08 | PERFMON_CREATE | no | Create a performance monitor |
| 0x09 | PERFMON_DESTROY | no | Destroy one |
| 0x0a | PERFMON_GET_VALUES | no | Read its values |
| 0x0b | SUBMIT_CPU | yes | Submit a CPU job (indirect CSD, queries) |
| 0x0c | PERFMON_GET_COUNTER | no | Describe a counter source |
| 0x0d | PERFMON_SET_GLOBAL | no | Set or clear a monitor that counts all jobs |

All are render-node ioctls. "Auth" means the ioctl additionally needs an authenticated (or render-node) client, because
the kernel cannot check the addresses inside a job.

### 17.2 Structures

Fields in order; all u32 unless stated.

| Structure | Fields |
|-----------|--------|
| `drm_v3d_extension` | next (u64, user pointer to the next extension or 0), id, flags |
| `drm_v3d_sem` | handle (syncobj), flags, point (u64, timeline point), mbz[2] |
| `drm_v3d_multi_sync` (id 1) | base, in_syncs (u64 pointer to `drm_v3d_sem[]`), out_syncs (u64), in_sync_count, out_sync_count, wait_stage (queue whose job waits on in_syncs), pad |
| `drm_v3d_submit_cl` | bcl_start, bcl_end, rcl_start, rcl_end, in_sync_bcl, in_sync_rcl, out_sync, qma, qms, qts, bo_handles (u64 pointer to u32[]), bo_handle_count, flags, perfmon_id, pad, extensions (u64) |
| `drm_v3d_wait_bo` | handle, pad, timeout_ns (u64, in: relative timeout, out: time left) |
| `drm_v3d_create_bo` | size, flags, handle (out), offset (out: GPU address) |
| `drm_v3d_mmap_bo` | handle, flags, offset (u64, out) |
| `drm_v3d_get_param` | param, pad, value (u64, out) |
| `drm_v3d_get_bo_offset` | handle, offset (out) |
| `drm_v3d_submit_tfu` | icfg, iia, iis, ica, iua, ioa, ios, coef[4], bo_handles[4], in_sync, out_sync, flags, extensions (u64), v71 {ioc, pad} |
| `drm_v3d_submit_csd` | cfg[7], coef[4], bo_handles (u64), bo_handle_count, in_sync, out_sync, perfmon_id, extensions (u64), flags, pad |
| `drm_v3d_indirect_csd` (id 2) | base, submit (`drm_v3d_submit_csd`, the CSD job to run after), indirect (handle of the buffer whose words are patched with the counts: the CSD job's uniform buffer), offset (byte offset of the three u32 counts in the CPU job's buffer bo_handles[0]), wg_size, wg_uniform_offsets[3] (u32 word indices in `indirect` to overwrite with each count; 0xffffffff = none) |
| `drm_v3d_timestamp_query` (id 3) | base, offsets (u64 pointer to u32[]), syncs (u64 pointer to u32[]), count, pad |
| `drm_v3d_reset_timestamp_query` (id 4) | base, syncs (u64), offset, count |
| `drm_v3d_copy_timestamp_query` (id 5) | base, do_64bit (u8), do_partial (u8), availability_bit (u8), pad (u8), offset, stride, count, offsets (u64), syncs (u64) |
| `drm_v3d_reset_performance_query` (id 6) | base, syncs (u64), count, nperfmons, kperfmon_ids (u64) |
| `drm_v3d_copy_performance_query` (id 7) | base, do_64bit, do_partial, availability_bit, pad (u8 each), offset, stride, nperfmons, ncounters, count, syncs (u64), kperfmon_ids (u64) |
| `drm_v3d_submit_cpu` | bo_handles (u64), bo_handle_count, flags, extensions (u64) |
| `drm_v3d_perfmon_create` | id (out), ncounters, counters[32] (u8 source numbers) |
| `drm_v3d_perfmon_destroy` | id |
| `drm_v3d_perfmon_get_values` | id, pad, values_ptr (u64, user array of ncounters u64) |
| `drm_v3d_perfmon_get_counter` | counter (u8, in), name[64], category[32], description[256] (char, out), reserved[7] (u8, must be 0) |
| `drm_v3d_perfmon_set_global` | flags (bit 0 CLEAR), id |

Mesa's copy of the header (newer than the Linux tree used) adds GET_PARAM 17 `SUPPORTS_TFU_CCOL` and changes the TFU
v71 member to {ioc, ccol[4] (constant colour words), pad}. A kernel offering that must write the 7.1 TFU CCOL registers
before ICFG; their offsets are not in the sources (Open gaps).

### 17.3 Parameters (GET_PARAM)

| Nr | Name | Value |
|----|------|-------|
| 0 | V3D_UIFCFG | HUB UIFCFG register |
| 1 | V3D_HUB_IDENT1 | register |
| 2 | V3D_HUB_IDENT2 | register |
| 3 | V3D_HUB_IDENT3 | register |
| 4 | V3D_CORE0_IDENT0 | core register |
| 5 | V3D_CORE0_IDENT1 | core register |
| 6 | V3D_CORE0_IDENT2 | core register |
| 7 | SUPPORTS_TFU | 1 |
| 8 | SUPPORTS_CSD | 1 from 4.1 |
| 9 | SUPPORTS_CACHE_FLUSH | 1 (SUBMIT_CL honours FLUSH_CACHE) |
| 10 | SUPPORTS_PERFMON | 1 from 4.1 |
| 11 | SUPPORTS_MULTISYNC_EXT | 1 |
| 12 | SUPPORTS_CPU_QUEUE | 1 |
| 13 | MAX_PERF_COUNTERS | number of counter sources (93 on 7.1, 87 on 4.2, 0 otherwise) |
| 14 | SUPPORTS_SUPER_PAGES | 1 when buffers can use big and super pages |
| 15 | GLOBAL_RESET_COUNTER | number of GPU resets since boot |
| 16 | CONTEXT_RESET_COUNTER | resets caused by this client's jobs |

For the register parameters the input `value` must be 0 (-EINVAL otherwise), and the device is powered up to read them.
`pad` must be 0. Unknown parameters return -EINVAL.

### 17.4 Semantics

- **CREATE_BO**: flags must be 0; the size is rounded up to the CPU page size; returns the handle and the GPU address.
  The buffer is zero-filled (shmem).
- **MMAP_BO**: flags must be 0; returns the offset to pass to mmap on the DRM file.
- **WAIT_BO**: pad must be 0; waits for all fences on the buffer; on timeout returns -ETIME, or -EAGAIN if time remains
  (the wait was shorter than the scheduler's precision); writes back the remaining time.
- **SUBMIT_CL**: pad must be 0; flags may hold only FLUSH_CACHE (bit 0) and EXTENSION (bit 1, `extensions` is valid).
  A bin job is created only when bcl_start != bcl_end; the render job always. The render job depends on the bin job; the
  bin job waits on in_sync_bcl (a syncobj or 0), the render job on in_sync_rcl; out_sync (a syncobj or 0) receives the
  render (or cache clean) job's fence. With a multisync extension, in_sync_*/out_sync are ignored and the extension's
  lists are used instead: in_syncs are waited for by the job of queue `wait_stage` (BIN or RENDER for CL), out_syncs
  receive the last job's fence. bo_handle_count must be at least 1 (-EINVAL otherwise). The buffers are attached to
  the render job (not the bin job); the render job waits for their existing fences, and the submission's last fence
  is added to every buffer as a write fence (there is no read-only distinction). perfmon_id 0 means none. With
  FLUSH_CACHE a CACHE_CLEAN job runs after the render job.
- **SUBMIT_TFU**: up to four buffer handles, the list ending at the first 0 (Mesa puts the destination first and the
  source second); every listed buffer receives the job's fence as a write fence. The register values are passed
  through unchecked, because the TFU only reaches memory through the MMU.
- **SUBMIT_CSD**: needs SUPPORTS_CSD (-EINVAL otherwise). cfg[0..6] are the CSD register values (section 11.7); a
  CACHE_CLEAN job always follows.
- **SUBMIT_CPU**: exactly one CPU-job extension (ids 2-7) must be chained; the number of buffer handles must be 1 for
  indirect CSD, 1 for timestamp query, 1 for reset timestamp, 2 for copy timestamp (destination, then query buffer), 0
  for reset performance, 1 for copy performance. For indirect CSD a CSD job follows the CPU job.
- Extension errors: two multisync extensions, a multisync with no syncs, a CPU-job extension on a non-CPU submit, two
  CPU-job extensions, an unknown out-sync handle, or an unknown id give -EINVAL; an unknown in-sync handle gives
  -ENOENT. A non-zero perfmon_id gives -ENOENT if unknown and -EAGAIN while a global monitor is set.
- **CPU jobs** (run by the kernel on the CPU in queue order):
  - indirect CSD: read the three workgroup counts from the CPU job's buffer at `offset` and write them into cfg[0..2] of
    the following CSD job (offsets 0); if any is 0, stop (the CSD job then does nothing); else set cfg[4] to
    ceil(wg_size / 16) * x * y * z batches (minus 1 below 7.1 rev 6) and store each count into word
    wg_uniform_offsets[i] of the `indirect` buffer when that is not 0xffffffff.
  - timestamp query: write the current time in ns (u64) at the first query's offset and 0 at the other queries'
    offsets in the buffer, and replace each query's syncobj fence with this CPU job's completion fence.
  - reset timestamp query: zero the `count` u64 values starting at `offset` (8 bytes apart) and remove the syncobjs'
    fences.
  - copy timestamp query: for each query, if its syncobj has signalled (or do_partial is set) write its value, and if
    availability_bit is set write the availability (1 or 0) in the next slot; 32-bit or 64-bit writes; destinations at
    offset + i * stride.
  - reset performance query: for each query stop its nperfmons monitors without capturing, zero their values and remove
    the syncobj's fence. Copy performance query: for each query that is available (or with do_partial), stop and
    capture each monitor and write monitor m's counter j at element m * 32 + j; the availability flag goes at element
    ncounters; destinations start at offset and advance by stride per query.
- **PERFMON_CREATE**: 1 to 32 counters, each a valid source number; returns an id. **GET_VALUES** captures the running
  monitor if it is this one and copies the accumulated u64 values. **GET_COUNTER** describes one source (the Tables
  companion lists them). **SET_GLOBAL**: with flags 0 makes the monitor count every job of every client until cleared
  with CLEAR; while it is set, submissions naming their own monitor are refused (-EAGAIN). SET_GLOBAL returns -EBUSY
  if a monitor is already counting (global or per-job), -EINVAL for unknown flags or ids, and CLEAR returns -EINVAL
  when no global monitor is set. A job carrying its own monitor waits for every job in flight on every queue, and
  jobs submitted after it wait for it (section 10.1).

### 17.5 Other interfaces

- The DRM driver name is "v3d"; Mesa opens it as a render node and pairs it with a KMS-only display device (`vc4`).
- dma-buf import and export of buffers; implicit synchronisation through the buffers' reservation objects.
- fdinfo: per client and per queue, the engine time in ns (`drm-engine-<queue>`) and the number of jobs
  (`v3d-jobs-<queue>`).

### 17.6 Debug interfaces (Linux)

- debugfs `v3d_ident`: revision, MMU/TFU/TSY/MSO/L3C presence and per core slices, TMUs, QPUs, semaphores.
- debugfs `v3d_regs`: a dump of the main hub and core registers.
- debugfs `measure_clock`: the clock measurement of section 15.5.
- debugfs `bo_stats`, `v3d_mm`: buffer counts and the address space allocator.
- sysfs `gpu_stats`: one line per queue with a timestamp, the number of jobs and the accumulated runtime.

---

## 18. Implementation checklist

1. Parse the device tree node: windows by name, one or two interrupts, optional clock, reset and power domain.
2. Power and clock: request the power domain (PM block V3D sub-domain, section 15.1), enable the clock. On 7.1 run the
   SMS power-on and reset (15.2).
3. Read and check identification (section 1): version, cores (drive core 0 only), MMU and TFU presence.
4. Allocate the 4 MiB page table and the scratch page; program the MMU (7.3); set the DMA mask from MMU_DEBUG_INFO.
5. Write the invariant state (7.2); unmask the interrupt sources (7.4, 14.2).
6. Implement the GPU address allocator and buffer objects: page-granular, page 0 reserved, mapped at creation, PTE
   format of 9.2, big/super pages only with aligned physical memory, flush after every change (9.3).
7. Implement the five job types: bin/render (10.2), TFU (10.4), CSD (10.6), cache clean (10.5), CPU jobs (17.4), with one
   job in flight per queue, render depending on bin, fences per job.
8. Implement cache invalidation before every GPU job and cleaning after CSD and when asked (10.5), respecting
   GFXH-1897.
9. Implement the interrupt handlers (14.3) including the shared line of BCM2711 and the binner out-of-memory path (10.3).
10. Implement hang detection with progress checks and reset (10.7, 15.4); reprogram the MMU and interrupts after reset.
11. Implement runtime suspend and resume (15.3) with AXI idling and, on 7.1, the SMS.
12. Implement performance counters (5.10, 17.4) and the measured clock.
13. Offer the uAPI of section 17 to run Mesa unchanged, or, for an in-kernel renderer, build the control lists of 11.3 and
    11.4, the shader records of 11.5, and compile shaders to the QPU ISA of the Qpu companion.
14. Lay out images as in 9.5 and use the UIF modifier when sharing with the display (12).
15. Test: Mesa's `v3d` and `v3dv` on the real Pi 4 and Pi 5 (piglit, the Vulkan CTS), plus fault injection (an unmapped
   address in a control list must raise MMU_PTI and not hang the system).

---

## 19. Open gaps

- V3D 3.3 and 4.1 (BCM7268, BCM7278): the control list packet layouts and the QPU encodings are not in the Mesa tree
  used (removed in 2024). Only the kernel-side registers are documented here.
- VPM size unit: Linux's header calls IDENT1.VPM_SIZE "multiples of 1kb" while Mesa multiplies it by 8 KiB. Mesa's
  value is the one that works with real shaders (unverified on hardware).
- Multicore: the register map and packets (Multicore Rendering ...) foresee several cores, but no shipping part and no
  driver uses more than one; the per-core windows and the "number of bin tile lists" semantics are unverified.
- GMP: table format, TABLE_ADDR/CLEAR_LOAD/PRESERVE_LOAD use, VIO_TYPE values and PGCRSEN's bit are not documented.
  Linux leaves the GMP in its reset state and only uses STOP_REQ.
- CSD CFG7 (7.1): meaning unknown; written 0.
- CSD CFG3 MAX_SG_ID and OVERLAP_WITH_PREV: semantics unknown; Mesa leaves them 0.
- CT1QCFG MCDIS and ETSFLUSH (ETFILT and ETPROC are described by Linux's header, but no driver sets them), CTnCS, PCS,
  BFC/RFC field layouts, TFBC, TFIT, CT1CFG, CT1TILECT, CT1TSKIP, CT1PTCT, CTnSYNC, CTnLC, CTnPC, BPCA, BPCS: not
  documented in the sources.
- UIFCFG: the register layout is not documented; Mesa assumes 8 banks, 4 KiB pages and XOR value 0x10. Mesa's 7.1
  simulator reads HUB IDENT0 for the UIFCFG parameter, so whether 0x004 is UIFCFG on 7.1 is unverified.
- GMP: the 128 KiB protection granularity comes from a Linux comment about the intended use, not from a register
  description (unverified).
- TFU sand input: the unit of the sand column stride written to IIS is unverified.
- QPU magic write address 55 on 7.1: named "rep" in Mesa's register list but rejected by its validator (unverified
  whether it exists).
- HUB_IDENT0 and the meaning of NHOSTS, MSO, TSY, IPIDX, IDENT2.BCG_INT, MISCCFG.QRMAXCNT: unverified.
- Interrupt bits SPILLUSE, TRFB, PCTR, QPU and the hub TFUF and MSO bits: never enabled; meanings unverified.
- TFU: CCOL0-3 register offsets and the 7.1 constant-colour input path are not in the Linux tree used; the SU register
  fields and the 4.x CRC register are unused.
- Performance counters on 3.3 and 4.1: no source list; the V3 register set is defined but unused.
- MMU: ADDR_CAP unit, SHOOT_DOWN and BYPASS_START/END use, and the EXCEPTION bits of MMU_CTL are unverified.
- SMS: the mode, lock and SVP fields and the INTERRUPT bit are unverified; only the power and reset sequences are known.
- The V3D clock rates on the Pi 4 and Pi 5 (set by the firmware) are not in the sources.
- QPU details marked unverified in the Qpu companion: branch condition semantics in full, the `ucb` and `rot` signals.
- GFXH-1559: only Mesa's assertion is available; the failure it avoids is not described.
- BCM2712 PM: Linux runs the GRAFX parent switch sequence on PM 0x10c on BCM2712 too (it skips it only on BCM2711), but
  whether 0x10c controls the BCM2712 GRAFX island is unverified; the V3D sub-domain uses 0x304.
- Nothing in this document has been tested on hardware by this project.
