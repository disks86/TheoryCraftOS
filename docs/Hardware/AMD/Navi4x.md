# AMD Navi 4x (GFX12, RDNA 4) and newer graphics IP

## 1. Scope and identification

This document covers the RDNA 4 discrete GPUs and the newer graphics IP generations that are present in the reference trees:

| Chip | Graphics core (GC) IP | Mesa name | Product line | Status in this document |
|---|---|---|---|---|
| Navi 44 | 12.0.0 | `CHIP_GFX1200`, level `GFX12` | Radeon RX 9060 series | Full |
| Navi 48 | 12.0.1 | `CHIP_GFX1201`, level `GFX12` | Radeon RX 9070 series | Full |
| (unnamed) | 12.1.0 | `CHIP_GFX1210`, level `GFX12_1` | multi-die compute accelerator (SoC v1.0), no graphics engine | Section 16.6 and [Navi4x.Gc121.md](Navi4x.Gc121.md) |
| (unnamed) | 13.x | `CHIP_GFX1310`, level `GFX13` | none in the kernel tree | Register differences only |

How to recognise the hardware:

- **PCI.** Vendor 0x1002, class display. The kernel does not match these chips by a device-id table entry; it matches any AMD display
  device and identifies the chip from the IP discovery table (see [AmdgpuCore.md](AmdgpuCore.md)). The device ids appear only in
  name tables, listed below.
- **IP discovery.** The graphics core reports version 12.0.0 (Navi 44) or 12.0.1 (Navi 48). The driver family id is
  `AMDGPU_FAMILY_GC_12_0_0`.
- **Revision.** The silicon revision is the field `STRAP_ATI_REV_ID_DEV0_F0` of `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0` (NBIF). The
  "external revision" reported to user space is `revision + 0x40` for GC 12.0.0 and `revision + 0x50` for GC 12.0.1. User space
  identifies Navi 44 by external revision 0x40..0x4F and Navi 48 by 0x50..0xFE.
- **Device ids and marketing names.** From the libdrm marketing-name table `data/amdgpu.ids` (libdrm commit 92e145ce), which maps
  device id and PCI revision to a product name; the chip column follows from the external-revision ranges above and from the PCI ID
  database (`pci.ids`, version 2025.06.09, which names 0x7550 "Navi 48" and 0x7590 "Navi 44" and lists the HDMI/DP audio function of
  Navi 48 as device 0xAB40; it does not list 0x7551). Mesa's captured device description agrees for 0x7550 revision 0xC0, and the
  kernel kicker table (section 8.1) for 0x7551 revision 0xC8.

  | Device id | Revision | Product | Chip |
  |---|---|---|---|
  | 0x7550 | 0xC0 | Radeon RX 9070 XT | Navi 48 |
  | 0x7550 | 0xC2 | Radeon RX 9070 GRE | Navi 48 |
  | 0x7550 | 0xC3 | Radeon RX 9070 | Navi 48 |
  | 0x7551 | 0xC0 | Radeon AI PRO R9700 | Navi 48 |
  | 0x7551 | 0xC1 | Radeon AI PRO R9700S | Navi 48 |
  | 0x7551 | 0xC8 | Radeon AI PRO R9600D | Navi 48 |
  | 0x7590 | 0xC0 | Radeon RX 9060 XT | Navi 44 |
  | 0x7590 | 0xC1 | Radeon RX 9060 XT LP | Navi 44 |
  | 0x7590 | 0xC7 | Radeon RX 9060 | Navi 44 |
  | 0x7590 | 0xCF | Radeon RX 9050 | Navi 44 |
  | 0x7590 | 0xDF | Radeon RX 9050 4GB | Navi 44 |

  libdrm spells the professional cards "AI Pro". When the table has no entry Mesa reports the name "AMD Unknown"
  (`ac_gpu_info.c`); the "Radeon 9060" and "Radeon 9070" beside `CHIP_GFX1200` and `CHIP_GFX1201` in `amd_family.h` are only
  comments. The driver never needs these ids: identification is by IP discovery.
- **Topology of the captured Navi 48.** 4 shader engines, 2 shader arrays per engine, 64 compute units, 16 render backends, 8 hardware
  graphics contexts, `GB_ADDR_CONFIG` = 0x08200545, PCIe generation 4, GPU counter frequency 100 MHz.

The complete set of IP blocks on GC 12.0.0 and 12.0.1, in initialisation order:

| Block | IP version | Purpose | Where described |
|---|---|---|---|
| SoC common ("soc24") | - | reset, doorbell layout, clock/power gating flags | sections 7, 15 |
| GMC + GFXHUB 12.0 + MMHUB 4.1.0 + ATHUB 4.1.0 | 12.0 | memory controller, page tables, TLB | section 9 |
| IH | OSSSYS 7.0.0 (7.1.0 shares the programming) | interrupt ring | section 14 |
| PSP | MP0 14.0.2 / 14.0.3 (14.0.5 uses a TOC image) | security processor, firmware loading | section 8, [FirmwarePspSmu.md](FirmwarePspSmu.md) |
| SMU | MP1 14.0.2 / 14.0.3 | power management firmware | section 15, [FirmwarePspSmu.md](FirmwarePspSmu.md) |
| Display | DCN 4.0.1 | display controller | section 12, [DisplayCore.md](DisplayCore.md) |
| GFX | GC 12.0.x | command processor, RLC, IMU | sections 7, 8, 10, 11 |
| SDMA | 7.0.0 / 7.0.1 | two DMA engines | sections 10.6, 13 |
| VCN + JPEG | 5.0.0 | video codec and JPEG | section 13, [VideoCodecs.md](VideoCodecs.md) |
| MES | 12.0 | queue scheduler firmware | sections 8.6, 10.4 |
| NBIF | 6.3.1 | PCIe interface, doorbells, straps | sections 4, 7 |
| HDP | 7.0.0 | host data path | section 6.5 |
| LSDMA | 7.0.0 / 7.0.1 | small DMA engine for memory clears | section 13.2 |
| SMUIO | 14.0.2 | ROM access, GPU clock counter | section 6.6 |
| UMC | 8.14 | memory controller error reporting | section 15.8 |

Companion files:

- [Navi4x.Registers.md](Navi4x.Registers.md): every GFX12 register that user-space drivers program, with fields and enumerations.
- [Navi4x.KernelRegisters.md](Navi4x.KernelRegisters.md): the registers used for bring-up, memory, interrupts and firmware, per IP block.
- [Navi4x.Structures.md](Navi4x.Structures.md): queue descriptors (MQD), MES messages, SDMA packets, PM4 packets, clear-state values,
  firmware ids.
- [Navi4x.Swizzle.md](Navi4x.Swizzle.md): surface swizzle equations.
- [Navi4x.Gfx13Registers.md](Navi4x.Gfx13Registers.md): how the GFX13 register set differs from GFX12.
- [Navi4x.Commands.md](Navi4x.Commands.md): every GFX12 PM4 packet with its word layout, and how the GFX12 packet set differs from
  GFX11 and GFX13.
- [Navi4x.SmuInterface.md](Navi4x.SmuInterface.md): the SMU 14.0.2/14.0.3 driver interface tables (PPTable, metrics, overdrive,
  ECC) with offsets and sizes.
- [Navi4x.PerfCounters.md](Navi4x.PerfCounters.md): every performance counter block with its registers, counts and streaming
  monitor block numbers.
- [Navi4x.Formats.md](Navi4x.Formats.md): the section 11.8 rules applied to every Vulkan and Mesa format (features and hardware
  encodings).
- [Navi4x.Gc121.md](Navi4x.Gc121.md): GC 12.1.0 beyond the graphics core: die topology, partitions, NPS, memory hubs, interrupt
  handler, NBIO, SDMA/LSDMA 7.1, PSP/SMU 15.0.8, RAS, UALink, reset.
- [Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md): the GC 12.1.0 registers the Linux driver uses (`gc_12_1_0`, `gc_12_1_1`,
  MMHUB 4.2.0, OSSSYS 7.1.0/8.0.1, NBIO 6.3.2, HDP 8.0.1, LSDMA 7.1.0, SMUIO and MP 15.0.8).
- [Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md): the GC 12.1 PM4 packet subset and the SDMA 7.1 packet changes.

Shared documents: [AmdgpuCore.md](AmdgpuCore.md) (driver core, IP discovery, BARs, memory manager, command submission interface),
[FirmwarePspSmu.md](FirmwarePspSmu.md), [AtomBios.md](AtomBios.md), [DisplayCore.md](DisplayCore.md),
[VideoCodecs.md](VideoCodecs.md), [GcnShaderIsa.md](GcnShaderIsa.md). The previous generation is in [Navi3x.md](Navi3x.md); much of
the RDNA 4 design (RS64 command processors, IMU, MES, RLC autoload) started there.

## 2. Sources

Linux (`drivers/gpu/drm/amd/`, commit 21eda3ea):

- `amdgpu/soc24.c`, `amdgpu/amdgpu_discovery.c`: block list, reset, common setup.
- `amdgpu/gfx_v12_0.c`, `amdgpu/imu_v12_0.c`, `amdgpu/amdgpu_rlc.h`, `amdgpu/clearstate_gfx12.h`, `amdgpu/nvd.h`: graphics core.
- `amdgpu/gmc_v12_0.c`, `amdgpu/gfxhub_v12_0.c`, `amdgpu/mmhub_v4_1_0.c`, `amdgpu/athub_v4_1_0.c`, `amdgpu/amdgpu_vm.h`: memory.
- `amdgpu/ih_v7_0.c`, `include/soc15_ih_clientid.h`, `include/ivsrcid/gfx/irqsrcs_gfx_12_0_0.h`: interrupts.
- `amdgpu/sdma_v7_0.c`, `amdgpu/sdma_v6_0_0_pkt_open.h`, `amdgpu/sdma_common.h`, `amdgpu/lsdma_v7_0.c`: DMA engines.
- `amdgpu/mes_v12_0.c`, `include/mes_v12_api_def.h`, `include/v12_structs.h`: scheduler firmware and queue descriptors.
- `amdgpu/nbif_v6_3_1.c`, `amdgpu/hdp_v7_0.c`, `amdgpu/smuio_v14_0_2.c`, `amdgpu/psp_v14_0.c`, `amdgpu/amdgpu_doorbell.h`,
  `amdgpu/amdgpu_ucode.h`.
- `include/asic_reg/gc/gc_12_0_0_*.h`, `mmhub/mmhub_4_1_0_*.h`, `athub/athub_4_1_0_*.h`, `oss/osssys_7_0_0_*.h`,
  `nbif/nbif_6_3_1_*.h`, `pcie/pcie_6_1_0_*.h`, `hdp/hdp_7_0_0_*.h`, `lsdma/lsdma_7_0_0_*.h`, `smuio/smuio_14_0_2_*.h`,
  `mp/mp_14_0_2_*.h`: register headers.
- `amdgpu/amdgpu_ucode.c` (kicker-firmware device list), `display/amdgpu_dm/amdgpu_dm_dmub.h` (DMUB firmware name),
  `amdgpu/gfx_v11_0.c` (SET_Q_PREEMPTION_MODE layout, for comparison only).
- `include/uapi/drm/amdgpu_drm.h` (Linux tree root): user interface constants.
- GC 12.1.0 (section 16.6): `amdgpu/soc_v1_0.c`, `amdgpu/soc_v1_0.h`, `amdgpu/gfx_v12_1.c`, `amdgpu/gfx_v12_1_pkt.h`,
  `amdgpu/gmc_v12_1.c`, `amdgpu/gfxhub_v12_1.c`, `amdgpu/mes_v12_1.c`, `amdgpu/imu_v12_1.c`, `amdgpu/sdma_v7_1.c`,
  `amdgpu/sdma_v7_1_0_pkt_open.h`, `include/soc_v1_0_enum.h`, the GC 12.1 cases of `amdgpu/amdgpu_discovery.c` and `amdgpu/gmc_v12_0.c`,
  `amdgpu/psp_v15_0_8.c`, `amdkfd/kfd_svm.c` and `amdgpu/amdgpu_ualink.c` (atomics PTE bit). The companions
  [Navi4x.Gc121.md](Navi4x.Gc121.md), [Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md) and
  [Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md) also use `amdgpu/mmhub_v4_2_0.c`, `amdgpu/nbio_v6_3_2.c`, `amdgpu/ih_v8_0.c`,
  `amdgpu/hdp_v8_0.c`, `amdgpu/lsdma_v7_1.c`, `amdgpu/smuio_v15_0_8.c`, `amdgpu/amdgpu_gmc.c` (NPS), `amdgpu/ualink_v1_0.c`,
  `amdgpu/psp_gfx_if.h`, `pm/swsmu/smu15/smu_v15_0_8_ppt.c`, the `ras/` directory and the register headers `gc_12_1_0_*.h`,
  `gc_12_1_1_*.h`, `mmhub_4_2_0_*.h`, `osssys_7_1_0_*.h`, `osssys_8_0_1_*.h`, `nbio_6_3_2_*.h`, `hdp_8_0_1_*.h`,
  `lsdma_7_1_0_*.h`, `smuio_15_0_8_*.h`, `mp_15_0_8_*.h`.
- Cleaner shader and isolation (section 10.2): `amdgpu/amdgpu_gfx.c`, `amdgpu/amdgpu_mes.c`, `amdgpu/amdgpu_ib.c`,
  `amdgpu/amdgpu_job.c`, and `Documentation/gpu/amdgpu/process-isolation.rst` (Linux tree root).
- SMU (section 15.7): `pm/swsmu/smu14/smu_v14_0_2_ppt.c`, `pm/swsmu/smu14/smu_v14_0.c`, `pm/swsmu/inc/pmfw_if/smu14_driver_if_v14_0.h`,
  `pm/swsmu/inc/smu_v14_0_2_pptable.h`, `pm/swsmu/smu_cmn.c`.
- RAS and UMC (section 15.8): `amdgpu/umc_v8_14.c`, `amdgpu/umc_v8_14.h`, `amdgpu/amdgpu_ras.c`, `amdgpu/amdgpu_umc.c`,
  `include/asic_reg/umc/umc_8_14_0_*.h`.
- SR-IOV (section 15.9): `amdgpu/mxgpu_nv.c`, `amdgpu/amdgpu_virt.c` and the `amdgpu_sriov_vf()` branches of the files above.
- DF: `amdgpu/amdgpu_discovery.c` (the list of data-fabric versions with driver support).

Mesa (`src/amd/`, commit 3a97c266):

- `registers/gfx12.json`, `gfx12-rsrc.json`, `gfx13.json`, `gfx13-rsrc.json`, `pkt3.json`: register and packet databases.
- `common/ac_gpu_info.c`, `common/amd_family.h`, `common/amdgpu_devices.c`: identification, limits, hardware bug flags.
- `common/ac_cmdbuf.c`, `common/ac_cmdbuf_cp.c`, `common/sid.h`: preamble state and packet encodings.
- `common/ac_descriptors.c`, `common/ac_shader_util.h`: texture, colour and depth descriptors.
- `common/ac_surface.c`, `common/ac_surface.h`, `addrlib/src/gfx12/gfx12addrlib.cpp`, `gfx12SwizzlePattern.h`,
  `addrlib/src/core/addrlib3.*`, `addrlib/inc/addrtypes.h`: surface layout.
- `vulkan/radv_cmd_buffer.c`, `vulkan/radv_image.c`, `vulkan/radv_physical_device.c`: register emission order and workarounds as
  applied by a real driver.
- `packets/cp_pm4_table_data_gfx12.json`, `packets/pm4_it_opcodes_gfx12.h` (and the GFX11/GFX13 counterparts for comparison): the
  PM4 packet database used for [Navi4x.Commands.md](Navi4x.Commands.md).
- `common/ac_formats.c`, `vulkan/radv_formats.c`, `common/ac_surface.c` (DCC rules): format capabilities (section 11.8).
- `common/gfx10_format_table.py`, `registers/gfx11-rsrc.json`, `vulkan/radv_image_view.c`, and outside `src/amd/` the files
  `src/util/format/u_format.yaml`, `src/vulkan/util/vk_format.c` and `include/vulkan/vulkan_core.h`: the per-format table of
  [Navi4x.Formats.md](Navi4x.Formats.md).
- `common/ac_perfcounter.c`, `common/ac_perfcounter_gfx12.c`, `common/ac_spm.c`, `common/ac_spm.h`, `common/ac_sqtt.c`,
  `vulkan/radv_perfcounter.c`, `vulkan/radv_sqtt.c`: performance counters, streaming monitor and thread trace (section 11.9).

Other sources (each fact taken from them names them where it is used):

- libdrm `data/amdgpu.ids` (commit 92e145ce): device id and revision to product name.
- The PCI ID database `pci.ids` (version 2025.06.09): device names.
- linux-firmware `amdgpu/` (file list and container headers only): which firmware files exist per IP version.
- igt-gpu-tools `lib/amdgpu/amd_spm.c` (commit fdd72b2): a report of a streaming-monitor capture on a Navi 48 board (section 11.9).

## 3. Hardware overview

A Navi 4x GPU is a PCIe device with these functional blocks:

- **NBIF**: the PCIe endpoint logic. It owns the straps, the doorbell routing table, the HDP flush request register and the BAR decode.
- **GC (graphics core)**: one block that contains
  - GRBM, the register bus master, with a selector register for per-queue and per-shader-engine register banks;
  - the command processor: a graphics micro engine pair PFP and ME (RS64, RISC-V based, two pipes each), a compute micro engine MEC
    (RS64, up to four pipes, two used), and the MES scheduler (RS64, two pipes: pipe 0 is the scheduler, pipe 1 the kernel interface
    queue, KIQ);
  - RLC, the run-list controller, a small processor that handles power gating, save and restore, and firmware autoload;
  - IMU, the integrated management unit, a processor that powers the graphics core up and talks to the SMU;
  - the 3D pipeline: geometry engine (GE), primitive assembly (PA), scan converter (SC), shader processor input (SPI), shader cores
    (SQ), depth block (DB), colour block (CB), texture units, and the cache hierarchy GL1/GL2 with the GCR cache control;
  - GFXHUB, the graphics-side virtual memory hub (16 VMIDs, page table walker, TLBs);
  - two SDMA engines.
- **MMHUB**: the multimedia-side virtual memory hub, used by VCN, JPEG, the display controller and LSDMA.
- **ATHUB**: address translation hub between the hubs and the PCIe side.
- **HDP**: the host data path that lets the CPU reach video memory through BAR 0.
- **OSSSYS/IH**: the interrupt handler that writes interrupt vectors into a ring buffer in memory.
- **MP0 (PSP) and MP1 (SMU)**: security and power management processors.
- **DCN 4.0.1, VCN 5.0.0, JPEG 5.0.0, LSDMA, SMUIO, UMC.**

Data flow for rendering: a driver writes PM4 packets into an indirect buffer in GPU virtual memory, writes an INDIRECT_BUFFER packet
into a ring (a "queue"), and writes the new write pointer to the queue's doorbell. The PFP parses the packets, the ME executes them,
state reaches the pipeline blocks through the register bus, and completion is signalled by a RELEASE_MEM packet that writes a fence
value to memory and optionally raises an end-of-pipe interrupt. Compute queues are served by the MEC in the same way. Which queue is
mapped to which hardware queue slot is decided by the MES firmware.

Sizes fixed by the kernel for GC 12.0.x:

| Item | Value |
|---|---|
| Graphics micro engines | 1 ME, 1 pipe used, 8 queues per pipe; 1 kernel graphics ring |
| Compute micro engines | 1 MEC, 2 pipes, 4 queues per pipe; kernel compute rings = min(requested, 2 x 4 / 2) |
| Hardware graphics contexts | 8 (`CP_MAX_CONTEXT` is written with 7) |
| VMIDs per hub | 16; VMID 0 is the kernel (GART) context |
| Scan converter FIFOs | primitive FIFO front end 0x20, back end 0x100, HiZ tile FIFO 0, early-Z tile FIFO 0x4C0 |
| End-of-pipe buffer per compute/MES queue | 2048 bytes |
| GPU virtual address space | 48 bits (256 TiB), four-level page table, 4 KiB pages, 512 entries per table |
| Physical address field in a PTE | bits 47:12 |
| DMA address width | 44 bits |

## 4. Bus resources

BAR assignment is the one common to all current AMD GPUs (see [AmdgpuCore.md](AmdgpuCore.md)):

| BAR | Content |
|---|---|
| 0 (64-bit, prefetchable, resizable) | video memory aperture (the frame buffer, reached through HDP) |
| 2 (64-bit, prefetchable) | doorbells, 4 bytes per doorbell index |
| 5 (32-bit) | register MMIO |

The amount of video memory in MiB is read from `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` (NBIF).

**Register addressing.** Every register is named by a segment number and an index in dwords. Its byte offset in BAR 5 is
`4 * (base[ip][segment] + index)`, where the per-IP segment bases come from the IP discovery table. For the graphics core the first
two bases are 0x1260 and 0xA000; both can be cross-checked against the absolute byte offsets used by user space (`GB_ADDR_CONFIG` is
segment 0 index 0x13DE, byte offset 0x98F8; `GRBM_GFX_INDEX` is segment 1 index 0x2200, byte offset 0x30800). A driver must still take
all bases from the discovery table. Offsets above the size of the directly mapped MMIO window are reached through the NBIF indirect
pair `BIF_BX_PF0_RSMU_INDEX` / `BIF_BX_PF0_RSMU_DATA` (write the byte address to the index register, then read or write the data
register).

**HDP remap.** The two HDP flush control registers are remapped into the MMIO BAR so that user space can map one page containing
them: the remap hole is at byte offset `0x80000 - 0x1000` when the CPU page size is 4 KiB and the function is not an SR-IOV virtual
function; otherwise no hole is used and the "remap" offset is simply the byte offset of `BIF_BX_PF0_HDP_MEM_COHERENCY_FLUSH_CNTL`
(user space then cannot map it). Program `BIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL`
and `BIF_BX0_REMAP_HDP_REG_FLUSH_CNTL` with the hole offset plus 0 and plus 4 respectively.

**Doorbell layout** (index in 64-bit doorbell units; the byte offset in BAR 2 is `index * 8`, and code that deals with 32-bit
doorbell slots uses `index * 2` as the dword index):

| Index | Owner |
|---|---|
| 0x000 | KIQ |
| 0x001, 0x002 | HIQ, DIQ (unused here) |
| 0x003..0x00A | kernel compute rings 0..7 |
| 0x00B, 0x00C | MES ring 0 (scheduler), MES ring 1 (KIQ pipe) |
| 0x00D..0x08A | compute user queues |
| 0x08B, 0x08C | kernel graphics rings 0, 1 |
| 0x08D..0x0FF | graphics user queues |
| 0x100, 0x10A, 0x114, 0x11E | SDMA engine 0..3 (20 slots of 32 bits reserved per engine) |
| 0x178 | IH ring 0; 0x179 IH ring 1; 0x17A retry CAM |
| 0x188..0x18F | VCN instance pairs |
| 0x190 | VPE (last assigned index) |

**Doorbell routing in NBIF.** The table `GDC_S2A0_S2A_DOORBELL_ENTRY_n_CTRL` routes doorbell ranges to IP blocks. Each entry has the
fields `S2A_DOORBELL_PORTn_ENABLE`, `_AWID`, `_RANGE_OFFSET` (in dwords), `_RANGE_SIZE` (in dwords) and `_AWADDR_31_28_VALUE`:

| Entry | Target | Programming |
|---|---|---|
| 0 | graphics core | write the whole register with 0x30000007 |
| 1 | IH | enable, AWID 0x0, offset = IH doorbell dword index, size 8, AWADDR 0x0 |
| 2 | SDMA | enable, AWID 0xE, offset = SDMA 0 doorbell dword index, size = 20 x engines, AWADDR 0x3 |
| 3 | (second graphics range) | write the whole register with 0x3000000D |
| 4 | VCN instance 0 | enable, AWID 0x4, offset, size 8, AWADDR 0x4 |
| 5 | VCN instance 1 or VPE | VCN: AWID 0x7, AWADDR 0x7, size 8; VPE: AWID 0xF, AWADDR 0xF |

Field layout of every entry n (`nbif_6_3_1_sh_mask.h`): bit 0 `ENABLE`, bits 5:1 `AWID`, bit 6 `FENCE_ENABLE`, bits 16:7
`RANGE_OFFSET`, bits 24:17 `RANGE_SIZE`, bit 25 `64BIT_SUPPORT_DIS`, bit 26 `NEED_DEDUCT_RANGE_OFFSET`, bit 27 `DROP_EN`, bits 31:28
`AWADDR_31_28_VALUE`. Entries 1, 2, 4 and 5 are read-modify-written (only the five fields named above change). To disable a range,
read the entry and write it back with `RANGE_SIZE` = 0 (the enable bit is left as it was). On parts whose NBIO reports 7.11.4 (an
APU NBIF, not Navi 4x) the same entries sit at other offsets (the `_nbif_4_10` variants); Navi 4x uses the plain offsets. The doorbell
aperture as a whole is enabled with
`RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN`. The "self-ring" aperture, which lets the GPU itself ring doorbells through
a GPU physical address, is enabled by writing the doorbell BAR base to `BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_BASE_LOW/HIGH` and then
`BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_CNTL` with `EN` = 1, `MODE` = 1, `SIZE` = 0.

**Interrupts.** One MSI (or MSI-X) vector; all sources are delivered through the IH ring (section 14).

## 5. Register reference

The registers are split by who programs them:

- Kernel-side registers (bring-up, queues, memory, interrupts, power): [Navi4x.KernelRegisters.md](Navi4x.KernelRegisters.md), listed
  per IP block with segment, index and fields.
- 3D and compute state registers written from command buffers: [Navi4x.Registers.md](Navi4x.Registers.md), listed by absolute byte
  offset. These offsets are the same numbers as the GC register indices times four plus the segment base, so a register appears in
  both files when both sides use it.

Register ranges as seen from a PM4 stream (byte offsets; a SET packet carries `(offset - range_start) / 4`):

| Range | Packet | Meaning |
|---|---|---|
| 0x08000..0x0AFFF | SET_CONFIG_REG (0x68) | global configuration; rarely needed on GFX12 |
| 0x0B000..0x0BFFF | SET_SH_REG (0x76), SET_SH_REG_PAIRS (0xBA) | per-stage shader registers (persistent state) |
| 0x28000..0x2FFFF | SET_CONTEXT_REG (0x69), SET_CONTEXT_REG_PAIRS (0xB8) | context registers; a write may roll the hardware context |
| 0x30000..0x3FFFF | SET_UCONFIG_REG (0x79), SET_UCONFIG_REG_PAIRS (0xBE) | user configuration; 0x34000..0x37FFF are performance counters |

The most important kernel-side registers, by function (all in the GC block unless noted):

**GRBM (register bus).**

- `GRBM_GFX_CNTL`: selects the bank for per-queue registers. Fields `PIPEID`, `MEID`, `VMID`, `QUEUEID`. Write the four values, access
  the banked registers (`CP_HQD_*`, `CP_GFX_HQD_*`, `CP_MQD_*`, `CP_*_PRGRM_CNTR_START`, `CP_MES_*`, interrupt enables of the selected
  pipe), then write zero. `MEID` 0 is the graphics engine, 1 the compute engine, 3 the MES. All accesses through this selector must
  be serialised by one lock.
- `GRBM_GFX_INDEX`: selects the shader engine, shader array and instance for per-SE registers. Fields `INSTANCE_INDEX`, `SA_INDEX`,
  `SE_INDEX` and three broadcast bits `INSTANCE_BROADCAST_WRITES`, `SA_BROADCAST_WRITES`, `SE_BROADCAST_WRITES`. The idle value is
  0xE0000000 (broadcast to everything).
- `GRBM_CNTL.READ_TIMEOUT`: register read time-out, set to 0xFF.
- `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3`: busy flags; `GRBM_STATUS.GUI_ACTIVE` = 0 means the core is idle.
- `GRBM_SOFT_RESET`: per-block soft reset bits (`SOFT_RESET_RLC`, `SOFT_RESET_SDMA0`, `SOFT_RESET_SDMA1`, and others).
- `GB_ADDR_CONFIG` (read-only for a driver): `NUM_PIPES` (log2), `PIPE_INTERLEAVE_SIZE` (256 << n bytes), `MAX_COMPRESSED_FRAGS`,
  `NUM_PKRS` (log2), `NUM_SHADER_ENGINES`, `NUM_RB_PER_SE`.
- `GRBM_CC_GC_SA_UNIT_DISABLE`, `GRBM_GC_USER_SA_UNIT_DISABLE` (field `SA_DISABLE`), `CC_RB_BACKEND_DISABLE`,
  `GC_USER_RB_BACKEND_DISABLE` (field `BACKEND_DISABLE`), `CC_GC_SHADER_ARRAY_CONFIG`, `GC_USER_SHADER_ARRAY_CONFIG` (field
  `INACTIVE_WGPS`): harvesting information (section 7.6).

**Command processor.**

- `CP_ME_CNTL`: `ME_HALT`, `PFP_HALT`, per-pipe resets `PFP_PIPE0_RESET`, `PFP_PIPE1_RESET`, `ME_PIPE0_RESET`, `ME_PIPE1_RESET`.
- `CP_MEC_RS64_CNTL`: `MEC_HALT`, `MEC_INVALIDATE_ICACHE`, `MEC_PIPE0..3_RESET`, `MEC_PIPE0..3_ACTIVE`.
- `CP_MES_CNTL`: `MES_HALT`, `MES_INVALIDATE_ICACHE`, `MES_PIPE0_RESET`, `MES_PIPE1_RESET`, `MES_PIPE0_ACTIVE`, `MES_PIPE1_ACTIVE`.
- Program counter start registers (banked by pipe): `CP_PFP_PRGRM_CNTR_START(_HI)`, `CP_ME_PRGRM_CNTR_START(_HI)`,
  `CP_MEC_RS64_PRGRM_CNTR_START(_HI)`, `CP_MES_PRGRM_CNTR_START(_HI)`.
