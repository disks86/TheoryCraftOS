# AMD Radeon common driver core (amdgpu generation)

This document describes what every AMD GPU of the "amdgpu" generation has in common: how the device is identified and split into IP
blocks, how its registers are reached, how the GPU address space, the command rings, the interrupt ring, the doorbells and the firmware
scheduler (MES) work, how the device is reset, and what the kernel offers to user mode. The per-generation documents describe the
graphics, display and multimedia blocks themselves and refer back to this one for everything shared.

Companion files (generated tables):

- [AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md): PCI device IDs and the chip each one selects.
- [AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md): IP discovery binary structures, hardware IDs, fixed IP versions and base addresses of
  the chips without a discovery table, and the IP-version to implementation tables.
- [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md): interrupt-handler, VM hub, NBIO, HDP and MES registers with their bit fields, per IP
  version, and the interrupt client IDs.
- [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md): PM4 type-3 opcodes with their control fields, and the SDMA packet layouts per SDMA
  version.
- [AmdgpuCore.Mes.md](AmdgpuCore.Mes.md): MES scheduler command structures and enumerations (API v11 and v12).
- [AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md): ioctl numbers, flags and structure layouts of the kernel-to-user interface.
- [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md): interrupt source IDs per IP block and version (display excluded; display
  sources are in [DisplayCore.Tables.md](DisplayCore.Tables.md) section 3).
- [AmdgpuCore.Kfd.md](AmdgpuCore.Kfd.md): the compute (KFD) interface: ioctl request codes, structure layouts, flags, enumerations
  and topology property bits.

## 1. Scope and identification

### 1.1 What is covered

All AMD GPUs with PCI vendor ID 0x1002 from the Southern Islands family onward:

| Family | Chips | Identified by | Per-generation document |
|--------|-------|---------------|-------------------------|
| SI | Tahiti, Pitcairn, Verde, Oland, Hainan | PCI ID table | [SouthernSeaIslands.md](SouthernSeaIslands.md) |
| CIK | Bonaire, Hawaii, Kaveri, Kabini, Mullins | PCI ID table | [SouthernSeaIslands.md](SouthernSeaIslands.md) |
| VI | Topaz, Tonga, Fiji, Carrizo, Stoney, Polaris 10/11/12, Vega M | PCI ID table | [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) |
| SOC15, GC 9.x | Vega 10/12/20, Raven/Raven2/Picasso, Renoir, Arcturus, Aldebaran and later GC 9.4/9.5 parts | PCI ID table, then fixed or discovered IP versions | [Vega.md](Vega.md) |
| GC 10.1 | Navi 10/12/14, Cyan Skillfish | PCI ID table or class match, then IP discovery | [Navi1x.md](Navi1x.md) |
| GC 10.3 | Sienna Cichlid, Navy Flounder, Dimgrey Cavefish, Beige Goby, Van Gogh, Yellow Carp and other APUs | IP discovery | [Navi2x.md](Navi2x.md) |
| GC 11.x | Navi 3x and the APUs of that generation | IP discovery | [Navi3x.md](Navi3x.md) |
| GC 12.x | Navi 4x and later | IP discovery | [Navi4x.md](Navi4x.md) |

The older Radeon driver generation (R100 to Northern Islands) is in [RadeonKmsCore.md](RadeonKmsCore.md). Those device IDs carry the same
vendor ID and must be refused; the list is in [AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md).

### 1.2 Matching a device

1. Match vendor 0x1002 and the device ID against [AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md). The entry gives the chip and flags
   (`IS_APU`, `IS_MOBILITY`, `NEED_SWITCHEROO`, `EXP_HW_SUPPORT`).
2. If there is no entry, accept the device when its PCI class is VGA (0x0300), other display (0x0380) or processing accelerator (0x1200)
   and identify it through the IP discovery table (section 7.2).
3. Refuse the IDs in the "refused" list of the companion file.

### 1.3 Chip family from the graphics core version

For a device identified by IP discovery, the version of the GC (graphics core) IP gives the family and whether it is an APU:

| GC version | Family | Linux family name |
|------------|--------|-------------------|
| 9.0.1, 9.2.1, 9.4.0 to 9.4.4, 9.5.0 | Vega dGPU and data-centre parts | AI |
| 9.1.0, 9.2.2, 9.3.0 | Raven, Raven2/Picasso, Renoir APUs | RV |
| 10.1.x, 10.3.0, 10.3.2, 10.3.4, 10.3.5 | Navi 1x, Navi 2x | NV |
| 10.3.1 | Van Gogh | VGH |
| 10.3.3 | Yellow Carp | YC |
| 10.3.6, 10.3.7 | one family each | GC_10_3_6, GC_10_3_7 |
| 11.0.0, 11.0.2, 11.0.3 | Navi 3x | GC_11_0_0 |
| 11.0.1, 11.0.4 | APUs | GC_11_0_1 |
| 11.5.0 to 11.5.4, 11.5.6 | APUs | GC_11_5_0 |
| 11.7.0, 11.7.1 | APUs | GC_11_5_4 |
| 12.0.0, 12.0.1, 12.1.0 | Navi 4x and later | GC_12_0_0 |

A device is an APU when its GC version is one of 9.1.0, 9.2.2, 9.3.0, 10.1.3, 10.1.4, 10.3.1, 10.3.3, 10.3.6, 10.3.7, 11.0.1, 11.0.4,
11.5.0 to 11.5.4, 11.5.6, 11.7.0, 11.7.1.

An IP version is the tuple major.minor.revision (plus variant and sub-revision on newer tables) and is compared as the integer
`major << 24 | minor << 16 | revision << 8 | variant << 4 | subrevision`.

### 1.4 The IP block model

The device is a set of IP blocks, each with its own register segment(s) and version. The driver side has one handler per block type,
brought up in a fixed order (section 7.3):

| Order | Block type | Hardware it drives |
|------:|------------|--------------------|
| 1 | COMMON | SoC glue: register access, NBIO/NBIF (PCIe bridge logic), HDP (host data path), reset |
| 2 | GMC | memory controller and the VM hubs (GFXHUB, MMHUB) |
| 3 | IH | interrupt handler (OSSSYS) |
| 4 | SMC | power management controller (MP1) |
| 5 | PSP | platform security processor (MP0), firmware loader |
| 6 | DCE | display |
| 7 | GFX | graphics and compute engines (GC) |
| 8 | SDMA | system DMA engines |
| 9, 10 | UVD, VCE | legacy video decode and encode |
| 11 | ACP | audio co-processor |
| 12 | VCN | video codec next |
| 13 | MES | micro engine scheduler |
| 14 | JPEG | JPEG decoder |
| 15 | VPE | video processing engine |
| 16 | UMSCH_MM | multimedia user-mode scheduler |
| 17 | ISP | image signal processor |
| 18 | RAS | reliability services |
| 19 | UALINK | UALink interconnect |

Which implementation serves each block is selected by IP version; the tables are in [AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md)
("IP version to implementation"). The order in which blocks are added on a discovery-based device is: COMMON, GMC, then IH and PSP
(PSP before IH on an SR-IOV virtual function), SMC (when firmware is loaded through the PSP), display, GFX, SDMA, RAS, SMC (when firmware
is loaded directly, or through the RLC back door), the multimedia blocks (VCN/JPEG or UVD/VCE), MES, VPE, UMSCH_MM, ISP, UALINK.

## 2. Sources

Linux kernel, commit `21eda3ea` (7.4-rc7), all under `drivers/gpu/drm/amd/` unless a full path is given:

| File | Used for |
|------|----------|
| `amdgpu/amdgpu_drv.c` | PCI ID table, class matches, refused IDs, driver interface version |
| `amdgpu/amdgpu_device.c` | bring-up order, BAR use, POST decision, reset and recovery, VRAM-lost check |
| `amdgpu/amdgpu_discovery.c`, `amdgpu_discovery.h`, `include/discovery.h`, `include/soc15_hw_ip.h` | IP discovery binary, harvest rules, IP-version to block selection |
| `amdgpu/amdgpu_ip.h`, `include/amd_shared.h` | block types, IP version encoding |
| `amdgpu/amdgpu_reg_access.c`, `soc15_common.h`, `soc15.c`, `nv.c`, `vi.c`, `cik.c`, `si.c` | direct and indirect register access, reset method choice |
| `amdgpu/amdgpu_virt.c`, `amdgpu_virt.h`, `mxgpu_nv.c`, `mxgpu_nv.h`, `mxgpu_ai.c` | SR-IOV: RLCG access, KIQ access, VF mailbox |
| `amdgpu/vega10_reg_init.c`, `vega20_reg_init.c`, `arct_reg_init.c`, `aldebaran_reg_init.c`, `cyan_skillfish_reg_init.c`, `include/*_ip_offset.h` | fixed base addresses |
| `amdgpu/amdgpu_gmc.c`, `amdgpu_gmc.h`, `gmc_v9_0.c`, `gmc_v10_0.c`, `gmc_v11_0.c`, `gmc_v12_0.c` | address-space placement, TLB flush, fault handling |
| `amdgpu/gfxhub_v1_0.c` to `gfxhub_v12_0.c`, `mmhub_v*.c` | VM hub programming |
| `amdgpu/amdgpu_vm.c`, `amdgpu_vm.h`, `amdgpu_vm_pt.c`, `amdgpu_vm_sdma.c`, `amdgpu_ids.c`, `amdgpu_csa.c`, `amdgpu_seq64.c` | page tables, PTE flags, VMIDs, reserved ranges |
| `amdgpu/amdgpu_ring.c`, `amdgpu_ring.h`, `amdgpu_ib.c`, `amdgpu_fence.c`, `amdgpu_job.c`, `amdgpu_wb.c`, `amdgpu_sa.c` | rings, IBs, fences, write-back |
| `amdgpu/nvd.h`, `soc15d.h`, `vid.h`, `cikd.h`, `sid.h` | PM4 packet encodings |
| `amdgpu/gfx_v9_0.c`, `gfx_v10_0.c`, `gfx_v11_0.c`, `gfx_v12_0.c`, `amdgpu_gfx.c` | kernel-emitted PM4 sequences, KIQ |
| `amdgpu/sdma_v4_0.c`, `sdma_v5_0.c`, `sdma_v5_2.c`, `sdma_v6_0.c`, `sdma_v7_0.c`, `*_sdma_pkt_open.h` | SDMA packets and ring behaviour |
| `amdgpu/amdgpu_ih.c`, `amdgpu_ih.h`, `amdgpu_irq.c`, `vega10_ih.c`, `vega20_ih.c`, `navi10_ih.c`, `ih_v6_0.c`, `ih_v6_1.c`, `ih_v7_0.c`, `include/soc15_ih_clientid.h` | interrupt ring |
| `amdgpu/amdgpu_doorbell.h`, `amdgpu_doorbell_mgr.c`, `nbio_v*.c`, `nbif_v*.c` | doorbells, NBIO programming |
| `amdgpu/hdp_v4_0.c` to `hdp_v7_0.c`, `amdgpu_hdp.c` | HDP flush and invalidate |
| `amdgpu/amdgpu_mes.c`, `amdgpu_mes.h`, `mes_v11_0.c`, `mes_v12_0.c`, `include/mes_v11_api_def.h`, `include/mes_v12_api_def.h` | MES |
| `amdgpu/amdgpu_userq.c`, `mes_userqueue.c`, `amdgpu_userq_fence.c` | user queues |
| `amdgpu/amdgpu_cs.c`, `amdgpu_kms.c`, `amdgpu_gem.c`, `amdgpu_ctx.c`, `amdgpu_bo_list.c`, `include/uapi/drm/amdgpu_drm.h` (top level of the tree), `include/uapi/linux/kfd_ioctl.h` | kernel-to-user interface |
| `amdgpu/amdgpu_reset.c`, `amdgpu_reset.h`, `soc21.c`, `soc24.c` | reset levels, reset method choice for GC 11 and 12 |
| `include/ivsrcid/**` | interrupt source IDs (through the generated companion) |
| `include/asic_reg/**` | register offsets and fields (through the generated companion) |
| `amdgpu/amdgpu_ucode.c`, `psp_v15_0.c`, `amdgpu_psp.c` | firmware-variant file-name suffixes (8.1) |
| `amdgpu/amdgpu_gmc.c` (`amdgpu_gmc_handle_retry_fault`, `amdgpu_gmc_filter_faults*`), `amdgpu_irq.c`, `amdgpu_vm.c` (`amdgpu_vm_handle_fault`) | retry-fault path (9.12) |
| `amdkfd/kfd_chardev.c`, `kfd_priv.h`, `kfd_queue.c`, `kfd_events.c`, `kfd_flat_memory.c`, `kfd_topology.c`, `kfd_device.c`, `kfd_doorbell.c`, `kfd_svm.c`, `kfd_debug.c`, `kfd_int_process_v9.c`, `amdgpu/amdgpu_amdkfd.c`, `amdgpu_amdkfd_gpuvm.c`, `include/uapi/linux/kfd_ioctl.h`, `include/uapi/linux/kfd_sysfs.h` | compute (KFD) interface (17.2), demand paging (9.12) |
| `amdgpu/mes_v11_0.c`, `mes_v12_0.c`, `mes_v12_1.c`, `amdgpu_virt.c` | `SET_HW_RESOURCES_1` fields (10.9) |

Sources other than the two trees (they can disagree with mainline; each fact taken from them is marked where it is used):

| Source | Used for |
|--------|----------|
| Mesa `src/amd/common/ac_gpu_info.c` (sparse and null-PRT notes), `src/amd/vulkan/radv_physical_device.c` (`sparseResidencyNonResidentStrict`), `src/amd/vulkan/winsys/amdgpu/radv_amdgpu_bo.c` | observed behaviour of PRT pages (9.5) |
| libdrm `amdgpu/amdgpu_vamgr.c`, `amdgpu/amdgpu_device.c` | the PRT work-around address bit user mode reserves (9.5) |
| amd-gfx mailing list, April 2017, thread "[PATCH] drm/amdgpu: PRT support for gfx9" (v1 and v2) | GFX 9 PRT is the hardware TILED bit, bit 51, and works with VALID clear (9.4, 9.5) |
| Linux commit 24bf9fd19740 "drm/amdgpu: Set correct DMA mask for aldebaran" (commit message) | Aldebaran has 48-bit physical addressing (9.2) |
| Linux commit 403475be6d8b "drm/amdgpu/gmc6: fix DMA mask from 44 to 40 bits" (commit message) | SI DMA addressing is 40 bits (9.2) |
| linux-firmware `amdgpu/gc_11_7_*_mes*.bin` (common header read with a parsing script, not executed) | the firmware-variant files exist and share the common header (8.1) |

Mesa, commit `3a97c266` (27.0.0-devel):

| File | Used for |
|------|----------|
| `src/amd/common/ac_gpu_info.c` | which queries user mode makes at start-up |
| `src/amd/common/sid.h`, `src/amd/registers/pkt3.json` | PM4 opcodes and fields as user mode sees them |
| `src/amd/common/ac_cmdbuf_cp.h`, `ac_cmdbuf_sdma.h` | which CP and SDMA packets user mode emits |
| `src/amd/common/ac_linux_drm.c`, `src/gallium/winsys/amdgpu/drm/` | how the ioctls are used |

## 3. Hardware overview

```
 CPU  --PCIe-->  NBIO/NBIF (BARs, doorbell routing, indirect PCIE regs, HDP flush remap)
                   |
   +---------------+----------------------------------------------------------+
   | register bus (MMIO BAR, 32-bit registers at 4 * word offset)             |
   |                                                                          |
   |  MP0 (PSP)   MP1 (SMU)   OSSSYS (IH ring)   HDP   ATHUB   THM  SMUIO  DF  |
   |                                                                          |
   |  GC: CP micro engines (PFP, ME, [CE], MEC, MES), RLC, GFXHUB (VM)        |
   |  SDMA0..n    MMHUB (VM for multimedia)   VCN/JPEG/VPE   DCN/DCE display   |
   +--------------------------------------------------------------------------+
                   |                         |
              VRAM (frame buffer)       system memory through GART / per-process page tables
```

- The CPU talks to the device through three PCI BARs: registers, the frame-buffer aperture, and doorbells (section 4).
- Work reaches an engine as packets in a ring buffer in GPU-visible memory. The CPU advances a write pointer by writing a register or a
  doorbell; the engine advances a read pointer and reports completion by writing a sequence number to memory and raising an interrupt.
- Two VM hubs translate GPU virtual addresses: GFXHUB (inside GC; used by graphics, compute and SDMA) and MMHUB (used by the video
  engines). Each hub has 16 contexts (VMIDs); context 0 is the kernel's flat map (GART), 1 to 15 are per-process page tables.
- Interrupts from all blocks are queued by the IH block into one or more rings in memory; the PCI interrupt (MSI) only says that the
  ring is not empty.
- Three management processors run signed firmware: the PSP (loads and authenticates all other firmware, see
  [FirmwarePspSmu.md](FirmwarePspSmu.md)), the SMU (power and clocks) and, from GC 11, the MES (schedules queues onto the hardware queue
  slots). GC 9 and 10 use a kernel interface queue (KIQ) on a compute micro engine for the same job.

## 4. Bus resources

### 4.1 PCI BARs

| BAR | Content | Notes |
|----:|---------|-------|
| 0 | frame-buffer aperture (64-bit, prefetchable) | CPU window onto the start of VRAM; may be resized up to the VRAM size |
| 2 | doorbells (64-bit) | Bonaire and later; on SI and on the chips before Bonaire, BAR 2 is the register BAR |
| 5 | registers (32-bit MMIO) | Bonaire and later |
| ROM | video BIOS | see [AtomBios.md](AtomBios.md) for the other places the image can be fetched from |

- Register `R` (a 32-bit-word index) is at byte offset `4 * R` of the register BAR. Registers at or beyond the end of the BAR are
  reached through the PCIE index/data pair (section 6.2).
- Legacy I/O BAR (index/data at I/O ports) exists on the pre-SOC15 chips only and is not needed.

### 4.2 Interrupts

One MSI or MSI-X vector (legacy INTx as a fallback). The vector is level-like: it is re-armed by updating the IH ring read pointer
(section 14).

### 4.3 PCI configuration requirements

- Enable memory decoding and bus mastering before the IH ring and the engines are started. Bus mastering is cleared around a full reset.
- 64-bit and 32-bit atomic-operation requests to the root port (PCIe AtomicOp, both `COMP32` and `COMP64`) are used by the CP for
  semaphores and `ATOMIC_MEM`. On bare metal, request AtomicOp completion from the root port; APUs with a GC version above 9.0.0
  (they have an internal atomic path) and GC 12.1 parts attached to the CPU over XGMI are treated as supporting atomics without the
  request. A VF does not request them. The result feeds the GC 12.1 BUS_ATOMICS PTE bit (9.4) and is reported to the compute stack.
- DMA mask: 40 bits on GMC 6 to 8, 44 bits on GC 9 before 9.4.2, GC 10, 11 and 12.0, 48 bits on GC 9.4.2 to 9.5.0, 52 bits on GC
  12.1 (9.2, which also gives what each value is based on).
- PCIe atomics are reported to user mode only through the compute interface's topology (17.2.2): the GPU's own I/O link gets the
  NO_ATOMICS_32_BIT and NO_ATOMICS_64_BIT flags when the request failed (always on Hawaii), and the CPU's link to the GPU gets them
  when the GPU's DEVCAP2 lacks both AtomicOp completer bits; XGMI links always report atomics. A compute device whose firmware needs
  PCIe atomics (the CIK and VI compute devices except Hawaii and except on a VF, and GC 10.1.1 and later; not GC 9 or 10.1.0) is not offered to compute at all when the request fails, unless its
  MEC firmware is at least the version that works without them: GC 10.1.1+ 145, GC 10.3.0+ 92, GC 10.3.6 14, GC 10.3.7 3, GC 11 with
  RS64 firmware 509 (F32 firmware never), GC 12 2090; later major versions have no such threshold (atomics always required).

### 4.4 Doorbell BAR layout

The doorbell BAR is an array of 32-bit slots. A 64-bit doorbell (all SOC15 and later engines) occupies two consecutive slots and is
written as one 64-bit store. SI has no doorbell BAR. The kernel reserves the first `min(BAR size / 4, 2 * highest assigned value + 1)`
32-bit slots (the legacy layout: highest value + 1), plus 0x400 slots (one 4 KiB page) on Vega 10 and later so that the SDMA page-queue
doorbells in the second page are covered; that count is rounded up to a whole CPU page, and one more page follows it for the MES's own
kernel use (ring tests). The rest of the BAR is handed out to user queues one page at a time. Slot assignments are fixed per generation:

| Use | Legacy (CIK/VI) | Vega 10 class (Vega 10/12, Raven, Renoir) | Vega 20 class (Vega 20, Arcturus, Aldebaran) | Navi 10 and later dGPU/APU (GC 10, 11, 12.0) | "Layout 1" (GC 9.4.3 class) | SOC v1.0 (GC 12.1) |
|-----|----------------:|----------:|---------------:|---------------------------:|----------------------------:|-------------------:|
| KIQ | 0x000 | 0x00 | 0x000 | 0x000 | 0x000 | 0x000 |
| HIQ, DIQ | 0x001, 0x002 | 0x01, 0x02 | 0x001, 0x002 | 0x001, 0x002 | 0x001, 0x002 | 0x001, 0x002 |
| Compute rings 0 to 7 | 0x010 to 0x017 | 0x03 to 0x0A | 0x003 to 0x00A | 0x003 to 0x00A | 0x008 to 0x00F | 0x003 to 0x00A |
| MES ring 0, 1 | | | | 0x00B, 0x00C | | 0x00B, 0x00C |
| User (compute) queues | | 0x0B to 0x8A | 0x00B to 0x08A | 0x00D to 0x08A | 0x010 to 0x01F | 0x00D to 0x01F |
| Per-XCC range size | | | | | 0x020 | 0x020 |
| GFX ring 0 (, 1) | 0x020 | 0x8B | 0x08B | 0x08B, 0x08C | | |
| GFX user queues | | | | 0x08D to 0x0FF | | |
| SDMA engine 0, 1, ... | 0x1E0, 0x1E1 | 0xF0, 0xF2 (high priority 0xF1, 0xF3) | 0x100 + 0x0A * n (n = 0..7) | 0x100, 0x10A, 0x114, 0x11E | 0x100 to 0x19F | 0x100 to 0x19F |
| IH ring 0 (, 1, 2) | 0x1E8 | 0xF4, 0xF5, 0xF6 | 0x178 (0x179, 0x17A) | 0x178 (0x179, 0x17A) | 0x1A0 | 0x1A0 |
| VCN/UVD rings | | 0xF8 to 0xFB | 0x188 to 0x18B | 0x188 to 0x18F | 0x1B0 to 0x1E8 | 0x1B0 to 0x1EF |
| VCE rings | | 0xFC to 0xFF | 0x18C to 0x18F | | | |
| VPE | | | | 0x190 | | |
| Second XCC KIQ / first compute | | | 0x190 / 0x197 | | | |
| Second AID SDMA | | | 0x1D0 | | | |
| Highest assigned slot | 0x3FF | 0xFF | 0x1F7 | 0x190 | 0x1E8 | 0x1EF |

Values in the 64-bit layouts count 64-bit doorbells: the 32-bit slot index is twice the value shown (so the IH ring-0 doorbell of a
Navi device is slot 0x2F0, byte offset 0xBC0). The legacy column counts 32-bit slots.

A doorbell only works after the owning block's range has been enabled in NBIO (section 7.6) and the queue's own doorbell-control
register has the same offset and its enable bit set.

## 5. Register reference

The register sets used by the common code are large and differ per IP version, so they are in
[AmdgpuCore.Registers.md](AmdgpuCore.Registers.md), one table per IP version, with segment index, word offset and bit fields. This
section states how to read those tables and lists the registers whose address is fixed.

### 5.1 Addressing

Every SOC15-style register is named by (IP, instance, segment index, word offset). Its MMIO byte address is

```
address = 4 * (base[IP][instance][segment] + offset)
```

`base[][][]` comes from the IP discovery table: the `base_address[]` array of the IP entry whose `hw_id` maps to the IP and whose
`number_instance` is the instance (section 7.2). Up to five segments per instance on the chips with fixed tables; the discovery entry
states its own count. On Vega 10/12/20, Raven, Arcturus, Aldebaran and Cyan Skillfish the bases are fixed
([AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md)). On SI, CIK and VI there are no segments: the word offsets in the legacy register
headers are absolute.

### 5.2 Fixed-address registers

These are needed before the discovery table is available, so their word offsets are fixed across SOC15 and later chips:

| Word offset | Register | Access | Meaning |
|------------:|----------|--------|---------|
| 0x0000 | MM_INDEX | RW | bit 31 = 1 selects VRAM (not registers); bits 30:0 = byte offset (low part) |
| 0x0001 | MM_DATA | RW | data at the selected offset |
| 0x0006 | MM_INDEX_HI | RW | byte offset bits 62:31 of a VRAM access |
| 0x000E, 0x000F | PCIE_INDEX, PCIE_DATA | RW | legacy (pre-SOC15) PCIE indirect pair; fallback pair on later chips |
| 0x0011 | fallback PCIE index-high | RW | bits 7:0 = address bits 39:32 of an extended PCIE access (byte offset 0x44) |
| 0x0094, 0x0095, 0x0096 | DRIVER_SCRATCH_0, _1, _2 | RO | set by firmware: discovery binary offset low, offset high, size (section 7.2) |
| 0x0DE3 | RCC_CONFIG_MEMSIZE | RO | VRAM size in MiB; 0xFFFFFFFF while the device is not ready (also the "has the device been posted / come back from reset" probe) |
| 0x10C01 | RCC_HW_DEBUG | RO | on a virtual function whose RCC_CONFIG_MEMSIZE reads 0: the whole 32-bit value is taken as the VRAM size in MiB, with no field mask. On NBIF 7.10 the same fallback reads `RCC_DEV0_EPF0_RCC_HW_DEBUG`, NBIO segment 3, word 0x0801. No register header in the tree gives this register any fields (19) |
| 0x16061 | MP0_SMN_C2PMSG_33 | RO | bit 31 = PSP boot firmware has finished; discovery data is valid |
| 0x16A00 | IP_DISCOVERY_VERSION | RO | value 4 means a failed discovery can be explained by reading the RAS boot status |

The fallback PCIE pair when the NBIO implementation is not yet known is at byte offsets 0x38 (index) and 0x3C (data), that is words
0x0E and 0x0F, with the index-high register at byte offset 0x44.

### 5.3 Legacy indirect index/data pairs

| Space | Index | Data | Chips | Notes |
|-------|------:|-----:|-------|-------|
| PCIE | 0x000E | 0x000F | SI, CIK, VI | read the index back after writing it |
| SMC | 0x01AC (SMC_IND_INDEX_11) | 0x01AD | VI dGPUs, CIK | SMU address space; Carrizo/Stoney use the MP0PUB_IND pair instead |
| UVD context | 0x3D28 | 0x3D29 | CIK, VI | index is masked to 9 bits (0x1FF) |
| DIDT | 0x3280 | 0x3281 | CIK, VI | on SOC15 the pair is a GC register (IP-relative) |
| GC CAC | 0x129A | 0x129B | VI | |
| SE CAC | SE_CAC_IND_INDEX | SE_CAC_IND_DATA | SOC15 | GC-relative |