- Instruction and data cache control for direct firmware load: `CP_PFP_IC_BASE_LO/HI/CNTL`, `CP_PFP_IC_OP_CNTL`,
  `CP_ME_IC_BASE_*`, `CP_ME_IC_OP_CNTL`, `CP_GFX_RS64_DC_BASE0_LO/HI`, `CP_GFX_RS64_DC_BASE_CNTL`, `CP_GFX_RS64_DC_OP_CNTL`,
  `CP_CPC_IC_BASE_LO/HI/CNTL`, `CP_CPC_IC_OP_CNTL`, `CP_MEC_MDBASE_LO/HI`, `CP_MEC_DC_BASE_CNTL`, `CP_MEC_DC_OP_CNTL`,
  `CP_MES_IC_BASE_LO/HI/CNTL`, `CP_MES_IC_OP_CNTL`, `CP_MES_MIBOUND_LO`, `CP_MES_MDBASE_LO/HI`, `CP_MES_MDBOUND_LO`.
- Hardware queue descriptor registers, graphics (`MEID` 0): `CP_GFX_MQD_BASE_ADDR(_HI)`, `CP_GFX_MQD_CONTROL`, `CP_GFX_HQD_ACTIVE`,
  `CP_GFX_HQD_VMID`, `CP_GFX_HQD_QUEUE_PRIORITY`, `CP_GFX_HQD_QUANTUM`, `CP_GFX_HQD_BASE(_HI)`, `CP_GFX_HQD_RPTR`,
  `CP_GFX_HQD_RPTR_ADDR(_HI)`, `CP_GFX_HQD_CNTL`, `CP_GFX_HQD_WPTR(_HI)`, `CP_RB_WPTR_POLL_ADDR_LO/HI`, `CP_RB_DOORBELL_CONTROL`.
- Hardware queue descriptor registers, compute and MES (`MEID` 1 and 3): `CP_MQD_BASE_ADDR(_HI)`, `CP_MQD_CONTROL`, `CP_HQD_ACTIVE`,
  `CP_HQD_VMID`, `CP_HQD_PERSISTENT_STATE`, `CP_HQD_PQ_BASE(_HI)`, `CP_HQD_PQ_RPTR`, `CP_HQD_PQ_RPTR_REPORT_ADDR(_HI)`,
  `CP_HQD_PQ_WPTR_POLL_ADDR(_HI)`, `CP_HQD_PQ_DOORBELL_CONTROL`, `CP_HQD_PQ_CONTROL`, `CP_HQD_PQ_WPTR_LO/HI`, `CP_HQD_IB_CONTROL`,
  `CP_HQD_DEQUEUE_REQUEST`, `CP_HQD_EOP_BASE_ADDR(_HI)`, `CP_HQD_EOP_CONTROL`, `CP_HQD_EOP_RPTR`, `CP_HQD_GFX_CONTROL`.
- Doorbell ranges: `CP_RB_DOORBELL_RANGE_LOWER/UPPER`, `CP_MEC_DOORBELL_RANGE_LOWER/UPPER`, `CP_MES_DOORBELL_CONTROL1..5`,
  `CP_UNMAPPED_DOORBELL`.
- Interrupt enables: `CP_INT_CNTL_RING0` (graphics pipe 0), `CP_INT_CNTL_RING1`, `CP_ME1_PIPE0_INT_CNTL`, `CP_ME1_PIPE1_INT_CNTL`,
  `CPC_INT_CNTL` (banked, used for the MES pipes).
- Status: `CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`,
  `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`.
- Reset and recovery: `CP_VMID_RESET` (`RESET_REQUEST` one bit per VMID, `PIPE0_QUEUES`, `PIPE1_QUEUES`), `CP_GFX_INDEX_MUTEX`
  (`REQUEST`, `CLIENTID`), `SPI_COMPUTE_QUEUE_RESET`.
- `SCRATCH_REG0`: scratch register used by ring tests.

**RLC and IMU.** `RLC_CNTL` (`RLC_ENABLE_F32`), `RLC_SAFE_MODE` (`CMD`, `MESSAGE`), `RLC_CP_SCHEDULERS`, `RLC_PG_CNTL`,
`RLC_CGCG_CGLS_CTRL`, `RLC_CGCG_CGLS_CTRL_3D`, `RLC_CGTT_MGCG_OVERRIDE`, `RLC_SRM_CNTL`, `RLC_CSIB_ADDR_LO/HI`, `RLC_CSIB_LENGTH`,
`RLC_GPM_UCODE_ADDR/DATA`, `RLC_GPM_THREAD_ENABLE`, `RLC_LX6_IRAM_ADDR/DATA`, `RLC_LX6_DRAM_ADDR/DATA`, `RLC_LX6_CNTL`,
`RLC_RLCS_BOOTLOAD_STATUS` (`BOOTLOAD_COMPLETE`), `RLC_SPM_MC_CNTL`; `GFX_IMU_I_RAM_ADDR/DATA`, `GFX_IMU_D_RAM_ADDR/DATA`,
`GFX_IMU_CORE_CTRL`, `GFX_IMU_GFX_RESET_CTRL`, `GFX_IMU_C2PMSG_16`, `GFX_IMU_C2PMSG_ACCESS_CTRL0/1`, `GFX_IMU_SCRATCH_10`,
`GFX_IMU_RLC_RAM_INDEX/ADDR_HIGH/ADDR_LOW/DATA`, `GFX_IMU_RLC_BOOTLOADER_ADDR_HI/LO`, `GFX_IMU_RLC_BOOTLOADER_SIZE`.

**Memory hubs.** The GFXHUB registers are prefixed `GCVM_` and `GCMC_`, the MMHUB registers `MMVM_` and `MMMC_`; the two sets have the
same layout and are programmed identically (section 9).

**Interrupt handler (OSSSYS).** `IH_RB_BASE(_HI)`, `IH_RB_CNTL`, `IH_RB_RPTR`, `IH_RB_WPTR`, `IH_RB_WPTR_ADDR_LO/HI`,
`IH_DOORBELL_RPTR`, the `_RING1` variants, `IH_CNTL2`, `IH_CHICKEN`, `IH_INT_FLOOD_CNTL`, `IH_STORM_CLIENT_LIST_CNTL`,
`IH_MSI_STORM_CTRL`, `IH_RING1_CLIENT_CFG_INDEX/DATA`, `IH_RETRY_INT_CAM_CNTL`, `IH_DOORBELL_RETRY_CAM`, `IH_VMID_0_LUT` ..
`IH_VMID_15_LUT`, `IH_VMID_0_LUT_MM` .. (section 14).

## 6. Access patterns

### 6.1 Banked queue registers

1. Take the bank lock.
2. Write `GRBM_GFX_CNTL` = `PIPEID(pipe) | MEID(me) | VMID(vmid) | QUEUEID(queue)`.
3. Read or write the banked registers.
4. Write `GRBM_GFX_CNTL` = 0 and release the lock.

### 6.2 Per-shader-engine registers

Write `GRBM_GFX_INDEX` with the wanted `SE_INDEX`, `SA_INDEX` and `INSTANCE_INDEX` (or the broadcast bits), access the register, then
restore 0xE0000000.

### 6.3 RLC safe mode

Clock gating and some queue registers may only be changed while the RLC holds the core out of its low power states.

- Enter: write `RLC_SAFE_MODE` = `CMD` bit | (1 << `MESSAGE` shift); poll (1 us steps, up to the device time-out, 100 ms by default)
  until the `CMD` bit reads 0.
- Leave: write `RLC_SAFE_MODE` = `CMD` bit only (message 0). No wait is needed.

### 6.4 Shader wave debug registers

`SQ_IND_INDEX` (fields `WAVE_ID`, `WORKITEM_ID`, `INDEX`, `AUTO_INCR`) selects an indirect wave register and `SQ_IND_DATA` reads it.
With `AUTO_INCR` = 1 consecutive reads of `SQ_IND_DATA` return consecutive registers. The graphics index must first select the shader
engine and array that hold the wave.

### 6.5 HDP flush and HDP memory power

Writes that the CPU makes through BAR 0 are flushed by the common HDP flush (write 1 to the remapped memory flush control register,
see [AmdgpuCore.md](AmdgpuCore.md)). From a ring, a flush is a WAIT_REG_MEM packet in "write, wait, write" form on the NBIF pair
`BIF_BX_PF0_GPU_HDP_FLUSH_REQ` / `BIF_BX_PF0_GPU_HDP_FLUSH_DONE`. The request and done registers have one bit per requester: `CP0` ..
`CP9`, `SDMA0`, `SDMA1`. A graphics ring uses `CP0` shifted left by its pipe number (and executes the wait on the PFP), a compute
ring `CP2` shifted left by its pipe number, a MES ring `CP8`, the KIQ `CP9`, and SDMA engine n uses `SDMA0` shifted left by n.

HDP memory power control (`HDP_MEM_POWER_CTRL`, with `HDP_CLK_CNTL.RC_MEM_CLK_SOFT_OVERRIDE` held at 1 during the change):

1. Set `RC_MEM_CLK_SOFT_OVERRIDE` = 1.
2. Clear `ATOMIC_MEM_POWER_CTRL_EN`, `ATOMIC_MEM_POWER_LS_EN`, `ATOMIC_MEM_POWER_DS_EN`, `ATOMIC_MEM_POWER_SD_EN`,
   `RC_MEM_POWER_CTRL_EN`, `RC_MEM_POWER_LS_EN`, `RC_MEM_POWER_DS_EN`, `RC_MEM_POWER_SD_EN`.
3. When gating is wanted, enable exactly one mode for both memories, in this order of preference: shut-down (`*_SD_EN`), light sleep
   (`*_LS_EN`), deep sleep (`*_DS_EN`); then set both `*_CTRL_EN` bits. Navi 4x sets the shut-down mode.
4. Clear `RC_MEM_CLK_SOFT_OVERRIDE`.

### 6.6 SMUIO

- ROM access: write the dword index to `ROM_INDEX`, read `ROM_DATA` repeatedly.
- GPU clock counter (64 bits): read `GOLDEN_TSC_COUNT_UPPER`, then `GOLDEN_TSC_COUNT_LOWER`, then the upper half again; if the upper
  half changed, read the lower half again. The value is `upper << 32 | lower`.

### 6.7 Register access through firmware

When the KIQ or the MES is running, privileged register accesses that must be ordered with queue activity (TLB flush requests, for
example) are sent to the firmware instead of being written directly: either a WRITE_DATA / WAIT_REG_MEM packet pair on the KIQ ring or
a MES `MISC` message (`WRITE_REG`, `READ_REG`, `WAIT_REG_MEM`; section 10.4).

### 6.8 Time-outs

Unless a step says otherwise, a poll loop reads every 1 us for at most the device time-out, 100 ms. MES messages have their own
time-out of 2.1 s.

## 7. Initialization

### 7.1 Deciding whether the chip needs a reset first

Before any block is touched, read `MPASP_SMN_C2PMSG_81` (MP0). A non-zero value means the security OS is already alive (the card was
initialised before, for example by a previous driver instance). A discrete card in that state is reset before initialisation (section
15.4). On resume from S3, read the register twice 100 ms apart; if the value changed the security OS is running and a reset is needed
too.

### 7.2 Order of bring-up

1. **Common.** On a discrete card program PCIe ASPM (section 15.3). Clear `RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2` (NBIF).
   Remap the HDP flush registers (section 4). Enable the doorbell aperture. Later, after all blocks are up, enable the self-ring
   doorbell aperture.
2. **GMC.** Read the video memory size, place the address spaces, build the GART table, enable both memory hubs (section 9.3).
3. **IH.** Program and enable the interrupt rings (section 14.2).
4. **PSP.** Load the security OS and, when the PSP is the firmware loader, hand it every firmware image (section 8.2).
5. **SMU.** Start power management (see [FirmwarePspSmu.md](FirmwarePspSmu.md)).
6. **Display.** See [DisplayCore.md](DisplayCore.md).
7. **GFX.** Section 7.3.
8. **SDMA.** Section 7.5.
9. **VCN, JPEG.** See [VideoCodecs.md](VideoCodecs.md).
10. **MES.** Started from inside the GFX bring-up (section 7.4).

### 7.3 Graphics core bring-up

The sequence depends on who loads firmware: the PSP (normal), the RLC "backdoor autoload" (the driver copies all images into one
buffer and the RLC distributes them), or direct load (the driver writes every engine's memory itself; used for bring-up and
emulation).

1. *Backdoor autoload only:* program the IMU register RAM (section 8.5), then build the autoload buffer and start the IMU (section
   8.4). *Direct load only:* load the IMU firmware, set it up and start it (section 8.3), then disable GPA mode: set the
   `GPA_OVERRIDE` bit in both `CPC_PSP_DEBUG` and `CPG_PSP_DEBUG` (read, OR the bit in, write back).
2. *PSP or backdoor:* wait for autoload to finish: poll until `CP_STAT` reads 0 and `RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE`
   reads 1.
3. Apply the golden register values (not under emulation or as a virtual function):

   | Register | Mask | Value | Condition |
   |---|---|---|---|
   | `DB_MEM_CONFIG` | 0x00008000 | 0x00008000 | always |
   | `DB_MEM_CONFIG` | 0x0000000F | 0x0000000F | silicon revision 0 only |
   | `CB_HW_CONTROL_1` | 0x03000000 | 0x03000000 | silicon revision 0 only |
   | `GL2C_CTRL5` | 0x00000070 | 0x00000020 | silicon revision 0 only |

4. Read `GB_ADDR_CONFIG` and derive the pipe configuration (section 7.6).
5. *PSP or backdoor:* program the program-counter start addresses of every RS64 pipe from the firmware headers and pulse the pipe
   resets (section 8.3, "start addresses").
6. Enable the GFXHUB page tables, set the default fault behaviour and flush the TLB of VMID 0 (section 9.3).
   *Direct or backdoor load with power management enabled:* load the SMU firmware now (see [FirmwarePspSmu.md](FirmwarePspSmu.md)),
   because on GC 12 the RLC firmware needs a running SMU; under PSP load the PSP has already done this.
7. Constants (the `GRBM_CNTL` write is skipped by an SR-IOV virtual function): `GRBM_CNTL.READ_TIMEOUT` = 0xFF. Set
   `DB_RING_CONTROL.COUNTER_CONTROL` = 1 when only one graphics pipe is used.
   For every VMID 0..15 (select it through `GRBM_GFX_CNTL.VMID`): write `SH_MEM_CONFIG` = address mode 64-bit, alignment mode
   unaligned, `INITIAL_INST_PREFETCH` = 3; for VMIDs 1..15 also write `SH_MEM_BASES` with `PRIVATE_BASE` = 0x1000 and `SHARED_BASE`
   = 0x2000 (the top 16 bits of the private and shared aperture bases 0x1000_0000_0000_0000 and 0x2000_0000_0000_0000). For the
   VMIDs reserved for compute processes (8..15 on GC 12.0.x; 1..15 when the driver runs without kernel queues) the kernel then writes
   `SH_MEM_CONFIG` again, overwrites `SH_MEM_BASES` with
   `SHARED_BASE` = 1 (LDS application base) and the low field = 2 (scratch application base), and sets
   `SPI_GDBG_PER_VMID_CNTL.TRAP_EN` = 1.
8. Program the graphics doorbell entries in NBIF (section 4).
9. Start the RLC (section 7.3.1).
10. Start the command processor (section 7.3.2).
11. Enable the privileged-register, privileged-instruction and bad-opcode interrupts, and the end-of-pipe interrupts.

To stop the core, do the reverse: disable interrupts, unmap the queues (through MES), halt the engines (`CP_ME_CNTL.ME_HALT` and
`PFP_HALT` = 1; `CP_MEC_RS64_CNTL` with all pipe resets and `MEC_HALT` set), stop the RLC (`RLC_CNTL.RLC_ENABLE_F32` = 0) unless
firmware is loaded by the PSP, and disable the GFXHUB.

#### 7.3.1 RLC

When the PSP loaded the firmware the RLC is already running; only do steps 4 and 5.

1. Stop: `RLC_CNTL.RLC_ENABLE_F32` = 0.
2. Write `RLC_CGCG_CGLS_CTRL` = 0 and `RLC_PG_CNTL` = 0.
3. *Direct load only:* load the RLC firmware (section 8.3).
4. Clear-state buffer: allocate a buffer in video memory and fill it (section 7.3.3). Write its GPU address to `RLC_CSIB_ADDR_HI`
   and `RLC_CSIB_ADDR_LO` (low two bits cleared) and its size in bytes to `RLC_CSIB_LENGTH`.
5. Save/restore machine: `RLC_SRM_CNTL` |= `AUTO_INCR_ADDR` | `SRM_ENABLE` (PSP load path).
6. Start: if the GFXOFF feature is not going to be used set `RLC_PG_CNTL.SMU_HANDSHAKE_DISABLE`; set `RLC_CNTL.RLC_ENABLE_F32` = 1;
   wait 50 us.

RLC soft reset: set `GRBM_SOFT_RESET.SOFT_RESET_RLC`, wait 50 us, clear it, wait 50 us.

#### 7.3.2 Command processor

1. On a discrete card disable the GUI idle interrupts (`CP_INT_CNTL_RING0`: `CNTX_BUSY_INT_ENABLE`, `CNTX_EMPTY_INT_ENABLE`,
   `CMP_BUSY_INT_ENABLE`, `GFX_IDLE_INT_ENABLE` = 0).
2. *Direct load only:* load PFP, ME and MEC firmware (section 8.3).
3. Doorbell ranges (values are byte offsets in the doorbell BAR): `CP_RB_DOORBELL_RANGE_LOWER` = (graphics ring 0 index x 2) << 2,
   `CP_RB_DOORBELL_RANGE_UPPER` = (last graphics user queue index x 2) << 2; `CP_MEC_DOORBELL_RANGE_LOWER` = (KIQ index x 2) << 2,
   `CP_MEC_DOORBELL_RANGE_UPPER` = (last compute user queue index x 2) << 2. With the layout of section 4 these are 0x458, 0x7F8,
   0x0 and 0x450.
4. Un-halt the graphics engines: clear `CP_ME_CNTL.ME_HALT` and `PFP_HALT`, then poll until `CP_STAT` reads 0. Un-halt the compute
   engine: write `CP_MEC_RS64_CNTL` with `MEC_INVALIDATE_ICACHE` = 0, all `MEC_PIPEn_RESET` = 0, all `MEC_PIPEn_ACTIVE` = 1,
   `MEC_HALT` = 0; wait 50 us. (To halt: `MEC_INVALIDATE_ICACHE` = 1, resets = 1, active = 0, `MEC_HALT` = 1.)
5. Write `CP_MAX_CONTEXT` = 7 and `CP_DEVICE_ID` = 1.
6. Start the MES KIQ pipe and then the MES scheduler (section 7.4). From here on all queue mapping goes through MES.
7. Build a queue descriptor for every kernel compute ring and for the kernel graphics ring (section 10.3) and ask MES to map each
   one (ADD_QUEUE with `map_legacy_kq`).
8. Test every ring (section 10.7).

#### 7.3.3 Clear-state buffer format

The buffer is a little-endian dword stream:

1. dword 0: the number of register runs that follow.
2. For each run: the number of registers, the index of the first register (dword index of a context register, for example 0xA03E
   for byte offset 0x280F8), then that many values.

The runs and values for GFX12 are in [Navi4x.Structures.md](Navi4x.Structures.md), section 5. The RLC uses this buffer to restore
context registers after power gating.

#### 7.3.4 Kernel queues without MES

The kernel programs queue registers itself only when the MES does not own the kernel interface queue (KIQ on the MEC, the driver's
non-default mode) or when graphics rings are not mapped through a queue manager (non-"async" mode). The default for Navi 4x is MES
KIQ plus async graphics rings; the two direct sequences are given here because they are the only way to run a queue without MES
firmware (`gfx_v12_0.c`).

KIQ on the MEC (me 1, pipe and queue as chosen; banked by `GRBM_GFX_CNTL`):

1. `RLC_CP_SCHEDULERS`: keep bits 31:8, set the low byte to `0x80 | (me << 5) | (pipe << 3) | queue`.
2. Build the compute queue descriptor (section 10.3), select the queue, then write in this order:
   1. As an SR-IOV virtual function only: `CP_HQD_ACTIVE` = 0.
   2. `CP_PQ_WPTR_POLL_CNTL.EN` = 0.
   3. `CP_HQD_EOP_BASE_ADDR(_HI)`, `CP_HQD_EOP_CONTROL` (the EOP size field encodes 2^(EOP_SIZE+1) dwords),
      `CP_HQD_PQ_DOORBELL_CONTROL` from the descriptor.
   4. If `CP_HQD_ACTIVE` bit 0 reads 1: write `CP_HQD_DEQUEUE_REQUEST` = 1, poll (1 us steps, device time-out) until bit 0 of
      `CP_HQD_ACTIVE` clears, then write `CP_HQD_DEQUEUE_REQUEST`, `CP_HQD_PQ_RPTR`, `CP_HQD_PQ_WPTR_LO`, `CP_HQD_PQ_WPTR_HI` from the
      descriptor.
   5. `CP_MQD_BASE_ADDR(_HI)`, `CP_MQD_CONTROL`, `CP_HQD_PQ_BASE(_HI)`, `CP_HQD_PQ_CONTROL`, `CP_HQD_PQ_RPTR_REPORT_ADDR(_HI)`,
      `CP_HQD_PQ_WPTR_POLL_ADDR(_HI)`.
   6. With a doorbell: `CP_MEC_DOORBELL_RANGE_LOWER` = (KIQ doorbell index x 2) << 2, `CP_MEC_DOORBELL_RANGE_UPPER` = (last compute
      user queue doorbell index x 2) << 2.
   7. `CP_HQD_PQ_DOORBELL_CONTROL`, `CP_HQD_PQ_WPTR_LO/HI`, `CP_HQD_VMID`, `CP_HQD_PERSISTENT_STATE`, `CP_HQD_ACTIVE` from the
      descriptor.
   8. With a doorbell: `CP_PQ_STATUS.DOORBELL_ENABLE` = 1.
3. Keep a copy of the descriptor. After a GPU reset, restore the descriptor from the copy, clear the ring, and repeat step 2 (the
   descriptor is not rebuilt).
4. Un-halt the MEC (section 7.3.2 step 4), then map each kernel compute queue with a MAP_QUEUES packet on this KIQ (section 10.5).

Graphics ring 0 without a queue manager (pipe 0, the legacy `CP_RB0_*` interface):

1. `CP_RB_WPTR_DELAY` = 0, `CP_RB_VMID` = 0.
2. Select pipe 0 (`GRBM_GFX_CNTL.PIPEID` = 0, other fields kept).
3. `CP_RB0_CNTL`: `RB_BUFSZ` = log2(ring size in bytes / 8), `RB_BLKSZ` = `RB_BUFSZ` - 2, `KMD_QUEUE` = 1.
4. `CP_RB0_WPTR` = `CP_RB0_WPTR_HI` = 0; `CP_RB0_RPTR_ADDR(_HI)` = read-pointer write-back address (high part masked to the field
   width); `CP_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer shadow address.
5. Wait 1 ms, write `CP_RB0_CNTL` again with the same value.
6. `CP_RB0_BASE` = ring address >> 8, `CP_RB0_BASE_HI` = bits 63:32 of (ring address >> 8).
7. `CP_RB_ACTIVE` = 1.
8. Doorbell: `CP_RB_DOORBELL_CONTROL` read-modify-write `DOORBELL_OFFSET` = ring doorbell index, `DOORBELL_EN` = 1 (or only
   `DOORBELL_EN` = 0 without a doorbell); `CP_RB_DOORBELL_RANGE_LOWER.DOORBELL_RANGE_LOWER` = ring doorbell index;
   `CP_RB_DOORBELL_RANGE_UPPER` = its field mask (the whole range).
9. Write `CP_MAX_CONTEXT` = hardware contexts - 1 and `CP_DEVICE_ID` = 1, then un-halt PFP and ME (section 7.3.2 step 4).

### 7.4 MES bring-up

MES has two pipes, selected with `GRBM_GFX_CNTL` `MEID` = 3 and `PIPEID` = 0 (scheduler) or 1 (KIQ). Each pipe has a ring (created
with the generic ring allocator and a requested size of 1024; for the unit see [AmdgpuCore.md](AmdgpuCore.md)), a 2048-byte
end-of-pipe buffer and a compute-style queue descriptor. The doorbells are index 0x00B (pipe 0) and 0x00C (pipe 1).

KIQ pipe first:

1. Tell the RLC which queue is the kernel interface queue: read `RLC_CP_SCHEDULERS`, replace the low byte with
   `0x80 | (me << 5) | (pipe << 3) | queue` (me = 3, pipe = 1, queue = 0, giving 0xE8) and write it back.
2. *Direct load:* load the MES firmware for both pipes (section 8.3). *Direct or backdoor:* program the start addresses: with MES
   disabled, for each pipe select it and write `CP_MES_PRGRM_CNTR_START` / `_HI` = start address >> 2.
3. Enable MES: for each pipe, select it; optionally (firmware event log enabled) write `CP_MES_MSCRATCH_LO/HI` with the address of
   that pipe's scratch area (the log buffer must be zeroed again before every enable, or the firmware follows stale pointers and
   faults); set the pipe's reset bit in `CP_MES_CNTL`; write the start address registers again; then
   write `CP_MES_CNTL` = `MES_PIPE0_ACTIVE` (for pipe 1: `MES_PIPE0_ACTIVE | MES_PIPE1_ACTIVE`) with the reset bits clear. Wait 50 us
   (500 us with unified MES firmware). To disable MES: `CP_MES_CNTL` with both active bits 0, `MES_INVALIDATE_ICACHE` = 1, both pipe
   resets 1, `MES_HALT` = 1.
4. Initialise the KIQ queue descriptor (section 10.3) and write it into the hardware registers directly, with the pipe selected:
   `CP_HQD_VMID.VMID` = 0; `CP_HQD_PQ_DOORBELL_CONTROL.DOORBELL_EN` = 0; `CP_MQD_BASE_ADDR(_HI)`; `CP_MQD_CONTROL` = 0;
   `CP_HQD_PQ_BASE(_HI)`; `CP_HQD_PQ_RPTR_REPORT_ADDR(_HI)`; `CP_HQD_PQ_CONTROL`; `CP_HQD_PQ_WPTR_POLL_ADDR(_HI)`;
   `CP_HQD_PQ_DOORBELL_CONTROL`; `CP_HQD_PERSISTENT_STATE`; `CP_HQD_ACTIVE` = 1.
5. Read the firmware version of the pipe from `CP_MES_GP3_LO` (banked).
6. With unified MES firmware, send SET_HW_RSRC and SET_HW_RSRC_1 on the KIQ pipe.

Scheduler pipe:

1. `CP_UNMAPPED_DOORBELL`: `PROC_LSB` = 0xD, `ENABLE` = 1.
2. Initialise the scheduler queue descriptor and map it: with unified MES firmware by an ADD_QUEUE message on the KIQ pipe
   (`map_legacy_kq` = 1, queue type "scheduler queue"); otherwise by a MAP_QUEUES PM4 packet on the KIQ ring (section 10.5).
3. Send SET_HW_RSRC; if the scheduler version (low 12 bits, mask 0xFFF) is at least 0x4B also send SET_HW_RSRC_1.
4. Aggregated doorbells: write `CP_MES_DOORBELL_CONTROL1..5` with `DOORBELL_OFFSET` = the aggregated doorbell of priority level low,
   normal, medium, high and real-time respectively, `DOORBELL_EN` = 1, `DOORBELL_HIT` = 0. Then write `CP_HQD_GFX_CONTROL` =
   `DB_UPDATED_MSG_EN`.
5. Send QUERY_SCHEDULER_STATUS as a liveness test.

SET_HW_RSRC contents: for the scheduler pipe the VMID masks of both hubs that MES may hand to user queues, the hardware queue masks
(which queue slots of each compute, graphics and SDMA pipe MES may use), the five aggregated doorbells, `paging_vmid` = 0; for both
pipes the GPU addresses of a scheduler context page and of a query-status fence, the first five segment bases of the GC, MMHUB and
OSSSYS register blocks, and the flags `disable_reset` = 1, `disable_mes_log` = 1, `use_different_vmid_compute` = 1,
`enable_reg_active_poll` = 1, `enable_level_process_quantum_check` = 1, `unmapped_doorbell_handling` = 2, `oversubscription_timer`
= 50 (0 for scheduler versions below 0x8B), and `limit_single_process` = 1 when process isolation is enforced. SET_HW_RSRC_1 carries
`mes_kiq_unmap_timeout` = 0xA and the GPU address of a 4 KiB page for the cleaner-shader fence.

To stop the scheduler without unified firmware: select MES pipe 0; if `CP_HQD_ACTIVE` bit 0 is set write `CP_HQD_DEQUEUE_REQUEST` = 1
and poll until it clears; write `CP_HQD_PQ_DOORBELL_CONTROL` with `DOORBELL_EN` = 0, `DOORBELL_HIT` = 1, then 0; write 0 to
`CP_HQD_PQ_WPTR_LO`, `CP_HQD_PQ_WPTR_HI`, `CP_HQD_PQ_RPTR`.

### 7.5 SDMA bring-up

The two engines have identical register sets; engine 1's registers are at engine 0's index + 0x600, except the hypervisor-decoded
range 0x5880..0x589A (segment 1), where engine 1 is at + 0x20.

1. *Direct load only:* halt (`SDMA0_MCU_CNTL.HALT` = 1), load firmware (section 8.3).
2. Un-halt: `SDMA0_MCU_CNTL.HALT` = 0.
3. For each engine, program queue 0 (the kernel ring):
   1. `SDMA0_QUEUE0_RB_CNTL`: `RB_SIZE` = log2(ring size in dwords), `RB_PRIV` = 1.
   2. `SDMA0_QUEUE0_RB_RPTR`, `_RPTR_HI`, `_RB_WPTR`, `_WPTR_HI` = 0 (or the saved write pointer << 2 when restoring after a queue
      reset).
   3. `SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_LO/HI` = address of the write-pointer shadow; `SDMA0_QUEUE0_RB_RPTR_ADDR_HI/LO` = address of
      the read-pointer report (low two bits clear).
   4. In the control value set `RPTR_WRITEBACK_ENABLE` = 1, `WPTR_POLL_ENABLE` = 0, `MCU_WPTR_POLL_ENABLE` = 1.
   5. `SDMA0_QUEUE0_RB_BASE` = ring address >> 8, `_RB_BASE_HI` = ring address >> 40.
   6. `SDMA0_QUEUE0_MINOR_PTR_UPDATE` = 1; write the write pointer registers (pointer << 2); program `SDMA0_QUEUE0_DOORBELL.ENABLE`
      = 1 and `SDMA0_QUEUE0_DOORBELL_OFFSET.OFFSET` = doorbell dword index; for engine 0 program the NBIF SDMA doorbell range;
      `SDMA0_QUEUE0_MINOR_PTR_UPDATE` = 0.
   7. `SDMA0_WATCHDOG_CNTL.QUEUE_HANG_COUNT` = max(time-out in units of 100 ms, 1).
   8. `SDMA0_UTCL1_CNTL`: `RESP_MODE` = 3, `REDO_DELAY` = 9. `SDMA0_UTCL1_PAGE`: read it, AND with 0x00FF0FFF (this clears the
      policy bits 15:12 and also bits 31:24), then set `RD_L2_POLICY` (bits 13:12) = 2 and `WR_L2_POLICY` (bits 15:14) = 3. The
      policy encodings are 0 LRU, 1 stream, 2 no-allocate, and for writes also 3 bypass; the defaults are "no-allocate" for reads
      and "bypass" for writes.
   9. `SDMA0_MCU_CNTL`: `HALT` = 0, `RESET` = 0.
   10. `SDMA0_QUEUE0_RB_CNTL.RB_ENABLE` = 1 (written together with the bits of step 4); `SDMA0_QUEUE0_IB_CNTL.IB_ENABLE` = 1.
   11. Ring test (section 10.7).
4. Enable the trap interrupt per engine: `SDMA0_CNTL.TRAP_ENABLE` = 1.

To stop: clear `RB_ENABLE` and `IB_ENABLE` of queue 0 on both engines, then `SDMA0_MCU_CNTL.HALT` = 1. Engine idle test:
`SDMA0_STATUS_REG.IDLE` = 1 on both engines. Soft reset of one engine: stop the queues; set `HALT` and `RESET` in `SDMA0_MCU_CNTL`;
write `SDMA0_QUEUE0_PREEMPT` = 0; wait 100 us; write `GRBM_SOFT_RESET` = `SOFT_RESET_SDMA0` << engine, read it back, wait 100 us; write
0, read back, wait 100 us; then run the bring-up again.

### 7.6 Topology and harvesting

- Shader engines and arrays: for each (SE, SA) pair the array is active when the corresponding bit is clear in
  `GRBM_CC_GC_SA_UNIT_DISABLE.SA_DISABLE | GRBM_GC_USER_SA_UNIT_DISABLE.SA_DISABLE`.
- Render backends: global mask = NOT (`CC_RB_BACKEND_DISABLE.BACKEND_DISABLE` | `GC_USER_RB_BACKEND_DISABLE.BACKEND_DISABLE`), limited
  to the number of backends. The kernel then keeps only the backends of active shader arrays: with w = (backends per SE / arrays per
  SE), array i (i = SE x arrays per SE + SA) owns backend bits [i x w, i x w + w); the enabled mask is the union over active arrays
  ANDed with the global mask, and its population count is the number of render backends reported to user space.
- Work group processors: select the SE/SA with `GRBM_GFX_INDEX`; active WGP mask = NOT (`CC_GC_SHADER_ARRAY_CONFIG.INACTIVE_WGPS` |
  `GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_WGPS`), limited to (maximum compute units per array / 2) bits. Each WGP is two compute
  units, so each set bit expands to two bits in the compute-unit bitmap reported to user space.
- From `GB_ADDR_CONFIG`: number of pipes = 1 << `NUM_PIPES`, packers = 1 << `NUM_PKRS`, pipe interleave = 256 << `PIPE_INTERLEAVE_SIZE`
  bytes, maximum compressed fragments = 1 << `MAX_COMPRESSED_FRAGS`, backends per SE = 1 << `NUM_RB_PER_SE`, shader engines = 1 <<
  `NUM_SHADER_ENGINES`. On GFX12 the value has no effect on surface addressing (the swizzle equations have no pipe terms).

## 8. Firmware

### 8.1 Files

All files are in the `amdgpu/` firmware directory. `<gc>` is `gc_12_0_0` (Navi 44) or `gc_12_0_1` (Navi 48).

| File | Engine | Header type | Notes |
|---|---|---|---|
| `<gc>_pfp.bin`, `<gc>_me.bin`, `<gc>_mec.bin` | PFP, ME, MEC (RS64) | graphics header v2.0 | code and data parts, start address |
| `<gc>_rlc.bin` (`gc_12_0_1_rlc_kicker.bin` on some Navi 48 boards) | RLC | RLC header v2.0..v2.2 | |
| `<gc>_imu.bin` (`gc_12_0_1_imu_kicker.bin`) | IMU | IMU header v1.0 | IRAM and DRAM parts |
| `<gc>_toc.bin` | RLC autoload table of contents | PSP firmware header v1.0 | only for backdoor autoload |
| `<gc>_mes.bin`, `<gc>_mes1.bin` | MES pipe 0, pipe 1 | MES header v1.0 | |
| `<gc>_uni_mes.bin` | MES, both pipes | MES header v1.0 | "unified MES", used when enabled |
| `sdma_7_0_0.bin`, `sdma_7_0_1.bin` | SDMA | SDMA header v3.0 | one image for both engines |
| `psp_14_0_2_sos.bin`, `psp_14_0_2_ta.bin`, `psp_14_0_3_sos.bin`, `psp_14_0_3_ta.bin` (+ `_kicker` variants for 14.0.3) | PSP | see [FirmwarePspSmu.md](FirmwarePspSmu.md) | |
| `smu_14_0_2.bin`, `smu_14_0_3.bin` (`smu_14_0_3_kicker.bin`) | SMU | see [FirmwarePspSmu.md](FirmwarePspSmu.md) | |
| `vcn_5_0_0.bin` | VCN | see [VideoCodecs.md](VideoCodecs.md) | |
| `dcn_4_0_1_dmcub.bin` | DCN 4.0.1 display microcontroller (DMUB) | see [DisplayCore.md](DisplayCore.md) | `display/amdgpu_dm/amdgpu_dm_dmub.h` |

**Kicker images.** A board takes the `_kicker` variant of the RLC, IMU, PSP SOS, PSP TA and SMU images exactly when its PCI device id
and PCI revision match an entry of a fixed list (`amdgpu/amdgpu_ucode.c`): device 0x7551 revision 0xC8 (a Navi 48 board, since the
graphics images it selects are `gc_12_0_1_*`), and device 0x744B revision 0x00 (a Navi 31 board, see [Navi3x.md](Navi3x.md)). The
SR-IOV virtual function never loads an RLC image.

**Which MP0/MP1 version goes with which chip.** The driver never pairs them: it takes the MP0 and MP1 versions from the IP discovery
table and handles 14.0.2 and 14.0.3 in the same code paths, so neither the kernel, Mesa, libdrm nor the firmware images (whose
strings name no chip) state the pairing. The one piece of evidence is the kicker list: the 0x7551 revision 0xC8 board selects
`gc_12_0_1_*` kicker images for the graphics core and `psp_14_0_3_*` and `smu_14_0_3` kicker images, and linux-firmware ships kicker
images only for those versions; so Navi 48 (GC 12.0.1) has MP0/MP1 14.0.3. That Navi 44 (GC 12.0.0) has 14.0.2 is the remaining
combination, not a stated fact; it needs the hardware check listed in section 19. The two versions differ in the driver in these
places: RAS is supported only on MP0 14.0.3 (section 15.8); the firmware-reservation query (the PSP commands that report the
firmware-reserved video memory ranges) needs PSP SOS version 0x3B0E0D or later on 14.0.2 and 0x3A0E14 or later on 14.0.3
(`amdgpu_psp.c`); the SMU message that enables the graphics power features is sent only on MP1 14.0.2 (`smu_v14_0_2_ppt.c`); and
the metrics energy accumulator is reported only on MP1 14.0.3 with SMU firmware 0x00685000 or later.

Header layouts (all fields 32-bit little-endian unless noted). Every file starts with the common header:

| Offset | Field |
|---|---|
| 0x00 | total size in bytes (header and images) |
| 0x04 | header size in bytes |
| 0x08 | header version major (16 bits), 0x0A header version minor (16 bits) |
| 0x0C | IP version major (16 bits), 0x0E IP version minor (16 bits) |
| 0x10 | microcode version |
| 0x14 | microcode size in bytes |
| 0x18 | microcode offset from the start of the file |
| 0x1C | CRC-32 of the payload |

Extensions that follow the common header at offset 0x20:

| Header | Fields in order |
|---|---|
| graphics v2.0 | feature version; code size; code offset; data size; data offset; start address low; start address high |
| IMU v1.0 | IRAM size; IRAM offset; DRAM size; DRAM offset (the kernel takes the IRAM at the common microcode offset and the DRAM right after it) |
| SDMA v3.0 | feature version; code offset; code size |
| MES v1.0 | code version; code size; code offset; data version; data size; data offset; code start address low, high; data start address low, high |
| RLC v2.1 (after the v2.0 part) | direct register list length; then for each of "cntl", "gpm", "srm": version, feature version, size, offset |
| RLC v2.2 (after v2.1) | IRAM size; IRAM offset; DRAM size; DRAM offset |

Minimum firmware versions for optional features:

| Feature | Requirement |
|---|---|
| User-mode queues (graphics, compute) | ME >= 3090, PFP >= 3190, MEC >= 3450, MES scheduler >= 147 |
| User-mode queues (SDMA) | SDMA firmware >= 7966358 |
| Cleaner shader (clears state between processes) | ME >= 2480, PFP >= 2530, MEC >= 2680, MES >= 100 |
| Per-queue reset of kernel graphics and compute rings | ME >= 2660, MEC >= 2920, not an SR-IOV virtual function |
| Queue reset performed by MES (RESET message) | MES scheduler >= 0x8D on GC 12.0.x (0x7B on GC 12.1) |
| SUSPEND/RESUME of all gangs at once | always available on GC 12 (`suspend_all_gangs`) |
| PASID TLB invalidation through MES | unified MES, scheduler version >= 0x84 |
| `remove_queue_after_reset` in REMOVE_QUEUE | MES scheduler >= 0x5A |
| UPDATE_DB_SUMMARIZER_TIMEOUT packet | PFP >= 2680 |

### 8.2 Loading through the PSP

The normal path. The PSP boot sequence and the "load IP firmware" command are described in [FirmwarePspSmu.md](FirmwarePspSmu.md);
the parts specific to MP0 14.0.x:

- Sign of life: `MPASP_SMN_C2PMSG_81` non-zero means the security OS runs; every boot-loader step is skipped in that case.
- Boot-loader handshake: wait until bit 31 of `MPASP_SMN_C2PMSG_35` is set (retry up to 10 times). To load a component copy the image
  to the PSP private buffer, write the buffer's GPU address >> 20 to `MPASP_SMN_C2PMSG_36`, write the boot-loader command to
  `MPASP_SMN_C2PMSG_35`, and wait for bit 31 again. Components in order: key database, SPL table, system driver, SoC driver,
  interface driver, debug (HAD) driver, RAS driver, IP key manager driver, then the security OS. After the security OS command wait
  20 ms and then until `MPASP_SMN_C2PMSG_81` changes.
- Command ring: wait for the ready flag (bit 31) in `MPASP_SMN_C2PMSG_64`; write the ring address to `MPASP_SMN_C2PMSG_69` (low) and
  `_70` (high), the ring size to `_71`, the ring type << 16 to `_64`; wait 20 ms and then for the response flag in `_64` (bit 31 set,
  status in the low 16 bits). The write pointer is `MPASP_SMN_C2PMSG_67`. To destroy the rings write the destroy command to `_64` and
  wait the same way.
- MP0 14.0.5 uses a single TOC image and TA image (`psp_14_0_5_toc.bin`, `psp_14_0_5_ta.bin`) instead of an SOS image.

After the PSP has loaded the graphics images the RLC autoload distributes them; the driver only has to wait (section 7.3 step 2) and
program the start addresses.

### 8.3 Direct load of each engine

**Start addresses (all load paths except that direct load does it as part of the load).** The start address is the 64-bit value
`hi:lo` from the firmware header. For each pipe select it with `GRBM_GFX_CNTL` and write

- `..._PRGRM_CNTR_START` = `(hi << 30) | (lo >> 2)`,
- `..._PRGRM_CNTR_START_HI` = `hi >> 2`,

then pulse the pipe's reset bit (set, write, clear, write). PFP and ME: 2 pipes, `MEID` 0, registers `CP_PFP_PRGRM_CNTR_START(_HI)`
and `CP_ME_PRGRM_CNTR_START(_HI)`, reset bits in `CP_ME_CNTL`. MEC: `MEID` 1, pipes 0..3 after a PSP load (0..1 after a backdoor
load), `CP_MEC_RS64_PRGRM_CNTR_START(_HI)`, reset bits in `CP_MEC_RS64_CNTL`.

**PFP (and ME, which is identical with `CP_ME_*` registers).**

1. Copy the code part to a buffer in video memory aligned to 64 KiB, and the data part to a second buffer aligned to 64 KiB with one
   copy per pipe (each copy at a 64 KiB aligned offset).
2. `CP_PFP_IC_BASE_LO/HI` = code buffer address. `CP_PFP_IC_BASE_CNTL`: `VMID` = 0, `CACHE_POLICY` = 0, `EXE_DISABLE` = 0.
3. Poll `CP_PFP_IC_OP_CNTL.INVALIDATE_CACHE_COMPLETE` (up to 50 ms); set `PRIME_ICACHE`; poll `ICACHE_PRIMED`.
4. For each pipe: select it; `CP_GFX_RS64_DC_BASE0_LO/HI` = that pipe's data copy.
5. `CP_GFX_RS64_DC_BASE_CNTL`: VMID 0, cache policy 0. Set `CP_GFX_RS64_DC_OP_CNTL.INVALIDATE_DCACHE`; poll
   `INVALIDATE_DCACHE_COMPLETE`.
6. Program the start addresses.

**MEC.** Same idea with `CP_CPC_IC_BASE_LO/HI`, `CP_CPC_IC_BASE_CNTL`, `CP_MEC_MDBASE_LO/HI` (per pipe), `CP_MEC_DC_BASE_CNTL`,
`CP_MEC_DC_OP_CNTL.INVALIDATE_DCACHE` (poll complete), `CP_CPC_IC_OP_CNTL.INVALIDATE_CACHE` (poll complete), then start addresses.

**MES (per pipe).** Disable MES. Copy code to a page-aligned buffer and data to a 64 KiB aligned buffer in video memory. Select the
pipe. `CP_MES_IC_BASE_CNTL` = 0; `CP_MES_IC_BASE_LO/HI` = code address; `CP_MES_MIBOUND_LO` = 0x1FFFFF; `CP_MES_MDBASE_LO/HI` = data
address; `CP_MES_MDBOUND_LO` = 0x7FFFF. Once (after the last pipe): `CP_MES_IC_OP_CNTL` with `PRIME_ICACHE` = 0 and
`INVALIDATE_CACHE` = 1, then `PRIME_ICACHE` = 1.

**RLC.** `RLC_GPM_UCODE_ADDR` = 0x2000; write every code dword to `RLC_GPM_UCODE_DATA`; `RLC_GPM_UCODE_ADDR` = firmware version. With
a v2.2 header also: `RLC_LX6_IRAM_ADDR` = 0, stream to `RLC_LX6_IRAM_DATA`, address = version; the same for `RLC_LX6_DRAM_ADDR/DATA`;
then `RLC_LX6_CNTL`: `PDEBUG_ENABLE` = 1, `BRESET` = 0.

**IMU.**

1. Load: `GFX_IMU_I_RAM_ADDR` = 0; write every IRAM dword to `GFX_IMU_I_RAM_DATA`; `GFX_IMU_I_RAM_ADDR` = firmware version. The same
   for the DRAM with `GFX_IMU_D_RAM_ADDR` / `GFX_IMU_D_RAM_DATA`.
2. Set up: `GFX_IMU_C2PMSG_ACCESS_CTRL0` = 0x00FFFFFF, `GFX_IMU_C2PMSG_ACCESS_CTRL1` = 0x0000FFFF. In debug mode (discrete cards):
   `GFX_IMU_C2PMSG_16` |= 1 and `GFX_IMU_SCRATCH_10` |= 0x20010007. (APUs run the IMU in "mission" mode and skip this.)
3. Start: clear bit 0 of `GFX_IMU_CORE_CTRL`; poll until `GFX_IMU_GFX_RESET_CTRL` & 0x1F == 0x1F.

**SDMA (per engine).** Copy the code to a page-aligned buffer in video memory. `SDMA0_IC_CNTL.GPA` = 0; `SDMA0_IC_BASE_LO/HI` = buffer
address; set `SDMA0_IC_OP_CNTL.PRIME_ICACHE`; poll until `SDMA0_IC_OP_CNTL.ICACHE_PRIMED` = 1 and
`SDMA0_STATUS_REG.UCODE_INIT_DONE` = 1.

### 8.4 RLC backdoor autoload

1. Parse the TOC file: after the PSP header it is an array of two-dword entries. Dword 0: bits 24:0 offset, bits 31:25 firmware id.
   Dword 1: bits 4:3 memory destination, bits 8:5 an image code used for virtual-function reset, bit 12 "size x16", bits 31:14 size.
   The byte offset of an image in the autoload buffer is `offset * 8 * 4`; its byte size is `size * 4`, or `size * 1024 * 4` when
   the "size x16" bit is set. The ids are in [Navi4x.Structures.md](Navi4x.Structures.md), section 6. The array ends at the first
   entry whose id is 0.
2. Buffer size: the sum of all entry sizes; if that is less than the offset of id 76 (the highest id), use that entry's offset +
   size instead; at least 23 MiB. Allocate it in video memory with 64 KiB alignment.
3. Copy each image to its offset, zero padding to the entry size: RS64_PFP (18) code, PFP pipe 0/1 stack (23, 24) = the data part;
   RS64_ME (19), ME stacks (25, 26); RS64_MEC (20), MEC stacks pipe 0..3 (27..30); RLC_G_UCODE (1); RLCG_SCRATCH (3) and RLC_SRM_ARAM
   (4) from the RLC v2.1 lists; RLX6_UCODE (7) and RLX6_DRAM_BOOT (9) from the RLC v2.2 parts; SDMA_UCODE_TH0 (11); RS64_MES_P0 (16)
   and P1 (17) code with their stacks (21, 22) = data parts; the TOC itself as RLC_TOC (2): before it is copied, the second-to-last
   dword of the TOC entry (dword index size/4 - 2, counted from the start of the TOC payload, with size the RLC_TOC entry size) is
   set to (165 << 24) | 1, the TOC format version. Copy order: SDMA, then the graphics and RLC images, then MES, then the TOC. An
   image longer than its entry is truncated to the entry size; a shorter one is zero-padded.
4. `GFX_IMU_RLC_BOOTLOADER_ADDR_HI/LO` = buffer address + offset of the RLC_G_UCODE entry - start of the video memory address
   space; `GFX_IMU_RLC_BOOTLOADER_SIZE` = size of the RLC_G_UCODE entry.
5. If power management (DPM) is on: load, set up and start the IMU, then set `GPA_OVERRIDE` in `CPC_PSP_DEBUG` and `CPG_PSP_DEBUG`
   (this disables GPA mode).
   Otherwise: set `RLC_GPM_THREAD_ENABLE` `THREAD0_ENABLE` and `THREAD1_ENABLE`, and `RLC_CNTL.RLC_ENABLE_F32` = 1.

### 8.5 IMU register RAM (backdoor path)

Before the IMU starts it is given a list of register writes that it replays when it powers the graphics core up.

1. `GFX_IMU_RLC_RAM_INDEX` = 2.
2. For each entry: `GFX_IMU_RLC_RAM_ADDR_HIGH` = 0, `GFX_IMU_RLC_RAM_ADDR_LOW` = register dword address (segment base + index) |
   0x001C0000 (a different mask where noted), `GFX_IMU_RLC_RAM_DATA` = value.
3. Terminate with an entry of three zeros, then set `RAM_VALID` in `GFX_IMU_RLC_RAM_INDEX`.

Entries in order (GC 12.0.0 and 12.0.1 use the same table):

| # | Register | Value | Note |
|---|---|---|---|
| 1..3 | `CH_PIPE_STEER`, `GL1X_PIPE_STEER`, `GL1_PIPE_STEER` | 0x000001E4 each | |
| 4..7 | `GL2_PIPE_STEER_0..3` | 0x13571357, 0x64206420, 0x02460246, 0x75317531 | |
| 8 | `GL2C_CTRL3` | 0xC0D41183 | |
| 9, 10 | `SDMA0_CHICKEN_BITS`, `SDMA1_CHICKEN_BITS` | 0x0507D1C0 | |
| 11 | `CP_RB_WPTR_POLL_CNTL` | 0x00600100 | |
| 12, 13 | `GC_EA_CPWD_SDP_CREDITS`, `GC_EA_SE_SDP_CREDITS` | 0x003F7FFF, 0x003F7EBF | |
| 14..16 | `GC_EA_CPWD_SDP_TAG_RESERVE0`, `GC_EA_CPWD_SDP_TAG_RESERVE1`, `GC_EA_CPWD_SDP_TAG_RESERVE2` | 0x02E00000, 0x0001A078, 0 | |
| 17..19 | `GC_EA_SE_SDP_TAG_RESERVE0..2` | 0, 0x00012030, 0 | |
| 20, 21 | `GC_EA_CPWD_SDP_VCC_RESERVE0..1` | 0x19041000, 0x80000000 | |
| 22, 23 | `GC_EA_SE_SDP_VCC_RESERVE0..1` | 0x1E080000, 0x80000000 | |
| 24, 25 | `GC_EA_CPWD_SDP_PRIORITY`, `GC_EA_SE_SDP_PRIORITY` | 0x00000880, 0x00008880 | |
| 26, 27 | `GC_EA_CPWD_SDP_ARB_FINAL`, `GC_EA_SE_SDP_ARB_FINAL` | 0x17, 0x77 | |
| 28, 29 | `GC_EA_CPWD_SDP_ENABLE`, `GC_EA_SE_SDP_ENABLE` | 1, 1 | |
| 30 | `GCVM_L2_PROTECTION_FAULT_CNTL2` | 0x00020000 | |
| 31 | `GCMC_VM_APT_CNTL` | 0x0000000C | |
| 32 | `GCMC_VM_CACHEABLE_DRAM_ADDRESS_END` | 0x000FFFFF | |
| 33, 34 | `GC_EA_CPWD_MISC`, `GC_EA_SE_MISC` | 0x91, 0x91 | |
| 35 | `GRBM_GFX_INDEX` | 0xE0000000 | |
| 36 | `GCR_GENERAL_CNTL` | 0x00008500 | |
| 37 | `PA_CL_ENHANCE` | 0x00880007 | |
| 38 | `TD_CNTL` | 0x00000001 | |
| 39..46 | four pairs: `GRBM_GFX_INDEX` = 0x0, 0x1, 0x100, 0x101, each followed by `RMI_GENERAL_CNTL` = 0x01E00000 | | one pair per render-backend instance |
| 47 | `GRBM_GFX_INDEX` | 0xE0000000 | |
| 48 | `GB_ADDR_CONFIG` | 0x08200545 | |
| 49 | `GRBMH_CP_PERFMON_CNTL` | 0 | |
| 50 | `CB_PERFCOUNTER0_SELECT1` | 0x000FFFFF | |
| 51 | `CP_DEBUG_2` | 0x00020000 | |
| 52 | `CP_CPC_DEBUG` | 0x00500010 | |
| 53 | `GCMC_VM_MX_L1_TLB_CNTL` | 0x00000500 | |
| 54, 55 | `GCMC_VM_SYSTEM_APERTURE_LOW_ADDR`, `_HIGH_ADDR` | 1, 0 | |
| 56, 57 | `GCMC_VM_LOCAL_FB_ADDRESS_START`, `_END` | 0, 0xF | |
| 58 | `GCMC_VM_FB_LOCATION_BASE` | table value 0x6000, replaced by video memory start >> 24 | |
| 59 | `GCMC_VM_FB_LOCATION_TOP` | table value 0x600F, replaced by video memory end >> 24 | |
| 60, 61 | `GCVM_CONTEXT0_CNTL`, `GCVM_CONTEXT1_CNTL` | 0, 0 | |
| 62 | `GCMC_VM_NB_TOP_OF_DRAM_SLOT1` | 0xFF800000 | address mask 0xE0000000 instead of 0x001C0000 |
| 63, 64 | `GCMC_VM_NB_LOWER_TOP_OF_DRAM2`, `GCMC_VM_NB_UPPER_TOP_OF_DRAM2` | 1, 0xFFFF | |
| 65 | `GCMC_VM_AGP_BASE` | table value 0, replaced by 0x00FFFFFF | |
| 66, 67 | `GCMC_VM_AGP_BOT`, `GCMC_VM_AGP_TOP` | 2, 0 | |
| 68 | `GCVM_L2_PROTECTION_FAULT_CNTL` | 0x00001FFC | |
| 69 | `GCMC_VM_MX_L1_TLB_CNTL` | 0x00000551 | |
| 70 | `GCVM_L2_CNTL` | 0x00080603 | |
| 71 | `GCVM_L2_CNTL2` | 0x00000003 | |
| 72 | `GCVM_L2_CNTL3` | 0x00100003 | |
| 73 | `GCVM_L2_CNTL5` | 0x00003FE0 | |
| 74, 75 | `GCMC_VM_SYSTEM_APERTURE_LOW_ADDR`, `_HIGH_ADDR` | 0x0003D000, 0x0003D7FF | |
| 76, 77 | `GCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB`, `GCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB` | 0, 0 | |

The kernel also contains a second path that takes the list
from the RLC firmware image and rewrites `GRBM_GFX_INDEX` selections into address bits (low word: `SE_BROADCAST` << 18 |
`SA_BROADCAST` << 19 | `INSTANCE_BROADCAST` << 20 | `SE_INDEX` << 21 | `SA_INDEX` << 25 | instance low 5 bits; high word: instance >>
5), but in this tree that path is never taken.

### 8.6 MES message protocol

Messages are 64-dword frames written to the MES ring of a pipe (section 10.4).

## 9. Memory management

### 9.1 Address spaces

| Item | GC 12.0.x value |
|---|---|
| GPU virtual address space | 256 TiB (48 bits), split into a low and a high half by sign extension as on earlier generations |
| Page table | 4 levels (the hardware "depth" field is 3), 512 entries of 8 bytes per level, 4 KiB pages |
| Video memory location | read back from `MMMC_VM_FB_LOCATION_BASE` (field `FB_BASE`, << 24); physical offset `MMMC_VM_FB_OFFSET` << 24 |
| GART (VMID 0 mapping of system pages) | 512 MiB by default, one-level table of 8-byte entries in video memory |
| VMIDs | 0 = kernel; 1..7 graphics processes; 8..15 compute processes when kernel-managed compute queues are used |
| Shared aperture (compute) | 0x2000_0000_0000_0000, 4 GiB |
| Private aperture (compute) | 0x1000_0000_0000_0000, 4 GiB |
| Hubs | GFXHUB (graphics core, SDMA) and MMHUB (VCN, JPEG, display, LSDMA) |

### 9.2 Page table entry format

| Bits | Name | Meaning |
|---|---|---|
| 0 | VALID | entry is valid |
| 1 | SYSTEM | page is system memory (not video memory) |
| 2 | SNOOPED | cache-snooped access |
| 3 | TMZ | encrypted (trusted memory zone) page |
| 4 | EXECUTABLE | |
| 5 | READABLE | |
| 6 | WRITEABLE | |
| 11:7 | FRAG | fragment size: the entry is part of an aligned run of 2^FRAG pages mapped contiguously |
| 47:12 | address | physical page address (mask 0x0000_FFFF_FFFF_F000) |
| 55:54 | MTYPE | memory type: 0 normal cached (default), 3 uncached; the full hardware enumeration is 0 C_RW_US, 2 C_RO_S, 3 UC, 4 C_RW_S, 6 C_RO_US in a wider field of which the kernel uses two bits |
| 56 | PRT | partially-resident texture page: accesses to an invalid page with this bit do not fault |
| 58 | DCC | GFX12: the page holds a compressed surface (the memory controller keeps compression metadata for it) |
| 59 | BUS_ATOMICS | GC 12.1 only: the page may be the target of atomic operations carried over the bus. GC 12.0.x leaves it clear (no code path of `gmc_v12_0.c` sets it). On GC 12.1 `gmc_v12_1.c` sets it on every mapping whose memory is local video memory, or when the PCIe link supports atomics; it is set on NPA pages (section 16.6), by `kfd_svm.c` for shared-virtual-memory ranges on GC 12.1.0 when the link supports atomics, and by `amdgpu_ualink.c` for UALink peer mappings |
| 62:58 | BFS (directory entries) | block fragment size in a directory entry |
| 63 | IS_PTE / PDE-as-PTE | on a directory entry: this entry is a leaf (huge page) |

Rules:

- A directory entry address must have no bits set in 0xFFFF_0000_0000_003F. Directory entries that point to tables in video memory
  hold the table's physical address (GPU address - video memory start + video memory physical offset).
- GART entries are written as VALID | SYSTEM | SNOOPED | READABLE | WRITEABLE with MTYPE uncached and EXECUTABLE; every leaf written by
  the kernel on GFX12 also carries IS_PTE (bit 63).
- A PRT page is written as PRT | SNOOPED | SYSTEM | IS_PTE with VALID clear.
- A buffer created with the GFX12 DCC flag gets the DCC bit in all its entries; an "uncached" buffer gets MTYPE = 3.
- Buffers with the DCC flag are aligned in video memory: with `t` = number of texture channel caches, alignment = (`t` / 4 if `t` is
  a power of two, else `t` rounded up to a power of two) x `t` KiB.

Page table updates are done with SDMA packets: WRITE (literal entries), PTEPDE (generate a run of entries from a base, an increment and
flags) and COPY (copy entries from the GART table); see section 10.6.

### 9.3 Enabling a hub

The same sequence is used for GFXHUB (register prefix `GCVM_`/`GCMC_`) and MMHUB (`MMVM_`/`MMMC_`).

1. Context 0 (GART): `*VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` = physical address of the GART table | 1 (valid bit);
   `*VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32/HI32` = GART start >> 12 and >> 44;
   `*VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32/HI32` = GART end >> 12 and >> 44.
2. System aperture: `*MC_VM_AGP_BASE` = 0, `*MC_VM_AGP_BOT` = AGP start >> 24, `*MC_VM_AGP_TOP` = AGP end >> 24;
   `*MC_VM_SYSTEM_APERTURE_LOW_ADDR` = min(video memory start, AGP start) >> 18; `*MC_VM_SYSTEM_APERTURE_HIGH_ADDR` = max(video
   memory end, AGP end) >> 18; `*MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB/MSB` = scratch page physical address >> 12 and >> 44;
   `*VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32/HI32` = dummy page address >> 12 and >> 44; `*VM_L2_PROTECTION_FAULT_CNTL2`:
   `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY` = 1 (GFXHUB also `ENABLE_RETRY_FAULT_INTERRUPT` = 1).
3. TLB: `*MC_VM_MX_L1_TLB_CNTL`: `ENABLE_L1_TLB` = 1, `SYSTEM_ACCESS_MODE` = 3, `ENABLE_ADVANCED_DRIVER_MODEL` = 1,
   `SYSTEM_APERTURE_UNMAPPED_ACCESS` = 0, `ECO_BITS` = 0, `MTYPE` = uncached.
4. L2 cache: `*VM_L2_CNTL`: `ENABLE_L2_CACHE` = 1, `ENABLE_L2_FRAGMENT_PROCESSING` = 0, `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` = 1,
   `L2_PDE0_CACHE_TAG_GENERATION_MODE` = 0, `PDE_FAULT_CLASSIFICATION` = 0, `CONTEXT1_IDENTITY_ACCESS_MODE` = 1,
   `IDENTITY_MODE_FRAGMENT_SIZE` = 0. `*VM_L2_CNTL2`: `INVALIDATE_ALL_L1_TLBS` = 1, `INVALIDATE_L2_CACHE` = 1. `*VM_L2_CNTL3`: start
   from the default (0x80120007 GFXHUB, 0x80100007 MMHUB) and set `BANK_SELECT` = 9, `L2_CACHE_BIGK_FRAGMENT_SIZE` = 6.
   `*VM_L2_CNTL4`: default 0xC1 with `VMC_TAP_PDE_REQUEST_PHYSICAL` = 0 and `VMC_TAP_PTE_REQUEST_PHYSICAL` = 0. `*VM_L2_CNTL5`: default
   0x3FE0 with `L2_CACHE_SMALLK_FRAGMENT_SIZE` = 0.
5. Context 0 control: `*VM_CONTEXT0_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 0,
   `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 0.
6. Disable the identity aperture: `*VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32/HI32` = 0xFFFFFFFF / 0xF, `_HIGH_ADDR_LO32/HI32` =
   0, `*VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32/HI32` = 0.
7. Contexts 1..15 (register for context n is the context 1 register + n - 1 times the per-context stride): `*VM_CONTEXTn_CNTL`:
   `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 3, `PAGE_TABLE_BLOCK_SIZE` = 0 (block size 9 bits minus 9), all of
   `RANGE_`, `DUMMY_PAGE_`, `PDE0_`, `VALID_`, `READ_`, `WRITE_`, `EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT` = 1,
   `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 1 unless retry faults are disabled. Start address 0; end address = number of pages in
   the address space - 1 (LO32/HI32).
8. Invalidation engines 0..17: `*VM_INVALIDATE_ENGn_ADDR_RANGE_LO32` = 0xFFFFFFFF, `_HI32` = 0x1F.
9. Fault defaults: on GFXHUB set `CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE` = 1. In `*VM_L2_PROTECTION_FAULT_CNTL` set every
   `*_PROTECTION_FAULT_ENABLE_DEFAULT` field (RANGE, PDE0, PDE1, PDE2, TRANSLATE_FURTHER, NACK, DUMMY_PAGE, VALID, READ, WRITE, EXECUTE)
   to 1 to stop on faults (0 to redirect faults to the dummy page), and `CRASH_ON_NO_RETRY_FAULT` and `CRASH_ON_RETRY_FAULT` to the
   opposite value.
10. Flush the TLB of VMID 0.

To disable a hub: write 0 to all 16 `*VM_CONTEXTn_CNTL`; clear `ENABLE_L1_TLB` and `ENABLE_ADVANCED_DRIVER_MODEL`; clear
`ENABLE_L2_CACHE`; write `*VM_L2_CNTL3` = 0.

MMHUB clock gating: clear `DISABLE_RDRET_TAP_CHAIN_FGCG` and `DISABLE_WRRET_TAP_CHAIN_FGCG` in `DAGB0_CNTL_MISC2` and
`DAGB1_CNTL_MISC2` to enable gating, set them to disable. ATHUB: `ATHUB_MISC_CNTL.CG_ENABLE` (clock gating) and
`CG_MEM_LS_ENABLE` (memory light sleep).

### 9.4 Per-process page tables and TLB flush

To bind a page directory to VMID n: write its address | 1 to `*VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` + n x context stride, then
flush.

Direct flush of VMID n on a hub, using invalidation engine 17 (all steps under one lock shared by both hubs). Before it, flush the HDP
(section 6.5). A GFXHUB flush is skipped while the graphics core is powered off (before its bring-up has started).

1. MMHUB only (and not as an SR-IOV virtual function): acquire the engine semaphore by reading `MMVM_INVALIDATE_ENG17_SEM` (1 us
   steps, device time-out) until bit 0 reads 1.
2. Write `*VM_INVALIDATE_ENG17_REQ` = `PER_VMID_INVALIDATE_REQ` (1 << n) | `FLUSH_TYPE` (0 = legacy; 2 = heavy-weight when supported;
   MMHUB always 0) | `INVALIDATE_L2_PTES` | `INVALIDATE_L2_PDE0` | `INVALIDATE_L2_PDE1` | `INVALIDATE_L2_PDE2` | `INVALIDATE_L1_PTES`.
3. Poll `*VM_INVALIDATE_ENG17_ACK` until bit n is set.
4. MMHUB only: write 0 to the semaphore register (releases it); then, except on an SR-IOV virtual function, set bit 25 (private
   cache invalidation) of `MMVM_L2_BANK_SELECT_RESERVED_CID2` by read-modify-write and read it back to make sure it has taken effect.

When the KIQ or MES is running, steps 2 and 3 are sent as one "write register, wait for register" request through the firmware
(section 6.7). A flush emitted on a ring (before a job that switches page tables) is the same sequence as ring commands: optional
semaphore wait, two register writes for the page directory base, a write to the request register, a wait on the acknowledge bit, and
the semaphore release; each ring uses its own invalidation engine.

Flush by PASID: with unified MES of scheduler version 0x84 or newer send an INV_TLBS message on the MES KIQ pipe, once for GFXHUB and,
when all hubs are to be flushed, once more for MMHUB (`inv_sel` = 0, `inv_sel_id` = PASID, flush type; MES `hub_id` 0 = GFXHUB, 1 =
MMHUB); otherwise find the VMID that currently holds the PASID and flush it.

The PASID of each VMID is written to `IH_VMID_0_LUT` + n (GFXHUB) and `IH_VMID_0_LUT_MM` + n (MMHUB) so that fault interrupts carry
it.

### 9.5 Faults

A page fault raises an interrupt (section 14.3). The handler reads `*VM_L2_PROTECTION_FAULT_STATUS_LO32` (twice on GFXHUB, the second
read is the valid one), decodes `CID` (client), `MORE_FAULTS`, `WALKER_ERROR`, `PERMISSION_FAULTS`, `MAPPING_ERROR` and `RW`, and
clears the status by setting bit 0 of `*VM_L2_PROTECTION_FAULT_CNTL`.

Client ids:

| Hub | Ids |
|---|---|
| GFXHUB | 0 CB, 1 DB, 2 GE1, 3 GE2, 4 CPF, 5 CPC, 6 CPG, 7 RLC, 8 TCP, 9 SQC (instructions), 10 SQC (data), 11 SQG/PC/SC, 13 SDMA0, 14 SDMA1, 15 GCR, 18 WGS, 19 DSM, 20 PA |
| MMHUB, read | 0 VMC, 4 DCEDMC, 6 MP0, 7 MP1, 8 MPIO, 16 LSDMA, 17 JPEG, 19 VCNU, 22 VSCH, 23 HDP, 55 VCNRD |
| MMHUB, write | 3 DCEDWB, 4 DCEDMC, 6 MP0, 7 MP1, 8 MPIO, 10 DBGU0, 11 DBGU1, 12 DBGUNBIO, 14 XDP, 15 OSSSYS, 16 LSDMA, 17 JPEG, 18 VCNWR, 19 VCNU, 22 VSCH, 23 HDP |

## 10. Command submission

### 10.1 Queues

| Queue | Engine (`MEID`) | Ring packets | Doorbell | Descriptor |
|---|---|---|---|---|
| Kernel graphics ring | PFP/ME (0), pipe 0, queue 0 | PM4 | 0x08B | `v12_gfx_mqd` |
| Kernel compute rings | MEC (1), pipes 0..1, queues 0..3 | PM4 (compute bit set) | 0x003.. | `v12_compute_mqd` |
| KIQ | MES pipe 1 (3), queue 0 | PM4 (non-unified MES) or MES messages (unified MES) | 0x00C | `v12_compute_mqd` |
| MES scheduler | MES pipe 0 (3), queue 0 | MES messages | 0x00B | `v12_compute_mqd` |
| SDMA kernel rings | SDMA engine 0, 1, queue 0 | SDMA packets | 0x100, 0x10A | registers (kernel ring), `v12_sdma_mqd` (user queues) |
| User queues | graphics, compute, SDMA | same as the kernel ring of that type | allocated from the user ranges | per type |

Ring pointers are 64-bit and count dwords without wrapping; the hardware masks them with the ring size. A PM4 or MES ring is
advanced by storing the new write pointer in the ring's write-pointer shadow in memory and then writing it to the 64-bit doorbell.
An SDMA ring does the same with the pointer shifted left by 2 (byte units).

### 10.2 PM4 packets used by the kernel

Header of a type-3 packet: bits 31:30 = 3, bits 29:16 = number of body dwords - 1, bits 15:8 = opcode, bit 2 = "reset filter CAM",
bit 1 = compute shader type, bit 0 = predicate. Opcodes and field encodings are in [Navi4x.Structures.md](Navi4x.Structures.md),
sections 4 and 7. The forms the kernel emits (body dwords listed after the header):

| Purpose | Packet | Body |
|---|---|---|
| Run an indirect buffer | INDIRECT_BUFFER (0x3F), 3 dwords | address low (bits 1:0 clear); address high; length in dwords \| VMID << 24 (compute rings also set the VALID bit 23) |
| Fence | RELEASE_MEM (0x49), 7 dwords | event dword: event type CACHE_FLUSH_AND_INV_TS_EVENT, event index 5, cache policy 3, GCR sequence, GL2 write-back; select dword: data select (1 = 32-bit value, 2 = 64-bit value) and interrupt select (2 = interrupt after the write is confirmed, 0 = none); address low; address high; value low; value high; 0 |
| Wait for a memory value or register | WAIT_REG_MEM (0x3C), 6 dwords | control: function 3 (equal), memory space bit (1 = memory), operation (0 = wait, 1 = write-wait-write), engine (0 = ME, 1 = PFP); address or register 0; address high or register 1; reference; mask; poll interval |
| Write a register | WRITE_DATA (0x37), 4 dwords | control: destination select 0 (register), write-confirm bit (graphics ring also engine select 1; the KIQ uses "no address increment", bit 16, instead of write-confirm); register dword address; 0; value |
| Write memory | WRITE_DATA, 4 + n dwords | control: destination select 5 (memory), write-confirm; address low; address high; data |
| Read a register to memory | COPY_DATA (0x40), 5 dwords | control: source 0 (register), destination 5 << 8 (memory), write-confirm bit 20; register; 0; address low; address high |
| Synchronise PFP with ME | PFP_SYNC_ME (0x42), 1 dword | 0 |
| Context control | CONTEXT_CONTROL (0x28), 2 dwords | 0x80000000 (plus load bits 0x00008001 \| 0x01000000 \| 0x00010002 when switching context); 0 |
| Skip packets when preempted | COND_EXEC (0x22), 4 dwords | address low; address high; 0; number of dwords to skip (patched later) |
| Flush and invalidate caches | ACQUIRE_MEM (0x58), 7 dwords | 0 (coherence control); 0xFFFFFFFF (size); 0x00FFFFFF (size high); 0 (base); 0 (base high); 0x0000000A (poll interval); GCR control |
| Clear register state between processes | RUN_CLEANER_SHADER (0xD2), 1 dword | 0 (reserved) |
| Padding | NOP (0x10) | a single header with count field 0x3FFF is a one-dword no-op; longer padding uses one NOP header with count n - 2 followed by n - 1 filler dwords |

The GCR control dword of the kernel's ACQUIRE_MEM requests: GL2 invalidate, GL2 write-back, GLM invalidate, GLM write-back, GL1
invalidate, GLV invalidate, GLK invalidate, and GLI invalidate = "all" (field layout: Structures companion, section 7, `GCR_CNTL`).

Order of what the kernel puts around a user job on a graphics or compute ring: COND_EXEC (if preemption is possible); pipeline sync
(WAIT_REG_MEM on the previous fence, memory space, poll interval 4) when the page table changes; the TLB flush sequence (section 9.4)
followed on a graphics ring by PFP_SYNC_ME; CONTEXT_CONTROL (graphics); INDIRECT_BUFFER; RELEASE_MEM fence. Before the write pointer
is published, the ring is padded with NOPs so that the write pointer is a multiple of 256 dwords on graphics and compute rings
(alignment mask 0xFF), 16 dwords on SDMA rings (mask 0xF) and 2 dwords on MES rings (mask 1). Indirect buffers are padded the same
way at their end.

**Cleaner shader.** Purpose (`Documentation/gpu/amdgpu/process-isolation.rst`): a short shader run between jobs of different
processes that clears the local data share and the general-purpose registers, so that one process cannot read data left behind by
another. On GC 12.0.0 and 12.0.1 the kernel turns the feature on only when the firmware is new enough: ME version 2480 or later, PFP
2530 or later, MEC 2680 or later and MES 100 or later. Unlike GFX9.4 and GFX11, the GFX12 kernel carries no cleaner shader binary and
never uploads one: the shader is part of the command-processor and MES firmware, and the kernel only tells MES where to write the
fence it uses, in the SET_HW_RSRC_1 message (`cleaner_shader_fence_mc_addr` = the GPU address of that pipe's own resource-1 area)
together with `mes_kiq_unmap_timeout` = 0xA (the unit is 100 ms, so one second). SET_HW_RSRC_1 goes to the KIQ pipe right after its SET_HW_RSRC when unified MES is
enabled, and to the scheduler pipe when the MES scheduler version (low bits) is 0x4B or later. If isolation is already enforced
for partition 0 at bring-up, SET_HW_RSRC itself carries `limit_single_process` = 1. (GFX11, by contrast, passes the address of a kernel-supplied shader, shifted right by 8, in dwords 4
and 5 of the KIQ SET_RESOURCES packet.) The shader is started in two ways:

- In a job: when isolation is enforced for a partition and the job is the first of a new process on that partition (the "isolation
  spearhead"), the ring emits RUN_CLEANER_SHADER (0xD2, one reserved body dword, accepted by PFP and MEC per
  [Navi4x.Commands.md](Navi4x.Commands.md)) before the job's indirect buffers: inside the VM flush part of the frame, after the
  COND_EXEC and the pipeline sync and before the TLB flush (`amdgpu_vm.c`). Only isolation mode 1 of the sysfs `enforce_isolation`
  control sets the per-job flag; mode 2 (legacy isolation) and mode 3 (isolation without the cleaner) never run it
  (`amdgpu_cs.c`). The sysfs control `run_cleaner_shader` runs it on
  demand by submitting a 16-dword NOP indirect buffer with that flag on a compute ring of the chosen partition.
- Through MES: the MISC message has an operation `LAUNCH_CLEANER_SHADER` (10) in `mes_v12_api_def.h`; the kernel does not send it.
  When the isolation setting changes, the kernel sends MISC `CHANGE_CONFIG` with the option "limit to a single process"
  (`limit_single_process`) set or cleared for each partition (`amdgpu_mes_update_enforce_isolation`), so that MES itself runs only
  one process at a time and cleans between them.

The instructions of the firmware-resident shader are not in any source (section 19).

**SET_Q_PREEMPTION_MODE (0xF0) is not a GFX12 packet.** `nvd.h` still defines the opcode and the GFX11 kernel emits it, but Mesa's
GFX12 packet database (`cp_pm4_table_data_gfx12.json`) and opcode list do not contain it, nor do those of GFX13, while the GFX11
database does; the GFX12 kernel never emits it. On GFX12 preemption is configured through MES and the queue descriptor's shadow,
GDS backup and context save areas (section 10.3). The other packets that GFX12 dropped or added relative to GFX11 are listed in
[Navi4x.Commands.md](Navi4x.Commands.md) ("Differences from the GFX11 and GFX13 packet tables"). For comparison, the GFX11 form
(`gfx_v11_0.c`, `nvd.h`) is 8 body dwords: shadow area address low, high; GDS backup address low, high; context save area address
low, high; a dword holding the indirect buffer VMID from bit 0 up (`IB_VMID`, written only with a shadow area); a dword whose bit 0
(`INIT_SHADOW_MEM`) asks the firmware to initialise the shadow area.

On GFX12 the kernel does not use the CE (constant engine) and has no register shadowing for kernel queues; user space saves and
restores nothing across preemption either: the firmware uses the shadow and work areas given in the queue descriptor (section 10.3).

### 10.3 Queue descriptors

Layouts are in [Navi4x.Structures.md](Navi4x.Structures.md), section 1. Initial values:

**Compute, KIQ and MES queues (`v12_compute_mqd`).**

| Field | Value |
|---|---|
| `header` | 0xC0310800 |
| `compute_pipelinestat_enable` | 1 |
| `compute_static_thread_mgmt_se0..3` | 0xFFFFFFFF |
| `compute_misc_reserved` | 7 |
| `cp_hqd_eop_base_addr_lo/hi` | end-of-pipe buffer address >> 8 |
| `cp_hqd_eop_control` | default 6 with `EOP_SIZE` = log2(2048 / 4) - 1 = 8 |
| `cp_mqd_base_addr_lo/hi` | address of the descriptor itself (low two bits clear) |
| `cp_mqd_control` | default 0x100, `VMID` = 0 |
| `cp_hqd_pq_base_lo/hi` | ring address >> 8 |
| `cp_hqd_pq_rptr_report_addr_lo/hi` | address of the read-pointer report (low: bits 1:0 clear; high: 16 bits) |
| `cp_hqd_pq_wptr_poll_addr_lo/hi` | address of the write-pointer shadow (low: bits 1:0 clear; high: 16 bits) |
| `cp_hqd_pq_control` | default 0x00308509 with `QUEUE_SIZE` = log2(ring bytes / 4) - 1, `RPTR_BLOCK_SIZE` = log2(4096 / 4) - 1 = 9, `UNORD_DISPATCH` = 1, `TUNNEL_DISPATCH` = 0 (1 for tunnelled user queues), `TMZ` = 1 for a protected (TMZ) queue, and for kernel queues `PRIV_STATE` = 1 and `KMD_QUEUE` = 1 (MES and KIQ queues also `NO_UPDATE_RPTR` = 1) |
| `cp_hqd_pq_doorbell_control` | with a doorbell: register default with `DOORBELL_OFFSET` = doorbell dword index, `DOORBELL_EN` = 1, `DOORBELL_SOURCE` = 0, `DOORBELL_HIT` = 0; without a doorbell: 0 |
| `cp_hqd_pipe_priority`, `cp_hqd_queue_priority` | the queue's pipe and queue priority (0 for kernel queues) |
| `cp_hqd_dequeue_request` | 0 |
| `cp_hqd_vmid` | 0 |
| `cp_hqd_active` | 1 |
| `cp_hqd_persistent_state` | default 0x0BE05501 with `PRELOAD_SIZE` = 0x55 |
| `cp_hqd_ib_control` | default 0x00300000, `MIN_IB_AVAIL_SIZE` = 3 |
| `cp_hqd_quantum` | `QUANTUM_EN` = 1, `QUANTUM_SCALE` = 1, `QUANTUM_DURATION` = 1 (compute); register default for MES queues |
| `cp_hqd_pq_rptr`, `cp_hqd_pq_wptr_lo/hi` | 0 |
| dwords 446, 447 (compute user queues) | fence address low, high |
| dword 184 (`reserved_184`, MES queues) | bit 15 set |

**Graphics queues (`v12_gfx_mqd`).**

| Field | Value |
|---|---|
| `cp_mqd_base_addr`, `cp_mqd_base_addr_hi` | address of the descriptor (low two bits clear) |
| `cp_gfx_mqd_control` | default 0x100 with `VMID` = 0, `PRIV_STATE` = 1, `CACHE_POLICY` = 0 |
| `cp_gfx_hqd_vmid` | default 0 |
| `cp_gfx_hqd_queue_priority` | default 0 |
| `cp_gfx_hqd_quantum` | default 0x00000A01 with `QUANTUM_EN` = 1 |
| `cp_gfx_hqd_base`, `_hi` | ring address >> 8 |
| `cp_gfx_hqd_rptr_addr`, `_hi` | address of the read-pointer report (low two bits clear; high 16 bits) |
| `cp_rb_wptr_poll_addr_lo/hi` | address of the write-pointer shadow (low two bits clear; high 16 bits) |
| `cp_gfx_hqd_cntl` | default 0x00F00000 with `RB_BUFSZ` = log2(ring bytes / 4) - 1, `RB_BLKSZ` = `RB_BUFSZ` - 2, `KMD_QUEUE` = 1 for kernel queues, `TMZ_MATCH` = 1 for a protected queue, `RB_NON_PRIV` = 1 for user queues, `BUF_SWAP` = 1 only on a big-endian host |
| `cp_gfx_hqd_wptr`, `_hi` | 0 |
| `cp_rb_doorbell_control` | `DOORBELL_OFFSET`, `DOORBELL_EN` = 1 |
| `cp_gfx_hqd_rptr` | default 0 |
| `cp_gfx_hqd_active` | 1 |
| `shadow_base_lo/hi` | user queues: address of the register shadow area (73728 bytes, aligned to 256) |
| `fw_work_area_base_lo/hi` | user queues: address of the firmware work area (484 bytes, aligned to 256) |
| dwords 510, 511 | user queues: fence address low, high |

**SDMA user queues (`v12_sdma_mqd`).** `sdmax_rlcx_rb_cntl` = `RB_SIZE` (log2 of ring dwords) | `RPTR_WRITEBACK_ENABLE` |
`RPTR_WRITEBACK_TIMER` = 4 | `MCU_WPTR_POLL_ENABLE`; `sdmax_rlcx_rb_base`, `_hi` = ring address >> 8; write-pointer poll address;
read-pointer report address; `sdmax_rlcx_ib_cntl` = the current value of `SDMA0_QUEUE0_IB_CNTL`; `sdmax_rlcx_doorbell_offset` =
doorbell dword index in the `OFFSET` field; `sdmax_rlcx_doorbell` = `ENABLE`; `sdmax_rlcx_doorbell_log` = 0;
`sdmax_rlcx_rb_aql_cntl` = 0x4000; `sdmax_rlcx_dummy_reg` = 0xF; `sdmax_rlcx_csa_addr_lo/hi` = context save area (32 bytes, aligned
to 4); `sdmax_rlcx_mcu_dbg0/1` = fence address low, high.

User queue buffers reported by the kernel: descriptor shadow 73728 bytes, firmware work area 484 bytes and end-of-pipe buffer 2048
bytes, each aligned to 256 bytes.

### 10.4 MES messages

Every message is a 64-dword frame (layouts: [Navi4x.Structures.md](Navi4x.Structures.md), section 2). Dword 0 is the header: bits 3:0
type (1 = scheduler), bits 11:4 opcode, bits 19:12 size in dwords (always 64). Each message contains a status block of two 64-bit
values: the address where the firmware writes the completion value, and the value to write.

Submission of one message:

1. Allocate a 64-bit status slot in memory and store its address and the value 1 in the message's status block.
2. Write the message to the pipe's ring, followed immediately by a QUERY_SCHEDULER_STATUS message whose status block points to the
   ring's fence location with the ring's next sequence number.
3. Commit (write-pointer shadow, then doorbell).
4. Wait until the fence location holds the sequence number (poll; time-out 2.1 s). The message succeeded if the low 32 bits of the
   status slot are non-zero. On failure the low 32 bits are 0 and the high 32 bits hold: bits 7:0 message-specific error, bits 15:8
   opcode, bits 23:16 MISC sub-opcode, bits 30:24 error category (1 API error, 2 scheduling error, 3 unknown), bit 31 = 1.

Opcodes: 0 SET_HW_RSRC, 1 SET_SCHEDULING_CONFIG, 2 ADD_QUEUE, 3 REMOVE_QUEUE, 4 PERFORM_YIELD, 5 SET_GANG_PRIORITY_LEVEL, 6 SUSPEND,
7 RESUME, 8 RESET, 9 SET_LOG_BUFFER, 10 CHANGE_GANG_PRIORITY, 11 QUERY_SCHEDULER_STATUS, 13 SET_DEBUG_VMID, 14 MISC, 15
UPDATE_ROOT_PAGE_TABLE, 16 AMD_LOG, 17 SET_SE_MODE, 18 SET_GANG_SUBMIT, 19 SET_HW_RSRC_1, 20 INV_TLBS.

Which pipe: with unified MES, MISC and INV_TLBS messages and the mapping of MES's own queues go to the KIQ pipe (pipe 1) and everything
else to the scheduler pipe (pipe 0); the "set shader debugger" MISC message always goes to the scheduler pipe. Without unified MES
everything goes to pipe 0.

How the kernel fills the main messages:

| Message | Fields set |
|---|---|
| ADD_QUEUE (user queue) | process id, page table base address, process virtual address start and end, process quantum, process context address, gang quantum, gang context address, in-process gang priority, global gang priority, doorbell offset, descriptor address, write-pointer address, queue type (0 graphics, 1 compute, 2 SDMA, 3 scheduler queue), paging flag, `vm_context_cntl` = the value the hub uses for `*VM_CONTEXTn_CNTL`, GWS base and size, trap handler address, TMA address, trap enable, `skip_process_ctx_clear`, `is_kfd_process`, `is_aql_queue`, `gds_size` = queue size |
| ADD_QUEUE (kernel queue) | `map_legacy_kq` = 1, pipe id, queue id, doorbell offset, descriptor address, write-pointer address, queue type |
| REMOVE_QUEUE (user queue) | doorbell offset, gang context address, queue type, `remove_queue_after_reset` |
| REMOVE_QUEUE (kernel queue) | `unmap_legacy_queue` = 1, pipe id, queue id, doorbell offset, queue type; or, to preempt the kernel graphics queue without unmapping, `preempt_legacy_gfx_queue` = 1 with the trailing fence address and value |
| SUSPEND / RESUME | all-gangs flag, gang context address, doorbell offset; SUSPEND also a fence address and value |
| RESET (one queue) | `reset_queue_only` = 1, queue type, doorbell offset |
| RESET (kernel graphics queue) | `reset_legacy_gfx` = 1 with the `_lp` fields: pipe id, queue id, descriptor address, doorbell offset, write-pointer address, VMID |
| RESET (detect hung queues) | queue type, `hang_detect_only` or `hang_detect_then_reset`, `doorbell_offset_addr` = address of an array of 8 dwords that the firmware fills: entries 0..3 doorbell offsets of hung queues, entries 4..7 the matching hardware queue information |
| MISC WRITE_REG / READ_REG | register dword offset and value, or register and a buffer address for the result |
| MISC WAIT_REG_MEM | operation (wait, or write-then-wait on two registers), reference, mask, register offset 1 and 2 |
| MISC SET_SHADER_DEBUGGER | process context address, flags, `SPI_GDBG_PER_VMID_CNTL` value, four `TCP_WATCH_CNTL` values, trap enable |
| MISC CHANGE_CONFIG | option "limit single process" |
| INV_TLBS | `inv_sel` = 0, flush type, PASID, hub id |

After processing any message, successful or not, the MES pipes raise an end-of-pipe interrupt (source 181) with context id 0xB1
(dword 6 of the IH entry) and context type 8, when `CPC_INT_CNTL.TIME_STAMP_INT_ENABLE` is set on the MES pipe bank (`MEID` 3)
(`include/mes_v12_api_def.h`).

### 10.5 KIQ PM4 packets (non-unified MES only)

When the KIQ pipe runs PM4, these packets manage other queues (field encodings in the Structures companion, section 4):

| Packet | Body dwords | Content |
|---|---|---|
| SET_RESOURCES | 7 | VMID mask and queue type; queue mask low, high; GWS mask low, high; OAC mask; 0 |
| MAP_QUEUES | 6 | control: queue select, VMID, queue, pipe, ME, queue type, allocation format, engine select, number of queues = 1; doorbell offset << 2; descriptor address low, high; write-pointer address low, high. Engine select / ME: compute 0 / 1, graphics 4 / 0, MES 5 / 2 |
| UNMAP_QUEUES | 5 | control: action, queue select, engine select, number of queues = 1; doorbell offset << 2; for "preempt without unmap": fence address low, high and sequence; otherwise zeros |
| QUERY_STATUS | 6 | control; context id / doorbell and engine select; address low, high; value low, high |
| INVALIDATE_TLBS | 1 | destination select, all-hub flag, PASID, flush type |

The KIQ fence is a WRITE_DATA to memory, optionally followed by a WRITE_DATA of 0x20000000 to `CPC_INT_STATUS` to raise an interrupt.

### 10.6 SDMA packets

Header dword: bits 7:0 opcode, bits 15:8 sub-opcode, upper bits packet specific (full field list: Structures companion, section 3;
the header bit positions below were checked against `amdgpu/sdma_v6_0_0_pkt_open.h`, which SDMA 7.0 uses, and `sdma_v7_0.c`).
Opcodes: 0 NOP, 1 COPY, 2 WRITE, 4 INDIRECT, 5 FENCE, 6 TRAP, 7 SEM, 8 POLL_REGMEM, 9 COND_EXE, 10 ATOMIC, 11 CONST_FILL, 12 PTEPDE,
13 TIMESTAMP, 14 register write (the old SRBM_WRITE opcode; SRBM_WRITE itself is not supported on SDMA 7), 15 PRE_EXE, 16
GPUVM_INV, 17 GCR_REQ, 32 DUMMY_TRAP.

| Purpose | Header fields | Body dwords |
|---|---|---|
| NOP | opcode 0; bits 29:16 = number of filler dwords that follow (0 for a single-dword NOP) | the filler dwords |
| Indirect buffer | opcode 4; bits 19:16 VMID; bit 31 privileged | IB address low (32-byte aligned, bits 4:0 clear); address high; length in dwords; context save area address low; high. The next dword after the packet must be 8-dword aligned: before it, insert `(2 - write_pointer) & 7` NOP dwords |
| Fence | opcode 5; bits 18:16 MTYPE (3 = uncached, as used by the kernel); bit 19 GCC, 20 SYS, 22 SNP, 23 GPA, 25:24 L2 policy, 26 LLC policy, 28 CPV | address low (multiple of 4); address high; 32-bit value. A 64-bit fence is two fence packets, the second at address + 4 with the upper half |
| Trap (interrupt) | opcode 6 | bits 27:0 interrupt context (0) |
| Poll register or memory | opcode 8; bits 22:20 cache policy, bit 24 CPV, bit 26 HDP flush, bits 30:28 function (3 = equal), bit 31 memory (1) or register (0) | address low (memory, low 2 bits clear) or register byte offset (dword index << 2); address high or 0; reference; mask; bits 15:0 poll interval, bits 27:16 retry count (the kernel uses 0xFFF, interval 4 for fence waits and 10 for registers) |
| HDP flush | opcode 8 with HDP flush = 1, function 3, register form | byte offset of `BIF_BX_PF0_GPU_HDP_FLUSH_DONE`; byte offset of `BIF_BX_PF0_GPU_HDP_FLUSH_REQ`; reference = mask = `SDMA0` bit << engine; retry 0xFFF, interval 10 |
| Write register | opcode 14 | register byte offset (dword index << 2); value |
| Conditional execute | opcode 9 | address low; address high; reference 1; number of following dwords to skip (patched after the job is written) |
| Linear copy | opcode 1, sub-opcode 0; bit 16 encrypt, bit 18 TMZ, bit 19 CPV (always set by the kernel), bit 25 backwards, bit 27 broadcast | byte count - 1; 0 (source and destination endian swap); source low, high; destination low, high; compression control dword (below) |
| Constant fill | opcode 11; bit 16 "compress" (always set on SDMA 7.0; in the older generic layout bits 17:16 are a byte-swap field), bits 26:24 cache policy, bit 28 CPV, bits 31:30 fill size | destination low, high; 32-bit fill value; byte count - 1 |
| Write literal data | opcode 2, sub-opcode 0 | destination low, high; dword count - 1; data |
| Generate page table entries | opcode 12, sub-opcode 0 | destination low, high; flags low, high; first value low, high; increment; 0; entry count - 1 |
| Cache request (GCR) | opcode 17 | dword 1: base VA bits 31:7 in bits 31:7; dword 2: base VA bits 47:32 in bits 15:0, GCR control bits 15:0 in bits 31:16; dword 3: GCR control bits 18:16 in bits 2:0, limit VA bits 31:7 in bits 31:7; dword 4: limit VA bits 47:32 in bits 15:0, VMID in bits 27:24 |

GCR control bits (SDMA form): 1:0 GLI invalidate, 3:2 GL1 range, 4 GLM write-back, 5 GLM invalidate, 6 GLK write-back, 7 GLK
invalidate, 8 GLV invalidate, 9 GL1 invalidate, 10 GL2 "US", 12:11 GL2 range, 13 GL2 discard, 14 GL2 invalidate, 15 GL2 write-back,
17:16 sequence, 18 "range is physical". The kernel's full cache flush on an SDMA ring is a GCR request with base and limit 0 and GL2
invalidate, GL2 write-back, GLM invalidate, GL1 invalidate, GLV invalidate, GLK invalidate and GLI invalidate = 1.

Linear copy limits: 2^30 bytes per packet for copy and for fill. The eighth dword of a linear copy controls GFX12 compression:
bits 5:0 data format, bits 11:9 number type, bits 17:16 read mode (2 = read decompressed), bits 19:18 write mode (1 = write
compressed, 2 = write with compression disabled), bits 25:24 maximum compressed block size, bit 26 maximum uncompressed block size
(set to 1). It is 0 for a plain copy. Constant fill always sets the "compress" bit, which makes fills keep compression metadata
consistent.

An SDMA indirect buffer is padded to a multiple of 8 dwords with NOPs; the ring itself is aligned with mask 0xF.

Preempting the kernel SDMA ring: emit a fence to the trailing-fence location, write `SDMA0_QUEUE0_PREEMPT` = 1, poll the trailing
fence for the sequence number, write `SDMA0_QUEUE0_PREEMPT` = 0.

### 10.7 Ring and buffer tests

- Graphics and compute ring: write 0xCAFEDEAD to `SCRATCH_REG0` directly, then submit SET_UCONFIG_REG (on the KIQ: WRITE_DATA) that
  writes 0xDEADBEEF to it, and poll the register.
- SDMA ring: put 0xCAFEDEAD in a memory slot, submit a "write literal data" packet of one dword 0xDEADBEEF to it, poll the slot.
- Indirect buffer test: the same writes placed in an indirect buffer (PM4: WRITE_DATA to memory with destination select 5 and
  write-confirm; SDMA: the literal write followed by three NOPs to make 8 dwords), then wait for the fence.

### 10.8 User-space submission

The ioctl interface (buffer objects, virtual address mapping, command submission with chunks, fences, user queues) is the common
amdgpu interface described in [AmdgpuCore.md](AmdgpuCore.md). GFX12-specific points for a user-space driver:

- Indirect buffers must start at an address aligned to 32 bytes and have a size aligned to 32 bytes (reported by the kernel for both
  the graphics and the compute engine).
- Use the SET_*_REG_PAIRS packets for state: body = any number of (register offset, value) pairs, with the "reset filter CAM" header
  bit set and no two consecutive pairs naming the same register. The packed variants of GFX11 do not exist.
- RELEASE_MEM may carry cache (GCR) operations together with PS_DONE and CS_DONE events (new on GFX12). In the event dword the
  GLM write-back, GLM invalidate and GL1 invalidate bits are not used on GFX12.
- A RELEASE_MEM with the "PWS enable" bit only records an event; a later ACQUIRE_MEM in PWS form waits for it (pixel wait sync, as
  on GFX11).
- Register shadowing is not used with kernel queues on GFX12.

## 11. Rendering and compute state

This section lists what differs from GFX11 ([Navi3x.md](Navi3x.md)) and the values a driver must program at context creation. The
field layouts of every register named here are in [Navi4x.Registers.md](Navi4x.Registers.md); the shader instruction set is in
[GcnShaderIsa.md](GcnShaderIsa.md).

### 11.1 What changed in GFX12

- No CMASK, FMASK or separate DCC and HTILE surfaces. Colour and depth compression is transparent: the memory controller compresses
  pages that are marked with the DCC page table bit, and every reader (texture units, CB, DB, SDMA, display) decompresses on the
  fly. A driver chooses per surface whether compression is enabled and how writes behave; there are no decompress passes.
- Hierarchical Z and hierarchical stencil are two separate, ordinary surfaces (HiZ: 32 bits per tile; HiS: 16 bits per tile) at one
  element per 8x8 pixels, owned by the scan converter (`PA_SC_HIZ_*`, `PA_SC_HIS_*`).
- Texture descriptors, colour and depth buffer registers have a new layout (sections 11.4 to 11.6). All 2D surfaces use one of the
  five ADDR3 swizzle modes (section 11.3).
- Memory access hints ("temporal" hints and speculative read controls) are programmed per block.
- The geometry engine needs two more rings besides the attribute ring: a position ring and a primitive ring (section 11.2).
- `WAVES_PER_SH` limits count waves per shader engine, not per shader array.
- Ray tracing instruction set level 3.1. 768 physical vector registers per SIMD for 64-wide waves.
- The texture channel cache line is 256 bytes.

### 11.2 Preamble state

Program once per queue (or after every context loss). `va32_hi` is the upper 32 bits of the 4 GiB window that holds shader code;
"border colour buffer" is a table of 4096 border colours of 4 floats.

Compute state (shader registers unless noted):

| Register | Value |
|---|---|
| `TA_CS_BC_BASE_ADDR` (uconfig), `TA_CS_BC_BASE_ADDR_HI` | border colour buffer address >> 8; `ADDRESS` = address >> 40 |
| `COMPUTE_PERFCOUNT_ENABLE` | 0 |
| `COMPUTE_PGM_HI` | `DATA` = `va32_hi` >> 8 |
| `COMPUTE_DISPATCH_PKT_ADDR_LO/HI` | 0 |
| `COMPUTE_STATIC_THREAD_MGMT_SE0..SE8` | compute-unit enable mask in both the `SH0_CU_EN` and `SH1_CU_EN` fields for every existing shader engine, 0 for the others (note SE4..SE7 are at 0xB8AC..0xB8B8 and SE8 at 0xB88C) |
| `COMPUTE_USER_ACCUM_0..3` | 0 |
| `COMPUTE_DISPATCH_TUNNEL` | 0 |

Graphics state:

| Register | Value |
|---|---|
| `SPI_SHADER_PGM_RSRC3_PS` | `CU_EN` = 0xFFFF (masked by the enabled compute units) |
| `SPI_SHADER_REQ_CTRL_PS` | `SOFT_GROUPING_EN` = 1, `NUMBER_OF_REQUESTS_PER_CU` = 3 |
| `SPI_SHADER_USER_ACCUM_PS_0..3`, `_ESGS_0..3`, `_LSHS_0..3` | 0 |
| `SPI_SHADER_PGM_HI_ES`, `SPI_SHADER_PGM_HI_LS`, `SPI_SHADER_PGM_HI_PS` | `MEM_BASE` = `va32_hi` >> 8 |
| `SPI_SHADER_PGM_RSRC3_GS` | 0xFFFFFDFD (masked by the enabled compute units) |
| `SPI_SHADER_PGM_RSRC3_HS` | 0xFFFFFFFF (masked) |
| `DB_GL1_INTERFACE_CONTROL` | 0 |
| `DB_MEM_TEMPORAL` | Z and stencil read hints and write hints (see below), `OCCLUSION_TEMPORAL_WRITE` = regular |
| `DB_VIEWPORT_CONTROL`, `DB_SPI_VRS_CENTER_LOCATION` | 0 |
| `TA_BC_BASE_ADDR`, `TA_BC_BASE_ADDR_HI` | border colour buffer address >> 8; >> 40 |
| `DB_STENCIL_OPVAL` | `OPVAL` = 1, `OPVAL_BF` = 1 |
| `SC_MEM_TEMPORAL` | VRS, HiZ and HiS read hints = regular load, write hints = regular store |
| `SC_MEM_SPEC_READ` | VRS, HiZ, HiS speculative read = force on |
| `PA_SC_SCREEN_SCISSOR_TL` / `_BR` | 0 / x = 65535, y = 65535 (inclusive) |
| `PA_SC_WINDOW_SCISSOR_TL` | 0 |
| `PA_SC_GENERIC_SCISSOR_TL` / `_BR` | 0 / 65535, 65535 |
| `PA_SC_SCREEN_EXTENT_CONTROL` | 0 |
| `PA_SC_TILE_STEERING_OVERRIDE` | 0 (the kernel reports 0 for GC 12.0.x and 12.1.0 in the device information, and user space writes the reported value) |
| `PA_SC_VRS_INFO` | 0 |
| `CB_RMI_GL2_CACHE_CONTROL` | colour write policy and read policy: "stream" write and "no allocate" read by default, LRU for both when colour buffers should be cached in GL2 |
| `SPI_BARYC_SSAA_CNTL` | `COVERED_CENTROID_IS_CENTER` = 1 |
| `SX_PS_DOWNCONVERT_CONTROL` | 0xFF |
| `PA_CL_POINT_X_RAD`, `_Y_RAD`, `PA_CL_POINT_SIZE`, `PA_CL_POINT_CULL_RAD` | 0 |
| `PA_CL_NANINF_CNTL` | 0 |
| `PA_SU_LINE_STIPPLE_CNTL`, `PA_SU_LINE_STIPPLE_SCALE` | 0 |
| `PA_SU_SMALL_PRIM_FILTER_CNTL` | `SMALL_PRIM_FILTER_ENABLE` = 1, `SC_1XMSAA_COMPATIBLE_DISABLE` = 1 |
| `PA_SU_PRIM_FILTER_CNTL` | 0 (setting the exclusion fields drops zero-area triangles before clipping on GFX12) |
| `PA_SU_OVER_RASTERIZATION_CNTL` | 0 |
| `PA_STEREO_CNTL` | `STEREO_MODE` = 1 |
| `VGT_HOS_MAX_TESS_LEVEL` / `VGT_HOS_MIN_TESS_LEVEL` | 64.0 / 0.0 (IEEE single) |
| `GE_SE_ENHANCE`, `GE_IA_ENHANCE`, `GE_WD_ENHANCE` | 0 |
| `VGT_REUSE_OFF`, `VGT_DRAW_PAYLOAD_CNTL` | 0 |
| `DB_HTILE_SURFACE` | 0 |
| `VGT_TESS_DISTRIBUTION` | `ACCUM_ISOLINE` = 128, `ACCUM_TRI` = 128, `ACCUM_QUAD` = 128, `DONUT_SPLIT` = 24, `TRAP_SPLIT` = 6 |
| `PA_SC_HIS_INFO` | `SURFACE_ENABLE` = 0 |
| `PA_SC_BINNER_OUTPUT_TIMEOUT_COUNTER` | 0x800 |
| `PA_SC_BINNER_CNTL_1` | `MAX_ALLOC_COUNT` = 254, `MAX_PRIM_PER_BATCH` = 511 |
| `PA_SC_BINNER_CNTL_2` | `ENABLE_PING_PONG_BIN_ORDER` = 1 |
| `PA_SC_NGG_MODE_CNTL` | `MAX_DEALLOCS_IN_WAVE` = 64 |
| `PA_SC_SHADER_CONTROL` | `REALIGN_DQUADS_AFTER_N_WAVES` = 1 |
| `CB_MEM0_INFO` .. `CB_MEM7_INFO` | `TEMPORAL_READ` and `TEMPORAL_WRITE` = the colour hints |
| `GE_MIN_VTX_INDX`, `GE_INDX_OFFSET` | 0 |
| `GE_MULTI_PRIM_IB_RESET_EN` | `DISABLE_FOR_AUTO_INDEX` = 1 |
| `GE_GS_THROTTLE` | `T0` = 1, `T1` = 4, `T2` = 3, `STALL_CYCLES` = 0x40, `FACTOR1` = 2, `FACTOR2` = 3, `ENABLE_THROTTLE` = 0, `NUM_INIT_GRPS` = 0xFF |
| `GE_MAX_VTX_INDX` | 0xFFFFFFFF |
| `VGT_INSTANCE_BASE_ID`, `GE_STEREO_CNTL`, `GE_USER_VGPR_EN`, `VGT_PRIMITIVEID_RESET`, `GE_VRS_RATE` | 0 |
| `PA_SU_LINE_STIPPLE_VALUE`, `PA_SC_LINE_STIPPLE_STATE` | 0 |
| `SPI_GRP_LAUNCH_GUARANTEE_ENABLE` | `ENABLE` = 1, `GS_ASSIST_EN` = 1, `MRT_ASSIST_EN` = 1, `GFX_NUM_LOCK_WGP` = 2, `CS_NUM_LOCK_WGP` = 2, `LOCK_PERIOD` = 1, `LOCK_MAINT_COUNT` = 1 |
| `SPI_GRP_LAUNCH_GUARANTEE_CTRL` | `NUM_MRT_THRESHOLD` = 3, `GFX_PENDING_THRESHOLD` = 4, `PRIORITY_LOST_THRESHOLD` = 4, `ALLOC_SUCCESS_THRESHOLD` = 4, `CS_WAVE_THRESHOLD_HIGH` = 8 |

Then one EVENT_WRITE packet (opcode 0x46, 3 body dwords): event type PIXEL_PIPE_STAT_CONTROL with event index 1; a dword with
counter id 0, stride 2 and the low part of the render-backend enable mask; a dword with the high part of the mask (the mask has one
bit per render backend that exists).

Hint encodings (3-bit fields unless noted):

| Load hint | Value | Store hint | Value |
|---|---|---|---|
| regular temporal | 0 | regular temporal | 0 |
| non temporal | 1 | non temporal | 1 |
| high temporal | 2 | high temporal | 2 |
| last use, discard | 3 | high temporal, stay dirty | 3 |
| near non-temporal, far regular | 4 | near non-temporal, far regular | 4 |
| near regular, far non-temporal | 5 | near regular, far non-temporal | 5 |
| near non-temporal, far high | 6 | near non-temporal, far high | 6 |
| reserved | 7 | near non-temporal, far write-back | 7 |

Scope: 0 compute unit, 1 shader engine, 2 device, 3 memory. Speculative read: 0 automatic, 1 force on, 2 force off. Atomic hints
(bit mask): 1 return value, 2 non temporal, 4 accumulate with deferred scope (only without return value).

Default colour hints: read "near non-temporal, far regular" and the same for writes; when colour buffers are to be kept in GL2 use
regular for both. Depth and stencil hints follow the same rule with their own switch.

**Geometry rings.** One buffer holds, per shader engine, the attribute ring, the position ring and the primitive ring:

| Quantity | GFX12 value |
|---|---|
| Attribute ring size per SE | 1400 KiB rounded up to 64 KiB = 1408 KiB; total over all SEs at most 16 MiB |
| Position ring | 8192 entries of 32 bytes per SE |
| Primitive ring | 2046 entries of 32 bytes per SE (includes the allocation request slots) |
| Total position / primitive ring size | per-SE size x (number of SEs)^2, each rounded up to 64 KiB |

Entry counts of the position and primitive rings must be even (64-byte alignment). Programming (user configuration registers, in one
sequence starting at `SPI_GS_THROTTLE_CNTL1`): `SPI_GS_THROTTLE_CNTL1` = 0x12355123, `SPI_GS_THROTTLE_CNTL2` = 0x0001544D,
`SPI_ATTRIBUTE_RING_BASE` = ring address >> 16, `SPI_ATTRIBUTE_RING_SIZE` = `MEM_SIZE` (per-SE size / 64 KiB - 1) | `BIG_PAGE` = 0 |
`L1_POLICY` = 1. Then, as one sequence of four registers that must always be written together: `GE_POS_RING_BASE` = position ring
address >> 16, `GE_POS_RING_SIZE.MEM_SIZE` = per-SE size / 32, `GE_PRIM_RING_BASE` = primitive ring address >> 16, `GE_PRIM_RING_SIZE`
= `MEM_SIZE` (per-SE size / 32) | `SCOPE` = device | `PAF_TEMPORAL` = store high temporal stay dirty | `PAB_TEMPORAL` = load last use
discard | `SPEC_DATA_READ` = automatic | `FORCE_SE_SCOPE` = 1 | `PAB_NOFILL` = 1. The ring buffer must be in the same 4 GiB window as
shader code. These registers may only be written while the graphics queue is idle.

**Tessellation rings.** `VGT_TF_RING_SIZE.SIZE` = factor ring size in dwords / number of SEs; `VGT_HS_OFFCHIP_PARAM`;
`VGT_TF_MEMORY_BASE` = address >> 8; `VGT_TF_MEMORY_BASE_HI.BASE_HI` = address >> 40 (at 0x3099C on GFX12).

**Scratch ring.** `SPI_TMPRING_SIZE`, then the scratch base low (address >> 8) and high, as three consecutive context registers.

**Thread trace events.** `SPI_SQG_EVENT_CTL`: `ENABLE_SQG_TOP_EVENTS`, `ENABLE_SQG_BOP_EVENTS`.

### 11.3 Surfaces

Swizzle modes (the 3-bit `SW_MODE` value used in all descriptors and in the buffer metadata):

| Value | Mode | Block | Use |
|---|---|---|---|
| 0 | LINEAR | - | 1D and row-addressed 2D surfaces; no multisampling; pitch aligned to 128 bytes, slice size computed as if aligned to 256 bytes |
| 1 | 256B_2D | 256 bytes | small 2D surfaces |
| 2 | 4KB_2D | 4 KiB | 2D |
| 3 | 64KB_2D | 64 KiB | 2D; the mode used for scanout-capable modifiers |
| 4 | 256KB_2D | 256 KiB | large 2D |
| 5 | 4KB_3D | 4 KiB | 3D textures |
| 6 | 64KB_3D | 64 KiB | 3D |
| 7 | 256KB_3D | 256 KiB | 3D |

The in-block address equations are in [Navi4x.Swizzle.md](Navi4x.Swizzle.md). Block dimensions in elements follow from the
equations; for the 256-byte block of a 2D surface they are:

| Samples | 1 byte/element | 2 | 4 | 8 | 16 |
|---|---|---|---|---|---|
| 1 | 16x16 | 16x8 | 8x8 | 8x4 | 4x4 |
| 2 | 16x8 | 8x8 | 8x4 | 4x4 | 4x2 |
| 4 | 8x8 | 8x4 | 4x4 | 4x2 | 2x2 |
| 8 | 8x4 | 4x4 | 4x2 | 2x2 | 2x1 |

Larger blocks multiply both dimensions: 4 KiB is 4x the 256 B block in each direction (x4, x4), 64 KiB 16x, 256 KiB 32x in width and
32x in height for the squarer shapes (for one sample: 4 KiB 64x64, 64x32, 32x32, 32x16, 16x16; 64 KiB 256x256, 256x128, 128x128,
128x64, 64x64; 256 KiB 512x512, 512x256, 256x256, 256x128, 128x128; each additional doubling of samples halves one dimension as in
the table above). For 3D modes the 256-byte block is 8x4x8, 4x4x8, 4x4x4, 4x2x4, 2x2x4 for 1..16 bytes per element; 4 KiB blocks are
16x16x16, 8x16x16, 8x16x8, 8x8x8, 4x8x8; 64 KiB blocks 64x32x32, 32x32x32, 32x32x16, 32x16x16, 16x16x16; 256 KiB blocks 64x64x64,
32x64x64, 32x64x32, 32x32x32, 16x32x32.

Block extents as formulas (log2 values; `B` = log2 block bytes, `E` = log2 bytes per element, `S` = log2 samples):

- Linear: width = 2^(B - E), height = depth = 1.
- 2D modes: log2 width = B/2 - E/2 - S/2 - (E & S & 1); log2 height = B/2 - E/2 - S/2 - ((E | S) & 1) (integer halving). Only
  2D modes support multisampling.
- 3D modes: start from `b = B/3 - E/3` for all three axes; add 1 to x if `B mod 3 > 0`, add 1 to z if `B mod 3 > 1`, subtract 1
  from x if `E mod 3 > 0`, subtract 1 from z if `E mod 3 > 1`.

**Mip chain layout** (from the GFX12 address library, `addrlib/src/gfx12/gfx12addrlib.cpp`; the in-block equations and the full
address formula are in [Navi4x.Swizzle.md](Navi4x.Swizzle.md)). Level `m` has extent `ceil(w0 / 2^m)`, `ceil(h0 / 2^m)`,
`ceil(d0 / 2^m)` (depth only for 3D resources).

1. Mip tail. Linear and 256B_2D surfaces have no mip tail. For the other modes the largest level that fits in the tail is the block
   extent with one dimension halved: for 2D modes the width if `B` is even, else the height; for 3D modes the height if `B mod 3 =
   0`, the width if `B mod 3 = 1`, else the depth. The maximum number of levels in the tail: let `e = B`, and for 3D modes `e = B -
   (B - 8) / 3`; then `n = 1` if `e <= 8`, `n = 1 + 2^(e - 9)` if `e <= 11`, otherwise `n = e - 4`. The first level in the tail is
   the first `m` (only when the surface has more than one level) for which the level's width and height fit the tail extent and
   `levels - m <= n`.
2. Levels outside the tail (`m` < first tail level): pitch = width aligned to the block width; height aligned to the block height
   (or a custom height); depth aligned to the block depth. For linear surfaces the pitch is aligned to 128 bytes, and the slice size
   is computed with the pitch aligned to the block size (256 bytes) instead. `slice_size[m] = pitch_for_slice * height * samples *
   bytes_per_element`; `level_size[m] = slice_size[m] * aligned_depth`.
3. Offsets. Levels are stored smallest first. If a tail exists it occupies the first block (`block_size` bytes, times the number of
   block-depth slabs the first tail level needs for 3D images), then the levels `first_tail - 1` down to 0 follow, each at the end of
   the previous one. The per-layer base offset used for addressing (`level_offset` in the swizzle companion) advances by
   `slice_size[m] * block_depth` per level, starting at `block_size` when a tail exists. For linear surfaces (no tail) the levels are
   also stored smallest first, advancing by `slice_size[m] * block_depth`.
4. Slice (array layer) pitch of the whole surface = sum of `slice_size[m]` over the non-tail levels plus `block_size / block_depth`
   for the tail; the surface size is that times the number of layers (rounded up to the block depth).
5. Position of a tail level inside the tail block: `k = levels_in_tail_max - 1 - (m - first_tail)`, clamped at 0;
   `tail_offset = 16 << k` if `k > 6`, else `k << 8` (bytes). For a swizzled mode the level's origin in elements is: x = (bits 9,
   11, 13, 15, 17, 19 of `tail_offset` packed into bits 0..5) times the 256-byte micro-block width, y = (bits 8, 10, 12, 14, 16, 18
   packed likewise) times the micro-block height; these are added to the element coordinates before the block equation is applied
   (z origin 0). The 256-byte micro-block of a 2D mode is 2^ceil(b/2) x 2^floor(b/2) elements with `b = 8 - E`; of a 3D mode,
   width 2^(b/3 + (b mod 3 > 1)), height 2^(b/3), depth 2^(b/3 + (b mod 3 > 0)).

Mode selection used by Mesa (a policy, not a hardware rule): estimate the surface size for each allowed mode and take the largest
block size whose size is within a tolerance of the ideal size: 256 KiB if within 1.1x, else 64 KiB if within 1.3x (2D) or 1.2x (3D),
else 4 KiB if within 2.0x; otherwise 256 B if it is at most 3x the linear size, else linear. For a 2D single-level surface the pitch
is aligned to `1 << ceil((log2(block bytes) - log2(bytes per element)) / 2)` elements.

Layout of a depth/stencil image: depth plane, then stencil plane (own swizzle mode, aligned to its base alignment), then HiZ and
HiS. HiZ/HiS dimensions: width = ceil(width / 8) rounded up to 2, height likewise; HiZ uses a 32-bit element, HiS a 16-bit element;
they are ordinary swizzled 2D surfaces with their own mip chain.

Buffer metadata ("tiling flags", 64 bits) shared between processes on GFX12:

| Bits | Field |
|---|---|
| 2:0 | swizzle mode |
| 4:3 | DCC maximum compressed block size (0 = 64 B, 1 = 128 B, 2 = 256 B) |
| 7:5 | DCC number type (the `NUMBER_TYPE` of the colour buffer format) |
| 13:8 | DCC data format (bits 4:0 colour buffer `FORMAT`, bit 5 multimedia format flag) |
| 14 | DCC write compression disabled |
| 63 | scanout |

Format modifiers: vendor AMD with tile version "GFX12" and tile value 256B_2D, 4K_2D, 64K_2D or 256K_2D (the exact bit positions of
the modifier fields are the common AMD modifier layout, see [AmdgpuCore.md](AmdgpuCore.md)); DCC is expressed by the modifier's DCC
bit plus the maximum compressed block size.

### 11.4 Texture descriptors (8 dwords)

Field positions are in the resource section of [Navi4x.Registers.md](Navi4x.Registers.md). Contents for GFX12:

| Dword | Content |
|---|---|
| 0 | base address >> 8 (low 32 bits), with the low bits usable for a tile swizzle value |
| 1 | base address bits 47:40, `MAX_MIP` (levels - 1, or log2(samples) for multisampled), `FORMAT`, `BASE_LEVEL`, `WIDTH_LO` (low 2 bits of width - 1) |
| 2 | `WIDTH_HI` ((width - 1) >> 2), `HEIGHT` (height - 1) |
| 3 | `DST_SEL_X/Y/Z/W` component swizzle, `NO_EDGE_CLAMP` (set when a compressed-format image with several levels is viewed with an uncompressed format), `LAST_LEVEL` (or log2(samples)), `BC_SWIZZLE` (border colour swizzle), `TYPE`, `SW_MODE` |
| 4 | `DEPTH` (last accessible layer, or pitch - 1 low bits for a linear 2D view with a custom pitch, with `PITCH_MSB` = (pitch - 1) >> 14), `BASE_ARRAY` (first layer) |
| 5 | `UAV3D`, `PERF_MOD` = 4, `MIN_LOD_LO` (low 6 bits of the minimum LOD in 4.8 fixed point, clamped to 15) |
| 6 | `MIN_LOD_HI` (minimum LOD >> 6), `MAX_UNCOMPRESSED_BLOCK_SIZE` = 1 (256 B), `MAX_COMPRESSED_BLOCK_SIZE`, `COMPRESSION_EN`, `WRITE_COMPRESS_ENABLE` |
| 7 | 0 |

The minimum alignment of a custom pitch is 128 bytes. Sampler state: the LOD clamps are `MIN_LOD` and `MAX_LOD` in 5.8 fixed point,
clamped to 0..17. Buffer descriptors (4 dwords) keep the GFX11 layout except that the format field moved and two bits were added in
dword 3: `COMPRESSION_EN` and `WRITE_COMPRESS_ENABLE`.

A HiZ or HiS surface can be bound as a texture for clears and copies: format 32_UINT, component select X,0,0,1, its own swizzle mode,
`COMPRESSION_EN` = 1, `WRITE_COMPRESS_ENABLE` = 1, maximum compressed block size 0, with width and height in tiles.

### 11.5 Colour buffers

Per colour target n (registers `CB_COLORn_*`). Offsets of target 0 are given; targets 1..7 follow at a stride of 0x24 for the
registers at 0x28C60..0x28C7C and 4 for `CB_COLORn_BASE_EXT` (0x28E40 + 4n) and `CB_COLORn_INFO` (0x28EC0 + 4n):

| Register | Content |
|---|---|
| `CB_COLOR0_BASE` (0x28C60), `CB_COLOR0_BASE_EXT` (0x28E40) | address >> 8 and address >> 40 |
| `CB_COLOR0_INFO` (0x28EC0) | `FORMAT`, number type, component swap, blend and clamp controls as before |
| `CB_COLOR0_VIEW` (0x28C64) | `SLICE_START`, `SLICE_MAX` |
| `CB_COLOR0_VIEW2` (0x28C68) | `MIP_LEVEL` |
| `CB_COLOR0_ATTRIB` (0x28C6C) | `NUM_FRAGMENTS` (log2 of storage samples), `FORCE_DST_ALPHA_1` |
| `CB_COLOR0_ATTRIB2` (0x28C78) | `MIP0_HEIGHT` (height - 1), `MIP0_WIDTH` (width - 1) |
| `CB_COLOR0_ATTRIB3` (0x28C7C) | `MIP0_DEPTH` [13:0] (number of layers), `COLOR_SW_MODE` [17:15], `MAX_MIP` [23:19] (levels - 1), `RESOURCE_TYPE` [25:24] |
| `CB_COLOR0_FDCC_CONTROL` (0x28C70) | `MAX_UNCOMPRESSED_BLOCK_SIZE` = 1 (256 B), `MAX_COMPRESSED_BLOCK_SIZE`, `ENABLE_MAX_COMP_FRAG_OVERRIDE` = 1, `MAX_COMP_FRAGS` = 3 for 8 or more samples, 2 for 4 samples, else 0 |
| `CB_MEMn_INFO` | temporal hints (section 11.2) |

There is no FMASK/CMASK/DCC base register. Fast clears are done by drawing or by compute; "eliminate fast clear" and "decompress"
passes do not exist.

### 11.6 Depth and stencil

| Register | Content |
|---|---|
| `DB_DEPTH_VIEW` | `SLICE_START`, `SLICE_MAX` |
| `DB_DEPTH_VIEW1` | `MIPID`, `Z_READ_ONLY`, `STENCIL_READ_ONLY` |
| `DB_DEPTH_SIZE_XY` | `X_MAX` (width - 1), `Y_MAX` (height - 1) |
| `DB_Z_INFO` | `FORMAT` (16-bit or 32-bit float; 24-bit depth does not exist on GFX12), `NUM_SAMPLES` (log2), `SW_MODE`, `MAXMIP` (levels - 1) |
| `DB_STENCIL_INFO` | `FORMAT`, `SW_MODE` of the stencil plane, `TILE_STENCIL_DISABLE` = 1 |
| `DB_Z_READ_BASE`, `DB_Z_WRITE_BASE`, `DB_STENCIL_READ_BASE`, `DB_STENCIL_WRITE_BASE` (+ high parts) | address >> 8 of the depth plane and of the stencil plane |
| `PA_SC_HIZ_INFO` | `SURFACE_ENABLE`, `FORMAT` = 0 (16-bit unorm pairs), `SW_MODE` of the HiZ surface |
| `PA_SC_HIZ_SIZE_XY` | `X_MAX`, `Y_MAX` = HiZ size in tiles - 1 |
| `PA_SC_HIZ_BASE` (+ high part) | HiZ address >> 8 |
| `PA_SC_HIS_INFO`, `PA_SC_HIS_SIZE_XY`, `PA_SC_HIS_BASE` | the same for hierarchical stencil |
| `DB_RENDER_OVERRIDE` | `FORCE_STENCIL_READ` = 1; `FORCE_STENCIL_VALID` per the workaround in section 16.2 |

Mesa writes the same depth address (>> 8) to both `DB_Z_READ_BASE` (0x28020) and `DB_Z_WRITE_BASE` (0x28028), the stencil plane
address to `DB_STENCIL_READ_BASE` (0x28030) and `DB_STENCIL_WRITE_BASE` (0x28038); each `_HI` register (0x28024, 0x2802C, 0x28034,
0x2803C) takes `BASE_HI` = address >> 40. HiZ: `PA_SC_HIZ_INFO` 0x28B94, `PA_SC_HIZ_BASE` 0x28B9C (address >> 8),
`PA_SC_HIZ_BASE_EXT` 0x28BA0 (`BASE_256B` = address >> 40), `PA_SC_HIZ_SIZE_XY` 0x28BA4; HiS: `PA_SC_HIS_INFO` 0x28B98,
`PA_SC_HIS_BASE` 0x28BA8, `PA_SC_HIS_BASE_EXT` 0x28BAC, `PA_SC_HIS_SIZE_XY` 0x28BB0. When HiZ is not used, write
`PA_SC_HIZ_INFO` = 0 and skip the other three.

### 11.7 Draws, dispatches, queries

The draw and dispatch packets are those of GFX11 ([Navi3x.md](Navi3x.md)): DRAW_INDEX_2 (0x27), DRAW_INDEX_AUTO (0x2D),
DRAW_INDIRECT (0x24), DRAW_INDEX_INDIRECT (0x25) and their MULTI forms (0x2C, 0x38), DISPATCH_DIRECT (0x15), DISPATCH_INDIRECT (0x16),
mesh and task dispatch (0x4C, 0x4D, 0x4E, 0xA9, 0xAA, 0xAD), INDEX_TYPE (0x2A), INDEX_BASE (0x26), INDEX_BUFFER_SIZE (0x13),
NUM_INSTANCES (0x2F), EVENT_WRITE (0x46), EVENT_WRITE_ZPASS (0xB1) for occlusion queries, COPY_DATA (0x40), DMA_DATA (0x50),
SET_PREDICATION (0x20, 3 body dwords: operation, address low, address high), LOAD_*_REG (0x5E, 0x5F, 0x61, 0x63, 0x9F). New or
changed:

- SET_CONTEXT_REG_PAIRS (0xB8), SET_SH_REG_PAIRS (0xBA), SET_UCONFIG_REG_PAIRS (0xBE): section 10.8.
- UPDATE_DB_SUMMARIZER_TIMEOUT (0xEF), 1 body dword: bits 11:0 the summarizer eviction time-out (section 16.1).
- CP DMA (DMA_DATA) and SDMA and the geometry engine must use the "system memory scope" for their accesses on GFX12, so CP DMA cannot
  use the GL2 cache as source or destination.
- Uncached (bypass GL2) reads and writes of the same address can be reordered on GFX12; shaders that need ordering must wait
  explicitly.

### 11.8 Format capabilities

There is no per-format capability table in the hardware or in the sources; Mesa decides each capability from the format's channel
layout with the rules below (`ac_formats.c`, shared by RadeonSI and RADV, and `radv_formats.c`). The register encodings of the
formats (`COLOR_*`, `Z_*`, the image `FORMAT` enumeration) are in [Navi4x.Registers.md](Navi4x.Registers.md); GFX12 uses the GFX11
image-format table. [Navi4x.Formats.md](Navi4x.Formats.md) applies these rules to every format: for each Vulkan format the RADV
feature set (optimal, linear, buffer) with its image `FORMAT`, colour-target and depth encodings, and for each of the 495 Mesa formats
the image, sampling, colour-target, blending, depth and buffer-fetch encodings. It is generated by a script from Mesa's format and
register databases.

**Render target (colour).** A format can be a colour target when both its colour-buffer format and its component swap are defined:

- Only plain (non-compressed, non-subsampled) formats, plus two packed float formats: R11G11B10_FLOAT (`COLOR_10_11_11`) and
  R9G9B9E5_FLOAT (`COLOR_5_9_9_9`, GFX10.3 and later).
- Mixed formats (channels of different types) are refused, except depth/stencil layouts. USCALED/SSCALED formats are refused.
- Channel sizes map to: one channel 8/16/32 (`COLOR_8`, `_16`, `_32`; a 64-bit channel uses `COLOR_32_32`); two equal channels
  8/16/32 (`COLOR_8_8`, `_16_16`, `_32_32`), 8+24 (`COLOR_24_8`) and 24+8 (`COLOR_8_24`); three channels only 5-6-5 (`COLOR_5_6_5`)
  and 32-8-24 (`COLOR_X24_8_32_FLOAT`); four equal channels 4/8/16/32; 5-5-5-1 (`COLOR_1_5_5_5`), 1-5-5-5 (`COLOR_5_5_5_1`),
  10-10-10-2 (`COLOR_2_10_10_10`), 2-10-10-10 (`COLOR_10_10_10_2`). Three-channel 8, 16 and 32-bit formats are not renderable,
  and RADV does not offer 64-bit channel formats as colour targets.
- Component swap from the swizzle: one channel X = STD, in W = ALT_REV; two channels XY = STD, YX = STD_REV, X__Y = ALT, Y__X =
  ALT_REV; three channels starting with X = STD, ZYX = STD_REV; four channels XYZW = STD, WZYX = STD_REV, ZYXW = ALT, YZWX =
  ALT_REV (the first and last channel may be absent). Any other order is not renderable.
- On GFX12 the SX export of R9G9B9E5 with 16-bit exports uses the `9_9_9_E5` down-conversion directly; GFX10.3 to GFX11 needed a
  colour-mask workaround for an RB+ bug that GFX12 does not have.

**Blending.** Not available for pure integer formats (UINT/SINT) and for the `COLOR_8_24`, `COLOR_24_8` and `COLOR_X24_8_32_FLOAT`
layouts.

**Depth and stencil.** `Z_16` (Z16, also with S8), `Z_32_FLOAT` (Z32F, also with S8X24); stencil-only S8. `Z_24` exists in the
enumeration but is not present on GFX12 (`ac_translate_dbformat`); RADV never offers D24 formats.

**Sampling.** Every format that has an image data format, except R64_UINT/R64_SINT (RADV) and USCALED/SSCALED number formats;
linear filtering for UNORM, SNORM, FLOAT and SRGB number formats. Min/max reduction filtering is allowed for every format on GFX9
and later (`ac_is_reduction_mode_supported`). ETC2 and ASTC are not native on GFX12 (`has_etc_support` is set only for a few older
chips): RADV can emulate them by decompressing in a shader, which it enables when the application configuration asks for it. Block-compressed formats can be used with indirect image copies on GFX12 (GFX9 to GFX11.5 could
not, because of a mip-level problem).

**Storage images** (RADV; depth/stencil formats excluded). Number formats UNORM, SNORM, UINT, SINT and FLOAT; data formats 8,
16, 32, 8_8, 16_16, 32_32, 8_8_8_8, 16_16_16_16, 32_32_32_32, 10_11_11, 11_11_10, 10_10_10_2, 2_10_10_10, 5_6_5, 1_5_5_5,
5_5_5_1, 4_4_4_4, and 5_9_9_9 on GFX10.3 and later. Image atomics on R32_UINT, R32_SINT, R32_SFLOAT, R64_UINT and R64_SINT.

**Tiled images.** A format whose texel size is not a power of two (the three-channel formats) cannot be used with a tiled (swizzled)
layout, only linear (`radv_formats.c`).

**Compression (DCC).** On GFX12 compression is transparent: there is no separate metadata plane, and every format pair is
compatible for compressed reinterpretation (GFX11 and later). A surface is compressed when its modifier says so, or, without a
modifier, when compression is not disabled for it and it is a depth/stencil surface, a multisampled surface, or not linear
(scanout surfaces may be compressed on GFX12). The largest compressed block is 256 bytes, except 128 bytes for scanout surfaces when
the kernel's DRM minor version is below 63. Multi-planar formats may use DCC on GFX12 (not on earlier levels). The per-buffer
compression metadata the kernel keeps is described in section 11.3.

### 11.9 Performance counters, streaming counters and thread trace

All blocks, their counter counts, select and counter registers and streaming-monitor block numbers are in
[Navi4x.PerfCounters.md](Navi4x.PerfCounters.md). The programming below is that of Mesa (`ac_perfcounter.c`, `ac_spm.c`,
`ac_sqtt.c`, `radv_perfcounter.c`); all registers are user-configuration registers written with SET_UCONFIG_REG, except where noted.

**Selecting instances.** `GRBM_GFX_INDEX` (0x30800): `INSTANCE_INDEX` [6:0], `SA_INDEX` [9:8], `SE_INDEX` [19:16],
`SA_BROADCAST_WRITES` [29], `INSTANCE_BROADCAST_WRITES` [30], `SE_BROADCAST_WRITES` [31]. On GFX11 and later the instances of
blocks inside a WGP are addressed per WGP: TA, TD and TCP instance `i` is `((i / 2) << 2) | (i % 2)` (bits 4:2 the WGP, bits 1:0
the CU), SQ_WGP instance `i` is `i << 2`. Mesa measured this on GFX11.5 and notes that GFX12, with the same WGP layout, is
untested. Instance counts that depend on the chip: CB and DB = render backends per shader array; GL2C, GCEA and GCEA_SE = number of
GL2 channels; TA, TD and TCP = largest number of enabled CUs in a shader array; SQ_WGP = half of that; DMA = smaller of 2 and the
SDMA engine count; RMI = 2 x render backends per shader array. Restore broadcast (all three broadcast bits) when done.

**Sampled counters (per command buffer).**

1. Reset: `CP_PERFMON_CNTL` (0x36020; the GFX12 register database names it `CP_CP_PERFMON_CNTL`): `PERFMON_STATE` [3:0] = 0 (disable and reset). Fields: `PERFMON_STATE` [3:0] and
   `SPM_PERFMON_STATE` [7:4] (0 disable and reset, 1 start, 2 stop, 4 disable and reset "phantom", 5 count and dump "phantom"),
   `PERFMON_ENABLE_MODE` [9:8], `PERFMON_SAMPLE_ENABLE` [10].
2. Enable the SQ events: `SPI_SQG_EVENT_CTL` (0x31120) `ENABLE_SQG_TOP_EVENTS` [0] and `ENABLE_SQG_BOP_EVENTS` [1]. No clock-gating
   override is needed on GFX11 and later. For SQ counters set `SQ_PERFCOUNTER_CTRL` (0x36780) and `SQG_PERFCOUNTER_CTRL` (0x36760)
   to 0x7F (stage enables: `PS_EN` [0], `GS_EN` [2], `HS_EN` [4], `CS_EN` [6]; the `DISABLE_ME*PIPE*_PERF` bits [19:14] exclude
   queues).
3. For each block and instance: select it in `GRBM_GFX_INDEX`, then write the select registers with SET_UCONFIG_REG with the
   "reset filter CAM" header bit set. Generic select layout (for example `CB_PERFCOUNTER0_SELECT`): `PERF_SEL` [9:0], `PERF_SEL1`
   [19:10], `CNTR_MODE` [23:20], `PERF_MODE1` [27:24], `PERF_MODE` [31:28]; `SELECT1`: `PERF_SEL2` [9:0], `PERF_SEL3` [19:10],
   `PERF_MODE3` [27:24], `PERF_MODE2` [31:28]. The command-processor blocks (CPF, CPC, CPG) differ: [23:20] is `SPM_MODE`, [27:24]
   `CNTR_MODE1` and [31:28] `CNTR_MODE0`. SQ/SQG selects: `PERF_SEL` [8:0], `SPM_MODE` [23:20], `PERF_MODE` [31:28]; Mesa also ORs
   0xF000 into SQ selects, a GFX10 bank-mask field that the GFX12 register database no longer defines. For sampled counting Mesa
   writes only `PERF_SEL` and leaves `SELECT1` 0.
4. Start: `CP_PERFMON_CNTL.PERFMON_STATE` = 1; on a graphics queue EVENT_WRITE `PERFCOUNTER_START` (event 23); and
   `COMPUTE_PERFCOUNT_ENABLE` (0xB82C, a persistent shader register) = 1 so that compute work is counted ("windowed" counters).
5. Sample: EVENT_WRITE `PERFCOUNTER_SAMPLE` (27), wait for idle, then `CP_PERFMON_CNTL` = stop (2) with `PERFMON_SAMPLE_ENABLE`.
   GFX12 workaround (GFX12 only, `radv_perfcounter.c`): the CP's writes and reads of SQG registers may complete out of order, so
   after each sample, for each shader engine, write `SQG_PERFCOUNTER_CTRL` = 0x7F with `DISABLE_ME1PIPE3_PERF` set after the begin
   sample and clear after the end sample, then wait with WAIT_REG_MEM (register space, function equal, mask 0xFFFFFFFF, poll
   interval 4) until the register reads back that value, before the counters are read.
6. Read every counter with COPY_DATA: source select 4 (performance counter), destination 2 (memory through L2), count select (64
   bits), write confirm; source = the counter's LO register address. The PC block is an exception: the register database calls its
   first counter address 0x34630 `PC_PERFCOUNTER0_HI` and 0x34634 `..._LO`, and Mesa reads from 0x34630 as the low half, noting that
   the names seem inverted. The MCVML2 counters have their two LO registers before the two HI registers.
7. Stop: EVENT_WRITE `PERFCOUNTER_STOP` (24) and `COMPUTE_PERFCOUNT_ENABLE` = 0.

Event numbers RADV uses on GFX12 for its built-in counters: GRBM `GUI_ACTIVE` 2; CPF `STAT_BUSY` 0x18; SQ `WAVES` 0x13; SQ_WGP
`INSTS_LDS` 0x2D, `INSTS_SALU` 0x2E, `INSTS_SMEM` 0x2F, `INSTS_VALU` 0x32, `INSTS_TEX_LOAD` 0x36, `INSTS_TEX_STORE` 0x37,
`INST_CYCLES_VALU` 0x63; GL2C `REQ` 0x3, `MISS` 0x2A, `EA_WRREQ` 32/64/128/256 bytes 0x71..0x74, `EA_RDREQ` 32/64/128/256 bytes
0x92..0x95; TCP `REQ` 0x9, `REQ_MISS` 0x11.

**Streaming performance monitor (SPM).** The RLC samples selected counters at a fixed interval into a ring in memory.

1. `RLC_SPM_PERFMON_CNTL` (0x37200): `PERFMON_RING_MODE` [13:12] = 0 (no stall, no interrupt on overflow), `PERFMON_SAMPLE_INTERVAL`
   [31:16] in shader clocks, at least 32 (Mesa default 4096). `RLC_SPM_PERFMON_RING_BASE_LO` (0x37204) / `_HI` (0x37208, bits 15:0)
   and `RLC_SPM_PERFMON_RING_SIZE` (0x3720C); base and size aligned to 32 bytes.
2. `RLC_SPM_ACCUM_MODE` (0x3726C) = 0. `RLC_SPM_PERFMON_SEGMENT_SIZE` (0x3721C): `TOTAL_NUM_SEGMENT` [15:0] = all muxsel lines,
   `GLOBAL_NUM_SEGMENT` [23:16] = global lines, `SE_NUM_SEGMENT` [31:24] = the largest per-SE line count. `RLC_SPM_RING_WRPTR`
   (0x37210, pointer in bits 31:5) = 0.
3. Muxsel RAM: a line is 16 entries of 16 bits (8 dwords). Global lines go through `RLC_SPM_GLOBAL_MUXSEL_ADDR` (0x37220, [9:0]) and
   `_DATA` (0x37224); per-SE lines (select the SE in `GRBM_GFX_INDEX`) through `RLC_SPM_SE_MUXSEL_ADDR` (0x37228) and `_DATA`
   (0x3722C), written with WRITE_DATA to the register without address increment. Entry layout on GFX11 and later: counter [4:0]
   (2 x wire + 1 for the odd half), instance [9:5], shader array [10], block [15:11] (block numbers in the companion). The global
   segment starts with four timestamp entries 0xF840..0xF843. Counters alternate between even and odd lines. SQ_WGP muxsel
   instances count two per WGP; GL2C channel instances are interleaved (first half of the channels at even, second half at odd
   instances). Both were measured on GFX11.5; Mesa assumes GFX12 matches.
4. Counter selects for SPM: generic blocks use up to four 16-bit counters per module (`PERF_SEL`/`PERF_SEL1` in SELECT,
   `PERF_SEL2`/`PERF_SEL3` in SELECT1), with the 16-bit clamp mode 1 in [23:20]. SQG counters are 32-bit only (`SPM_MODE` = 3).
   SQ_WGP counters use `SPM_MODE` = 1 and must be written four times, once for each value of the low two instance bits (each
   addresses a quarter of the WGP; measured on GFX11.5, assumed for GFX12).
5. Start: `CP_PERFMON_CNTL` = `PERFMON_STATE` 0 | `SPM_PERFMON_STATE` 1, then the windowed start (step 4 of the sampled counters).
   Stop: the windowed stop, then `SPM_PERFMON_STATE` 2 (GFX10 and GFX10.3 leave SPM running). Reset: both states 0.
6. Reading: the first 32 bytes of the ring are a header; its first dword is the amount of data written, in bytes on GFX12 (in
   32-byte units on GFX11 to GFX11.7). A sample is `lines x 32` bytes and starts with the 64-bit timestamp.

Independent report (igt-gpu-tools `lib/amdgpu/amd_spm.c`, commit fdd72b2): a capture on a Navi 48 board faulted in the RLC until the
test reserved a VMID for the capture and used the windowed start/stop sequence, and until it skipped the 32-byte ring header; after
that, samples and timestamps were correct. The CPF busy counter still read zero there; that test writes its 16-bit mode into bits
31:28 of `CPF_PERFCOUNTER0_SELECT` (`CNTR_MODE0`), whereas Mesa's generic path writes 1 into bits 23:20, which on the CP blocks is
`SPM_MODE`. Which field the RLC needs for the CP blocks is not settled by either source (section 19).

**Thread trace (SQTT).** Per shader engine, with `GRBM_GFX_INDEX` = that SE, shader array 0, instance broadcast:

1. `SQ_THREAD_TRACE_BUF0_SIZE` (0x36798, `SIZE` [21:0]) = size >> 12; `SQ_THREAD_TRACE_BUF0_BASE_LO` (0x3679C) = address >> 12;
   `SQ_THREAD_TRACE_BUF0_BASE_HI` (0x367A0, [12:0]) = address >> 44; `SQ_THREAD_TRACE_WPTR` (0x367BC) = 0.
2. `SQ_THREAD_TRACE_MASK` (0x367B4): `SIMD_SEL` [1:0] = 0, `WGP_SEL` [7:4] = 0 (the first CU; GFX12 counts CUs here), `SA_SEL` [9]
   = 0, `WTYPE_INCLUDE` [16:10] = 0x7F without the bits 0x02, 0x08 and 0x20.
3. `SQ_THREAD_TRACE_TOKEN_MASK` (0x367B8): `REG_INCLUDE` [23:16] = SQDEC 0x01 | SHDEC 0x02 | GFXUDEC 0x04 | COMP 0x08 | CONTEXT 0x10
   | CONFIG 0x20 (OTHER 0x40 and READS 0x80 excluded); `TOKEN_EXCLUDE` [11:0] = VMEMEXEC 0x1 | ALUEXEC 0x2, plus VALUINST 0x4,
   IMMEDIATE 0x20 and INST 0x100 when instruction timing is not wanted (the others: WAVERDY 0x8, IMMED1 0x10, REG 0x40, EVENT 0x80,
   UTILCTR 0x200, WAVEALLOC 0x400, PERF 0x800); `BOP_EVENTS_TOKEN_INCLUDE` [13] = 1; `EXCLUDE_BARRIER_WAIT` [14] = 1;
   `REG_EXCLUDE` [28:26] = 2.
4. `SQ_THREAD_TRACE_CTRL` (0x367B0) last: `MODE` [1:0] = 1, `HIWATER` [8:6] = 5, `REG_AT_HWM` [10:9] = 2, `SPI_STALL_EN` [11],
   `SQ_STALL_EN` [12], `UTIL_TIMER` [14] = 1, `LOWATER_OFFSET` [22:20] = 4, `DRAW_EVENT_EN` [31]. (Other fields: `GL1_PERF_EN` [3],
   `INTERRUPT_EN` [4], `DOUBLE_BUFFER` [5], `STALL_ALL_SIMDS` [13], `WAVESTART_MODE` [16:15], `SYNC_COUNT_MARKERS` [18],
   `SYNC_COUNT_DRAWS` [19], `GL1X_PREFETCH_PAGE` [26:23], `AUTO_FLUSH_PADDING_DIS` [28], `AUTO_FLUSH_MODE` [29],
   `NCP_REG_TOKEN_EN` [30].)
5. Restore broadcast; start with EVENT_WRITE `THREAD_TRACE_START` (51), or on a compute queue `COMPUTE_THREAD_TRACE_ENABLE`
   (0xB878) = 1. Stop with `THREAD_TRACE_STOP` (52) then `THREAD_TRACE_FINISH` (55).
6. Per SE: wait until `SQ_THREAD_TRACE_STATUS` (0x367D0) `FINISH_DONE` [23:12] is non-zero, write `CTRL` with `MODE` 0, wait until
   `BUSY` [25] is 0 (other fields: `FINISH_PENDING` [11:0], `WRITE_ERROR` [24], `OWNER_VMID` [31:28]), then copy `WPTR` (`OFFSET`
   [28:0] in 32-byte units, `BUFFER_ID` [31]), `STATUS` and `SQ_THREAD_TRACE_DROPPED_CNTR` (0x367E8) to memory.

Buffer layout: one 12-byte record per SE (write offset, status, dropped count), then, from the next 4 KiB boundary, one data area of
the per-SE size for each SE (Mesa default 32 MiB per SE). The trace is complete unless the write offset x 32 equals the per-SE size
minus 32, in which case the buffer overflowed and must be enlarged; the dropped counter is not reliable for that.

## 12. Display

Navi 4x uses DCN 4.0.1. Everything about the display controller (pipes, planes, link training, DMUB firmware, DSC, HDMI and
DisplayPort outputs) is in [DisplayCore.md](DisplayCore.md). Device-specific points for the graphics side:

- A scanout buffer must use the linear or the 64KB_2D swizzle mode and set the scanout bit in its buffer metadata. The display
  controller reads GFX12 compressed surfaces directly, so a compressed (DCC page bit) buffer can be scanned out; the DCC fields of
  the buffer metadata tell the display driver the format.
- The display block is a client of MMHUB (client ids DCEDMC and DCEDWB in the fault table of section 9.5).
- Display connector and clock information comes from the video BIOS tables ([AtomBios.md](AtomBios.md)).

## 13. Video and other engines

### 13.1 VCN 5.0.0 and JPEG 5.0.0

See [VideoCodecs.md](VideoCodecs.md). Capabilities advertised for this chip:

| Direction | Codec | Maximum size | Notes |
|---|---|---|---|
| Encode | H.264 | 4096 x 4096 | |
| Encode | HEVC | 8192 x 4352 | |
| Encode | AV1 | 8192 x 4352 | |
| Decode | H.264 | 4096 x 4096 | level 5.2 |
| Decode | HEVC | 8192 x 4352 | level 6.2 (value 186) |
| Decode | VP9 | 8192 x 4352 | |
| Decode | AV1 | 8192 x 4352 | |
| Decode | JPEG | 16384 x 16384 | |

VCN and JPEG are power gated when idle; VCN uses dynamic power gating, and on Navi 48 JPEG does too.

### 13.2 LSDMA

A small DMA engine driven only through registers ("PIO"), used to copy or clear memory before the SDMA engines are up or when they
must not be used.

Copy:

1. `LSDMA_PIO_SRC_ADDR_LO/HI` = source address, `LSDMA_PIO_DST_ADDR_LO/HI` = destination address, `LSDMA_PIO_CONTROL` = 0.
2. `LSDMA_PIO_COMMAND` = `BYTE_COUNT` | `SRC_LOCATION` = 0 | `DST_LOCATION` = 0 | `SRC_ADDR_INC` = 0 | `DST_ADDR_INC` = 0 |
   `OVERLAP_DISABLE` = 0 | `CONSTANT_FILL` = 0. The write starts the operation.
3. Poll `LSDMA_PIO_STATUS` until `PIO_IDLE` and `PIO_FIFO_EMPTY` are both set.

Fill: write the 32-bit pattern to `LSDMA_PIO_CONSTFILL_DATA`, the destination address and control as above, and the command with
`CONSTANT_FILL` = 1. Memory power gating of the block: `LSDMA_MEM_POWER_CTRL.MEM_POWER_CTRL_EN`.

### 13.3 SDMA as a copy engine

Besides page table updates the kernel uses SDMA for buffer moves (linear copy, at most 2^30 bytes per packet, 8 dwords each) and
clears (constant fill, 5 dwords). When a buffer with the DCC flag moves, the copy sets the DCC control dword so that the data stays
compressed: read decompressed and write compressed, with the format, number type and maximum compressed block size taken from the
buffer metadata (section 11.3), and write mode 2 instead of 1 when the metadata says write compression is disabled (kernel interface
version 3.60 and later; before that the kernel always re-enabled compressed writes when moving a buffer back to video memory).

## 14. Interrupts

### 14.1 Ring format

The interrupt handler writes 32-byte (8-dword) entries into a ring in memory. The entry format (client id, source id, ring id, VMID,
timestamp, PASID, four source data dwords) is the common IH format of [AmdgpuCore.md](AmdgpuCore.md).

Rings: ring 0 (256 KiB) receives everything; ring 1 (discrete cards only) receives the entries selected by the ring-1 client filter
and is used to keep page-fault storms away from ring 0. The read pointer of a ring is written to its 32-bit doorbell.

### 14.2 Programming

1. Disable both rings: clear `RB_ENABLE` (and `ENABLE_INTR` on ring 0) in `IH_RB_CNTL` and `IH_RB_CNTL_RING1`; write 0 to the read and
   write pointers.
2. NBIF: `BIF_BX0_INTERRUPT_CNTL2` = dummy page address >> 8; `BIF_BX0_INTERRUPT_CNTL`: `IH_DUMMY_RD_OVERRIDE` = 0,
   `IH_REQ_NONSNOOP_EN` = 0.
3. If firmware is not loaded through the PSP and the ring uses a bus address: `IH_CHICKEN.MC_SPACE_GPA_ENABLE` = 1.
4. Ring 0: `IH_RB_BASE` = address >> 8; `IH_RB_BASE_HI` = (address >> 40) & 0xFF; `IH_RB_CNTL`: `MC_SPACE` = 4 for a GPU virtual
   address or 2 for a bus address, `WPTR_OVERFLOW_CLEAR` = 1, `WPTR_OVERFLOW_ENABLE` = 1, `RB_SIZE` = log2(ring bytes / 4),
   `WPTR_WRITEBACK_ENABLE` = 1, `MC_SNOOP` = 1, `MC_RO` = 0, `MC_VMID` = 0, `RPTR_REARM` = 1 when MSI is used;
   `IH_RB_WPTR_ADDR_LO` / `_HI` (16 bits) = address of the write-pointer shadow; `IH_RB_WPTR` = 0, `IH_RB_RPTR` = 0;
   `IH_DOORBELL_RPTR`: `OFFSET` = doorbell dword index, `ENABLE` = 1.
5. Ring 1: the same with the `_RING1` registers, but `WPTR_OVERFLOW_ENABLE` = 0 and `RB_FULL_DRAIN_ENABLE` = 1.
6. NBIF IH doorbell range (section 4).
7. `IH_STORM_CLIENT_LIST_CNTL.CLIENT18_IS_STORM_CLIENT` = 1 (client 0x12 is the page fault source);
   `IH_INT_FLOOD_CNTL.FLOOD_CNTL_ENABLE` = 1; `IH_MSI_STORM_CTRL.DELAY` = 3.
8. Ring 1 filter: `IH_RING1_CLIENT_CFG_INDEX.INDEX` = 0; `IH_RING1_CLIENT_CFG_DATA`: `CLIENT_ID` = 0x0A, `SOURCE_ID` = 0,
   `SOURCE_ID_MATCH_ENABLE` = 1 (graphics page faults go to ring 1).
9. Enable PCI bus mastering.
10. Discrete cards: retry CAM: `IH_DOORBELL_RETRY_CAM`: `OFFSET` = (IH doorbell index + 2) << 1, `ENABLE` = 1;
    `IH_RETRY_INT_CAM_CNTL`: `ENABLE` = 1, `CAM_SIZE` = 0xF.
11. Enable the rings: `RB_ENABLE` = 1 (ring 0 also `ENABLE_INTR` = 1).
12. `IH_CNTL2`: `SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT` = 8, `SELF_IV_FORCE_WPTR_UPDATE_ENABLE` = 1; `IH_RB_CNTL_RING1.RB_USED_INT_THRESHOLD`
    = 0 (ring 1 raises a "self" interrupt as soon as it has an entry).

On OSSSYS 7.1.0 the registers `IH_RING1_CLIENT_CFG_INDEX`, `IH_RING1_CLIENT_CFG_DATA` and `IH_CHICKEN` are at segment 0 indices
0x122, 0x123 and 0x129.

Service loop: read the write pointer from the shadow. If its overflow bit is set (`IH_RB_WPTR.RB_OVERFLOW`), re-read the register,
set the read pointer to (write pointer + 32) masked to the ring size so that the oldest entry is dropped, and pulse
`WPTR_OVERFLOW_CLEAR` in the ring's control register (write 1 then 0). Process entries up to the write pointer, then write the read
pointer to the doorbell. A self interrupt (client 0x00, source 0, ring id 1) means "process ring 1".

Clock gating of the block: `IH_CLK_CTRL` soft override bits (`DBUS_MUX_CLK_SOFT_OVERRIDE`, `OSSSYS_SHARE_CLK_SOFT_OVERRIDE`,
`LIMIT_SMN_CLK_SOFT_OVERRIDE`, `DYN_CLK_SOFT_OVERRIDE`, `REG_CLK_SOFT_OVERRIDE`): all 0 to enable gating, all 1 to disable.

### 14.3 Sources

Client ids: 0x00 IH, 0x02 ATHUB, 0x03 BIF, 0x04 DCN, 0x05 ISP, 0x06 MP3, 0x07 RLC, 0x0A GFX, 0x0B IMU, 0x0E VCN1, 0x0F THM, 0x10 VCN,
0x11 VPE1, 0x12 VMC, 0x14 GRBM_CP, 0x16 ROM_SMUIO, 0x17 DF, 0x18 VPE, 0x19 PWR, 0x1A LSDMA, 0x1B UTCL2, 0x1E MP0, 0x1F MP1.

| Client | Source id | Meaning | Handling |
|---|---|---|---|
| GRBM_CP (0x14) | 181 | CP end of pipe | ring id decodes the queue: bits 1:0 pipe, bits 3:2 ME, bits 6:4 queue. ME 0 = graphics ring, ME 1 = compute ring, ME 3 = MES debug message. For a user queue source data 0 is the queue's doorbell offset: signal that queue's fence |
| GRBM_CP | 183 | bad opcode | report, schedule a reset of the queue |
| GRBM_CP | 184 | privileged register fault | same |
| GRBM_CP | 185 | privileged instruction fault | same |
| GFX (0x0A) | 49 | SDMA trap (fence) | ring id bits 3:0 queue, bits 7:4 engine; queue 0 is the kernel ring |
| GFX | 70 | SDMA fence of a user queue | source data 0 >> the `OFFSET` field shift is the doorbell offset |
| GFX | 0 | UTCL2 (GFXHUB) page fault | section 9.5 |
| VMC (0x12) | 0 | MMHUB page fault (VM fault source of the VMC client) | section 9.5 |
| DF (0x17) | 0 | memory ECC | section 15.8 |
| BIF (0x03) | 0x61 (ATHUB error event) | RAS fatal-error event from ATHUB (the data fabric froze); status and clear bits in `BIF_BX0_BIF_DOORBELL_INT_CNTL` | section 15.8 |
| IH (0x00) | 0 | ring 1 has entries | process ring 1 |

Other source ids of the GFX and GRBM_CP clients: 1 UTCL2 data poisoning, 10 memory access monitor, 48 SDMA atomic return done, 50
SDMA register write, 51 SDMA context empty, 52 SDMA preempt, 53 SDMA IB preempt, 54 SDMA doorbell invalid, 55 SDMA queue hang, 56
SDMA atomic time-out, 57 SDMA poll time-out, 58 SDMA page time-out, 59 SDMA page null, 60 SDMA page fault, 61 SDMA VM hole, 62 SDMA
ECC, 63 SDMA frozen, 64 SDMA SRAM ECC, 65 and 66 SDMA semaphore time-outs, 128 RLC fatal error, 177 CP generic, 180 CP reserved-bit
error, 186 CP wait-memory semaphore fault, 187 CP context empty, 188 CP context busy, 192 CP wait-register poll time-out, 193 CP
signal incomplete, 194 CP preempt acknowledge, 195 CP general protection fault, 196 CP GDS allocation error, 197 CP ECC error, 199
CP compute query status, 200 CP VM doorbell, 201 CP FUE error, 202 RLC streaming performance monitor, 232 GRBM read time-out, 233
GRBM GUI idle, 239 SQ interrupt.

Page fault entry: faulting address = source data 0 << 12 | (source data 1 & 0xF) << 44; source data 1 also carries the retry and
write flags; source data 2 & 0x3FF is the retry CAM index. The entry's VMID and PASID identify the address space.

Enable bits: `CP_INT_CNTL_RING0` (graphics pipe 0): `TIME_STAMP_INT_ENABLE` (end of pipe), `GENERIC0_INT_ENABLE`,
`PRIV_REG_INT_ENABLE`, `PRIV_INSTR_INT_ENABLE`, `OPCODE_ERROR_INT_ENABLE`; `CP_ME1_PIPE0_INT_CNTL` and `CP_ME1_PIPE1_INT_CNTL` for the
compute pipes with the same field names; `SDMA0_CNTL.TRAP_ENABLE` per SDMA engine; the fault enables of section 9.3.

## 15. Power, clocks, thermal, reset

Power management as a whole (SMU messages, power tables, fan and thermal control, GFXOFF, clock levels) is in
[FirmwarePspSmu.md](FirmwarePspSmu.md). This section covers what the graphics driver programs itself.

### 15.1 Clock gating

Feature set enabled on both chips: graphics coarse-grain gating (CGCG) and light sleep (CGLS), medium-grain gating (MGCG), 3D CGCG and
CGLS, repeater fine-grain gating, graphics fine-grain gating, performance-counter clock gating, ATHUB MGCG and light sleep, memory
controller MGCG and light sleep, HDP memory shut-down.

All graphics clock gating changes are made in RLC safe mode (section 6.3).

Enable:

1. `RLC_CGTT_MGCG_OVERRIDE`: clear the override bits of the features being enabled: `GFXIP_MGCG_OVERRIDE`, `GFXIP_CGCG_OVERRIDE`,
   `GFXIP_CGLS_OVERRIDE`, `GFXIP_GFX3D_CG_OVERRIDE`, `GRBM_CGTT_SCLK_OVERRIDE`, `RLC_CGTT_SCLK_OVERRIDE`,
   `GFXIP_REPEATER_FGCG_OVERRIDE`, `RLC_REPEATER_FGCG_OVERRIDE`, `GFXIP_FGCG_OVERRIDE`; the performance counter clock is controlled by
   `PERFMON_CLOCK_STATE`.
2. `RLC_CGCG_CGLS_CTRL`: `CGCG_GFX_IDLE_THRESHOLD` = 0x36, `CGCG_EN` = 1; with light sleep also `CGLS_REP_COMPANSAT_DELAY` = 0xF and
   `CGLS_EN` = 1.
3. `RLC_CGCG_CGLS_CTRL_3D`: the same fields for the 3D pipeline.
4. `CP_RB_WPTR_POLL_CNTL`: `POLL_FREQUENCY` = 0x100, `IDLE_POLL_COUNT` = 0x90.
5. Enable the idle interrupts in `CP_INT_CNTL`: `CNTX_BUSY_INT_ENABLE`, `CNTX_EMPTY_INT_ENABLE`, `CMP_BUSY_INT_ENABLE`,
   `GFX_IDLE_INT_ENABLE`.
6. `SDMA0_RLC_CGCG_CTRL.CGCG_INT_ENABLE` = 1 and the same for SDMA 1.

Disable: set the override bits again and clear `CGCG_EN` / `CGLS_EN` in both control registers.

Other blocks: ATHUB (section 9.3), MMHUB (section 9.3), HDP (section 6.5), IH (section 14.2), LSDMA memory power (section 13.2). The
NBIF clock gating hooks do nothing on NBIF 6.3.1.

### 15.2 Power gating

- Graphics core: GFXOFF. The driver allows or forbids it through the SMU; when it is not used, set
  `RLC_PG_CNTL.SMU_HANDSHAKE_DISABLE` before starting the RLC. Any direct register access to the graphics core must first disallow
  GFXOFF (or enter RLC safe mode).
- VCN and JPEG: gated through the SMU when idle (dynamic power gating).

### 15.3 PCIe ASPM (discrete cards)

Done only when ASPM is to be used. The `PCIE_LC_*` registers belong to the PCIE IP block (register header `pcie_6_1_0`, segment 1:
`PCIE_LC_CNTL` 0x100A0, `PCIE_LC_CNTL2` 0x100B1, `PCIE_LC_CNTL3` 0x100B5, `PCIE_LC_CNTL4` 0x100B6, `PCIE_LC_CNTL7` 0x100BC,
`PCIE_LC_RXRECOVER_RXSTANDBY_CNTL` 0x10102) and are accessed directly like other IP registers; the `RCC_*` registers are NBIF 6.3.1
segment 2 (`RCC_STRAP0_RCC_BIF_STRAP2` 0x05, `_STRAP3` 0x06, `_STRAP5` 0x08, `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL` 0x4A). Every step is
read-modify-write, and the write is skipped when the value does not change.

1. `PCIE_LC_CNTL`: clear `LC_L0S_INACTIVITY` (bits 11:8) and `LC_L1_INACTIVITY` (bits 15:12), set `LC_PMI_TO_L1_DIS` (bit 16).
2. `PCIE_LC_CNTL7`: set `LC_NBIF_ASPM_INPUT_EN` (bit 4).
3. `PCIE_LC_CNTL3`: set `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK` (bit 23).
4. `RCC_STRAP0_RCC_BIF_STRAP3`: clear `STRAP_VLINK_ASPM_IDLE_TIMER` (bits 15:0) and `STRAP_VLINK_PM_L1_ENTRY_TIMER` (bits 31:16).
   `RCC_STRAP0_RCC_BIF_STRAP5`: clear `STRAP_VLINK_LDN_ENTRY_TIMER` (bits 15:0).
5. PCI configuration space: clear "LTR mechanism enable" in the PCI Express Device Control 2 register; if the device has the LTR
   extended capability, write 0x10011001 to its "maximum snoop latency" dword (which covers both the snoop and the no-snoop latency).
6. `PCIE_LC_CNTL2`: set `LC_ALLOW_PDWN_IN_L1` (bit 17) and `LC_ALLOW_PDWN_IN_L23` (bit 18), clear `LC_RCV_L0_TO_RCV_L0S_DIS` (bit 21).
7. `PCIE_LC_CNTL4`: set `LC_L1_POWERDOWN` (bit 4).
8. `PCIE_LC_RXRECOVER_RXSTANDBY_CNTL`: set `LC_RX_L0S_STANDBY_EN` (bit 16).
9. Only if the root complex and every switch above the device support LTR: write `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL` = 0x35EB with
   `LTR_PRIV_MSG_DIS_IN_PM_NON_D0` (bit 14) and `LTR_PRIV_RST_LTR_IN_DL_DOWN` (bit 15) clear (0x35EB has neither set); clear
   `STRAP_LTR_IN_ASPML1_DIS` (bit 14) in `RCC_STRAP0_RCC_BIF_STRAP2`; set "LTR mechanism enable" in Device Control 2.
10. `RCC_STRAP0_RCC_BIF_STRAP3`: OR in 0x5DE0 into `STRAP_VLINK_ASPM_IDLE_TIMER` and 0x0010 into `STRAP_VLINK_PM_L1_ENTRY_TIMER`.
    `RCC_STRAP0_RCC_BIF_STRAP5`: OR in 0x0010 into `STRAP_VLINK_LDN_ENTRY_TIMER`.
11. `PCIE_LC_CNTL`: `LC_L0S_INACTIVITY` |= 0, `LC_L1_INACTIVITY` |= 9 (the fields were cleared in step 1, so they become 0 and 9),
    clear `LC_PMI_TO_L1_DIS`.
12. `PCIE_LC_CNTL3`: clear `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK`.

This sequence is an optimisation; a driver may leave ASPM as configured by firmware. (Source: `amdgpu/nbif_v6_3_1.c`.)

### 15.4 Reset

- Methods: mode 1 (full ASIC reset through the SMU; the default for MP1 14.0.2 and 14.0.3), BACO (bus active, chip off) when the SMU
  reports support, and mode 2. See [FirmwarePspSmu.md](FirmwarePspSmu.md) for the SMU messages.
- After a reset every block is initialised again from section 7.2.
- Per-queue recovery without a chip reset (register form, used when MES does not do it; every variant runs inside RLC safe mode,
  section 6.3, and every poll is 1 us steps up to the device time-out; `mes_v12_0.c`):
  - Compute queue: select it; write `CP_HQD_DEQUEUE_REQUEST` = 2 and `SPI_COMPUTE_QUEUE_RESET` = 1; poll `CP_HQD_ACTIVE` bit 0 = 0.
  - Graphics queue: acquire the graphics index mutex (write `CP_GFX_INDEX_MUTEX` = `REQUEST` 1 | `CLIENTID` 4 until it reads back the
    same); select the queue; for a user queue take the VMID from `CP_GFX_HQD_VMID` (a kernel queue uses its job's VMID); write
    `GRBM_GFX_INDEX` = `SE_BROADCAST_WRITES` only; write `CP_VMID_RESET` = `RESET_REQUEST` (1 << VMID) |
    `PIPE0_QUEUES` or `PIPE1_QUEUES` (1 << queue); release the mutex (write `REQUEST` 0 until the read-back differs from the request
    value); poll `CP_GFX_HQD_ACTIVE` bit 0 = 0.
  - SDMA queue: write 1 << queue to `SDMA0_QUEUE_RESET_REQ` (or `SDMA1_QUEUE_RESET_REQ`); poll until the bit clears; then reprogram
    the queue from its saved pointers.
  - Graphics pipe: in RLC safe mode, with the pipe selected, set then clear `PFP_PIPEn_RESET` and `ME_PIPEn_RESET` in `CP_ME_CNTL`;
    poll until bit 16 + pipe x 8 + queue of `CP_VMID_RESET` and `CP_GFX_HQD_ACTIVE` bit 0 are clear; then unmap and remap the other
    kernel queues of that pipe.
  - Compute pipe: in RLC safe mode set `MEC_PIPEn_RESET` in `CP_MEC_RS64_CNTL`; write 0 to `CP_HQD_ACTIVE` and
    `CP_HQD_DEQUEUE_REQUEST` of every queue of the pipe; clear the reset bit; the pipe restarted correctly if
    `CP_MEC_RS64_INSTR_PNTR` << 2 equals the firmware start address.
  - Through MES: the RESET message (section 10.4), then remap the queue.
- After a queue reset the kernel restores the queue descriptor from a saved copy, clears the ring and maps the queue again.

### 15.5 Suspend and resume

Suspend takes the blocks down in the reverse of the bring-up order of section 7.2, and resume brings them up again with the normal
initialisation of each block. What each block does to the hardware on suspend (sources: `soc24.c`, `gfx_v12_0.c`, `mes_v12_0.c`,
`sdma_v7_0.c`, `gmc_v12_0.c`, `ih_v7_0.c`):

| Block | Suspend | Resume |
|---|---|---|
| GFX | disable the user-queue end-of-pipe, bad-opcode, privileged-instruction and privileged-register interrupts; unmap the kernel graphics queues (async mode) and the kernel compute queues through MES; stop the MES KIQ pipe; halt PFP/ME and MEC (section 7.3); disable the GUI idle interrupts; disable the GFXHUB (section 9.3); mark the core powered off. As an SR-IOV virtual function only halt PFP/ME and clear the low byte of `RLC_CP_SCHEDULERS` | section 7.3. The queue descriptors are restored from the copies kept at first initialisation (rings cleared, write pointers 0) instead of being rebuilt |
| MES | nothing beyond stopping the firmware debug log; the scheduler keeps no state the driver restores | section 7.4 again |
| SDMA | clear `RB_ENABLE` and `IB_ENABLE` of queue 0 on both engines, then set `SDMA0_MCU_CNTL.HALT` (not as a virtual function) | section 7.5 |
| GMC | disable the VM-fault (and ECC) interrupts; disable both hubs | section 9.3; all VMID assignments are forgotten, so every process page directory is bound again on its next job |
| IH | disable both rings (section 14.2 step 1) | section 14.2 |
| SoC common | disable the doorbell aperture and the self-ring aperture | see below |

SoC common resume: on a discrete card that is resuming from S3, read `MPASP_SMN_C2PMSG_81` twice, 100 ms apart. If the two values
differ the suspend was aborted while the security OS kept running, and the whole chip is reset (section 15.4) before anything else.
Then repeat the SoC common bring-up of section 7.2 step 1 (ASPM, NBIF registers, HDP remap, doorbell aperture); the self-ring aperture
is enabled again at the end, after the memory controller is up, because a resized BAR may move the doorbell BAR.

### 15.6 Registers readable by user space

The kernel allows unprivileged reads of: `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3`, `SDMA0_STATUS_REG`, `SDMA1_STATUS_REG`,
`CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`,
`CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `GB_ADDR_CONFIG`.