On SOC15 and later the UVD-context, DIDT, GC-CAC and SE-CAC pairs exist as registers of the UVD and GC IPs (looked up by name in the
IP's register header); the access pattern is the same.

## 6. Access patterns

Every indirect access below must be made under a lock that covers the index write and the data access, with interrupts unable to
interleave another access to the same pair.

### 6.1 Direct

- Read or write the 32-bit little-endian word at `4 * R`.
- If `4 * R` is at or beyond the size of the register BAR, use the PCIE indirect pair with address `4 * R`.

### 6.2 PCIE indirect (SOC15 and later)

The index and data registers are NBIO registers whose word offsets the NBIO implementation supplies (`PCIE_INDEX2`/`PCIE_DATA2` on
NBIO 2.3, 4.3, 7.x; see [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md)).

Read of 32-bit address `A`:

1. Write `A` to the index register.
2. Read the index register back (forces the write to land).
3. Read the data register.

Write: steps 1 and 2, then write the data register and read it back.

64-bit register: two accesses, low half at `A`, high half at `A + 4`.

Extended address (more than 32 bits, used for SMN addresses on multi-die parts):

1. Write `A & 0xFFFFFFFF` to index, read it back.
2. Write `(A >> 32) & 0xFF` to the index-high register, read it back.
3. Access the data register.
4. Write 0 to the index-high register and read it back, so that a later 32-bit access is not redirected.

The "PCIE port" space uses a second NBIO index/data pair with index `4 * reg`.

SMN base for a register of a secondary die (device IDs whose upper 12 bits are 0x74A, 0x74B, 0x75A or 0x75B): die 0 uses offset 0; for
the XGMI, NBIO, MP0, UMC and DF IPs of die `d > 0` add `((d & 3) << 32) | (1 << 34)` to the address.

### 6.3 Other indirect pairs

SMC, UVD context, DIDT, GC CAC, SE CAC, audio endpoint: write the index, access the data register. No read-back is required except for
PCIE.

### 6.4 VRAM through MM_INDEX

To read or write VRAM that is outside the CPU-visible aperture (used for the discovery binary and for debug access), for byte offset
`P` (4-byte aligned):

1. Write `(P & 0x7FFFFFFF) | 0x80000000` to MM_INDEX.
2. Write `P >> 31` to MM_INDEX_HI.
3. Read or write MM_DATA.

Prefer the aperture (BAR 0) for the part of the range below its size.

### 6.5 Waiting on a register

Standard poll: read every 1 microsecond until `(value & mask) == expected`. The time-out counter is 100000 iterations (100 ms; ten
times that under emulation) and restarts whenever the value read changes, so a slowly progressing field does not time out.

### 6.6 Register access through a ring

A register in an engine's power or clock domain can be written in order with the command stream:

- PM4 `WRITE_DATA` to register space and `WAIT_REG_MEM` (section 10.5).
- SDMA `SRBM_WRITE` and `POLL_REGMEM` (section 10.8).
- With MES running, the MES `MISC` command with sub-operations `READ_REG`, `WRITE_REG`, `WAIT_REG_MEM` and `WR_WAIT_WR_REG`
  ([AmdgpuCore.Mes.md](AmdgpuCore.Mes.md)).

### 6.7 SR-IOV virtual function

A virtual function (VF) may not touch most GC and MMHUB registers directly while it does not hold exclusive ("full") access.

Capability word kept by the driver: bit 0 SR-IOV video BIOS, bit 1 IOV enabled, bit 2 is a VF, bit 3 pass-through, bit 4 runtime (not
in exclusive mode), bit 5 MMIO access protection.

Access rules:

| State | Register access |
|-------|-----------------|
| Exclusive access held, RLCG supported | RLCG protocol below for the registers the host marks as protected |
| Exclusive access held, no RLCG | direct |
| Runtime | through the KIQ ring (or MES when its ring is ready): section 6.8 |

Which registers go through the RLC is decided by the host: the VF reads a register-access feature word from the host's
init data (bit 0 program `IH_RB_CNTL` through the PSP, bit 1 MMHUB registers through the RLC, bit 2 GC registers through the RLC,
bit 3 `MC_VM_MX_L1_TLB_CNTL` through the PSP, bit 4 `SQ_CONFIG1` through the RLC). With bit 2 set, every GC register read and write
made while exclusive access is held goes through the RLC (command "GC read" / "GC write"); with bit 1 set, MMHUB writes marked for
the RLC use "MMHUB write"; a GC write marked for the RLC on a host without bit 2 uses "legacy GC write".

RLCG protocol (GC 9 to GC 12.0). Registers (GC segment 1 word offsets, the same on GC 9, 10, 11 and 12.0): `SCRATCH_REG0` 0x2040,
`SCRATCH_REG1` 0x2041, `SCRATCH_REG2` 0x2042, `SCRATCH_REG3` 0x2043; `GRBM_GFX_INDEX` 0x2200 (segment 1); `GRBM_GFX_CNTL` (segment 0
word 0x0022 on GC 9, 0x0DC2 on GC 10; segment 1 word 0x0900 on GC 11 and 12); the spare-interrupt register `RLC_SPARE_INT`
(segment 1 word 0x4CCC on GC 9 and GC 10.1, and on GC 10.3 parts other than 10.3.0) or `RLC_SPARE_INT_0` (segment 1 word 0x4CA5 on
GC 10.3.0, 0x098D on GC 11 and 12). One lock covers the whole exchange.

1. A write to GRBM_GFX_CNTL goes to SCRATCH_REG2 instead; a write to GRBM_GFX_INDEX goes to SCRATCH_REG3 instead. With the "legacy
   GC write" command the value is also written to the real register. No handshake follows.
2. Any other register: write the value to SCRATCH_REG0; write `offset | command` to SCRATCH_REG1 (bits 19:0 dword offset, bits 31:28
   command: 0x0 GC write, 0x1 GC read, 0x2 MMHUB write, 0x8 legacy GC write); write 1 to the spare-interrupt register.
3. Poll SCRATCH_REG1 every 10 microseconds, up to 50000 times (0.5 s), until bits 19:0 read 0.
4. If the poll timed out or any of bits 27:24 is set the request failed: 0x04000000 VF gate disabled, 0x02000000 wrong operation
   type, 0x01000000 register not in range.
5. Read SCRATCH_REG0: for a read it holds the result.

VFi protocol (GC 12.1 and later). Registers in GC segment 1: `RLC_VFI_CMD` 0x099A, `RLC_VFI_STAT` 0x099B, `RLC_VFI_GRBM_GFX_INDEX`
0x099C, `RLC_VFI_GRBM_GFX_CNTL` 0x099D, `RLC_VFI_ADDR` 0x099E, `RLC_VFI_DATA` 0x099F (one set per XCC, at that XCC's GC base).
Only "GC read" and "GC write" are accepted.

1. Writes to GRBM_GFX_CNTL and GRBM_GFX_INDEX are not sent; the driver keeps the values (initially 0) and returns them on reads.
2. Write the register's dword offset to VFI_ADDR, the value (0 for a read) to VFI_DATA, the kept GRBM_GFX_CNTL and GRBM_GFX_INDEX
   values to VFI_GRBM_GFX_CNTL and VFI_GRBM_GFX_INDEX, 0 (busy) to VFI_STAT, then the command to VFI_CMD (0 write, 1 read).
3. Poll VFI_STAT every 10 microseconds, up to 100 times, while it reads 0 (busy).
4. Status 1 done (for a read, the result is in VFI_DATA), 2 invalid command, 3 invalid address, 0xFF error; still 0 means time-out.

VF mailbox (to request and release exclusive access). Registers are NBIO words, fixed on the Navi-style implementation:

| Word offset | Register | Meaning |
|------------:|----------|---------|
| 0xE56 to 0xE59 | MAILBOX_MSGBUF_TRN_DW0..3 | message to the host: DW0 request code, DW1..3 data |
| 0xE5A to 0xE5D | MAILBOX_MSGBUF_RCV_DW0..3 | message from the host: DW0 event code |
| 0xE5E | MAILBOX_CONTROL | byte 0 (transmit, byte address 0x3978): bit 0 valid, bit 1 acknowledged by host; byte 1 (receive, byte address 0x3979): write 2 (8-bit store) to acknowledge a received message |
| 0xE5F | MAILBOX_INT_CNTL | bit 0 interrupt on a received message (valid), bit 1 interrupt on the host's acknowledge |

Send:

1. Write 0 to the transmit control byte (valid clear) and read it back; while bit 1 (acknowledge) is still set, sleep 1 ms and repeat.
2. Write DW0 = request, DW1..DW3 = parameters; write 1 to the transmit control byte (valid).
3. Poll bit 1 of the transmit control byte every 5 ms for up to 500 ms (a missing acknowledge is logged, not fatal); then write 0 to
   the transmit control byte.
4. If a reply is expected, poll RCV_DW0 every 10 ms for up to 15 s. FAIL (5) ends the wait with an error, UNRECOV_ERR_NOTIFICATION
   (17) means the VF is unusable; when RCV_DW0 equals the expected event, acknowledge by writing 2 to the receive control byte.
   On a time-out, repeat the whole exchange (steps 1 to 4) up to 5 attempts in all. A host that never answers REQ_GPU_INIT_DATA
   does not support it; carry on without the init data.
5. REQ_GPU_RESET_ACCESS is sent up to 11 times until one exchange succeeds.

REQ_GPU_INIT_DATA carries the requested init-data format in DW2 (2 = critical-region table version 2); the host's reply carries the
granted version in RCV_DW1 and, for version 2, the init-data byte offset in VRAM in RCV_DW2 and its size in KiB in RCV_DW3 (any
other version: version 1, no location).

| Request | Code | Expected event |
|---------|-----:|----------------|
| REQ_GPU_INIT_ACCESS | 1 | READY_TO_ACCESS_GPU |
| REL_GPU_INIT_ACCESS | 2 | none |
| REQ_GPU_FINI_ACCESS | 3 | READY_TO_ACCESS_GPU |
| REL_GPU_FINI_ACCESS | 4 | none |
| REQ_GPU_RESET_ACCESS | 5 | READY_TO_ACCESS_GPU |
| REQ_GPU_INIT_DATA | 6 | REQ_GPU_INIT_DATA_READY |
| LOG_VF_ERROR | 200 | none |
| READY_TO_RESET | 201 | none |
| RAS_POISON | 202 | RAS_POISON_READY when DW1 is non-zero, otherwise none |
| REQ_RAS_ERROR_COUNT | 203 | RAS_ERROR_COUNT_READY |
| REQ_RAS_CPER_DUMP | 204 | RAS_CPER_DUMP_READY |
| REQ_RAS_BAD_PAGES | 205 | none (the host later sends RAS_BAD_PAGES_READY as an unsolicited event) |
| REQ_RAS_CHK_CRITI | 206 | REQ_RAS_CHK_CRITI_READY |
| REQ_RAS_REMOTE_CMD | 207 | REQ_RAS_REMOTE_CMD_READY |
| REQ_PTL_UPDATE | 208 | PTL_UPDATE_READY |

| Event | Code | Event | Code |
|-------|-----:|-------|-----:|
| CLR_MSG_BUF | 0 | RAS_ERROR_DETECTED | 10 |
| READY_TO_ACCESS_GPU | 1 | RAS_ERROR_COUNT_READY | 11 |
| FLR_NOTIFICATION | 2 | RAS_CPER_DUMP_READY | 14 |
| FLR_NOTIFICATION_CMPL | 3 | RAS_BAD_PAGES_READY | 15 |
| SUCCESS | 4 | RAS_BAD_PAGES_NOTIFICATION | 16 |
| FAIL | 5 | UNRECOV_ERR_NOTIFICATION | 17 |
| QUERY_ALIVE | 6 | REQ_RAS_CHK_CRITI_READY | 18 |
| REQ_GPU_INIT_DATA_READY | 7 | REQ_RAS_REMOTE_CMD_READY | 19 |
| RAS_POISON_READY | 8 | PTL_UPDATE_READY | 20 |
| PF_SOFT_FLR_NOTIFICATION | 9 | TEXT_MESSAGE | 255 |

A host-initiated function-level reset is announced with FLR_NOTIFICATION (received through the mailbox interrupt); the VF stops all
work, sends READY_TO_RESET (no reply expected), and polls RCV_DW0 every 10 ms for up to 10 s for FLR_NOTIFICATION_CMPL before
re-initialising.

### 6.8 Register access through the KIQ

Used in SR-IOV runtime mode, and for GC registers that need the CP to perform the write.

- Read: emit `COPY_DATA` from the register to a write-back slot, then a fence; wait for the fence; read the slot.
- Write: emit `WRITE_DATA` with the no-address-increment bit, then a fence.
- Write-then-wait (used for TLB invalidation): one `WAIT_REG_MEM` with operation 1 (write register 0, wait on register 1, write
  register 1), 32 dwords of ring space.
- Wait for the fence by polling for 5 ms; if it has not signalled, sleep 5 ms and poll again, up to 1000 times. Do not sleep when called
  from interrupt context or during reset; fail instead.

### 6.9 HDP flush and invalidate

Data written by the CPU through the frame-buffer aperture is cached by the host data path. Before the GPU reads it (page tables, ring
contents in VRAM) flush the HDP:

- Direct: write 0 to the remapped `HDP_MEM_FLUSH_CNTL` register, then read `RCC_CONFIG_MEMSIZE` back so the write has landed. NBIO remaps
  two HDP registers into a hole of the register BAR so that they can be mapped into user mode: `HDP_MEM_FLUSH_CNTL` at hole + 0 and
  `HDP_REG_FLUSH_CNTL` at hole + 4. The hole is at byte offset 0x80000 minus the CPU page size (0x1A000 on NBIO 7.9, 0x44000 on NBIO
  7.11), and is programmed into the NBIO `REMAP_HDP_MEM_FLUSH_CNTL` and `REMAP_HDP_REG_FLUSH_CNTL` registers during COMMON hardware
  init. The remap is used only on bare metal with a 4 KiB CPU page size; on a VF, or with larger pages, the flush register is the
  NBIO `BIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL` register itself (`BIF_BX_PF1_HDP_MEM_COHERENCY_FLUSH_CNTL` on NBIO 7.11)
  and nothing is mapped to user mode. In SR-IOV runtime mode a CPU flush is sent through the KIQ (a register write on the KIQ ring) when it
  is available.
- In a ring: `WAIT_REG_MEM` with operation 1 on the NBIO `GPU_HDP_FLUSH_REQ` / `GPU_HDP_FLUSH_DONE` pair, with the per-engine bit as
  reference and mask (CP0..CP9 for the GFX and compute rings, SDMA0.. for SDMA), poll interval 0x20.
- The flush is skipped on x86-64 APUs that are not passed through to a guest and on parts connected to the CPU over XGMI, where the
  aperture is not cached.
- Invalidate the HDP read cache (before the CPU reads what the GPU wrote): write 1 to `HDP_READ_CACHE_INVALIDATE` and read it back
  (from a ring: a register write). Only HDP 4.x (except 4.4.0, 4.4.2, 4.4.5, which skip it) and HDP 5.0 have this register; HDP 5.2,
  6 and 7 need no invalidate. The same APU / XGMI exceptions as for the flush apply.

## 7. Initialization

### 7.1 Overall order

1. Map the register BAR. Create the reset serialisation domain (one per device, or shared by all devices of an XGMI hive).
2. Detect virtualisation: read the NBIO IOV identification register (`RCC_IOV_FUNC_IDENTIFIER`: bit 0 = this is a VF, bit 31 = IOV
   enabled); if neither is set but a hypervisor is present, treat the device as passed through.
3. Read the PCIe link capabilities.
4. Early init of every block. For the first (COMMON) block this includes: select the chip (PCI table) or parse IP discovery (7.2);
   parse the optional `gpu_info` firmware (Vega-era chips); fetch the video BIOS; parse it (ATOM, see [AtomBios.md](AtomBios.md)).
5. Take the device away from any boot frame-buffer driver (VGA or other display class only).
6. Read XGMI topology if present. Request PCIe atomic operations (4.3).
7. Map the doorbell BAR and size the kernel doorbell area (4.4).
8. Decide whether the device must be reset before init (7.4) and whether it must be POSTed (7.5); do so.
9. Read clock information from the BIOS, set up the I2C buses.
10. Initialise the fence bookkeeping for every possible ring.
11. Software and hardware init of the blocks (7.3).
12. Start fence interrupt handling; late init of the blocks: per-block late init, then clock gating for all blocks, then power gating.
    Record the "reset magic": the first 64 bytes of the GART table as mapped by the CPU.
13. After 2000 ms, run the IB tests of every ring (10.10) from a delayed work item. Time-outs in 10.10.

### 7.2 IP discovery

The discovery binary describes every IP in the device. Structure layouts are in [AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md).

Locating it:

1. On bare metal, wait until bit 31 of MP0_SMN_C2PMSG_33 is set: poll every 1 ms up to 2000 times.
2. Read RCC_CONFIG_MEMSIZE (VRAM size in MiB). 0xFFFFFFFF is a failure. A VF that reads 0 reads RCC_HW_DEBUG instead and uses the
   whole value as the size in MiB.
3. The default location is the last 64 KiB of VRAM: byte offset `(vram_MiB << 20) - 0x10000`, size 10 KiB. A VF whose host
   publishes a dynamic critical-region table (in the init-data header the host places in VRAM) takes the offset and size of the IP
   discovery entry from that table instead; the size must be non-zero and at most 16 KiB. A VF without that table uses the default
   location and skips steps 4 to 6.
4. If VRAM size is non-zero and the 32-bit signature 0x28211407 is found at the default location, use it.
5. Otherwise, if DRIVER_SCRATCH_2 (the size) is non-zero, the binary is at byte offset `DRIVER_SCRATCH_1 << 32 | DRIVER_SCRATCH_0`.
6. Otherwise, if VRAM size is 0 (APU with no carved-out memory), the binary is in system memory at
   `tmr_offset + tmr_size - 0x10000`, where the trusted-memory-region location comes from the platform's ACPI interface for the device.
7. Read the binary through the frame-buffer aperture, MM_INDEX/MM_DATA (6.4), or a system-memory mapping.

A firmware-file override exists for the chips whose tables are wrong or absent: `amdgpu/ip_discovery.bin` (forced by an option) and
`amdgpu/vega10_ip_discovery.bin`, `vega12_`, `raven_`, `raven2_`, `picasso_`, `vega20_`, `arcturus_`, `aldebaran_` (optional).

Validating it:

1. `binary_header.binary_signature` must be 0x28211407.
2. `binary_checksum` (bytes 8-9) must equal the 16-bit wrapping sum of the bytes that follow it: the summed region starts at byte
   10 (the `binary_size` field itself) and is `binary_size - 10` bytes long.
3. For each of the tables IP_DISCOVERY (index 0), GC (1), HARVEST_INFO (2), VCN_INFO (3): if its `offset` is non-zero, check the table's
   own signature or ID (IP discovery 0x53445049 "IPDS", GC 0x4347, harvest 0x56524148, VCN 0x004E4356) and that the 16-bit byte sum
   over the table's size at `offset` equals the `checksum` of its `table_info` entry. The size is taken from the table's own header
   (`ip_discovery_header.size`, `gpu_info_header.size`, `vcn_info_header.size_bytes`); for the harvest table it is the fixed size of
   the harvest table structure (136 bytes). A table whose `offset` or size is 0 is skipped. MALL_INFO (4, ID 0x4C4C414D) and
   MEM_RESERVED_INFO (6, signature 0x0049524D, version 1) are checked only for their ID/signature when used. NPS_INFO (5, ID
   0x0053504E) is checked when it is used (memory-partition setup): ID, then the byte sum over `nps_info_header.size_bytes` against
   its `table_info.checksum`.
4. A header with `version_major` 2 has an explicit `num_tables` and the table list follows it.
5. On failure, if IP_DISCOVERY_VERSION reads 4, query the RAS boot status for the reason.

Walking it:

1. At the IP discovery table offset: `ip_discovery_header` with `num_dies` and, per die, a `die_offset` (from the start of the binary).
2. At each die offset: `die_header` (`num_ips`), followed by `num_ips` variable-length IP entries.
3. Each IP entry: `hw_id` (16 bits), `number_instance` (8), `num_base_address` (8), `major`, `minor`, `revision` (8 each), one byte whose
   low nibble is the harvest flag (header version up to 2) or, from header version 3, `sub_revision` in bits 3:0 and `variant` in bits
   7:4; then `num_base_address` base addresses. Header version 4 with `base_addr_64_bit` (bit 0 of byte 0x4E of the
   `ip_discovery_header`) set uses 64-bit base addresses; only bits 29:0 of the low word are kept as the dword base (the upper bits
   have a chip-specific meaning). Below header version 3 the variant and sub-revision are taken as 0. The entry's size is
   `8 + 4 * num_base_address` bytes (`8 + 8 * num_base_address` with 64-bit bases). Entries with `number_instance` >= 16 (the
   driver's per-IP instance limit) or an unknown `hw_id` are skipped.
4. Map `hw_id` to the driver's IP slot (table "Driver IP slot to hardware ID" in the companion; several SDMA and VCN instances share an
   ID and are told apart by `number_instance`). Store the version and the base addresses: `base[slot][instance][segment]`.
5. For the VCN entry (hw_id 12), the `revision` byte carries capability bits in bits 7:6: 00 normal, 10 encode disabled, 01 decode
   disabled; bits 5:0 are the revision.

Harvest (blocks fused off on this die):

- GC before 10.2.0 with discovery header version up to 2: the per-entry harvest nibble (value 1 = harvested) is honoured only for
  device 0x731E revision 0xC6/0xC7, device 0x7340 revision 0xC9 and device 0x7360 revision 0xC7.
- Otherwise read the harvest table: up to 32 entries of (hw_id, instance), ending at hw_id 0. Recognised IDs: VCN (per instance), DMU
  (display), UMC, GC, SDMA0, MMHUB, LSDMA, ISP.
- Quirk: a device with VCN 3.0.1 instance 1 and GC 10.3.2 whose PCI revision is one of C1, C2, C3, C5, C7, CF, DF has its second VCN
  instance harvested although the table does not say so.
- When every VCN instance is harvested, neither VCN nor JPEG is brought up.

Other tables:

- GC info (`gc_info_v1_x` / `v2_x`): shader engine, shader array, compute unit and render back-end counts, cache geometry, wave size and
  maximum waves per SIMD, LDS size, scratch slots. The maximum number of compute units per shader array is:
  v1.0 to v1.3: `2 * (gc_num_wgp0_per_sa + gc_num_wgp1_per_sa)` (a work-group processor holds two CUs);
  v1.4: `2 * max(rwgp0 + rwgp1 + twgp0 + twgp1 of shader array 0, the same sum for shader array 1)`;
  v1.5: `max(wgp0 + wgp1 of array 0, wgp0 + wgp1 of array 1)` with no factor 2;
  v2.x: `gc_num_cu_per_sh` directly.
- VCN info: per instance, a 32-bit fuse word whose bits disable AV1 (bit 0), VP9 (bit 1), HEVC (bit 2) and H.264 (bit 3); bits 31:4
  are reserved. (The header declares these as the first four one-bit fields of a little-endian bit-field, which places them at bits
  0 to 3.) See [VideoCodecs.md](VideoCodecs.md).
- MALL info: memory-attached last-level cache size per memory channel.
- NPS info: memory address ranges per NUMA-per-socket node.
- Reserved-memory table: up to 16 regions of (id, size, start). IDs: 1 pre-OS display frame buffer, 2 firmware memory of the master die,
  3 DCC metadata, 4 VM page-fault storage, 5 and 6 power-state apertures, 7 mirror, 8 memory-training data, 9 special purpose. These
  ranges of VRAM must not be handed to the allocator.

### 7.3 Block bring-up phases

For the ordered block list of 1.4:

1. Software init of every block in order (allocate rings, firmware requests, interrupt sources). Exceptions inside this pass:
   - Hardware-init the COMMON block immediately after its software init (register access, NBIO remap).
   - Immediately after the GMC block's software init: allocate the memory-controller scratch page, hardware-init GMC (section 9.6),
     allocate the write-back page (10.2), allocate the static context-save area (128 KiB) when mid-command-buffer preemption is on, and
     the per-device 64-bit sequence page pool for user queues.
2. Create the IB pools: 1 MiB (normal submissions), 128 KiB (immediate), 512 KiB (direct), all in GART memory.
3. Allocate the buffer that holds firmware images for direct loading.
4. Hardware init, phase 1: COMMON, IH (and PSP on a VF).
5. Firmware: on Vega 10 and later, hardware-init the PSP block (it loads all firmware, [FirmwarePspSmu.md](FirmwarePspSmu.md)); then load
   the SMU firmware where the SMU loads the rest.
6. Hardware init, phase 2: every remaining block in list order (SMC, display, GFX, SDMA, multimedia, MES, ...).
7. RAS recovery data, XGMI hive registration, start the schedulers, enable the SDMA-based memory copy/fill functions.

Suspend runs the list backwards (display first in an extra early phase); resume is phase 1 (COMMON, GMC, IH), firmware, phase 2, then
display last.

### 7.4 Reset before init

A device left in an unknown state by a previous owner is reset first. The test reads the PSP "sign of life" register
`MP0_SMN_C2PMSG_81` (MP0 segment 0 word 0x0091 on MP0 11.0 and 13.0; `MPASP_SMN_C2PMSG_81` on SOC24): non-zero means the PSP secure
OS is already running.

- NV (GC 10), SOC21 (GC 11) and SOC24 (GC 12): reset when the device is a dGPU and the register is non-zero; APUs never.
- SOC15 (GC 9): reset when the memory controller reports that it needs one, or when the PSP trusted OS must be reloaded; otherwise
  only for a dGPU passed through to a guest with the register non-zero.

The reset method is the one of section 15.3.

### 7.5 POST decision

The decision, in order (first match wins):

1. A VF never POSTs. A device whose video BIOS is to be skipped (or is optional and absent) is not POSTed.
2. Fiji passed through to a guest: POST is forced when `amdgpu/fiji_smc.bin` cannot be loaded or its version word (32-bit word 69 of
   the file) is below 0x00160E00, because older SMC firmware hangs the GPU after a guest reboot unless the driver POSTs it.
3. During the minimal bring-up used before a whole XGMI hive is reset: no POST.
4. A hardware reset was just done: POST.
5. Bonaire and later: POST when the ATOM BIOS scratch register says the device has not been initialised (see
   [AtomBios.md](AtomBios.md)).
6. Before Bonaire: POST when CONFIG_MEMSIZE reads 0 or 0xFFFFFFFF.

On GC 9.4.3, 9.4.4, 9.5.0 and 11.0.0 and later, first wait for the PSP boot loader to be ready, then run the
ATOM-firmware `asic_init` with the boot clocks from the firmware-info table.

### 7.6 NBIO programming done by the common code

Registers and fields per NBIO version are in [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md).

1. Remap the HDP flush registers (6.9).
2. Doorbell aperture: set `RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN` = 1.
3. Self-ring aperture (lets the GPU write its own doorbells, used by the CP for wake-up): `DOORBELL_SELFRING_GPA_APER_CNTL` with
   EN = 1, MODE = 1, SIZE = 0, and the aperture base registers set to the doorbell BAR's bus address (low and high).
4. Per-block doorbell ranges: `BIF_SDMAn_DOORBELL_RANGE` with OFFSET = first slot and SIZE = number of slots (0 disables);
   `BIF_IH_DOORBELL_RANGE` with OFFSET = IH slot and SIZE = number of IH doorbells: 2 on NBIO 2.3, 7.0, 7.2, 7.7, 7.11 and 7.11.5, 6 on
   NBIO 6.1, 8 on NBIO 7.4 and 7.9 (section 14); the VCN and MES/CSDMA ranges where the NBIO has them. NBIO 4.3 and 6.3.2 (GC 11/12
   class) program `S2A_DOORBELL_ENTRY_n_CTRL` instead: entry 1 for the IH (ENABLE 1, AWID 0, RANGE_OFFSET = slot, RANGE_SIZE 8,
   AWADDR_31_28_VALUE 0), entry 2 for SDMA instance 0 on NBIO 4.3 (ENABLE 1, AWID 0xE, RANGE_OFFSET, RANGE_SIZE, AWADDR_31_28_VALUE
   3); RANGE_SIZE 0 disables an entry.
5. Interrupt control: `INTERRUPT_CNTL2` = bus address of a dummy page >> 8; in `INTERRUPT_CNTL`, clear `IH_DUMMY_RD_OVERRIDE` (dummy
   reads go to the dummy page, not to address 0) and clear `IH_REQ_NONSNOOP_EN`.
6. ASPM, clock-gating and LTR settings are per NBIO version and are described in the per-generation documents.

## 8. Firmware

Firmware naming, container headers, the PSP load protocol and the SMU message interface are in
[FirmwarePspSmu.md](FirmwarePspSmu.md). What the common code adds:

| Image | File name | Notes |
|-------|-----------|-------|
| IP discovery override | `amdgpu/ip_discovery.bin`, `amdgpu/<chip>_ip_discovery.bin` | 7.2 |
| GPU info (Vega 10/12, Raven family, Arcturus, Navi 12 class) | `amdgpu/<chip>_gpu_info.bin` | gives the GC configuration (the fields of `gc_info`) for chips without a GC table |
| MES scheduler pipe | GC 11: `amdgpu/gc_11_<min>_<rev>_mes_2.bin`, falling back to `..._mes.bin`; GC 12 without the unified MES: `amdgpu/gc_12_<min>_<rev>_mes.bin` | GC 11.0.0 to 11.0.4 ship both names, GC 11.5.x and 11.7.x only `_mes_2`; on GC 11.7.0/11.7.1 the name may carry a signing-variant suffix (8.1) |
| MES KIQ pipe | `amdgpu/gc_<maj>_<min>_<rev>_mes1.bin` | not used with the unified MES |
| Unified MES (one image for both pipes) | `amdgpu/gc_12_0_0_uni_mes.bin`, `gc_12_0_1_uni_mes.bin`, `gc_12_1_0_uni_mes.bin` | GC 12 with the unified MES enabled (always on GC 12.1) |

Load methods, chosen once per device: direct (the driver writes micro-code into the engines' memories through registers; no PSP), PSP
(default from Vega 10 on), SMU (Carrizo/Stoney/Topaz/Tonga/Fiji/Polaris: the SMU loads the rest), RLC back-door auto (the RLC loads
the CP engines from an image the driver places in memory).

MES firmware version word: bits 11:0 scheduler version, bits 23:12 API version, bits 31:24 feature level. The running firmware
reports it in `CP_MES_GP3_LO`: after the MES pipe has started, select ME 3, pipe 0 (scheduler) or 1 (KIQ), queue 0 with
`GRBM_GFX_CNTL` and read `CP_MES_GP3_LO`, then select ME 0 again. The image's own version is dword
24 of the payload that follows the common firmware header (low 12 bits). The MES firmware header gives the 64-bit micro-code and
data start addresses (`mes_uc_start_addr_lo/hi`, `mes_data_start_addr_lo/hi`). Feature thresholds used by the
driver are given in section 10.9.

### 8.1 Signing variants of the firmware files

Some parts run firmware signed with a different key, so every firmware file name of such a device gets a variant suffix before
`.bin`: `_l` for the "alternative" signing and `_p` for a pre-production part (for example `gc_11_7_0_mes_2.bin`,
`gc_11_7_0_mes_2_l.bin`, `gc_11_7_0_mes_2_p.bin`; the same three names exist in linux-firmware for the PFP, ME, MEC, RLC and MES KIQ
images of GC 11.7.0 and 11.7.1). The IMU image is the exception: the driver declares all three names, but linux-firmware ships only
`gc_11_7_0_imu_p.bin` and `gc_11_7_1_imu_p.bin`. On these APUs the IMU file is optional when the PSP loads firmware (the PSP then
loads the IMU micro-code from the system firmware image, IFWI), so a missing `_imu.bin` or `_imu_l.bin` is not an error. The variant is decided once, before any firmware is requested, after the register bases are known, only when the PSP
loads firmware and never on a VF:

1. Only for MP0 (PSP) versions 15.0.0 and 15.0.9. Other PSP versions always use the plain name.
2. Read `MPASP_SMN_C2PMSG_63` (MP0 segment 0, word 0x007F). 0xFFFFFFFF means the register is not reachable: keep the plain names.
3. Bit 6 = alternative signing, bit 28 = pre-production part. Bit 28 set: suffix `_p`. Otherwise bit 6 set: suffix `_l`. Neither:
   no suffix. Both set: the combination is not known; the reference driver then refuses every firmware request (the plain image
   may not work either).

The suffix applies to every image requested through the common request path, so a device in the `_l` or `_p` state needs the whole
set of variant files. In linux-firmware the variant images of GC 11.7.0 have the same common header (header 72 bytes, version 1.0,
IP version field 11.4) as the plain ones and differ in payload size (for MES: 266976 bytes plain and `_p`, 268396 bytes `_l`).


## 9. Memory management

### 9.1 Address spaces

Three kinds of address are in use:

- **Bus (physical) address**: what the device puts on PCIe. System pages are reached through it, and so is the device's own VRAM
  through the BAR 0 window when another device (or the CPU) accesses it.
- **MC address** (memory-controller address, 48 bits): the flat space seen by VM context 0 and by blocks that bypass translation. It
  contains three windows that the driver places:
  - the **VRAM (frame buffer) aperture**, `FB_LOCATION_BASE` to `FB_LOCATION_TOP` (24-bit granularity, set by the BIOS or the
    hypervisor; the driver only reprograms it on a VF);
  - the **GART aperture**, translated by the context-0 page table (a single-level table of PTEs in VRAM);
  - the **AGP aperture**, a linear window onto bus addresses with no table (`AGP_BASE`, `AGP_BOT`, `AGP_TOP`).
  The **system aperture** (`SYSTEM_APERTURE_LOW/HIGH`, 256 KiB granularity, shifted right by 18) is set to cover both the VRAM and the
  AGP windows; accesses outside it but inside no context go to `DEFAULT_ADDR`.
- **GPU virtual address** (per process): translated by the context (VMID) the engine runs under, with a multi-level page table
  (9.3). The space is 48 bits on GC 9 to 12.0 and 57 bits on GC 12.1, with a hole in the middle: addresses from 0x0000800000000000
  to 0xFFFF800000000000 (57-bit: 0x0100000000000000 to 0xFF00000000000000) are invalid, and addresses above the hole are the
  sign-extended upper half. The page table indexes the address after the upper half has been folded down (bits above the space
  removed).

Translating MC to bus address for VRAM: `bus = mc - vram_start + vram_base_offset`, where `vram_base_offset` is the
`MC_VM_FB_OFFSET` register value << 24 (non-zero on APUs, where "VRAM" is carved out of system memory, and on XGMI-connected parts).

### 9.2 Placement of the MC windows

Done once during GMC software init, after the VRAM size is known.

1. **VRAM**: `vram_start` = `FB_LOCATION_BASE` << 24; `vram_end` = start + VRAM size - 1. With XGMI, the start is shifted by the
   physical node index times the per-node segment size so that all nodes of a hive share one MC map.
2. **GART** size: 1 GiB on GC 9.1.0, 9.2.2, 9.3.0, 10.3.1, 10.3.3, 10.3.6 and 10.3.7 (APUs whose display scans out of GART), 512 MiB
   on every other GC 9 to 12 part, plus the size of the SMU firmware's private buffer (a module option can override the total).
   Placement inside the MC space, where `max_mc` = min(MC mask, start of the VA hole - 1) and `size_bf` = space below VRAM
   (`fb_start`), `size_af` = `max_mc + 1 - align_up(fb_end + 1, 4 GiB)`:
   - the size is first limited to `max(size_bf, size_af)`;
   - "high" (GC 11): `gart_start = max_mc - size + 1`;
   - "low" (GMC 6, GC 12): 0 if it fits below VRAM, else `align_up(fb_end, 4 GiB)`;
   - "best fit" (GMC 7, 8, GC 9, 10): 0 when it fits below VRAM and that gap is the smaller one, or when it does not fit above;
     otherwise the "high" position;
   - then `gart_start` is rounded down to 4 GiB (some engines must not see a buffer cross a 4 GiB boundary), `gart_end = start +
     size - 1`.
   When context 0 uses a PDB0 level (hub attached to the CPU over XGMI, 9.11, on GC 9.4.x and 12.1), VRAM of node `n` starts at
   `n * node_segment_size` and the GART starts at the end of the hive's VRAM rounded up to 8 GiB.
3. **AGP**: disabled by default (start 0xFFFFFFFFFFFF, end 0, size 0). Only on request (module option), never on a VF, and on GC 11
   only below 11.5, it is placed in the larger of the two gaps between the VRAM and GART windows (or between them and the ends of
   the MC space), aligned to 16 GiB.
4. Pre-OS frame buffer ("stolen" VRAM at offset 0): on bare metal with display hardware, reserve from VRAM offset 0 the size of the
   frame buffer the video BIOS or firmware left scanning out. On Vega 10, Raven, Renoir and on Apple boards with VRAM at MC 0 the
   reservation is at least 9 MiB (8 MiB VGA emulation plus 1 MiB frame buffer), because a client outside the driver writes the first
   8 MiB on S3 resume; those parts also do not use seamless boot. No reservation is made on a VF, without display hardware, or when
   less than 8 MiB of VRAM would be left. A reservation larger than 9 MiB is split into the first 9 MiB and the rest. The
   reservations are returned only when the driver unloads.
5. Separately, 8 MiB (`AMDGPU_VM_RESERVED_VRAM`) is kept back from the VRAM user buffers may take and from the VRAM size reported to
   user mode, so that page tables can always be allocated; it is an amount, not a fixed range.

DMA addressing limits: the MC itself decodes 48 bits (57 on GC 12.1). The DMA mask the driver sets: 40 bits on GMC 6 to 8; 44 bits on
GC 9 before 9.4.2, GC 10, GC 11 and GC 12.0; 48 bits on GC 9.4.2, 9.4.3, 9.4.4 and 9.5.0; 52 bits on GC 12.1. The PTE address mask is
bits 47:12 except on GC 12.1 (bits 51:12).

What the DMA mask is based on:

- SI (GMC 6): the hardware DMA width is 40 bits. Source: Linux commit 403475be6d8b, whose message states that the SI mask is 40 bits
  and that an earlier 44 was a copy error.
- Aldebaran (GC 9.4.2) and later accelerators: 48-bit physical addressing. Source: Linux commit 24bf9fd19740, whose message states
  that Aldebaran supports 48-bit physical addresses; the 9.4.3, 9.4.4 and 9.5.0 parts inherit the value through the same
  `>= 9.4.2` test.
- GC 9 before 9.4.2, GC 10, 11 and 12.0: the 44-bit mask was carried over unchanged from the first GMC 9 code; no commit message,
  register header or other source states the width of the bus addresses these hubs emit, although their PTE address field (bits
  47:12) and the 48-bit MC space could hold more. Keep 44 bits; whether more works is a hardware test (19).

### 9.3 Page-table levels

On GC 9 and later every context except 0 has a multi-level table. Level names from the leaf up: PTB (page table block), PDB0, PDB1,
PDB2, PDB3.

| Generation | VM size default | Levels | Root | PTB entries ("block size") | Page directory entries |
|------------|-----------------|--------|------|----------------------------|------------------------|
| GMC 6, 7, 8 (SI to VI) | at least 64 GiB, 40-bit space | 2 (one directory, one table) | PDB0 | `1 << block_size`, block_size derived from the VM size | rest of the VM size |
| GC 9.x, 10.x, 11.x, 12.0 | 256 TiB (48-bit) | 4 | PDB2 | 512 | 512 |
| Raven rev >= 2 (GC 9.1/9.2.2 class) with translate-further | 128 TiB + 512 GiB, rounded | 3 | PDB1 | 512 | 512 |
| GC 12.1 | 128 PiB (57-bit), 52-bit physical | 5 | PDB3 | 512 | 512 |

- The shift of level L is `9 * (PDB0_level - L) + block_size` bits (block_size normally 9), i.e. each PDB0 entry covers 2 MiB, each
  PDB1 entry 1 GiB, each PDB2 entry 512 GiB.
- `max_pfn` = VM size in GiB << 18 (the number of 4 KiB pages).
- Context `n` is told its depth (`PAGE_TABLE_DEPTH` = number of levels - 1) and its leaf block size (`PAGE_TABLE_BLOCK_SIZE` =
  block_size - 9) in `CONTEXTn_CNTL` (9.6); with translate-further the values differ (9.5).
- GPU page size is 4 KiB. A PTE may describe a larger contiguous, equally-aligned run through its **fragment** field: fragment `f`
  tells the TLB that `2^f` pages starting at an address aligned to `2^f * 4 KiB` share this mapping.

### 9.4 PTE and PDE formats

Bits common to GC 9, 10 and 11 (64-bit entries):

| Bits | Meaning in a PTE | Meaning in a PDE |
|------|------------------|------------------|
| 0 | VALID | VALID |
| 1 | SYSTEM: address is a bus address (system memory), not VRAM | SYSTEM |
| 2 | SNOOPED: CPU-cache-coherent access | SNOOPED |
| 3 | TMZ: page is in the protected (trusted) region | |
| 4 | EXECUTABLE | |
| 5 | READABLE | |
| 6 | WRITEABLE | |
| 11:7 | FRAGMENT | |
| 47:12 | page address >> 12 (4 KiB aligned) | 47:6: address of the next-level table (the field allows 64-byte alignment; the driver's tables are 4 KiB aligned) |
| 50:48 | MTYPE (GC 10 and 11) | |
| 51 | PRT, the hardware "T" (tiled) bit: partially-resident texture page (9.5) | |
| 53:52 | free for software ("SW") | |
| 54 | | PDE_PTE ("P"): this PDB0 entry is a large-page PTE (2 MiB or larger), not a pointer |
| 55 | LOG ("L"): log the access | |
| 56 | TF ("F"): translate further (9.5) | |
| 58:57 | MTYPE (GC 9) | |
| 58 | NOALLOC: do not allocate in the last-level cache (MALL); GC 10.3 (Sienna Cichlid) and later GC 10 and 11 parts | |
| 63:59 | | BFS: block fragment size of the table the PDE points at |

The PRT bit of GC 9: the GC 9 format comment in the driver lists the "T" bit as bit 52 (and 53 alone as SW, 51 not listed), while the code and the GC 10
and 11 format comments use bit 51. AMD's engineer stated, when GC 9 PRT support was added, that the TILED bit (bit 51) is the real
PRT control on GFX 9 and that it is meant to be used with VALID clear (amd-gfx list, April 2017, "PRT support for gfx9" v2 thread); the bit-52
comment is stale. Use bit 51. Bit 3 ("Z" in the format comments) is the TMZ bit. Before GFX 9 there is no PRT bit in the PTE: the
driver's PRT flag is a reserved bit used as a marker, and GMC 6 to 8 implement PRT through `VM_PRT_CNTL` and the PRT aperture (9.5).

GC 12 (12.0 and 12.1) keeps bits 11:0 and the address field, and changes the upper bits:

| Bits | Meaning in a PTE | Meaning in a PDE |
|------|------------------|------------------|
| 47:12 (51:12 on GC 12.1) | page address >> 12 | 47:6: address of the next-level table (64-byte aligned) |
| 53:52 | free for software ("SW") | |
| 55:54 | MTYPE ("M", 2 bits) | MTYPE ("M") |
| 56 | PRT ("T") | "A" (not set by the driver; meaning not stated in any source) |
| 57 | "G" (not set by the driver; meaning not stated in any source, 19) | reserved |
| 58 | "D": DCC, the page holds compressed data (see [Navi4x.md](Navi4x.md)) | (BFS, bits 62:58) |
| 59 | BUS_ATOMICS (GC 12.1): atomics to this page may be sent over the bus (both format comments, the GC 12.1 one a copy of GC 12.0's, still list 62:59 as reserved; the GC 12.1 code sets it) | |
| 62:58 | | BFS |
| 63 | IS_PTE ("P"): set in every leaf PTE and in a large-page PDB0 entry | PDE_PTE ("P"): this PDB0 entry is a large-page PTE |

Bit 58 on GC 12: the GC 12.0 and 12.1 PTE format comments name bit 58 "D" and the GC 12 format has no MALL no-allocate bit. The
reference driver nevertheless still writes its generic NOALLOC flag (bit 58) when a mapping request asks for NOALLOC on GC 12.0, so
on that hardware such a request marks the page as DCC-compressed. Mesa never sends the NOALLOC request on any generation. A new
driver should not set bit 58 for NOALLOC on GC 12 (reject or ignore the request) and set it only for buffers created with the GFX 12
DCC flag. PDE bit 2 is named "C" in the GC 9 to 12 PDE format comments; the driver writes SNOOPED (bit 2) there.

On GC 12.1 every PDE is written with SNOOPED, and a PDE address outside the 52-bit PTE address mask is refused (entry left invalid).

MTYPE values:

| MTYPE | GC 9 (bits 58:57) | GC 10, 11 (bits 50:48) | GC 12.0 (bits 55:54) | GC 12.1 (bits 55:54) |
|-------|-----:|----------------:|--------:|--------:|
| NC (non-coherent, cached) | 0 | 0 | 0 | 0 |
| WC (write-combined); RW (cached read-write, GC 9.4.x local memory) | 1 | 1 (WC) | | |
| CC (cache-coherent) | 2 | 2 | | |
| RW | | | | 2 |
| UC (uncached) | 3 | 3 | 3 | 3 |

The GC 10/11/12.0 enumeration headers list the 3-bit memory-type field as C_RW_US 0, C_RO_S 2, UC 3, C_RW_S 4, C_RO_US 6 (1, 5, 7
reserved) and the cache-side TCC MTYPE as NC 0, WC 1, CC 2; the driver writes the values NC 0, WC 1, CC 2 and UC 3. GC 12.1 lists NC 0,
RW 2, UC 3 (1 reserved).

How the driver picks it:

- Kernel GART entries and doorbell/MMIO mappings: UC.
- User mappings on GC 10 and 11: the MTYPE the mapping request asks for (default NC); a buffer created COHERENT, EXT_COHERENT or
  UNCACHED is mapped UC whatever the request. NOALLOC (bit 58) from the request.
- GC 12.0: request NC (default) or UC only (any other request gives NC); an UNCACHED buffer is UC. DCC (bit 58) is set for buffers
  created with the GFX 12 DCC flag.
- GC 12.1: request NC, RW or UC. For valid mappings of buffers the locality rule replaces it: UNCACHED gives UC; local VRAM of the same
  device uses the "local" type (RW on AID stepping A1, NC otherwise, overridable), anything else the "remote" type (UC by default,
  overridable to NC); EXT_COHERENT local memory uses the local type only on AID A1 or in single-partition (SPX) mode, otherwise UC.
  SNOOPED is always set, and BUS_ATOMICS is set for local memory or when the root port supports PCIe atomics. Buffers of the "NPA"
  placement get the remote type with SNOOPED | PRT | BUS_ATOMICS and VALID, SYSTEM and EXECUTABLE cleared.
- GC 9.4.x (compute parts) choose per page by locality: local VRAM RW (or CC for EXT_COHERENT), remote VRAM or system memory NC or
  UC depending on coherence flags; see [Vega.md](Vega.md).

Older chips (GMC 6 to 8) use the same low bits (valid, system, snooped, exe, read, write, fragment, address) with a two-level table;
the per-generation documents give the rest.

### 9.5 Translate-further, PRT and the retry encodings

- **Translate-further** (TF) is used on Raven/Picasso with PCI revision >= 2 (GC 9.1.0 and 9.2.2, 3-level table), on GC 9.4.1,
  9.4.2, 9.4.3, 9.4.4 and 9.5.0 (4 levels) and on GC 12.1 (5 levels); not on the other GC 9, 10, 11 or 12.0 parts. Under TF the PDB0
  level is walked as one more level of the table:
  - every PDB1 entry that points to a PDB0 gets BFS 9;
  - a PDB0 entry that points to a PTB gets the TF bit (56) set (GC 9 encoding; GC 12.1 sets only the PDB1 BFS);
  - a PDB0 entry that would be a large-page PTE has PDE_PTE cleared, and if it is not VALID, bit 12 of its address is set (GC 9);
  - the context registers get `PAGE_TABLE_DEPTH` = number of levels - 2 and `PAGE_TABLE_BLOCK_SIZE` = 9 (without TF: levels - 1
    and block_size - 9 = 0);
  - `VM_L2_CNTL3` gets BANK_SELECT 12 and L2_CACHE_BIGK_FRAGMENT_SIZE 9 (without TF: 9 and 6).
- **PRT mapping**: PRT | SNOOPED | LOG | SYSTEM with VALID clear (GC 12: PRT bit 56 | SNOOPED | SYSTEM | IS_PTE, no LOG).
  Behaviour of such a page (a "null PRT" page), as Mesa relies on it (`ac_gpu_info.c`, RADV, libdrm; Mesa sources, not mainline
  Linux):
  - Vector-memory loads (buffer, image, flat/global) return zero and stores are discarded, without a fault. RADV advertises Vulkan
    `sparseResidencyNonResidentStrict` on every generation on this basis. AMD's own user-mode driver PAL agrees for GFX 9 to 12
    (reference tree `pal`: `src/core/hw/gfxip/gfx9/gfx9Chip.h` and `gfx12/gfx12Chip.h` list the "strict null" PRT feature, zeros for
    unmapped tiles; `gfx9Device.cpp` and `gfx12Device.cpp` mark the universal, compute and SDMA engines as able to access unmapped
    PRT pages). PAL states nothing about SMEM or CP DMA on such pages, so the two items below rest on Mesa alone.
  - Scalar-memory (SMEM) loads: GFX 6 to 8 return garbage instead of zero; GFX 10, 11 and 12 raise a VM fault and hang the GPU; only
    GFX 9 returns zero. Exception named by Mesa: the GFX 11.5.6 part ("GFX1156") behaves correctly.
  - CP DMA on GFX 8 and 9 neither reads zero nor discards writes and hangs; GFX 10 and later handle PRT pages.
  - Fiji: rendering (colour-buffer writes) to unmapped parts of a sparse image raises VM faults.
  - Before GFX 9 there is no PRT PTE bit: GMC 6 to 8 get the same behaviour by setting, in `VM_PRT_CNTL`, CB and TC
    DISABLE_READ/WRITE_FAULT_ON_UNMAPPED_ACCESS, L2_CACHE_STORE_INVALID_ENTRIES, L1_TLB_STORE_INVALID_ENTRIES and MASK_PDE0_FAULT, and
    programming the PRT aperture to the user VA range (`gmc_v8_0.c`); the driver warns that VM faults are then disabled.
  Mesa's work-around on the affected generations: user mode splits its VA range in two halves selected by one address bit (the
  highest bit that differs between the start and end of the range, reported by libdrm as `address_prt_wa_control_bit`). Ordinary
  buffers live in the "low" half (bit clear). A sparse buffer that SMEM may read is placed in the "high" half and given a mirror in
  the low half at the same address with the bit cleared; the mirror carries the same bindings, except that every unbound page is
  mapped to a zero-filled 8 MiB VRAM buffer (read-only, or a writable one for Fiji colour buffers) instead of being left PRT. Shader
  SMEM loads and uniform-buffer descriptors (and Fiji colour-buffer addresses) clear the control bit so that they read the mirror.
- **No-retry entry** for addresses the driver wants to fail fast while retry faults are on (a leaf PTE with address 0): VALID |
  SYSTEM | PRT on GC 9 and GC 11 (also GMC 7/8); SYSTEM | SNOOPED on GC 12; on GC 10 the entry carries no flag bits at all (the
  driver's generic marker EXECUTABLE | PDE_PTE | TF is replaced by the per-generation combination when a PTB entry is written,
  because that marker does not work with translate-further).
- **Retry-fault resolution** (9.9): for a compute process the faulting page gets the no-retry entry above, so the next access raises
  a normal (non-retry) fault. For a graphics process the page is pointed at the dummy page with VALID | SNOOPED | SYSTEM | EXECUTABLE |
  READABLE | WRITEABLE when the "never stop on faults" option is set, otherwise at address 0 with VALID | SNOOPED | SYSTEM (the
  hardware keeps retrying silently). Only that one 4 KiB entry is written (immediately, through the page-table update path), then
  the page directories above it are updated.

### 9.6 VM hub hardware init

Both hubs (GFXHUB in GC, MMHUB) are programmed the same way; register offsets per hub version are in
[AmdgpuCore.Registers.md](AmdgpuCore.Registers.md). The sequence below is for the GC 11 / MMHUB 3 generation; older hubs use the same
fields under `MC_VM_*` / `VM_*` names.

1. On a VF only: write `FB_LOCATION_BASE` / `FB_LOCATION_TOP` (MC >> 24).
2. Context 0 (GART):
   - `CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` = the PDE value of the GART table (its MC address with VALID set);
   - `CONTEXT0_PAGE_TABLE_START_ADDR` = gart_start >> 12 (HI32: >> 44); `..._END_ADDR` = gart_end >> 12 (>> 44).
3. System aperture:
   - `MC_VM_AGP_BASE` = 0, `MC_VM_AGP_BOT` = agp_start >> 24, `MC_VM_AGP_TOP` = agp_end >> 24;
   - `MC_VM_SYSTEM_APERTURE_LOW_ADDR` = min(fb_start, agp_start) >> 18, `..._HIGH_ADDR` = max(fb_end, agp_end) >> 18;
   - `MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB/MSB` = bus address of the scratch page >> 12 / >> 44;
   - `VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32/HI32` = bus address of the dummy page >> 12 / >> 44;
   - `VM_L2_PROTECTION_FAULT_CNTL2`: ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY = 1, ENABLE_RETRY_FAULT_INTERRUPT = 1.
4. L1 TLB (`MC_VM_MX_L1_TLB_CNTL`): ENABLE_L1_TLB = 1, SYSTEM_ACCESS_MODE = 3, ENABLE_ADVANCED_DRIVER_MODEL = 1,
   SYSTEM_APERTURE_UNMAPPED_ACCESS = 0, ECO_BITS = 0, MTYPE = UC.
5. L2 cache:
   - `VM_L2_CNTL`: ENABLE_L2_CACHE = 1, ENABLE_L2_FRAGMENT_PROCESSING = 0, ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY = 1,
     L2_PDE0_CACHE_TAG_GENERATION_MODE = 0, PDE_FAULT_CLASSIFICATION = 0, CONTEXT1_IDENTITY_ACCESS_MODE = 1,
     IDENTITY_MODE_FRAGMENT_SIZE = 0;
   - `VM_L2_CNTL2`: INVALIDATE_ALL_L1_TLBS = 1, INVALIDATE_L2_CACHE = 1;
   - `VM_L2_CNTL3`: from its reset value, BANK_SELECT and L2_CACHE_BIGK_FRAGMENT_SIZE as in 9.5;
   - `VM_L2_CNTL4`: VMC_TAP_PDE_REQUEST_PHYSICAL = 0, VMC_TAP_PTE_REQUEST_PHYSICAL = 0 (both 1 when the hub is attached to the
     CPU over XGMI, 9.11, where page tables are fetched by physical address);
   - `VM_L2_CNTL5`: L2_CACHE_SMALLK_FRAGMENT_SIZE = 0.
6. `VM_CONTEXT0_CNTL`: ENABLE_CONTEXT = 1, PAGE_TABLE_DEPTH = 0, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT = 0.
7. Identity aperture off: `VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32/HI32` = 0xFFFFFFFF / 0xF, `..._HIGH_ADDR_*` = 0,
   `VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_*` = 0.
8. Contexts 1 to 15 (`VM_CONTEXTn_CNTL`): ENABLE_CONTEXT = 1, PAGE_TABLE_DEPTH = number of levels - 1 (levels - 2 with TF), every
   `*_PROTECTION_FAULT_ENABLE_DEFAULT` = 1 (range, DUMMY_PAGE, PDE0, VALID, READ, WRITE, EXECUTE), PAGE_TABLE_BLOCK_SIZE =
   block_size - 9 (9 with TF), RETRY_PERMISSION_OR_INVALID_PAGE_FAULT = retry faults enabled (9.10). `CONTEXTn_PAGE_TABLE_START_ADDR` = 0,
   `..._END_ADDR` = max_pfn - 1. The page-table base of contexts 1 to 15 is written per submission (9.7), not here.
   Register strides: CNTL registers 1 apart per context, address registers 2 apart; invalidation engines REQ/ACK 1 apart, address
   registers 2 apart.
9. Every invalidation engine (0 to 17): `VM_INVALIDATE_ENGn_ADDR_RANGE_LO32` = 0xFFFFFFFF, `..._HI32` = 0x1F (whole space).
10. Fault behaviour (`VM_L2_PROTECTION_FAULT_CNTL`): every *_PROTECTION_FAULT_ENABLE_DEFAULT and the range/PDE fault defaults set to
    the chosen value (1 normally), and the CRASH_ON_NO_RETRY_FAULT / CRASH_ON_RETRY_FAULT bits to its inverse. On GFXHUB also set
    `CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE` = 1 so that the CP does not halt on a translation error.
11. After both hubs: HDP flush (6.9), then a TLB flush of VMID 0 on every hub (9.7).

On a VF the MMHUB contexts are left to the host (only the GART context is set). Disabling a hub writes 0 to every `CONTEXTn_CNTL`,
clears ENABLE_L1_TLB and ENABLE_L2_CACHE, and writes `VM_L2_CNTL3` = 0.

### 9.7 TLB invalidation

Each hub has 18 invalidation engines. An engine is a request/acknowledge register pair plus an optional semaphore:

- `VM_INVALIDATE_ENGn_REQ`: PER_VMID_INVALIDATE_REQ = `1 << vmid` (bits 15:0), FLUSH_TYPE (0 legacy, 1 lightweight, 2 heavyweight),
  INVALIDATE_L2_PTES, INVALIDATE_L2_PDE0, INVALIDATE_L2_PDE1, INVALIDATE_L2_PDE2, INVALIDATE_L1_PTES all 1.
- `VM_INVALIDATE_ENGn_ACK`: bit `vmid` sets when the flush is done.
- `VM_INVALIDATE_ENGn_SEM`: reading it returns 1 in bit 0 when the semaphore was acquired; writing 0 releases it.

Engine assignment: engine 17 is the driver's own (GART flushes from the CPU). Engines 2 and 3 belong to firmware and are never
assigned. With MES, engine 5 (GFXHUB) is reserved for the MES, engine 6 additionally with the unified MES, and MMHUB engine 3 for the
UMSCH (multimedia scheduler). The remaining engines of the mask 0x1FFF3 are handed to the rings in order (one per ring; the SDMA
page ring shares its SDMA engine's, JPEG decode rings share one).

**CPU flush** (no firmware help):

1. On MMHUB, and not on a VF: poll `SEM` until bit 0 reads 1 (up to the usec timeout, 100 ms). The semaphore avoids losing the flush
   when the hub is power-gated meanwhile. On GC 9 both MMHUB instances take it, except on GC 9.4.2, multi-AID parts (9.4.3, 9.4.4,
   9.5.0) and Picasso (but Raven 2 does take it); GC 10, 11 and 12 take it on MMHUB 0 only. GFXHUB never takes it.
2. Write REQ.
3. Poll ACK until bit `vmid` is set.
4. Write SEM = 0 (if it was taken).
5. On MMHUB of some versions also request the private invalidation (bit 25 of `VM_L2_BANK_SELECT_RESERVED_CID2`).

When the KIQ or the MES is running, the CPU instead asks the firmware to "write REQ, then wait for ACK" (the MES `MISC` command or a
KIQ `WAIT_REG_MEM` with operation "write then wait", 10.5), so that the request is not lost under GFXOFF.

**Ring flush** (emitted at the start of a submission that switches page table, 10.4):

1. If the semaphore is used: `WAIT_REG_MEM` on the SEM register for 1.
2. Write `CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32/HI32` of the job's VMID with the root PDE.
3. Write REQ and wait for the ACK bit (one "write then wait" packet).
4. Release the semaphore.
5. On the GFX ring add `PFP_SYNC_ME` so the prefetch parser does not run ahead with stale translations.
6. Write the PASID of the job into the IH VMID lookup (`IH_VMID_n_LUT` for GFXHUB, `IH_VMID_n_LUT_MM` for MMHUB) so that fault
   interrupts carry the PASID.

**Flush by PASID** (when a process's mapping changes and the VMID is not known): KIQ `INVALIDATE_TLBS` with DST_SEL 1 (both hubs),
or the MES equivalent. A firmware register wait is given 5 ms, then retried in 5 ms sleeps up to 1000 times.

Errata: GC 9.4.0 with XGMI, and GC 9.4.3, 9.4.4 and 9.5.0, need an extra heavyweight (type 2) flush after the requested one. On
Navi 1x (GFXHUB 2.0) an SDMA-issued invalidation can be lost; the driver flushes GART through an SDMA job instead (16).

### 9.8 VMIDs

- VMID 0: kernel (GART only).
- VMIDs 1 to `first_kfd_vmid - 1`: graphics contexts, assigned per submission by the kernel (a job keeps its VMID while its page
  table and the flushed state stay valid; otherwise a flush is emitted).
- `first_kfd_vmid` to 15: compute (KFD) processes and MES user queues on GFXHUB. `first_kfd_vmid` is 8 normally; 3 on GC 9.4.1,
  9.4.2, the multi-die GC 9.4.3/9.4.4/9.5.0 parts and GC 12.1; 1 when the kernel queues are disabled (all work through the MES; on
  GC 9 only when GFX, JPEG and VCN kernel queues are all disabled and SDMA has no kernel submission). On GC 12.1 VMID 15 is kept for
  the "NPA" mappings and removed from the MMHUB pool. The MMHUB user-queue pool is VMIDs 8 to 15 (mask 0xFF00).
- A user may ask for a reserved VMID (`AMDGPU_VM_OP_RESERVE_VMID`, for SPM/debug).

### 9.9 Faults

A translation fault raises an interrupt from client VMC (MMHUB) or UTCL2 (GFXHUB), source 0 (IDs in
[AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md)). Payload:

| Field | Content |
|-------|---------|
| src_data0 | fault address bits 43:12 |
| src_data1 bits 3:0 | fault address bits 47:44 (GC 12.1: bits 12:0 give address bits 56:44) |
| src_data1 | 0x80 retry fault, 0x40 read, 0x20 write, 0x10 execute (GC 12.1: 0x400000, 0x200000, 0x100000 for read, write, execute; a retry fault there arrives as its own source ID 1, `UTCL2_RETRY`, instead of the 0x80 flag) |
| src_data2 bits 9:0 | retry-CAM index (when the IH has a retry CAM; GC 12.1: src_data3 bits 9:0) |
| vmid, vmid_src, pasid | from the IV header (14.2) |

Handling a non-retry fault: read `VM_L2_PROTECTION_FAULT_STATUS` (on GFXHUB issue a dummy read first so that the status register has
been updated), decode it, then set bit 0 (CLEAR_PROTECTION_FAULT_STATUS_ADDR) of `VM_L2_PROTECTION_FAULT_CNTL` to unlock the status for
the next fault. Status fields: MORE_FAULTS, WALKER_ERROR, PERMISSION_FAULTS,
MAPPING_ERROR, CID (client ID), RW, ATOMIC, VMID, VF, VFID, PRT. GFXHUB 3.0 client IDs: 0 CB/DB, 2 GE1, 3 GE2, 4 CPF, 5 CPC, 6 CPG,
7 RLC, 8 TCP, 9 SQC instruction, 10 SQC data, 11 SQG, 13 SDMA0, 14 SDMA1, 15 GCR, 16 SDMA2, 17 SDMA3.

Retry faults (used for demand paging of compute memory): the engine replays the access until the page is valid. They are routed to
IH ring 1 (or a software ring) so that ring 0 is not flooded (14.3). A fault filter (256 entries, hashed by address and PASID,
entries expire after 5000 IH timestamp ticks) drops duplicates. With a retry CAM, after the page has been handled the CAM index is
written to the retry-CAM doorbell (14.3) so that the hardware can raise the next fault for that address. The full handling order,
including the SVM page restore of a compute process, is in 9.12.

### 9.10 Retry faults, TMZ and reserved virtual addresses

- Retry faults are disabled by default (`noretry` = 1) on GC 9.0.1, 9.4.0 to 9.4.4, 9.5.0 and on GC 10.1 and later (enabled by
  default on GC 9.1.0, 9.2.1, 9.2.2 and 9.3.0); always disabled on a VF whose host does not allow XNACK, and on GC 12.1 whatever is
  requested.
- TMZ (secure memory) is on by default on GC 9.1.0, 9.2.2, 9.3.0, 10.3.7 and 11.0.1; available but off by default ("experimental")
  on GC 10.1.10, 10.1.1, 10.1.2, 10.1.3, 10.3.0 to 10.3.6, 11.0.4, 11.5.0 to 11.5.4, 11.5.6, 11.7.0 and 11.7.1; not supported on the
  other parts.
- Each process VM reserves, from the top of the lower half of the address space downward: a 2 MiB context-save area (CSA, for
  mid-command-buffer preemption), a 2 MiB "seq64" area (64-bit fence slots of user queues, 10.11), a 64 KiB trap-handler area.
  The bottom 64 KiB of the address space is reserved too (null pointer).

### 9.11 Hub attached to the CPU over XGMI

On parts whose VRAM is CPU-addressable over XGMI (GC 9.4.x accelerator class), context 0 uses a PDB0 level as well: the first `n`
PDB0 entries are large-page PTEs covering all of the hive's VRAM (each covers `2^block << 21` bytes) with UC | VALID | READ | WRITE |
SNOOPED | FRAGMENT(block + 9) | PDE_PTE; the next entry points to the GART PTB with VALID | SNOOPED and BFS 0.

### 9.12 Demand paging: the retry-fault path end to end

With retry faults enabled for a context (9.10, `CONTEXTn_CNTL.RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 1), an access to an invalid
PTE does not fail: the UTCL2 raises a fault interrupt with the retry bit (src_data1 bit 7, 9.9) and keeps replaying the access. The
driver must then either make the page valid or turn the fault into a non-retry fault. Order of handling for every VMC/UTCL2 fault
interrupt (GC 9 to 12):

1. Decode address (src_data0 << 12 | (src_data1 & 0xF) << 44; GC 12.1: (src_data1 & 0x1FFF) << 44), hub (client VMC = MMHUB0,
   VMC1 = MMHUB1, UTCL2 = GFXHUB of the XCC given by the IV node ID; GC 12.1: MMHUB instance node ID / 8), write flag, retry flag
   (src_data1 bit 7; GC 12.1: source ID 1) and, with a retry CAM, the CAM index (src_data2 bits 9:0; GC 12.1: src_data3 bits 9:0,
   both in the GMC handler and in the KFD fast path).
2. **Retry fault, retry CAM present** (14.3): if the entry came from IH ring 0, copy the 8-dword IV into the software IH ring and
   process it later from a worker (the fault handler sleeps; ring 0 must not wait). Otherwise resolve it (step 4), then write the CAM
   index to the retry-CAM doorbell, whatever the result, so the hardware can raise the next fault for that address.
3. **Retry fault, no CAM**: unless the entry came from the software ring, run the fault filter: drop the fault if its IH timestamp is
   older than the last processed timestamp of that ring, or if the 256-entry filter (key = `address << 4 | PASID`, hashed into 256
   buckets) already holds the key with a timestamp within the last 5000 ticks and the entry has not been expired; the fault is also
   dropped when the 256-entry fault ring is full, i.e. the entry about to be overwritten is itself younger than 5000 ticks. Then, if it came
   from ring 0, delegate it to the software ring as above; otherwise resolve it.
4. **Resolve** (`handle_fault`): find the VM by PASID. For a compute VM, ask the SVM layer to restore the page (below); on success
   the fault is consumed. If that fails, or for a graphics VM, write the single 4 KiB PTE of 9.5 ("retry-fault resolution": the
   no-retry entry for compute, the dummy page or the silent-retry entry for graphics) through the normal page-table update (9.5),
   so the replayed access completes or fails as a non-retry fault.
5. If the fault was not consumed (and for every non-retry fault), on GC 9 and GC 12.1 a fast path runs for entries from the software
   ring or IH ring 1: the first fault of a KFD process sets a "has faulted" flag and goes on to be reported; later ones of the same
   process are dropped (with a CAM, the CAM index is written so the hardware stops replaying), unless a debugger has enabled traps
   on the process. GC 10, 11 and 12.0 report every such fault. The fault status register of 9.9 is then read and cleared and the
   IV is passed to the compute side, which for a compute process evicts all its queues on that GPU and sets every memory-exception
   event of the process with the fault data (17.2.5), or raises `EC_DEVICE_MEMORY_VIOLATION` to an attached debugger. On GC 9.4.2,
   9.4.3, 9.4.4 and 9.5.0 the process's queues are first cleaned (GPR cleaner). The reported data: VA = the IV's page number
   (dwords 4 and 5 bits 3:0) << 12; NotPresent = ring-ID field bit 3 (0x08) set; ReadOnly = ring-ID bit 5 (0x20, write) set;
   NoExecute never set. The module option `no_queue_eviction_on_vm_fault` = 1 keeps VMC/UTCL2 faults away from the compute side.

SVM restore of one faulting page (`svm_range_restore_pages`), for a compute process with XNACK enabled (17.2.6):

1. Drop the fault (as handled) if the process is draining faults, or if the fault's IH timestamp is not after the per-GPU
   "checkpoint" timestamp taken when ranges were last unmapped (stale fault); if no process owns the PASID, drop it too.
2. Find the SVM range containing the address. If none exists, create an "unregistered" range covering the CPU mapping (VMA) around
   the address, with default attributes, under the process's mmap write lock.
3. If the range is marked to skip recovery (being unmapped or migrated), expire the filter entry (below) and return. If the range was
   validated less than 2 ms ago, treat the fault as a duplicate.
4. The CPU VMA must still exist (else the fault is stale and dropped) and must allow the access: read permission, plus write
   permission for a write fault; otherwise the fault fails with "permission".
5. Choose where the page should live: system memory on APUs that prefer GTT; else the preferred location if it is this GPU, system
   memory or a GPU in the same XGMI hive; else this GPU if the range has ACCESS for it; else, if it has ACCESS_IN_PLACE, its current
   location (system memory if it is there or on a GPU outside the hive); otherwise the access is refused.
6. Migrate the aligned block around the address (2^granularity pages, default granularity 9 = 2 MiB, clipped to the range) to that
   location: to VRAM through SDMA copies (falling back to system memory if VRAM migration fails), or back to system memory. Then
   validate and map the block into the GPU page tables, with the TLB flush of 9.7.
7. Emit the SMI page-fault start/end and migration events (17.2.7). A fault that must be retried later (`-EAGAIN`) expires its
   filter entry: the entry gets an expiry timestamp equal to the IH ring's last written timestamp, so the next fault for the
   address after that point passes the filter.

## 10. Command submission

### 10.1 Rings

A ring is a power-of-two buffer of 32-bit words in GART memory (page aligned), plus a read pointer the engine maintains and a write
pointer the driver maintains.

- Size: `roundup_pow2(max_dw_per_submission * 4 * hw_submissions)`; `hw_submissions` (jobs in flight per ring) is 2 by default,
  256 for the KIQ and for the SDMA page ring, 8 for the MES ring.
- Maximum IBs per submission: 192 on GFX, 125 on compute, 16 on JPEG, 49 on the other engines.
- Each ring takes write-back slots (10.2) for: the read-pointer copy the engine writes, the write-pointer shadow the engine reads
  when it is woken by a doorbell, the fence sequence number, the trailing fence (preemption), and the conditional-execute word
  (initialised to 1).
- The ring is padded with the engine's NOP after each submission so that the write pointer lands on `align_mask + 1` words (GFX and
  compute: 256 words, SDMA: 16 words, MES: 2 words). The PM4 padding NOP is a type-3 NOP whose count field is 0x3FFF ("skip to the
  next packet header"), the SDMA NOP carries the count of following NOP words.
- Commit: write memory barrier, then publish the write pointer.
  - GC 11 GFX ring: 64-bit write pointer, stored in the write-pointer shadow and written to the doorbell; without a doorbell, to
    `CP_RB0_WPTR` / `CP_RB0_WPTR_HI`. The read pointer is 32 bits.
  - Compute rings always use the doorbell (the MQD points at the shadow).
  - SDMA: pointers in bytes (word index << 2), doorbell or `SDMAn_QUEUE0_RB_WPTR`.

### 10.2 Write-back memory

One GART page set of 1024 slots of 32 bytes (8 dwords) each. A slot is identified by its dword offset (slot index << 3); the engine
writes to `wb_gpu_addr + 4 * offset` and the CPU reads `wb_cpu[offset]`. Slots hold ring pointers, fence values and the results of
register reads done through a ring (`COPY_DATA` from a register to memory with write confirm).

### 10.3 PM4 packet header

| Type | Bits 31:30 | Layout |
|------|-----------:|--------|
| 0 | 0 | bits 29:16 count (data words - 1), bits 15:0 first register; the data words go to consecutive registers (pre-GC 9 use) |
| 2 | 2 | 0x80000000: one-word filler (SI-era) |
| 3 | 3 | bits 29:16 count (words after the header - 1), bits 15:8 opcode, bit 1 shader type (1 = compute), bit 0 predicate |

Type-3 register-setting packets take an offset relative to their range:

| Packet | Register range (dword index) |
|--------|------------------------------|
| SET_CONFIG_REG | 0x2000 to 0x2BFF |
| SET_SH_REG | 0x2C00 to 0x2FFF |
| SET_CONTEXT_REG | 0xA000 to 0xA3FF |
| SET_UCONFIG_REG | 0xC000 to 0xC3FF |

Opcodes and control-word fields: [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md).

### 10.4 A kernel-queue submission

What the kernel writes to a GFX or compute ring for one job, in order (each step only if it applies):

1. Reserve `frame_size + number_of_IBs * ib_size` words.
2. VM part: wait for the previous job's fence if the VMID changes (pipeline sync: `WAIT_REG_MEM` on the ring's fence slot, equal to
   the last sequence, poll interval 4); VM flush (9.7); write the PASID lookup; a fence for the VM flush.
3. Pipeline sync, SPM VMID, GDS switch, memory sync (cache invalidation request), GFX shadow setup (GC 11), conditional execute
   (`COND_EXEC` on the cond-exec slot, with the skip count patched in at step 11).
4. HDP flush (only if the IBs might read CPU-written VRAM).
5. `CONTEXT_CONTROL` (GFX ring): first word 0x80000000 with, on a context switch, 0x8001 | 0x01000000 | 0x10002 added; second word 0.
6. `FRAME_CONTROL` start (bit 0 = TMZ, bits 31:28 command 0 = start) on GFX rings that use it.
7. The IBs: `INDIRECT_BUFFER` (count 2): IB address low (dword aligned), high, control word. Control word layout (GC 11 and 12, from
   Mesa's packet database `src/amd/packets/cp_pm4_table_data_gfx11.json`):

   | Bits | GFX ring (PFP) | Compute ring (MEC) |
   |------|----------------|--------------------|
   | 19:0 | IB_SIZE in dwords | IB_SIZE in dwords |
   | 20 | CHAIN | CHAIN |
   | 21 | PRE_ENA (preemptible) | |
   | 22 | INHERIT_VMID | |
   | 23 | | VALID (must be 1) |
   | 27:24 | VMID | VMID |
   | 29:28 | CACHE_POLICY (GC 11) | CACHE_POLICY (GC 11) |
   | 30 | PRE_RESUME (resubmitted after preemption) | INHERIT_VMID |
   | 31 | PRIV | PRIV |

   The kernel writes length | VMID << 24 | VALID (compute) | PRE_ENA | PRE_RESUME as applicable.
8. `FRAME_CONTROL` end (command 1).
9. HDP invalidate.
10. The user fence if the submission has one (64-bit, write-back only, no interrupt), then the ring fence (with interrupt, 10.5).
11. Patch the conditional execute skip count.
12. Switch buffer (GFX rings that have one), then commit (10.1).

On a compute ring a submission that requests it resets `GDS_COMPUTE_MAX_WAVE_ID` first.

### 10.5 Packets the kernel emits

**`WAIT_REG_MEM`** (count 5): word 1: FUNCTION (bits 2:0; 3 = equal), MEM_SPACE (bit 4; 0 register, 1 memory), OPERATION (bits 7:6;
0 wait, 1 write then wait), ENGINE (bit 8; 0 ME, 1 PFP); then address/register 0, address high/register 1, reference, mask,
poll interval (0x20 for register polls, 4 for fence polls). "Write then wait" writes the reference to register 0 and waits on
register 1 (used for HDP flush: `GPU_HDP_FLUSH_REQ` / `GPU_HDP_FLUSH_DONE` with reference = mask = the client's bit, and for TLB
invalidation REQ/ACK).

**`WRITE_DATA`** (register write): word 1: DST_SEL (bits 11:8; 0 register, 5 memory), ADDR_INCR (bit 16; 1 = do not increment),
WR_CONFIRM (bit 20), ENGINE_SEL (bits 31:30; 1 = PFP on the GFX ring); then register, 0, value.

**`COPY_DATA`** (register read into a write-back slot): source select 0 (register), destination 5 (memory), write confirm.

**`RELEASE_MEM`** (the ring fence, GC 10 to 12; 7 words after the header):

| Word | Content |
|------|---------|
| 1 | EVENT_TYPE (bits 5:0) = 0x14 (CACHE_FLUSH_AND_INV_TS_EVENT), EVENT_INDEX (bits 11:8) = 5, GLM_WB (bit 12), GLM_INV (bit 13), GL2_WB (bit 21), GCR_SEQ (bit 22), CACHE_POLICY (bits 26:25) = 3; GC 12 omits GLM_WB and GLM_INV. Kernel fence word 1 on GC 11: 0x06603514 (GC 12: 0x06603514 & ~0x3000 = 0x06600514) |
| 2 | DATA_SEL (bits 31:29: 1 = 32-bit value, 2 = 64-bit value), INT_SEL (bits 26:24: 2 = interrupt after the write is confirmed, 0 = no interrupt), DST_SEL (bits 17:16) |
| 3, 4 | fence address low, high |
| 5, 6 | sequence low, high |
| 7 | 0 |

On GC 9 the cache-action bits differ: EOP_TCL1_ACTION_EN (bit 16) | TC_ACTION_EN (bit 17) | TC_WB_ACTION_EN (bit 15) plus the
event, or TC_NC_ACTION_EN (bit 19) | TC_WB_ACTION_EN for a write-back-only fence; EXECUTE (bit 28) for an exec fence. The fence
interrupt arrives as the CP end-of-pipe interrupt (14.4).

**KIQ fence**: `WRITE_DATA` of the sequence to memory, then, for an interrupting fence, a `WRITE_DATA` of 0x20000000 to
`CPC_INT_STATUS` (raises the generic-interrupt source 178).

### 10.6 Fences, timeouts and the scheduler

- Every ring has a 32-bit sequence number. A job's fence is the value written by its last packet; the driver keeps
  `2 * hw_submissions` fence slots indexed by `seq & (2 * hw_submissions - 1)`.
- Completion is detected by the end-of-pipe interrupt or, as a fallback, a timer (every 500 ms) that reads the fence slot.
- Fence emission flags: 64-bit value (1), interrupt (2), write-back only / no cache invalidate (4), exec (8).
- Job timeout: 2000 ms on every engine type by default (configurable per type: GFX, compute, SDMA, video; 0 keeps the default, a
  negative value disables the timeout).

### 10.7 KIQ packets (GC 9, 10 and the GC 11/12 parts without the unified MES)

The KIQ is a compute queue that only the kernel uses; it maps and unmaps the other hardware queues.

- **`SET_RESOURCES`** (count 6): word 1 VMID_MASK (bits 15:0) 0, UNMAP_LATENCY (from bit 16) 0xA (about one second), QUEUE_TYPE
  (from bit 29) 0 (KIQ); words 2, 3: queue mask low
  and high, bit = `mec * 32 + pipe * 8 + queue` for each queue the kernel owns (all ones when the MES maps the kernel queues and
  the KIQ is still used for SET_RESOURCES); words 4, 5: cleaner-shader address >> 8 (low, high); words 6, 7: 0 (OAC mask, GDS heap
  base and size).
- **`MAP_QUEUES`** (count 5): word 1 QUEUE_SEL (from bit 4) 0, VMID (from bit 8) 0, QUEUE (from bit 13), PIPE (from bit 16), ME
  (from bit 18; GFX 0, compute 1, MES 2), QUEUE_TYPE (from bit 21) 0, ALLOC_FORMAT (from bit 24) 0, ENGINE_SEL (from bit 26; compute
  0, GFX 4, MES 5), NUM_QUEUES (from bit 29) 1; word 2 doorbell offset (32-bit slot index) << 2; words 3, 4 MQD address; words 5, 6
  write-pointer shadow address. Exact field widths: [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md).
- **`UNMAP_QUEUES`** (count 4): ACTION (0 preempt, 1 reset, 2 disable process, 3 preempt without unmapping, with fence address and
  value), doorbell offset, and the fence address and value for action 3.
- **`QUERY_STATUS`** (count 5): COMMAND 2, doorbell offset, engine select, fence address, fence value (confirms the KIQ processed
  everything before it).

Field positions of every packet: [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md). MQD layouts per generation are in the per-generation
documents.

### 10.8 SDMA

SDMA packets have a different header: bits 7:0 opcode, bits 15:8 sub-opcode, bits 31:16 packet-specific. SDMA 6 opcodes: NOP 0,
COPY 1, WRITE 2, INDIRECT 4, FENCE 5, TRAP 6, SEMAPHORE 7, POLL_REGMEM 8, COND_EXE 9, ATOMIC 10, CONST_FILL 11, PTEPDE 12, TIMESTAMP
13, SRBM_WRITE 14, PRE_EXE 15, GPUVM_INV 16, GCR_REQ 17. Layouts for each SDMA version: [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md).

- **IB**: pad with NOPs so that the 6-word `INDIRECT` packet ends on an 8-word boundary (`(2 - wptr) & 7` NOPs); IB address 32-byte
  aligned; words: header (with VMID), address low, high, length in dwords, CSA address low, high.
- **Fence**: `FENCE` with MTYPE UC (3), address, low 32 bits of the sequence; for a 64-bit fence a second `FENCE` at address + 4
  with the high half; then `TRAP` (interrupt context 0) for an interrupting fence.
- **HDP flush**: `POLL_REGMEM` with HDP_FLUSH = 1, FUNC 3 (equal): done register << 2, request register << 2, reference = mask = the
  SDMA engine's bit in the HDP flush mask, then retry count 0xFFF and interval 10.
- **Pipeline sync**: `POLL_REGMEM` on the fence slot (memory), interval 4.
- **Register write**: `SRBM_WRITE` with byte enable 0xF.
- **VM flush**: register writes of the page-table base, then the invalidation packet (`POLL_REGMEM` sub-opcode 4, VM_INVALIDATION)
  with GFX engine = the ring's invalidation engine, MM engine 0x1F (none), the REQ value, address range low 0xFFFFFFFF, and
  ACK mask `1 << vmid` with range high 0x1F.
- **Test**: a `WRITE` (linear, one dword) of 0xDEADBEEF to a write-back slot preset to 0xCAFEDEAD (10.10).

### 10.9 MES (GC 11 and later)

The MES is a firmware scheduler on its own micro engine: the kernel hands it queues (by MQD address and doorbell) and it maps them
onto the hardware queue slots, time-slicing by priority (levels 0 low to 4 real-time). The kernel talks to it through its own ring
of 64-dword command frames, each answered by writing a fence value to memory.

- Frame layouts and enumerations: [AmdgpuCore.Mes.md](AmdgpuCore.Mes.md).
- Submission protocol, `SET_HW_RESOURCES` fields, `ADD_QUEUE` / `REMOVE_QUEUE` / `RESET` / `SUSPEND`: [Navi3x.md](Navi3x.md)
  section 10.2; bring-up: [Navi3x.md](Navi3x.md) section 7.5. MES 12 differences (unified MES, two pipes, KIQ replaced):
  [Navi4x.md](Navi4x.md) sections 7.4, 8.6, 10.4 and 10.5.
- Ring: alignment 2 words, NOP is 0. Command timeout 2.1 s (on a VF 9 s: up to 15 other VFs may each hold the engine for about
  600 ms; 100 times longer under emulation).
- Feature thresholds on the scheduler version (bits 11:0 of the version word, section 8):
  - MES 11 (GC 11): mapping kernel queues through the MES from 0x47; `SET_HW_RESOURCES_1` from 0x52; `REMOVE_QUEUE.
    remove_queue_after_reset` from 0x60; suspend/resume of all gangs and the `CHANGE_CONFIG` misc command from 0x63;
    `NOTIFY_WORK_ON_UNMAPPED_QUEUE` from 0x70; per-queue reset by the MES from 0x8C.
  - MES 12 (GC 12.0): `remove_queue_after_reset` from 0x5A; suspend/resume of all gangs always; per-queue reset by the MES from 0x8D.
  - GC 12.1: per-queue reset by the MES from 0x7B; suspending all SDMA gangs together with the others from 0x71.
  - API version (bits 23:12) 2 or above (MES 11): `ADD_QUEUE.wptr_addr` is the MC (GART) address of the write-pointer shadow, not
    the process virtual address. API version 14 or above: the shader-debugger command carries the trap-enable flag.
- Per queue the kernel allocates a 4 KiB gang context, per process a 4 KiB process context (firmware that keeps them internally
  takes array indices instead: up to 128 processes, 512 gangs). MQD buffers are sized `(mqd_size + 32)` rounded up to a page.

`SET_HW_RESOURCES_1` (opcode 19), every field (layouts in [AmdgpuCore.Mes.md](AmdgpuCore.Mes.md); header, `api_status` and
`timestamp` as in every frame):

MES 11 (GC 11, scheduler firmware >= 0x52; packed layout, `api_status` at 0x04):

| Offset | Field | Value written |
|-------:|-------|---------------|
| 0x1C bit 0 | `enable_mes_info_ctx` | 1 |
| 0x20, 64 bits | `mes_info_ctx_mc_addr` | under SR-IOV with the host's "MES info" feature (bit 8 of the host feature flags): resource page + 4 KiB; else 0 |
| 0x28, 32 bits | `mes_info_ctx_size` | in that case 128 pages (512 KiB); else 0 |
| 0x2C, 64 bits | `reserved1` | 0 |
| 0x34, 64 bits | `cleaner_shader_fence_mc_addr` | GPU address of the resource page |

MES 12 (GC 12.0 and 12.1; `api_status` at 0x08):

| Offset | Field | GC 12.0 | GC 12.1 |
|-------:|-------|---------|---------|
| 0x20 bit 0 | `enable_mes_debug_ctx` | 0 (never set) | 0 |
| 0x20 bit 1 | `mes_coop_mode` | 0 | 1 in cooperative mode (below) |
| 0x28, 64 bits | `mes_debug_ctx_mc_addr` | 0 | 0 |
| 0x30, 32 bits | `mes_debug_ctx_size` | 0 | 0 |
| 0x34, 32 bits | `mes_kiq_unmap_timeout`, in 100 ms units | 10 (1 s) | 100 (10 s) |
| 0x38, 64 bits | `coop_sch_shared_mc_addr` | 0 | in cooperative mode the GPU address of the master XCC's shared command buffer (one 4 KiB VRAM page per pipe and XCC, allocated when there is more than one XCC) |
| 0x40, 64 bits | `cleaner_shader_fence_mc_addr` | GPU address of the pipe's resource page | 0 (not set) |

- The resource page is one 4 KiB VRAM page per MES pipe (MES 11: scheduler pipe only, enlarged by the 128-page info area under
  SR-IOV); the MES writes the cleaner-shader fence there, the kernel never reads it. Under SR-IOV the guest reports the info area's
  address and size to the host in its VF-to-PF message (`mes_info_addr`, `mes_info_size`); its contents are read by the host only.
- When sent: MES 11 on the scheduler pipe right after `SET_HW_RESOURCES`; MES 12 on the scheduler pipe when its version is at least
  0x4B, and on the KIQ pipe with unified MES; GC 12.1 on the KIQ pipe and on the scheduler pipe of every XCC. The cooperative
  fields are sent on the scheduler pipe always and on the KIQ pipe only when its firmware is at least 0x74.
- Cooperative mode (GC 12.1 with more than one XCC, in SPX, DPX and QPX partition modes; not CPX): each partition has a master XCC
  (SPX: XCC 0; DPX: `(xcc / xccs_per_partition) * (num_xcc / 2)`; QPX: the same with `num_xcc / 4`) whose MES receives the
  ADD_QUEUE, REMOVE_QUEUE and TLB-invalidation commands for the whole partition.

### 10.10 Ring and IB tests

Run once after hardware init and after every reset; a failing ring is marked not ready.

- **Ring test (GFX/compute)**: write 0xCAFEDEAD to `SCRATCH_REG0` (GC segment 1 word 0x2040) with the CPU, submit `SET_UCONFIG_REG`
  (count 1) of 0xDEADBEEF to it (on the KIQ a `WRITE_DATA` register write instead), commit, and read the register every 1 microsecond
  for up to 100000 reads (100 ms) until it holds 0xDEADBEEF.
- **Ring test (SDMA)**: the `WRITE` of 10.8 to a write-back slot, polled the same way.
- **IB test**: an IB of one `WRITE_DATA` to memory (DST_SEL 5, write confirm) of 0xDEADBEEF to a write-back slot preset to
  0xCAFEDEAD (SDMA: `WRITE` plus 3 NOPs), submitted directly with a fence; wait for the fence, then compare. Fence time-out: 1000 ms;
  for GFX, compute and SDMA rings 2000 ms on a member of an XGMI hive and 8000 ms in SR-IOV runtime mode; for UVD, VCE, VCN and JPEG
  rings 8000 ms on any VF. The KIQ has no IB test (it takes no IBs and has no interrupt).

### 10.11 User-mode queues

From GC 11 with the MES, a process can own hardware queues directly: it writes packets into its own ring and rings its own doorbell;
the kernel only creates the queue and manages fences.

Create (`DRM_AMDGPU_USERQ`, op CREATE; GFX, compute and SDMA only):

- Flags: priority (bits 1:0: normal-low 0, low 1, normal-high 2, high 3; mapped to the MES levels normal, low, medium and high;
  "high" needs CAP_SYS_NICE or the DRM master) and SECURE (bit 2). Other flag bits are rejected. The reference driver rejects SECURE
  only for an SDMA queue on a device without TMZ (its log message says SECURE is meant for GFX and compute queues). FREE must have
  every other input field zero.
- `queue_va` non-zero; `queue_size` a power of two, at least 4096; `rptr_va` and `wptr_va` non-zero and 8-byte aligned.
- Doorbell: a handle to a buffer in the DOORBELL domain plus `doorbell_offset` in 64-bit units, which must lie inside that buffer.
- Per-IP input (`mqd` pointer): compute gives `eop_va` (2048 bytes, validated); GFX gives `shadow_va` and `csa_va` (sizes from the
  GFX shadow info query); SDMA gives `csa_va` (32 bytes).
- The kernel builds the MQD in GTT, allocates the process and gang contexts, maps the write-pointer page into GART (the MES reads
  it by MC address), allocates a 64-bit fence slot in the seq64 area (9.10) mapped read-only into every VM and writes its address into
  the MQD, then adds the queue with `ADD_QUEUE`.

Fences: the CP writes the queue's monotonic (non-wrapping) read pointer, in dwords, to the fence slot when a
`PROTECTED_FENCE_SIGNAL` (PM4 0xD0) packet completes (SDMA: `FENCE` sub-opcode 3). `DRM_AMDGPU_USERQ_SIGNAL` reads the queue's
current write pointer and returns a kernel fence that signals when the slot is >= that value; `DRM_AMDGPU_USERQ_WAIT` returns, for
the buffers and sync objects given, the list of (fence slot address, value) pairs the queue must wait for. The end-of-pipe interrupt
of a user queue carries the doorbell offset in src_data0, which the kernel uses to find the queue. A worker watches for queues that stop
making progress and starts a reset (15).

A job as Mesa builds it (GFX/compute):

1. GC 11.5 and 11.7 GFX queues only: `COND_EXEC` (count 3) with address 0 (data words 1 to 3 zero) and, in data word 4, the skip
   count in dwords (bits 13:0) from the end of this packet to the end of the job, with EXEC_USERQ_OVERRULE_CMD (bit 31) set; that
   word is patched after the job has been written.
2. `FENCE_WAIT_MULTI` (PM4 0xD1, count = 4 * fences): data word 1 ENGINE_SEL (bit 0; 1 = PFP), WAIT_PREEMPTABLE (bit 1), CACHE_POLICY
   (bits 3:2), POLL_INTERVAL (bits 31:16) = 4; then for each dependency address low, high (bits 23:0), value low, high. Up to 32
   fences per packet on dGPUs and GC 12, 4 on APUs before GC 12; more dependencies take more packets. On GC 11.5/11.7 GFX queues
   each such packet is followed by another `COND_EXEC` like step 1, skipping to the end of the job.
3. `HDP_FLUSH` (PM4 0x95), one data word 0.
4. GFX: an `INDIRECT_BUFFER` to the shadowing preamble IB (if any), then the job IB, both with INHERIT_VMID (bit 22) in the control
   word; compute: the job IB with VALID (bit 23) and the MEC INHERIT_VMID (bit 30). No VMID field is set: the queue's VMID is used.
5. `RELEASE_MEM` writing the 64-bit user fence (event and cache bits as the kernel fence of 10.5, DATA_SEL 2, no interrupt) with
   the value = the write pointer (dwords, monotonic) after this 8-dword packet and the 2-dword packet of step 6.
6. `PROTECTED_FENCE_SIGNAL`, one data word 0. This must be the last packet before the doorbell.
7. Store the new write pointer in the write-pointer page, memory fence, write it to the doorbell (64-bit).

SDMA: `POLL_REGMEM` (greater-or-equal, memory) per dependency, NOP padding, `INDIRECT` (6 words, with the CSA), two `FENCE`
packets for the 64-bit user fence, and `FENCE` sub-opcode 3 (protected). Mesa places the ring (64 KiB) and its user fence in one GTT
buffer, the write pointer in GTT, the read pointer in VRAM, and uses fixed doorbell indices within its doorbell page (GFX 0x8D,
compute 4, SDMA 0x100, in 64-bit units).

## 11. Rendering and compute engines

The graphics core (command processor, shader engines, render back ends), its register programming, golden settings and the shader
instruction set are per generation:

- GC 6 to 8: [SouthernSeaIslands.md](SouthernSeaIslands.md), [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md).
- GC 9: [Vega.md](Vega.md). GC 10.1: [Navi1x.md](Navi1x.md). GC 10.3: [Navi2x.md](Navi2x.md). GC 11: [Navi3x.md](Navi3x.md).
  GC 12: [Navi4x.md](Navi4x.md).
- Shader ISA: [GcnShaderIsa.md](GcnShaderIsa.md).

What is common is the submission model of section 10: rings and IBs of PM4 packets, fences through `RELEASE_MEM`, queues described by
MQDs and mapped through the KIQ or the MES.

## 12. Display

The display engine (DCE before Vega, DCN from Raven on) is a separate IP block with its own interrupt sources and firmware (DMCU,
DMCUB). See [DisplayCore.md](DisplayCore.md). Its interrupt source IDs (DCE and DCN, with the context IDs that tell sources
sharing one ID apart) are in [DisplayCore.Tables.md](DisplayCore.Tables.md) section 3, not in
[AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md).

## 13. Video and other engines

- UVD, VCE, VCN, JPEG: [VideoCodecs.md](VideoCodecs.md). They are reached through MMHUB, use their own rings (decode, encode) with
  their own packet formats, and take doorbells from the multimedia range of 4.4.
- VPE (video processing engine, GC 11.5 class APUs) and UMSCH (multimedia scheduler): per-generation documents.
- PSP and SMU: [FirmwarePspSmu.md](FirmwarePspSmu.md).

## 14. Interrupts

### 14.1 IH rings

The interrupt handler block (IH, part of OSSSYS) writes one 32-byte entry ("IV", interrupt vector) per event into a ring in memory
and raises MSI. There are up to three rings:

| Ring | Size | Use |
|------|------|-----|
| 0 | 256 KiB | all interrupts |
| 1 | 256 KiB | retry page faults redirected from ring 0 (dGPU only) |
| 2 / soft ring | 4 KiB (PSP ring on older parts), 16 KiB soft ring | ring 2 carries PSP-related interrupts on chips that have it; the soft ring is a driver-side ring for faults delegated from ring 0 when there is no ring 1 |

The hardware updates a write-pointer copy in memory; the driver updates the read pointer by register or doorbell. When the ring is
in bus-address mode (no GPU VA), the write-pointer and read-pointer copies are placed right after the ring (offsets ring size and ring
size + 4); otherwise they are write-back slots.

### 14.2 IV entry

| Word | Bits | Field |
|-----:|------|-------|
| 0 | 7:0 | client ID |
| 0 | 15:8 | source ID |
| 0 | 23:16 | ring ID (engine-specific: for the CP, ME / pipe / queue) |
| 0 | 27:24 | VMID |
| 0 | 31 | VMID source (0 GFXHUB / 1 MMHUB) |
| 1 | 31:0 | timestamp bits 31:0 |
| 2 | 15:0 | timestamp bits 47:32 |
| 2 | 31 | timestamp source |
| 3 | 15:0 | PASID |
| 3 | 23:16 | node ID |
| 4 to 7 | | source data 0 to 3 |

Client and source IDs: [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md) and the client list in
[AmdgpuCore.Registers.md](AmdgpuCore.Registers.md). Timestamps are 48 bits; when comparing, shift both left by 16 so that wrapping
compares correctly.

Processing: read the write pointer (bytes, masked to the ring size), handle entries from the read pointer (advancing 32 bytes each,
at most 31 entries per pass), write the new read pointer, then read the write pointer again and repeat while it has moved. Writing
the read pointer re-arms the interrupt.

### 14.3 IH initialization (OSSSYS 6, GC 11 generation)

Register fields per IH version: [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md).

1. Disable all rings (14.6).
2. NBIO interrupt control (7.6 step 5).
3. With direct or back-door firmware loading and bus-address rings: `IH_CHICKEN.MC_SPACE_GPA_ENABLE` = 1.
4. For each ring:
   - `IH_RB_BASE` = ring address >> 8, `IH_RB_BASE_HI` = (address >> 40) & 0xFF;
   - `IH_RB_CNTL`: MC_SPACE = 2 (bus address) or 4 (GPU VA), WPTR_OVERFLOW_CLEAR = 1, WPTR_OVERFLOW_ENABLE = 1, RB_SIZE =
     log2(size in dwords), WPTR_WRITEBACK_ENABLE = 1, MC_SNOOP = 1, MC_RO = 0, MC_VMID = 0, RPTR_REARM = 1 when MSI is used
     (ring 0). Ring 1: overflow disabled and RB_FULL_DRAIN_ENABLE = 1;
   - ring 0: `IH_RB_WPTR_ADDR_LO/HI` (high part masked to 0xFFFF);
   - `IH_RB_WPTR` = `IH_RB_RPTR` = 0;
   - `IH_DOORBELL_RPTR`: OFFSET = ring doorbell, ENABLE (bit 28) = 1.
5. NBIO IH doorbell range: offset = IH doorbell, size 2.
6. Interrupt storm control: `IH_STORM_CLIENT_LIST_CNTL.CLIENT18_IS_STORM_CLIENT` = 1, `IH_INT_FLOOD_CNTL.FLOOD_CNTL_ENABLE` = 1,
   `IH_MSI_STORM_CTRL.DELAY` = 3.
7. Redirect retry faults to ring 1: `IH_RING1_CLIENT_CFG_INDEX` = 0, `IH_RING1_CLIENT_CFG_DATA`: CLIENT_ID 0x0A (UTCL2),
   SOURCE_ID 0, SOURCE_ID_MATCH_ENABLE = 1.
8. Enable PCI bus mastering.
9. dGPU with a retry CAM: `IH_DOORBELL_RETRY_CAM` = (IH doorbell + 2) << 1 with enable; `IH_RETRY_INT_CAM_CNTL`: ENABLE = 1,
   CAM_SIZE = 0xF.
10. Enable each ring: pulse WPTR_OVERFLOW_CLEAR (write 0, 1, 0), set RB_ENABLE, and on ring 0 ENABLE_INTR.
11. Self-interrupt: `IH_CNTL2.SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT` = 8, `SELF_IV_FORCE_WPTR_UPDATE_ENABLE` = 1;
    `IH_RB_CNTL_RING1.RB_USED_INT_THRESHOLD` = 0.

Doorbells: ring 0 uses slot `ih << 1`, ring 1 `(ih + 1) << 1` (dGPU), the retry CAM `(ih + 2) << 1` (values of 4.4 counted in 32-bit
slots).

### 14.4 Main interrupt sources

| Source | Client | ID | Meaning |
|--------|--------|---:|---------|
| CP end of pipe | GRBM_CP | 181 | ring fence; ring ID bits 3:2 = ME, 1:0 = pipe, 6:4 = queue. ME 3 = MES (context bits 31:26 give the type; 7 = debug message) |
| CP bad opcode | GRBM_CP | 183 | |
| CP privileged register | GRBM_CP | 184 | an IB touched a privileged register |
| CP privileged instruction | GRBM_CP | 185 | |
| CP generic interrupt | GRBM_CP | 178 | KIQ fence (10.5) |
| SDMA trap | GFX (GC 11/12) / SDMAn (SDMA 4) | 49 / 224 | SDMA fence |
| VM fault | VMC, UTCL2 | 0 | 9.9 |
| IH self | IH | 0 | ring 1/soft ring work |

The full list per IP: [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md).

### 14.5 Overflow and read-pointer update

- Overflow: if the write-pointer copy in memory has RB_OVERFLOW set, re-read `IH_RB_WPTR`; if the register also has RB_OVERFLOW set,
  set the read pointer to `(wptr + 32) & mask` (the oldest entry still intact) and pulse WPTR_OVERFLOW_CLEAR in `IH_RB_CNTL` (write 1,
  then 0). Entries were lost. On a VF the driver instead stops updating the read pointer and schedules the FLR recovery work (6.7)
  in SR-IOV runtime mode. The soft ring never overflows this way.
- Read pointer: write the in-memory copy and the doorbell (32 bits). On a VF, if `IH_RB_RPTR` does not match afterwards, rewrite up
  to 10 times (re-arm).

### 14.6 Disable

Turn off the self-interrupt write-pointer update, clear RB_ENABLE (and ENABLE_INTR on ring 0) on every ring, then wait 1 ms for
interrupts in flight.

## 15. Power, clocks, thermal, reset

### 15.1 Power and clocks

Clock and power management (DPM, gating, BACO, thermal) is done by the SMU firmware. Its message interface and the PSP are in
[FirmwarePspSmu.md](FirmwarePspSmu.md); clock gating and power gating of the individual blocks are in the per-generation
documents. Late init enables clock gating on every block first, then power gating (7.1 step 12). GFXOFF (the graphics core powered
off when idle) means register access to GC can hit a powered-down block: use the RLC-mediated or KIQ/MES paths of section 6, or
disable GFXOFF for the duration.

### 15.2 Reset levels

A hang is handled with the least disruptive method that works, in this order:

1. **Soft recovery** (GFX/compute): kill the waves of the guilty VMID and see whether the fence signals within 10 ms. On GC 9:
   `SQ_CMD` with CMD 3 (kill), MODE 1, CHECK_VMID 1, VM_ID = vmid, written inside RLC safe mode; repeated until the fence signals or
   the deadline passes. Not on a VF.
2. **Per-queue reset**: stop the queue's scheduler, reset only that hardware queue (through the MES on GC 11/12: `RESET`, or the
   KIQ `UNMAP_QUEUES` with action reset), re-initialise it, run the ring test, set an error on the guilty context's fences and re-emit
   the others.
3. **IP soft reset**: reset the one IP block (GRBM/SRBM soft-reset bits and the busy-bit rules that choose them, per generation:
   [SouthernSeaIslands.md](SouthernSeaIslands.md) 5 and 15.6, [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) 15.6,
   [Vega.md](Vega.md) 15.6, [Navi1x.md](Navi1x.md) 10.7 and 15.1, [Navi2x.md](Navi2x.md) 15.1, [Navi3x.md](Navi3x.md) 15.4,
   [Navi4x.md](Navi4x.md) 15.4).
4. **Full adapter reset** with the method of 15.3, followed by re-initialization (15.4).

A job timeout (10.6) walks this list. Other triggers (a fatal RAS error, a user request, a hung user queue) go to a full reset.

### 15.3 Reset methods

| Method | What it does | VRAM |
|--------|--------------|------|
| LEGACY | SI, CIK, VI register-based reset: [SouthernSeaIslands.md](SouthernSeaIslands.md) section 15.6, [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) section 15.6 (PCI configuration reset, BACO, APUs without a whole-device reset) | lost |
| MODE1 | all IP blocks reset by firmware: the SMU if it supports the message, otherwise the PSP | lost |
| MODE2 | a smaller set of blocks (per ASIC); keeps the memory controller and, on APUs, blocks shared with the CPU | kept |
| BACO | "bus alive, chip off": power the chip off and on with the PCIe link kept; dGPU only | lost |
| LINK | link reset coordinated over XGMI | lost |
| PCI | secondary bus reset or function-level reset through the PCI core | decided by the magic test |

VRAM is treated as lost when the first 64 bytes of the GART table differ from the copy taken at init (the "reset magic", 7.1 step
12), and always after a LEGACY, LINK, BACO or MODE1 reset.

Default method per SMU (MP1) version. A module option can force MODE1, MODE2 or BACO on every family and PCI on SOC15 and NV; any
other forced value falls back to the default. On SOC15 parts whose hub is attached to the CPU over XGMI any forced method becomes
MODE2.

| Family | MP1 version | Method |
|--------|-------------|--------|
| SOC15 (GC 9) | 10.0.0, 10.0.1, 12.0.0, 12.0.1 (APUs) | MODE2 |
| SOC15 | 9.0.0, 11.0.2 (Vega 10/20) | BACO if supported (Vega 20: PSP secure OS >= 0x80067, and not with RAS on SMU firmware <= 0x283400), else MODE1 |
| SOC15 | 13.0.2 | MODE2 if the hub is attached to the CPU, else MODE1 |
| SOC15 | 13.0.6, 13.0.12, 13.0.14 | LINK while a PCIe link reset is in progress; MODE2 when the GPU-recovery option is 4 or 5; otherwise MODE1 on a dGPU and MODE2 on an APU |
| SOC15, others | | MODE1 |
| NV (GC 10) | 11.5.0, 11.5.2, 13.0.1, 13.0.3, 13.0.5, 13.0.8 (APUs) | MODE2 |
| NV | 11.0.7, 11.0.11, 11.0.12, 11.0.13 | MODE1 |
| NV, others | | BACO if supported, else MODE1 |
| SOC21 (GC 11) | 13.0.0, 13.0.7, 13.0.10 | MODE1 |
| SOC21 | 13.0.4, 13.0.11, 14.0.0, 14.0.1, 14.0.4, 14.0.5, 15.0.0, 15.0.5, 15.0.9 (APUs) | MODE2 |
| SOC21, others | | BACO if supported, else MODE1 |
| SOC24 (GC 12) | 14.0.2, 14.0.3 | MODE1 |
| SOC24, others | | BACO if supported, else MODE1 |

MODE1 sequence: set the ATOM BIOS "engine hung" scratch flag; save the PCI configuration space; clear bus mastering; send the SMU
MODE1 message (or the PSP reset command); restore the PCI configuration space; wait for the PSP boot loader; poll the NBIO memory
size register until it no longer reads 0xFFFFFFFF (up to the usec timeout); clear the "engine hung" flag.

### 15.4 Recovery after a full reset

1. Stop the schedulers of every ring of every device in the reset domain (XGMI hive); mark the guilty job.
2. Unless the coredump is skipped, dump the IP state. Suspend all blocks.
3. Reset (15.3). On XGMI hives every device is reset together.
4. POST: run `asic_init` (7.5).
5. Resume phase 1 (COMMON, GMC, IH); check whether VRAM was lost (15.3) and if so increment the VRAM-lost counter (reported to user
   mode, 17).
6. Reload firmware (PSP/SMU), restore the compute partition mode, resume phase 2 and phase 3.
7. If VRAM was lost, record a new reset magic.
8. Late init (clock and power gating), restore user queues, resume RAS.
9. Run the IB tests (10.10); restart the schedulers, resubmitting the jobs that were not guilty.

## 16. Quirks and errata

- **Navi 1x SDMA invalidation**: on GFXHUB 2.0 a TLB invalidation request issued while SDMA is translating can be lost; the GART TLB
  flush is done through an SDMA job (9.7).
- **Extra heavyweight flush**: GC 9.4.0 with XGMI and GC 9.4.3, 9.4.4 and 9.5.0 need a second flush of type 2 (9.7).
- **MMHUB semaphore**: invalidations on MMHUB must take the engine semaphore (except on a VF), or the request can be lost when the hub
  is power-gated (9.7).
- **GFXHUB fault status**: a dummy read is needed before reading the protection-fault status (9.9).
- **Engines 2 and 3** of every hub are used by firmware and must not be given to rings (9.7).
- **Fiji passed through**: always POST when the SMC firmware is older than 0x00160E00 (7.5).
- **Vega 10, Raven, Renoir, Apple boards with VRAM at MC 0**: reserve at least the first 9 MiB of VRAM (S3 resume corrupts the
  first 8 MiB; on Apple boards the cursor misbehaves at address 0) (9.2).
- **Raven rev >= 2**: needs translate-further and a 3-level table (9.3, 9.5).
- **GC 11.5 / 11.7 user GFX queues**: Mesa wraps the job in `COND_EXEC` packets with the user-queue overrule bit (bit 31 of the
  count word, 10.11). GC 12 packet tables have no such bit.
- **Interrupt storms**: client 18 is marked as a storm client and flood control enabled (14.3).
- Per-generation quirks (harvesting, golden settings, firmware version limits) are in the per-generation documents.

## 17. Kernel-to-user interface

Linux exposes two interfaces: the amdgpu DRM render node (graphics, video, user queues; 17.1) and the compute interface `/dev/kfd`
(ROCm/HSA; 17.2). A compute process uses both: it allocates and maps memory through `/dev/kfd` inside the VM of a render node it has
opened.

### 17.1 The render-node interface

The kernel exposes the device as a DRM render node with the ioctls below (numbers, flags and structure layouts:
[AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md)). The interface version reported is 3.65.

| Ioctl | Purpose |
|-------|---------|
| `GEM_CREATE` | allocate a buffer: size, alignment, domains (CPU, GTT, VRAM, GDS, GWS, OA, DOORBELL, MMIO_REMAP), creation flags (CPU access, USWC, cleared, contiguous, always-valid in the VM, explicit sync, encrypted (TMZ), coherent, uncached, GFX 12 DCC, ...) |
| `GEM_MMAP` | get the fake offset to `mmap` a buffer |
| `GEM_USERPTR` | wrap user memory as a buffer |
| `GEM_VA` | map / unmap / clear / replace a range of a buffer in the process VM, with page flags (read, write, execute, PRT, MTYPE, NOALLOC) |
| `GEM_METADATA`, `GEM_OP`, `GEM_WAIT_IDLE`, `GEM_LIST_HANDLES` | tiling metadata for sharing, placement change and queries, wait, list |
| `CTX` | create and free submission contexts, query reset state (guilty / innocent / VRAM lost / RAS), set the stable power state |
| `BO_LIST` | create a list of buffers referenced by submissions |
| `CS` | submit: a list of chunks (IB, fence, dependencies, sync objects in and out, timeline points, BO handles, GFX shadow); returns a sequence number |
| `WAIT_CS`, `WAIT_FENCES`, `FENCE_TO_HANDLE` | wait for submissions; convert to sync object / sync file |
| `INFO` | queries: device info, IP info and counts, firmware versions, memory sizes and usage, VBIOS, sensors, register reads, ... |
| `VM` | reserve a VMID for the process |
| `SCHED` | override process or context priority |
| `USERQ`, `USERQ_SIGNAL`, `USERQ_WAIT` | user-mode queues (10.11) |
| `PROC_OPTIONS` | per-process options; operation 0 sets the delay in milliseconds before a compute-process memory fault raises SIGBUS (0 = at once, 0xFFFFFFFF = never) |
| `UALINK_HANDLE` | export (operation 0) or import (1) a buffer handle for sharing over a UALink fabric |

Behaviour that a reimplementation must match:

- **CS**: one submission targets one ring chosen by (IP type, instance, ring); several IP types can be "ganged" in one submission
  (up to the gang size). Each IB must lie inside a mapping of the process VM (address after hole folding, 9.1) and must not exceed
  the ring's IB size limit. IB flags: preamble, preemptible, write-back without invalidate, reset GDS max wave ID, secure (TMZ),
  memory sync. The kernel adds the frame of 10.4 around the IBs.
- **INFO `READ_MMR_REG`**: up to 128 consecutive registers, from an allow list per SoC, optionally selecting a shader engine and
  array (instance field; all bits set = broadcast).
- **Device info flags**: fusion (APU), preemption, TMZ, conformant coordinate truncation, gang submit, and the virtualization mode
  (PF, VF, passthrough). PCIe atomics support (4.3) is not reported through this interface; it is reported through the compute
  topology (17.2.2).
- **Context reset query**: reset counter, VRAM-lost counter (15.4) and the guilty flag.

### 17.2 The compute interface (`/dev/kfd`)

Request codes, every structure layout and every flag value are in [AmdgpuCore.Kfd.md](AmdgpuCore.Kfd.md). Interface version 1.23
(`GET_VERSION` returns major 1, minor 23); user mode checks the minor version before using a newer ioctl or structure field.

#### 17.2.1 Device node and process model

- One character device `/dev/kfd` (class and device name "kfd", minor 0; any other minor is refused with ENODEV) serves every GPU.
- `open` creates (or finds) the KFD process for the calling thread group; 32-bit (compat) callers are refused with EPERM. One
  process per thread group; `mmap` from another thread group is refused (EBADF). `CREATE_PROCESS` (no argument) makes an additional
  ("secondary") KFD process context for the same thread group on this file descriptor; a secondary context may not allocate
  userptr memory (EOPNOTSUPP).
- Each GPU is named by its 16-bit `gpu_id` (17.2.2). A process binds to a GPU lazily, on its first queue, allocation or VM acquire.
- Before allocating memory on a GPU the process must call `ACQUIRE_VM` with a file descriptor of that GPU's amdgpu render node: the
  render node's per-file VM becomes the process's compute VM on that GPU (VMIDs from the compute range of 9.8; PASID shared with the
  render node, so graphics and compute use one address space).
- Process apertures (`GET_PROCESS_APERTURES_NEW`, one `kfd_process_device_apertures` per GPU; the old fixed-array version allows 7
  GPUs). The LDS and scratch apertures are windows in the non-canonical address hole that FLAT instructions decode; GPUVM is the
  ordinary virtual range:

| GPU | LDS base / limit | Scratch base / limit | GPUVM base / limit |
|-----|------------------|----------------------|--------------------|
| CIK, VI (Kaveri to VegaM) | 0x2000000000000000 / 0x20000000FFFFFFFF | 0x2000000100000000 / 0x20000001FFFFFFFF | max(16 KiB, 64 KiB reserved bottom) = 64 KiB / VM size - 1 |
| GC 9 to 12.0 | 0x0001000000000000 / 0x00010000FFFFFFFF | 0x0002000000000000 / 0x00020000FFFFFFFF | 64 KiB (reserved bottom, 9.10) / min(VM size, start of the VA hole) - 1 |
| GC 12.1 | the GMC "shared" aperture | the GMC "private" aperture | as GC 9 |

  On CIK/VI the kernel reserves the bottom of the SVM range for the trap handler (two GPU pages of TBA/TMA) and one page for a kernel
  IB; on GC 9 and later the trap-handler area is the reserved range at the top of the lower half (9.10), "on the other side of the
  hole" so that stray accesses do not trigger demand paging there.

#### 17.2.2 Topology (sysfs)

Before using the ioctls, user mode reads the topology under `/sys/devices/virtual/kfd/kfd/topology/`:

- `generation_id` (changes when a GPU is added or removed; read it before and after the walk and retry if it changed) and
  `system_properties` (platform OEM ID, platform ID, platform revision).
- `nodes/<n>/`, CPU nodes first (from the ACPI CRAT table, or one per NUMA node), then one per GPU (or per compute partition):
  `gpu_id` (0 for a CPU), `name`, `properties` (one `name value` pair per line), and the sub-directories `mem_banks/<m>/properties`
  (heap type, size in bytes, flags, width, max memory clock), `caches/<c>/properties` (level, size, line size, lines per tag,
  associativity, latency, type, processor ID), `io_links/<l>/properties` and `p2p_links/<l>/properties` (type, version, node from/to,
  weight, latency and bandwidth ranges, recommended transfer size, recommended SDMA engine mask, flags), and `perf`.
- GPU node properties: cpu_cores_count, simd_count, mem_banks_count, caches_count, io_links_count, p2p_links_count,
  cpu_core_id_base, simd_id_base, max_waves_per_simd, lds_size_in_kb, gds_size_in_kb, num_gws, wave_front_size, array_count,
  simd_arrays_per_engine, cu_per_simd_array, simd_per_cu, max_slots_scratch_cu, gfx_target_version (major * 10000 + minor * 100 +
  stepping, for example 110000 for GC 11.0.0), vendor_id, device_id, location_id (PCI bus/device/function), domain,
  drm_render_minor, hive_id, num_sdma_engines, num_sdma_xgmi_engines, num_sdma_queues_per_engine, num_cp_queues, cwsr_size,
  ctl_stack_size, max_engine_clk_fcompute, local_mem_size (always 0; sizes come from mem_banks), fw_version, capability,
  capability2, debug_prop, sdma_fw_version, unique_id, num_xcc, max_engine_clk_ccompute.
- `capability`, `capability2` and `debug_prop` bits, heap types, cache types and I/O-link types and flags: tables in
  [AmdgpuCore.Kfd.md](AmdgpuCore.Kfd.md). PCIe atomics appear as the NO_ATOMICS_32_BIT / NO_ATOMICS_64_BIT I/O-link flags (4.3).
- `gpu_id`: CRC-16 over eight 32-bit words (PCI devfn; subsystem vendor | subsystem device << 16; PCI domain; device ID; bus
  number; local memory size low and high words; first XCC index | XCC count << 16; the kernel's `crc16`: reflected polynomial 0xA001,
  initial value 0, over the 32 bytes in little-endian order), masked to 16 bits; 0 or a value already in use is
  replaced by the next free non-zero value.

#### 17.2.3 Memory

- `ALLOC_MEMORY_OF_GPU` (gpu_id, VA, size, flags): exactly one memory type flag:
  - VRAM: cleared on allocation and wiped on release; with PUBLIC it must be CPU-visible (refused with EINVAL on a small-BAR
    device); CONTIGUOUS asks for physically contiguous VRAM. On APUs that prefer GTT it is placed in GTT instead.
  - GTT: system memory mapped through the GPU.
  - USERPTR: wraps existing process memory; `mmap_offset` carries the CPU address on input.
  - DOORBELL: maps the process's doorbell page range into the GPU VM; the size must equal the process doorbell slice (17.2.4).
  - MMIO_REMAP: maps the HDP flush page (the remapped register page of 6.9: `HDP_MEM_FLUSH_CNTL` at byte 0, `HDP_REG_FLUSH_CNTL` at
    byte 4) so that user mode can flush HDP; size must be one page and the CPU page size must be 4 KiB.
  Attribute flags: WRITABLE, EXECUTABLE (PTE bits), COHERENT / EXT_COHERENT / UNCACHED (choose the MTYPE as in 9.4), AQL_QUEUE_MEM
  (the buffer is mapped twice back to back, so a queue ring appears at double size; only half is allocated), NO_SUBSTITUTE (no effect
  in the reference driver beyond being accepted).
  The VA must not overlap an SVM range (EADDRINUSE). Returns a 64-bit handle (`gpu_id << 32 | object index`) and an `mmap_offset`
  for CPU mapping through the render node (for MMIO_REMAP: a `/dev/kfd` offset, below).
- `MAP_MEMORY_TO_GPU` / `UNMAP_MEMORY_FROM_GPU`: map the allocation at its VA on a list of GPUs (array of 32-bit gpu_ids).
  `n_success` returns how many devices from the start of the list succeeded; pass it back to resume after an error.
- `FREE_MEMORY_OF_GPU`, `GET_DMABUF_INFO`, `IMPORT_DMABUF` (map a dma-buf at a VA), `EXPORT_DMABUF`, `AVAILABLE_MEMORY` (VRAM still
  allocatable by this process on that GPU).
- `SET_MEMORY_POLICY`: default and alternate cache policy (coherent 0, non-coherent 1; anything else EINVAL) and an alternate
  aperture (APE1), used only on CIK and VI; GC 9 and later ignore them. `misc_process_flag` bit 0 asks for high-precision MFMA
  (sets `SH_MEM_CONFIG.PRECISION_MODE`, GC 9.5.0 only).
- `SET_SCRATCH_BACKING_VA`, `GET_TILE_CONFIG` (the GFX 7/8 tile-mode and macro-tile-mode tables,
  `GB_ADDR_CONFIG`, bank and rank counts), `SET_TRAP_HANDLER` (TBA and TMA of the
  second-level trap handler), `GET_CLOCK_COUNTERS` (GPU counter, CPU raw monotonic, system boot time, frequency 1 GHz).
- `/dev/kfd` mmap offsets: bits 63:62 type (3 doorbell, 2 events (no longer supported), 1 reserved memory (no longer supported), 0
  MMIO), bits 61:46 gpu_id, low bits the offset within the object. The doorbell mapping must be exactly the process doorbell slice
  long.

#### 17.2.4 Queues

`CREATE_QUEUE` arguments and rules:

- `queue_type`: COMPUTE (PM4), COMPUTE_AQL, SDMA, SDMA_XGMI, SDMA_BY_ENG_ID (`sdma_engine_id` must be below the number of PCIe plus
  XGMI SDMA engines). Anything else: ENOTSUPP.
- `queue_percentage` bits 7:0 at most 100 (a queue with percentage 0, size 0 or address 0 is kept unmapped, "inactive"); bits 15:8 select the target XCC for PM4 queues on multi-XCC
  parts. `queue_priority` 0 to 15.
- `ring_size` a power of two or 0, raised to at least 1024 bytes; `metadata_ring_size` (AQL only) a power of two or 0.
- Every user address must be an exact mapping in the process VM: the write and read pointers each one GPU page; the ring
  `page_align(ring_size + metadata_ring_size)` (on GFX 7/8 AQL queues `ring_size / 2`, because the ring is double-mapped); for compute
  queues the EOP buffer at least the node's EOP size (4096 bytes; 0x8000 on Tonga), `ctl_stack_size` equal to the node's
  `ctl_stack_size`, and a context save area (CWSR) of at least `cwsr_size`, whose mapping must cover `(ctx_save_restore_size +
  debug_memory_size) * number of XCCs`, page aligned. A mismatch gives EINVAL.
- Node sizes (from the topology code, keyed by the node's `gfx_target_version` `v`; CUs per XCC): waves = min(CUs * 40,
  arrays / arrays-per-engine * 512) for v < 100100, CUs * 32 for v < 120500, CUs * 64 for v 120500 and 120501; control stack =
  page_align(40-byte header + waves * (8 bytes for v < 100100, else 12) + 8), at most 0x7000 for v 100000 to 109999; per-CU
  work-group data = VGPR (256 KiB; 512 KiB for v 90008, 90010, 90402, 90500, 120500, 120501; 384 KiB for v 110000, 110001, 110501,
  120000, 120001) + SGPR (16 KiB; 32 KiB for v 120500, 120501) + LDS (64 KiB; the node's LDS size for v 90500, 120500, 120501) +
  hardware registers (4 KiB; 32 KiB for v 120500, 120501); `cwsr_size` = page_align(control stack + page_align(CUs * work-group
  data)); debugger area = align(waves * 32, 64). No CWSR sizes before v 80001 (Carrizo).
- Returns `queue_id` and `doorbell_offset` = the `/dev/kfd` mmap offset of the doorbell page (type 3, gpu_id); on GC 9 and later it
  also includes the byte offset of this queue's doorbell inside the process doorbell slice (two pages). The slice is the doorbell
  size (8 bytes on GC 9 and later, 4 before) times 1024 queues, page aligned; with the MES it is the MES process slice.
- `UPDATE_QUEUE` (ring, size, percentage, priority), `DESTROY_QUEUE`, `SET_CU_MASK` (array of 32-bit CU masks, one bit per CU),
  `GET_QUEUE_WAVE_STATE` (copies the CWSR control stack of a suspended queue), `ALLOC_QUEUE_GWS` (global wave sync slots).
- The kernel builds the MQD and maps the queue through the HWS (KIQ/HIQ on GC 9/10, MES on GC 11 and later), so the queue itself works
  as described in 10.7 and 10.9. The AQL packet format is the HSA one and is consumed by the CP firmware.

#### 17.2.5 Events and signals

- Event types: SIGNAL 0, NODECHANGE 1, DEVICESTATECHANGE 2, HW_EXCEPTION 3, SYSTEM_EVENT 4, DEBUG_EVENT 5, PROFILE_EVENT 6,
  QUEUE_EVENT 7, MEMORY 8.
- The signal page: user mode allocates a buffer of at least 4096 * 8 bytes (one 64-bit slot per signal event) and passes its
  allocation handle in `event_page_offset` of the first `CREATE_EVENT`; the kernel maps it and sets every slot to
  0xFFFFFFFFFFFFFFFF ("not signalled"). Signal and debug events get IDs 0 to 4095 (limited by the page size); their `event_id`,
  `event_trigger_data` and `event_slot_index` are equal. Other events get IDs from 0x40000000 up.
- Signalling from the GPU: the producer writes a value other than all-ones to the event's slot and raises an interrupt that carries
  the event ID or its low bits: CP end-of-pipe (`RELEASE_MEM` with interrupt; context ID = full 32-bit event ID), an SQ message
  (`s_sendmsg`, 24 bits of data), or an SDMA trap (28 bits). The kernel finds the events whose low bits match and whose slot is
  not all-ones (all signalled slots when the bits do not match), marks them signalled and wakes waiters.
- `WAIT_EVENTS`: an array of `kfd_event_data` (event ID plus, for signal events, the last seen event age), wait for any or all,
  timeout in milliseconds (0 = poll, 0xFFFFFFFF = infinite); result COMPLETE 0, TIMEOUT 1, FAIL 2. Memory and hardware-exception
  events return their exception data (fault address, not-present / read-only / no-execute flags, RAS error type; reset type and
  cause). `SET_EVENT`, `RESET_EVENT`, `DESTROY_EVENT`.
- After a GPU reset every HW_EXCEPTION event of each affected process is set (reset type whole GPU, cause hang 0 or ECC 1,
  memory_lost 1); when the cause was an SRAM ECC error the MEMORY events are set too (error type SRAM ECC, imprecise). After a VM
  fault every MEMORY event is set and the process's queues on that GPU are evicted (9.12).

#### 17.2.6 Shared virtual memory and XNACK

- `SET_XNACK_MODE`: 1 enables recoverable faults (9.12) for the whole process, 0 disables, a negative value only queries. It can be
  changed only while the process has no queues, and every GPU of the process must support the mode (GFX 8 and older are not
  considered). Shaders must be compiled for the mode.
- `SVM` with op SET_ATTR or GET_ATTR over `[start_addr, start_addr + size)` of the CPU address space, with an array of
  (type, value) attributes: PREFERRED_LOC and PREFETCH_LOC (a gpu_id, 0 = system memory, 0xFFFFFFFF = undefined; setting PREFETCH_LOC
  migrates at once), ACCESS / ACCESS_IN_PLACE / NO_ACCESS for a gpu_id, SET_FLAGS / CLR_FLAGS (HOST_ACCESS, COHERENT, HIVE_LOCAL,
  GPU_RO, GPU_EXEC, GPU_READ_MOSTLY, GPU_ALWAYS_MAPPED, EXT_COHERENT), GRANULARITY (log2 pages, default 9). SET splits existing ranges
  as needed; GET returns the intersection (locations that differ give 0xFFFFFFFF; SET_FLAGS is the AND and CLR_FLAGS the NOR over
  all pages; the smallest granularity); an unknown attribute gives EINVAL. Without XNACK, the ranges a GPU may access are mapped up
  front; with XNACK, they are mapped on first fault (9.12).

#### 17.2.7 Debugging, profiling, checkpointing, monitoring

- `RUNTIME_ENABLE` (by the runtime in the target process) and `DBG_TRAP` (by a debugger, on a ptrace-attached process): enable or
  disable debugging, subscribe to exception codes (per queue 1 to 31, per device 32 to 36, per process 48 and 49; mask bit
  `code - 1`), set wave-launch overrides and modes, suspend and resume queues (with a grace period in units of 1024 GPU clocks; the
  context save area header is filled for each suspended queue), address watch points, precise memory/ALU flags, query events and
  exception data, and snapshot queues and devices (entry sizes negotiated through `entry_size`). Operations and exception codes are
  listed in the companion.
- `PROFILER`: lock a GPU for performance counters and force counters on for its queues, enable or disable PTL, query the profiler
  interface version (1).
- `CRIU_OP`: checkpoint (PROCESS_INFO, which evicts all queues; CHECKPOINT; UNPAUSE) and restore (RESTORE, RESUME) of a process's
  devices, buffers, queues, events and SVM ranges.
- `SMI_EVENTS`: returns an anonymous file descriptor; writing a 64-bit mask (bit `event - 1`) selects events (VM fault, thermal
  throttle, GPU pre/post reset, migration start/end, page-fault start/end, queue eviction/restore, unmap from GPU, process start/end;
  bit 63 = all processes, needs CAP_SYS_ADMIN). Each read returns text lines: the event number in hexadecimal, a space, then the
  event's fields.

## 18. Implementation checklist

1. Identify the device (1.2), map BARs 0, 2 and 5 (4.1), enable memory decode and bus mastering.
2. Detect SR-IOV (7.1) and choose the register access paths (6).
3. Parse IP discovery (7.2) or use the fixed tables; build the block list.
4. Reset if left running (7.4); POST if needed (7.5).
5. NBIO: HDP remap, doorbell aperture, doorbell ranges, interrupt control (7.6).
6. GMC: place the MC windows (9.2), allocate the GART table, program both hubs (9.6), flush.
7. Write-back page (10.2), IH rings (14.3), MSI handler that walks the ring (14.2).
8. PSP/SMU firmware loading ([FirmwarePspSmu.md](FirmwarePspSmu.md)).
9. GFX, compute (KIQ or MES), SDMA bring-up per generation; ring tests and IB tests (10.10).
10. Fence handling with interrupt and fallback timer, job timeouts (10.6).
11. Per-process VMs: page tables (9.3, 9.4), VMID assignment (9.8), ring VM flush (9.7), fault reporting (9.9).
12. Reset path: soft recovery, queue reset, full reset with VRAM-lost check (15).
13. User interface (17.1) if Linux programs must run unchanged; user queues (10.11) on GC 11 and later.
14. Compute interface (17.2) for ROCm/HSA programs: `/dev/kfd`, the sysfs topology with `gpu_id`, CWSR and control-stack sizes and the
    PCIe-atomics link flags, process apertures, memory and queue ioctls on top of the HWS (10.7) or MES (10.9), the event page and
    the interrupt-to-event path, and, with XNACK, retry faults and SVM restore (9.12).

## 19. Open gaps

Every gap below is classified. None stops a driver: each one either has documented behaviour that a hardware run must confirm, or
covers something the reference driver works without.

### No public source

- `RCC_HW_DEBUG` on a VF (5.2, 7.2): the reference driver takes the whole 32-bit register as the VRAM size in MiB. No register header
  in linux, mesa, PAL or any other reference tree defines fields for it (the only header entry is the NBIF 7.10 offset; the other
  users define the 0x10C01 offset locally), and no published AMD document found describes it. Unknown: whether any bit of it is not
  part of the size. A driver can do what the reference driver does (whole register = MiB). Experiment: on an SR-IOV VF
  (host-assigned VRAM sizes of several values, including one above 64 GiB) whose `RCC_CONFIG_MEMSIZE` reads 0, read `RCC_HW_DEBUG`
  and compare it with the size the host assigned; equal values for every size show the register is the size alone.

### Hardware internals a driver does not need

- GC 12 PTE bit 57 ("G") and PDE bit 56 ("A") (9.4): named only by one letter in the GC 12.0 and 12.1 format comments, never set by
  the reference driver, absent from Mesa, libdrm, PAL and every other reference tree. A driver leaves both 0, as the reference
  driver does. If their meaning is ever wanted: on a GC 12.0 part map one buffer through two virtual pages, one with G set and one
  without (and, separately, a PDB with and without A), invalidate the TLB per VMID with a legacy invalidation (9.7) after changing
  the backing page, and read through both aliases from a shader; a stale read only through the G page would show G marks a global
  (VMID-independent) TLB entry.
- MES contexts (10.9): the layout and contents of the MES "info" context (512 KiB under SR-IOV, written by the firmware and read by
  the host only) and of the debug context (`enable_mes_debug_ctx`, `mes_debug_ctx_mc_addr`, `mes_debug_ctx_size`, never enabled by
  the reference driver) are not defined in any reference tree (the MES API headers define only the fields that point at them) and
  the MES firmware is not documented. A guest driver only allocates the info area and reports its address and size; it never reads
  it, and it leaves the debug context disabled. If wanted: enable the debug context with a zeroed buffer of a few pages on GC 12.0
  and dump it after scheduling a queue; under SR-IOV dump the info context after queue creation.

### Needs a hardware test

The sources document the expected behaviour of these; only a run on hardware can confirm it.

- DMA addressing width of GC 9 before 9.4.2, GC 10, 11 and 12.0 (9.2): the reference driver limits bus addresses to 44 bits; the
  stated widths are 40 bits for SI (commit 403475be6d8b) and 48 bits for Aldebaran (commit 24bf9fd19740). The PTE address field and
  the MC address space hold 48 bits, but no source says the hub emits them. Use 44 bits. Experiment: on a GC 10 or 11 part with an
  IOMMU, map a system page at an IOVA between 2^44 and 2^48, put it into a GART PTE, write it with SDMA `WRITE_LINEAR`, and check the
  page from the CPU (and the IOMMU fault log): the write landing shows 48-bit decode; an IOMMU fault at the address modulo 2^44
  shows truncation.
- PRT ("null") page behaviour per generation (9.5): Mesa documents vector loads returning zero and stores being dropped on every
  generation (PAL agrees for GFX 9 to 12); SMEM loads returning garbage on GFX 6 to 8 and faulting/hanging on GFX 10 to 12 (only
  GFX 9 and GFX 11.5.6 correct); CP DMA hanging on GFX 8 and 9; Fiji faulting on colour writes to unbound sparse pages. Test with
  one PRT-mapped page per generation: a compute shader doing a buffer load, an `s_load`, and a store followed by a load, plus a CP
  DMA copy from the page; compare with the list and check for VM faults.
- None of this document has been tested on hardware by this project; every sequence and value comes from the reference sources.