### 15.7 SMU driver interface tables

The SMU firmware (MP1 14.0.2 and 14.0.3) and the driver exchange tables in video memory through the table-transfer messages of
[FirmwarePspSmu.md](FirmwarePspSmu.md) section 6.8. Every structure, enumeration and constant of the interface, with offsets and
sizes, is in [Navi4x.SmuInterface.md](Navi4x.SmuInterface.md), which also lays out the packed combined power-play table; the same
header is covered in [FirmwarePspSmu.TablesSmu14Smu15.md](FirmwarePspSmu.TablesSmu14Smu15.md), and the sizes of all 37 structures
agree between the two. The message numbers and the driver's maps are in
[FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md) and [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md).

- **Interface version.** The driver's header is driver-interface version 0x2E (`smu_v14_0_2_ppt.c`). At start it reads the
  firmware's interface version with the GetDriverIfVersion message and only logs both values (`smu_cmn_check_fw_version`); it does
  not compare them and carries on with the layouts of its own header.
- **Tables** (`smu_v14_0_2_tables_init`), each a separate buffer in video memory, aligned to a page: PPTABLE (`PPTable_t`, 4468
  bytes), WATERMARKS (`Watermarks_t`), SMU_METRICS (`SmuMetricsExternal_t`, 412 bytes), I2C_COMMANDS (`SwI2cRequest_t`), OVERDRIVE
  (`OverDriveTable_t`, 156 bytes), PMSTATUSLOG (tool buffer of 0x19000 bytes), ACTIVITY_MONITOR_COEFF
  (`DpmActivityMonitorCoeffIntExternal_t`), COMBO_PPTABLE (0x4000 bytes) and ECCINFO (`EccInfoTable_t`, 576 bytes). The firmware
  table ids are in the companion (for example `TABLE_PPTABLE` 0, `TABLE_COMBO_PPTABLE` 1, 13 tables in all).
- **Power-play table.** The table is not taken from the video BIOS: the driver asks the SMU for table `TABLE_COMBO_PPTABLE` (1) and
  receives the packed `smu_14_0_2_powerplay_table` (5812 bytes) defined in `smu_v14_0_2_pptable.h`. It copies the embedded
  firmware table (`smc_pptable`, at offset 0x540) into its `PPTable_t`, then reads the header: `platform_caps` bit HARDWAREDC
  means AC/DC switching is signalled by a GPIO; BACO means the board supports bus-active-chip-off; MACO (only with BACO) means
  memory can be kept in self refresh during BACO, so the BACO sequence becomes BAMACO. Overdrive is turned off when the
  `FeatureCtrlMask` of either the basic minimum or maximum overdrive limits (`SkuTable.OverDriveLimitsBasicMin/Max`) is 0. The
  board has no fan control when the fan-control feature bit is clear in `PFE_Settings.FeaturesToRun[0]`. A virtual function skips
  all of this.
- **Metrics.** The driver reads SMU_METRICS and reports it as GPU metrics version 1.3. The graphics and memory clock it reports is
  the frequency after deep sleep when the activity is at or below a busy threshold, otherwise the one before deep sleep. The energy
  accumulator is reported only on MP1 14.0.3 with firmware 0x00685000 or later (section 8.1).

Units and meanings of the individual table fields are given only by their names in the header; see section 19.

### 15.8 Memory error reporting (UMC 8.14) and RAS

- **When RAS is active.** On bare metal the driver supports RAS on these chips only when MP0 is 14.0.3 (`amdgpu_ras_asic_supported`),
  that is on Navi 48 (section 8.1); a virtual function never has RAS on MP0 14.x. Which blocks are covered then comes from the PSP
  or from the video BIOS memory-ECC and SRAM-ECC flags (see [AmdgpuCore.md](AmdgpuCore.md)).
- **Topology.** Each UMC instance has 2 channels; the number of instances is the number of UMC entries in the IP discovery table.
  Register addresses (`umc_8_14_0_offset.h`, segment 0 of the UMC block): channel `c` of instance `u` is at the channel-0 address +
  `0x400 x c + 0x40000 x u` dwords. The driver reaches them through the PCIe indirect index/data registers with the byte address
  (dword address x 4), not through the MMIO BAR.
- **Registers.** `UMCCH0_GeccErrCntSel` (0x328): `GeccErrInt` [13:12] (1 = report through an APIC interrupt), `GeccErrCntEn` [15],
  `PoisonCntEn` [17:16]. `UMCCH0_GeccErrCnt` (0x329): `GeccErrCnt` [15:0] correctable errors, `GeccUnCorrErrCnt` [31:16]
  uncorrectable errors.
- **Init** (per channel): read `GeccErrCntSel`, set `GeccErrInt` = 1, write it back; write `GeccErrCnt` = the initial value 0 (the
  counter maximum 0xFFFF minus the interrupt threshold 0xFFFF).
- **Query** (per channel): read `GeccErrCnt`; correctable count += `GeccErrCnt` - initial value, uncorrectable count +=
  `GeccUnCorrErrCnt` - initial value; after all channels, write the initial value back to every channel.
- **Interrupt.** The memory ECC interrupt arrives as IH client DF (0x17), source id 0 (the kernel registers it under the SOC21 client
  name for GC 12.0.0 and the SoC v1.0 name otherwise; both are 0x17). It is not registered on a virtual function. Its enable hook
  does nothing; the handler passes the entry to the RAS core, which then runs the query above. The UMC 8.14 code provides only the
  count query and the counter init: no error-address decoding, no bad-page retirement and no poison handling of its own.
- **Data fabric.** The DF version also comes from the discovery table. The kernel has data-fabric code only for DF 1.7, 3.6, 4.3,
  4.6.2, 4.15 and 5.0.2; it adds no DF functions for these chips, so nothing in the driver programs or reads the Navi 4x DF. Its
  version is unknown (section 19).
- **Fatal-error event.** NBIF 6.3.1 reports only fatal errors: the ATHUB error event tells software that the data fabric has frozen
  after a system fatal error. The driver installs it only when RAS covers the DF block, on bare metal. It is registered as BIF client
  source 0x61; enabling it clears `RAS_ATHUB_ERR_EVENT_INTERRUPT_DISABLE` in `BIF_BX0_BIF_DOORBELL_INT_CNTL`. Since the BIF ring is
  not used, the interrupt handler itself does nothing. Instead, after every pass over the IH ring the driver checks
  `RAS_ATHUB_ERR_EVENT_INTERRUPT_STATUS`; if it is set, it writes `RAS_ATHUB_ERR_EVENT_INTERRUPT_CLEAR` = 1, marks the device as
  having had a fatal error and requests a mode-1 reset (once; later events are ignored until the reset).

### 15.9 SR-IOV virtual function

The register access path (RLCG indirect writes) and the host mailbox are shared with GC 12.0 in general and described in
[AmdgpuCore.md](AmdgpuCore.md) section 6.7. What a GC 12.0 virtual function does differently, block by block:

- **SoC.** soc24 uses the `xgpu_nv` mailbox (`mxgpu_nv.c`) and its interrupt; the ATHUB RAS interrupt is not used. Clock and power
  gating calls return without doing anything.
- **Memory.** The GMC, GFXHUB and MMHUB L2, fault-handling and system-aperture registers are left to the host. The GFXHUB of a VF
  programs its frame-buffer location, and the video-memory base offset used in page tables is 0. GMC hardware teardown touches no
  register. The UMC ECC interrupt is not registered.
- **IH.** When the host asks for indirect IH programming, `IH_RB_CNTL_RING1` is written through the PSP register-programming command
  instead of directly.
- **PSP.** The VF talks to the PSP through other mailbox registers: `C2PMSG_101` (command and response flag bit 31), `C2PMSG_102`
  (ring address low, and the write pointer) and `C2PMSG_103` (ring address high), with commands INIT_GPCOM_RING 0x00020000,
  CONSUME_CMD 0x00090000 (after each write-pointer update) and DESTROY_GPCOM_RING 0x000C0000. Bare metal uses `C2PMSG_64`/`_67`
  ([FirmwarePspSmu.md](FirmwarePspSmu.md) section 6.3).
- **SDMA.** Ring control sets `WPTR_POLL_ENABLE` = 1 and the write pointer is never written to the registers (the engine polls the
  write-pointer copy in memory); the engine is not halted or released through `SDMA0_MCU_CNTL`; context switching and the engine are
  enabled after the rings are set up.
- **MES.** The time-out for a MES message is 15 x 600 ms (the worst case where every other VF times out first).
- **GFX.** No RLC image is loaded; the RLC save/restore machine (SRM) is not enabled; the GUI idle interrupt and `GRBM_CNTL`
  read time-out are not touched; on teardown the KIQ position in `RLC_CP_SCHEDULERS` (bits 7:0) is cleared. In "one VF" mode the
  streaming-monitor VMID field of `RLC_SPM_MC_CNTL` is written directly rather than through the KIQ.
- **SMU.** The power-play table is not read (section 15.7); RAS is off (section 15.8).

## 16. Quirks and workarounds

### 16.1 HiZ/HiS hang

GFX12 can hang when hierarchical Z or stencil is used under certain depth/stencil state combinations. Known mitigations, as applied
by the Vulkan driver in Mesa:

- **Full workaround (default).** Per draw, compute the effective depth/stencil state. If both depth (test or write) and stencil (test
  or write) are active, disable HiZ/HiS for the draw; if depth writes are enabled at the same time, mark the HiZ data of the affected
  levels invalid (tracked in a small per-level metadata block appended to the image, 4 bytes per mip level) so that HiZ stays off
  until the depth buffer is cleared or re-summarised. Internal clear and copy operations re-enable HiZ. A variant additionally forces
  the "re-Z" depth mode when late Z is not needed.
- **Partial workaround.** Keep HiZ enabled, emit a RELEASE_MEM with a BOTTOM_OF_PIPE_TS event (event index 5, no data, no
  interrupt) after every draw while HiZ is bound, and raise the DB summarizer eviction time-out to 0xFFF with
  UPDATE_DB_SUMMARIZER_TIMEOUT (needs PFP firmware 2680 or newer; otherwise the packet is not sent). Without the workaround send the
  packet with time-out 0. The packet must be sent while the graphics queue is idle (it is emitted with the geometry ring setup).
- On silicon revision 0 of GFX12 Mesa does not allocate HiZ/HiS at all.

### 16.2 Other hardware bugs (GFX12 unless noted)

| Bug | Mitigation |
|---|---|
| Stencil results wrong with a multisampled depth/stencil buffer when the stencil pass and depth-fail operations differ | set `DB_RENDER_OVERRIDE.FORCE_STENCIL_VALID` = 1 for such draws (stencil test enabled, more than one sample, pass operation not equal to depth-fail operation on the front or the back face) |
| Random hangs when the last geometry stage exports a variable-rate-shading rate | emit a RELEASE_MEM BOTTOM_OF_PIPE_TS event after every such draw |
| Wrong index count for back-to-back "draw opaque" (transform feedback) draws on different contexts (GFX11.5 and GFX12) | emit three SQ_NON_EVENT events after the draw packet |
| Scalar memory loads from a null PRT page can misbehave (all generations up to GFX12 except GFX9) | do not use scalar loads on memory that may be sparse-unbound |
| Uncached L2 accesses can be reordered | do not expose uncached mappings to general shader access, or add explicit waits |
| Zero-area triangles are dropped when the primitive filter exclusion fields are set | keep `PA_SU_PRIM_FILTER_CNTL` = 0 |
| Silicon revision 0 | golden register values of section 7.3 step 3; no HiZ |

The attribute-ring wait bug of GFX11 does not exist on GFX12. TC-compatible HTILE, displayable DCC retile blits and the "big page"
optimisation for discardable buffers are GFX11-and-older concepts that do not apply.

### 16.3 Kernel-side quirks

- SDMA: the linear copy packet must always set the "CPV" header bit, and constant fill must always set the "compress" header bit.
- MMHUB TLB flush needs the semaphore and the write to `MMVM_L2_BANK_SELECT_RESERVED_CID2` bit 25 afterwards (section 9.4).
- GFXHUB fault status must be read twice.
- The IMU runs in debug mode on discrete cards (section 8.3).
- With non-PSP firmware load the IH ring may need a bus (guest physical) address: `IH_CHICKEN.MC_SPACE_GPA_ENABLE`.
- Kernel queues and user queues are mutually selectable by a module option; when kernel queues are disabled the first compute VMID is
  1 instead of 8.

### 16.4 Limits a user-space driver must respect

- Position and primitive export counts per ring must be even.
- The attribute, position and primitive rings together must fit the sizes of section 11.2, and the attribute ring total must not
  exceed 16 MiB.
- Geometry ring registers and UPDATE_DB_SUMMARIZER_TIMEOUT only while the queue is idle.
- 24-bit depth formats are not available.

### 16.5 Performance notes from Mesa

Attribute ring size on Navi 48: 1024 KiB per SE is best for at most 4 varyings without NGG culling, 1900 KiB for 6 or more; with NGG
culling 1400 KiB is the best compromise, which is the value used.

### 16.6 Newer IP in the trees

**GC 12.1.0 (Mesa level GFX12_1).** A compute-only, multi-die part with its own kernel implementation: SoC "v1.0"
(`soc_v1_0.c`), `gfx_v12_1.c`, `gmc_v12_1.c` (with shared parts in `gmc_v12_0.c`), `gfxhub_v12_1.c`, `mmhub_v4_2_0.c`,
`mes_v12_1.c`, `imu_v12_1.c`, `sdma_v7_1.c` (SDMA 7.1.0), `lsdma_v7_1.c`, MP0 and MP1 15.0.8, register headers `gc_12_1_0_*.h`.
The interrupt handler is chosen from the OSSSYS version in the discovery table, not from the GC version: OSSSYS 7.0.0 and 7.1.0 use
`ih_v7_0.c`, OSSSYS 8.0.1 uses `ih_v8_0.c` (registers `osssys_8_0_1_*.h`), and HDP 8.0.1 uses `hdp_v8_0.c`; the 8.x blocks have no
other user in the tree, which points to GC 12.1.0, but no source states which OSSSYS version the part reports. It reports the same family id `AMDGPU_FAMILY_GC_12_0_0`; user space tells it apart
by the GC IP minor version 1. It is summarised here because it shares the GC 12 register set and packets; the rest of the device
(topology, partitions, memory hubs, NBIO, SDMA/LSDMA 7.1, PSP/SMU 15.0.8, RAS, UALink, reset) is in [Navi4x.Gc121.md](Navi4x.Gc121.md),
its registers in [Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md) and its packets in [Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md).

Structure and identification:

- The device is built from dies: MID, AID (active interposer die) and XCD (accelerator complex die, holding one or more XCCs, each an
  independent graphics-core instance with its own GRBM, CP, RLC, IMU and GFXHUB). Every XCC is programmed separately: the register
  offset of instance `i` uses the segment bases of GC instance `i` from the discovery table. A die revision word is built as `MID rev
  << 8 | AID rev << 4 | XCD rev`, where the MID and AID revisions come from the discovery table and the XCD revision from the PCI
  revision id. External revision: 1 = MID A0/AID A0/XCD A0, 2 = AID A0/XCD B0, 3 = AID A1/XCD A0, 4 = AID A1/XCD B0.
- System management network (SMN) addresses of other dies carry a die selector in the upper address bits: bits 47:40 socket id,
  bits 39:34 die id, bit 32 "remote die in the same socket", bit 33 "other socket". For socket 0 the extension is `die << 34 | 1 <<
  32`; for another socket with a non-zero die `socket << 40 | die << 34 | 3 << 32`; for another socket, die 0, `socket << 40 | 1 <<
  33`; die 0 of socket 0 needs no extension.
- Compute partitions: the XCCs are grouped into 1, 2, 3, 4 or N partitions (SPX, DPX, TPX, QPX, CPX = one XCC per partition). The
  number of XCCs per partition is read from `GFX_IMU_PARTITION_SWITCH_SHADOW.TOTAL_XCCS_IN_XCP` (in a virtual function from
  `RLC_IMU_AID_CONFIG.TOTAL_XCCS_IN_XCP`). Normally the PSP switches the mode; without a PSP the driver writes, on every XCC,
  `GFX_IMU_PARTITION_SWITCH` (GC segment 1, index 0x5F8C): `PARTITION_MODE` [1:0] (0 SPX, 1 DPX, 2 QPX, 3 CPX), `TOTAL_XCCS_IN_XCP`
  [5:2], `VIRTUAL_XCC_ID` [11:9] (index of the XCC inside its partition), `PHYSICAL_XCC_MASK` [23:16] (the physical XCCs of the
  partition). `GFX_IMU_MCM_ADDR_LUT_PF` (index 0x5F8D) holds, per partition, one 4-bit code per member XCC (bits 4j+3..4j): `((physical
  XCC / 4) + 1) << 2 | (physical XCC % 4)`, written to every XCC of the partition. SDMA and VCN instances are split evenly between
  partitions (rounded up). Valid memory (NPS) modes per partition mode (`soc_v1_0.c`): SPX with NPS1; DPX with NPS1 or NPS2; TPX,
  QPX and CPX each with NPS1 or NPS4. The driver intersects that set with the NPS modes the memory controller reports as supported
  (`gmc.supported_nps_modes`) before offering or accepting a mode. Shared per-partition resources (SDMA, VCN, JPEG) are divided as
  `instances / partitions`, at least 1.
- An interrupt's IH node id maps to a physical XCC as `(node & 7) - 2 + (node >> 3) * 4`.
- Doorbells (64-bit units): KIQ 0x000, kernel compute rings 0x003..0x00A, MES 0x00B and 0x00C, user queues 0x00D..0x01F, repeated per
  XCC at a stride of 0x020; SDMA engines from 0x100 with 7 doorbells per engine (range 14 in 32-bit slots), up to 0x19F; IH 0x1A0;
  VCN 0x1B0..0x1EF. `CP_RB_DOORBELL_RANGE_LOWER/UPPER` are written 0 (no graphics engine); the MEC range of XCC `i` is
  `((KIQ + i * 0x20) * 2) << 2` to `((0x1F + i * 0x20) * 2) << 2`.
- Clock gating flags are all off; only VCN dynamic power gating is enabled. Reset is mode 2 only (forced when the GPU is connected to
  the CPU over XGMI, or with MP1 15.0.8); a reset-on-init is never needed.
- VRAM may contain a firmware carve-out ("master die UMF" region from the discovery table) that the driver must not use.

Differences in the graphics core (per XCC):

| Item | GC 12.0.x | GC 12.1.0 |
|---|---|---|
| Engines | graphics ME/PFP + MEC (2 pipes x 4 queues) | no graphics engine; MEC with 4 pipes x 8 queues |
| Firmware | PFP, ME, MEC, RLC, IMU, MES, (TOC) | `gc_12_1_0_mec.bin`, `gc_12_1_0_rlc.bin` (`_mec_1.bin` and `_rlc_1.bin` when the combined die revision word is 0), `gc_12_1_0_imu.bin` (direct load only), `gc_12_1_0_uni_mes.bin` (unified MES always), `sdma_7_1_0.bin`; PSP `psp_15_0_8_toc.bin`, or `psp_15_0_8_toc_1.bin` when MP0 is 15.0.8, the combined die revision word (MID, AID and XCD revisions, see above) is 0, that is MID A0, AID A0 and XCD A0, and the driver is not in emulation mode (`psp_init_toc_microcode`), `psp_15_0_8_rl.bin`, `psp_15_0_8_ta.bin` |
| Kernel queues | kernel queues on by default | kernel queues and user queues both off by default (module option); MES runs one scheduler per XCC |
| MES multi-XCC | - | "cooperative mode" in SPX, DPX and QPX: each partition has a master XCC (SPX: XCC 0; DPX: `(xcc / per_partition) * (num_xcc / 2)`; QPX: `(xcc / per_partition) * (num_xcc / 4)`), whose MES handles suspend/resume of gangs and TLB invalidation for the whole partition; SET_HW_RSRC_1 carries `mes_coop_mode` = 1 and the address of a shared command buffer of the master. CPX: no cooperative mode |
| Virtual address space | 48 bits, 4 levels (`PAGE_TABLE_DEPTH` 3) | 57 bits (128 PiB), 5 levels; "translate further" mode: the hardware depth is one less and the PDB1 entries carry a block fragment size of 9 |
| PTE address mask | bits 47:12 | bits 51:12 |
| DMA width | 44 bits | 52 bits |
| GART / VMID 0 | GART table, system aperture | a "PDB0" page table for VMID 0 may cover both video memory and GART; then the AGP and system apertures are disabled |
| L2 cache setup | `BANK_SELECT` 9, big-K fragment 6 | `BANK_SELECT` 12, big-K fragment 9 (translate further) |
| VMIDs | user 1..7, compute 8..15 | user 1..2, compute 3..15; VMID 15 reserved for the "NPA" (network physical address) space and removed from the MMHUB pool |
| Private (scratch) aperture | 0x1000_0000_0000_0000, 4 GiB; `SH_MEM_BASES.PRIVATE_BASE` = base >> 48 | same base, 128 PiB (2^57 bytes); `PRIVATE_BASE` = base >> 58 |
| `SH_MEM_CONFIG` | as section 7.3 | additionally `RETRY_DISABLE` = 1 (XNACK cannot be enabled); `TCP_PERFCOUNTER_FILTER.COMPRESSION_ENABLE` is used as the XNACK chicken bit and written 0 |
| Compute VMIDs | `TRAP_EN` | also `SQ_DEBUG.DISABLE_VGPR_DEALLOC` = 1 per compute VMID |
| Golden settings | section 7.3 step 3 | per XCC: `GL1_DRAM_BURST_CTRL` = 0xF and `GLARB_DRAM_BURST_CTRL` = 0xF; `TCP_UTCL0_CNTL1.ATOMIC_REQUESTER_EN` = 1; `TCP_CNTL3.DISABLE_EARLY_WRITE_ACK` = 1; `TCP_CNTL.TCP_SPILL_CACHE_DISABLE` = 1 |
| Memory types | MTYPE 0 normal, 3 uncached | MTYPE enumeration 0 NC, 1 reserved, 2 RW, 3 UC. Local memory: RW on AID A1, else NC; remote memory UC; uncached buffers UC; "extended coherent" local buffers use the local type only on AID A1 or in SPX mode, else UC. The compute queue descriptor field `coherent_aql_mtype` (dword 509) must be 0 when either local or remote memory uses NC, else 1 |
| NPA pages | - | written with MTYPE = the remote type, SNOOPED, PRT (bit 56) and BUS_ATOMICS (bit 59), VALID, SYSTEM and EXECUTABLE clear; the NPA space is 2^40 pages (52 bits) |
| Page faults | GFX client, source 0 | UTCL2 client (0x1B) sources for fault and retry fault, VMC client for MMHUB faults and retries |
| SDMA packets | section 10.6 | linear copy has no CPV bit (bit 28 is "NPD"); the GCR request is six dwords with 57-bit addresses (base VA 56:32, limit VA split 15:7 / 47:16 / 56:48, VMID in dword 5 bits 29:26); PTEPDE copy gains MTYPE, snoop and scope header fields |
| User-space model | GFX12 | the same as GFX12 for surfaces and state (Mesa treats GFX12_1 like GFX12) |

Bring-up order per XCC follows section 7.3 without the graphics parts: wait for autoload (`CP_STAT` = 0 and `BOOTLOAD_COMPLETE`; with
backdoor autoload program the MEC start addresses of all 4 pipes), enable the GFXHUB of every XCC, apply the golden settings, set up
`SH_MEM_*` for every VMID, program the NBIF doorbell routing, start the RLC, then per XCC: (direct load) load the MEC firmware,
disable medium-grain clock gating, disable the GUI idle interrupt, set the doorbell ranges, un-halt the MEC (`CP_MEC_RS64_CNTL`
with all four pipes active, 50 us wait), start the MES KIQ pipe, map the kernel compute queues, test them, and re-enable medium-grain
clock gating. Partition mode is queried (and switched if unknown) before the per-XCC loop.

**GFX13.** Only Mesa has data: the register database and the state code paths. No kernel driver for it is in the tree. The register
differences are listed in [Navi4x.Gfx13Registers.md](Navi4x.Gfx13Registers.md). Behavioural differences visible in Mesa:

- HTILE returns as a real surface: `DB_Z_INFO.TILE_SURFACE_ENABLE`, `DB_HTILE_DATA_BASE`, `DB_HTILE_SURFACE` (`FULL_CACHE`,
  `PIPE_ALIGNED`, optional 4-bit VRS encoding); the separate HiZ/HiS surfaces of GFX12 are gone. 24-bit depth exists again.
- Compression modes are explicit per block: `DB_GL1_INTERFACE_CONTROL` (read mode 1 = raw compressed, write mode 1 = compressed for Z
  and stencil; mode 2 for occlusion and pipeline-statistics data) and `CB_COLOR0_FDCC_CONTROL` at 0x28870
  with read mode 2 (decompressed) and write mode 1 (compressed) for colour and FMASK; `CB_COLOR0_INFO.COMPRESSION` is set when an
  FMASK exists.
- `DB_MEM_TEMPORAL` gains speculative-read and block-size fields; `CB_MEMn_INFO` gains separate FMASK hints.
- The swizzle mode written to the hardware (`SW_MODE` fields of descriptors, `DB_Z_INFO`, `DB_STENCIL_INFO`,
  `CB_COLORn_ATTRIB3.COLOR_SW_MODE` at 0x2886C, the FMASK mode in `CB_COLORn_FDCC_CONTROL` at 0x28870) is no longer the address-library
  mode number but a remapped value: LINEAR 0, 256B_2D 3, 4KB_2D 7, 64KB_2D 0xB, 256KB_2D 0xF, 4KB_3D 4, 64KB_3D 8, 256KB_3D 0xC.
- FMASK exists again for colour: `CB_COLORn_FMASK` base, FMASK swizzle mode in `CB_COLORn_FDCC_CONTROL`, and
  `CB_COLORn_INFO.COMPRESSION` (0x28F20) set when an FMASK is present. `DB_Z_INFO.MAXMIP` is split (low bits plus `MAXMIP_HI` =
  (levels - 1) >> 4).
- Geometry rings move: `GE_POS_RING_BASE` at 0x31210, tessellation ring registers at 0x31200..0x3120C,
  `PA_SC_BINNER_OUTPUT_TIMEOUT_COUNTER` becomes a user configuration register at 0x30A0C. Position ring 16383 entries and primitive
  ring 2047 entries of 256 bytes; `GE_PRIM_RING_SIZE` gains `PAB_CSB_TEMPORAL`; `SPI_ATTRIBUTE_RING_SIZE` uses `FILL_CTRL` and scope
  and policy fields.
- `VGT_REUSE_OFF` and `VGT_DRAW_PAYLOAD_CNTL` move to 0x28A24 and 0x28A28; `SPI_SHADER_PGM_RSRC3_GS` default becomes 0xFFFDFFFD.
- Texture descriptors move several fields (width is no longer split; minimum LOD split differs: high part = value >> 9).

## 17. Kernel-to-user interface

The device uses the common amdgpu interface ([AmdgpuCore.md](AmdgpuCore.md)). GFX12-specific items:

- Family id `AMDGPU_FAMILY_GC_12_0_0`; external revision as in section 1.
- Buffer creation flag bit 16 ("GFX12 DCC"): the buffer's pages get the DCC page table bit and the buffer is placed with the
  alignment of section 9.2.
- Tiling flags layout for GFX12: section 11.3.
- Hardware IP ids for submission: 0 graphics, 1 compute, 2 SDMA, 6 VCN decode, 7 VCN encode (also unified VCN queues), 8 VCN JPEG,
  9 VPE.
- User queues: ioctl numbers 0x16 (create with operation 1 / free with operation 2), 0x17 (signal) and 0x18 (wait), relative to the
  driver's command base. Creating a queue needs, per engine type, the buffers of section 10.3 (shadow area, firmware work area,
  end-of-pipe buffer for compute, context save area for SDMA), a doorbell and the queue descriptor fields the kernel fills from the
  user's ring. Availability depends on the firmware versions of section 8.1.
- Interface version checks used by Mesa: minor version 60 (the DCC "write compression disable" metadata bit is honoured on buffer
  moves), 64 (a sync object can be attached to a virtual address operation).
- Information queries return 4 shader engines, 2 arrays per engine, the compute-unit bitmap built in section 7.6 (each WGP as two
  compute units), and the firmware versions.

## 18. Implementation checklist

1. PCI: map BAR 5 (registers), BAR 2 (doorbells), BAR 0 (video memory aperture). Read the IP discovery table; confirm GC 12.0.0 or
   12.0.1; take all segment bases from it.
2. Read the video BIOS ([AtomBios.md](AtomBios.md)); decide whether a reset is needed (section 7.1) and perform it.
3. Common setup: NBIF strap fix, HDP remap, doorbell aperture.
4. Memory: read the video memory size and location; set up the address spaces; create the GART table; enable MMHUB and GFXHUB
   (section 9.3); implement TLB flush (section 9.4) and the PTE format (section 9.2).
5. Interrupts: allocate the IH rings, program them (section 14.2), install the service loop and the dispatch by client and source id.
6. PSP: boot the security OS, create the command ring, load all firmware (section 8.2). SMU: start power management.
7. Display bring-up ([DisplayCore.md](DisplayCore.md)) can run here; a linear frame buffer in video memory is enough for a console.
8. Graphics core: wait for autoload; golden values; read the topology; program start addresses; SH_MEM setup; RLC clear state and
   save/restore; command processor doorbell ranges and un-halt (section 7.3).
9. MES: enable, KIQ pipe queue, SET_HW_RSRC, scheduler pipe, aggregated doorbells, status query (section 7.4). Implement the message
   submission of section 10.4.
10. Queues: build descriptors (section 10.3), map them through MES, run the ring and indirect-buffer tests (section 10.7).
11. SDMA: program both engines (section 7.5); implement page table updates, copies and fills with SDMA packets (section 10.6).
12. Enable clock gating (section 15.1) and allow GFXOFF once everything works.
13. Command submission: implement the kernel-side packet framing of section 10.2 (page table switch, context control, indirect
    buffer, fence) and fence interrupts.
14. User-space 3D driver: preamble (section 11.2), geometry rings, surface layout (section 11.3 and the swizzle companion),
    descriptors (sections 11.4 to 11.6), state through the register-pairs packets, shaders ([GcnShaderIsa.md](GcnShaderIsa.md)),
    workarounds (sections 16.1 and 16.2).
15. Video ([VideoCodecs.md](VideoCodecs.md)), LSDMA for early clears (section 13.2), queue reset and recovery (section 15.4).
16. Suspend and resume (section 15.5): stop queues through MES, halt engines, disable hubs and IH; on resume repeat from step 3,
    with the S3 check of section 7.1.

## 19. Open gaps

Sources searched: the Linux, Mesa, libdrm, linux-firmware and igt-gpu-tools trees under the reference directory, the PCI ID
database and the kernel documentation. Each remaining gap is listed under its class.

### No public source

- **Cleaner shader contents.** What the firmware-resident cleaner shader of GC 12.0 executes (section 10.2). The kernel and Mesa
  carry no GFX12 cleaner binary, and the CP and MES firmware images in linux-firmware were inspected only as containers (their
  code is not to be disassembled or run). The documented purpose is that LDS and VGPRs/SGPRs are cleared. A driver does not need
  the contents: it only enables the feature, gives MES the fence address and emits RUN_CLEANER_SHADER. A hardware experiment would
  show the effect: fill LDS and registers with a pattern in one process, run a job of another process with isolation enforced
  (sysfs `enforce_isolation` = 1, then `run_cleaner_shader`), and read LDS and registers back.
- **SMU table field meanings.** [Navi4x.SmuInterface.md](Navi4x.SmuInterface.md) gives every field's offset, size and type (all
  696 members checked against the header compiled with GCC), but the header documents units only through name suffixes (MHz, mV,
  W, temperature, fixed-point formats as named in [FirmwarePspSmu.TablesSmu14Smu15.md](FirmwarePspSmu.TablesSmu14Smu15.md));
  fields without such a suffix (for example most of `BoardTable_t` and the AVFS and droop coefficients) have no documented meaning
  or unit in any source. The driver reads only the fields section 15.7 names and passes the rest through unchanged; the others
  are interpreted by the SMU firmware alone.
- **OSSSYS (IH) version of GC 12.1.0.** No source states it; OSSSYS 8.0.1 (`ih_v8_0.c`) is the only candidate without another user
  (section 16.6). The driver needs no table: it picks the IH code from the version in the discovery table.
  [Navi4x.Gc121.md](Navi4x.Gc121.md) section 9 weighs the opposite evidence: the PSP and UALink software rings that only GC 12.1.0 feeds
  exist only in `ih_v7_0.c` (for OSSSYS 7.0.0 and 7.1.0 alike), and its die-name decoder is restricted to OSSSYS 7.1.0.
- **Other GC 12.1.0 IP versions.** No source names the UMC, XGMI or HDP version GC 12.1.0 reports, so it is not known which UMC
  address functions of the RAS layer (12.0, 13.1 or 15.0), which XGMI code (6.1.0, 6.4.0, 6.4.1) and whether HDP 7.0 or 8.0.1
  code applies ([Navi4x.Gc121.md](Navi4x.Gc121.md) sections 6.2, 9 and 15.1). Searched: the discovery code, the GC 12.1 driver
  files and the `ras/` directory. Settled by dumping the IP discovery table of a GC 12.1.0 board
  (`/sys/class/drm/cardN/device/ip_discovery/die/*/`).
- **Segment base of the `gc_12_1_1` registers.** The header lists 47 AID-side graphics registers
  ([Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md)), but no driver file includes it, so the discovery block whose base they
  use is not known. Settled by the discovery dump above (the GC entries of the AID dies) and a read of `GRBMA_GFX_INDEX`.
- **GC 12.1.0 RAS for GFX and NBIO.** The RAS layer marks both as to be done (GFX 12.1.0 and NBIO 6.3.2 cases empty); the error-bank
  decode of ACA 5.0 is complete ([Navi4x.Gc121.md](Navi4x.Gc121.md) section 15). No other source describes the missing
  functions.
- **GC 12.1.0 memory width and the UALink firmware.** The driver sets HBM4 with a 384 x 64-bit width as a constant instead of reading
  the discovery table; what the MPNHT firmware does with the ring metadata, and the meaning of the SDMA 7.1 COPY_LINEAR `npd` bit,
  are not described in any source ([Navi4x.Gc121.md](Navi4x.Gc121.md) sections 1, 16.4; [Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md)).
- **GFX13 kernel side.** The trees have no kernel driver for GFX13, only Mesa's register database
  ([Navi4x.Gfx13Registers.md](Navi4x.Gfx13Registers.md)) and packet table ([Navi4x.Commands.md](Navi4x.Commands.md)).

### Covered by other documents

- **DCN 4.0.1** register set and sequences: [DisplayCore.RegistersDcn4x.md](DisplayCore.RegistersDcn4x.md) and
  [DisplayCore.Sequences.md](DisplayCore.Sequences.md) (3D LUT fast load, FAMS2, dynamic metadata).
- **VCN 5.0.0 and JPEG 5.0.0**: [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) (VCN 5.0.0 against 4.0.5, JPEG 5.0.0) and
  [VideoCodecs.SharedMemory.md](VideoCodecs.SharedMemory.md) (`amdgpu_vcn5_fw_shared`). Nothing Navi 4x specific beyond sections 12
  and 13 is added here.

### Needs a hardware test

The sources document the expected behaviour (written into the sections named); only hardware can confirm it.

- **MP0/MP1 version of Navi 44.** Expected 14.0.2 (Navi 48 is 14.0.3 by the kicker-firmware evidence, section 8.1). Read the MP0 and
  MP1 entries of the IP discovery table on a 0x7590 board (on Linux: `/sys/class/drm/cardN/device/ip_discovery/die/0/`).
- **Segment bases and the DF version.** No static table exists for this generation; the driver takes every IP block's segment bases
  and the DF version from the discovery table. Dump the discovery table on a Navi 44 and a Navi 48 board. The DF version decides
  whether any of the kernel's DF code (1.7, 3.6, 4.3, 4.6.2, 4.15, 5.0.2) would apply (section 15.8).
- **Mip tail and mip offsets** (section 11.3), transcribed from the GFX12 address library: render a mip chain of each swizzle mode
  and compare the bytes with the computed layout.
- **GFX12 performance-counter and SPM addressing** (section 11.9): the SQ_WGP and TA/TD/TCP instance encoding, the SQ_WGP muxsel
  instance doubling, the per-quarter SQ_WGP select writes and the GL2C muxsel interleave were measured by Mesa on GFX11.5 and are
  assumed for GFX12. Program one counter per instance and compare with the sampled counter values.
- **PC counter halves** (section 11.9): Mesa reads 0x34630 (named `PC_PERFCOUNTER0_HI`) as the low half. Read both registers after
  a known amount of primitive work.
- **SPM select mode of the command-processor blocks** (section 11.9): an igt-gpu-tools capture on Navi 48 read zero from the CPF
  busy counter when it set `CNTR_MODE0` [31:28]; Mesa sets bits [23:20] (`SPM_MODE` on these blocks). Repeat the capture with
  `SPM_MODE` = 1.
- **RAS on Navi 48** (section 15.8): expected active only with MP0 14.0.3 and when the PSP or video BIOS reports ECC. Check the RAS
  capability and the UMC counters on a board with ECC memory enabled, and that Navi 44 reports none.
- **GC 12.1.0 sequences** ([Navi4x.Gc121.md](Navi4x.Gc121.md)): partition switching, NPS changes across a driver reload, MMHUB
  instance 1 through extended access, the NBIO doorbell routing, LSDMA error-bit clearing, mode-2 reset and the UALink metadata
  load were not run. Each needs a GC 12.1.0 board; the NPS change is checked by reading `PARTITION_MEM_STATUS` before and after the
  reload, the rest by the ring and buffer tests the driver runs after each step.
- **Per-format features** ([Navi4x.Formats.md](Navi4x.Formats.md)): generated from Mesa's rules; compare with
  `vkGetPhysicalDeviceFormatProperties` on a Navi 44 and a Navi 48 board running RADV.
- **Everything else.** Apart from the igt-gpu-tools SPM capture cited in section 11.9, nothing in this document was run on Navi 4x
  hardware; every sequence is as the Linux and Mesa sources perform it.
