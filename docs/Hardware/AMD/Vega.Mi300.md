# MI300 family (GC 9.4.3 / 9.4.4 / 9.5.0) bring-up

Companion to [Vega.md](Vega.md). Vega.md 1.5 describes the XCC/AID topology, compute and memory partitions, the doorbell layout 1
and the golden settings; the rest of Vega.md describes GC 9.0-9.4.2. This file covers what a driver must do differently to bring
up the MI300 family: the per-XCC graphics, RLC, KIQ and MEC sequence, the GFXHUB 1.2 and MMHUB 1.8 hubs, the single IH and how
interrupts from every die reach it, SDMA 4.4.2, the NBIO 7.9 doorbell routing, memory ranges per NUMA node and the MTYPE rules. The
registers named here, with their segment indices and every field, are in [Vega.Mi300Registers.md](Vega.Mi300Registers.md).

Where a step is identical to the GC 9.0-9.4.2 one, this file points to the Vega.md section and lists only the differences.

## 1. Sources

Linux kernel (7.4-rc7, commit 21eda3ea), `drivers/gpu/drm/amd/` (paths relative to that directory):

- Graphics: `amdgpu/gfx_v9_4_3.c`, `amdgpu/amdgpu_gfx.c` (queue ownership, KIQ queue choice, KCQ mapping), `amdgpu/soc15.c`
  (`soc15_grbm_select`, clock-gating flags, common block init), `include/v9_structs.h`.
- Memory: `amdgpu/gfxhub_v1_2.c`, `amdgpu/mmhub_v1_8.c`, `amdgpu/gmc_v9_0.c`, `amdgpu/amdgpu_gmc.c` (TLB flush wrappers, memory
  ranges, retry-fault handling), `amdgpu/amdgpu_vm.c`, `amdgpu/amdgpu_vm_cpu.c`, `amdgpu/amdgpu_vm_sdma.c` (where the per-page MTYPE
  override is applied), `amdkfd/kfd_svm.c` (`svm_range_get_pte_flags`), `amdgpu/amdgpu_acpi.c` (per-XCC NUMA information),
  `amdgpu/amdgpu_ttm.c` (firmware-reserved VRAM).
- SDMA: `amdgpu/sdma_v4_4_2.c`, `amdgpu/vega10_sdma_pkt_open.h`, `include/ivsrcid/sdma0/irqsrcs_sdma0_4_0.h`,
  `pm/swsmu/smu13/smu_v13_0_6_ppt.c` and `pm/swsmu/inc/pmfw_if/smu_v13_0_6_ppsmc.h` (SDMA engine reset through the SMU).
- Interrupts: `amdgpu/vega20_ih.c`, `amdgpu/amdgpu_irq.c`/`.h` (node IDs), `amdgpu/amdgpu_ih.c`/`.h`, `include/soc15_ih_clientid.h`,
  `amdkfd/kfd_device.c` and `amdkfd/kfd_priv.h` (interrupt routing to partitions).
- Bus and topology: `amdgpu/nbio_v7_9.c`, `amdgpu/aqua_vanjaram.c`, `amdgpu/amdgpu_xcp.c`/`.h`, `amdgpu/amdgpu_doorbell.h`,
  `amdgpu/amdgpu_discovery.c`, `include/discovery.h`, `amdgpu/amdgpu_device.c` (init order), `amdgpu/hdp_v4_0.c`.
- Register headers: `include/asic_reg/gc/gc_9_4_3_*.h`, `mmhub/mmhub_1_8_0_*.h`, `sdma/sdma_4_4_2_*.h`, `oss/osssys_4_4_2_*.h`,
  `oss/osssys_4_2_0_*.h`, `nbio/nbio_7_9_0_*.h`.

No MI300 IP discovery image is published (linux-firmware `amdgpu/` has none) and Linux has no `*_ip_offset.h` for this family, so
every segment base comes from the on-chip discovery table at run time. linux-firmware does ship the MI300 microcode images:
`gc_9_4_3_mec.bin`, `gc_9_4_3_rlc.bin`, `gc_9_4_3_sjt_mec.bin`, the `gc_9_4_4_*` and `gc_9_5_0_*` equivalents, `sdma_4_4_2.bin`,
`sdma_4_4_4.bin`, `sdma_4_4_5.bin`, and `psp_13_0_6_*`/`psp_13_0_14_*`.

## 2. Instances and addressing

### 2.1 Which copy of a block a register access goes to

| Block | Copies | Index used by the driver | Register base |
|---|---|---|---|
| GC (incl. GFXHUB 1.2, CP, RLC) | one per XCC | logical XCC n (0..count-1); converted to the physical instance with GET_INST (n-th set bit of the XCC mask) | discovery base of that GC instance |
| MMHUB 1.8 | one per AID | physical AID index i, walked over the AID mask | discovery base of MMHUB instance i |
| SDMA 4.4.2 | one per engine, 4 per AID | logical engine n, converted with GET_INST over the SDMA mask; AID = physical engine / 4 | discovery base of SDMA instance (segment 0) |
| OSSSYS 4.4.2 (IH) | instance 0 only is used | 0 | discovery base of OSSSYS instance 0 |
| NBIO 7.9 | per AID | 0 for almost everything; AID i through the SMN path for the S2A doorbell and doorbell-fence registers | instance 0 base, or SMN (below) |
| HDP 4.4 | instance 0 only is used | 0 | |
| VCN / JPEG | one per AID | logical, harvest information ignored | |

Logical instance numbers are assigned in mask order (lowest set bit first) for GC, SDMA and VCN; the AID and MMHUB index is the
physical AID number. The present AIDs are derived from the SDMA mask (Vega.md 1.5).

Registers of AID i > 0 that are not in its MMIO window are reached through the indirect PCIE index/data pair (NBIO
`BIF_BX0_PCIE_INDEX2`, `_INDEX2_HI`, `_DATA2`) at the SMN address (register byte offset) + ((i & 3) << 32) + (1 << 34). Source:
`amdgpu_reg_access.c` (the SMN base helper) and the `WREG32_SOC15_EXT` use in `nbio_v7_9.c`.

### 2.2 VM hubs

The driver numbers hubs GFXHUB(n) = n (one per XCC, n = 0-7) and MMHUB0(i) = 8 + i (one per AID, i = 0-3); a device has
count(XCC) GFXHUBs and count(AID) MMHUBs. Every compute ring of XCC n and its KIQ use GFXHUB(n); every SDMA engine on AID i uses
MMHUB0(i). Each hub is a full copy: page-table base, contexts, invalidation engines and fault status must all be programmed per copy.

### 2.3 Instances per compute partition

For a compute partition p (Vega.md 1.5) with x XCCs per partition, s = ceil(SDMA engines / partitions) and v = ceil(VCNs /
partitions):

| IP in the partition | Instance mask (logical) |
|---|---|
| GFXHUB and GFX | bits p*x .. p*x + x - 1 |
| SDMA | bits p*s .. p*s + s - 1 |
| VCN | bits q*v .. q*v + v - 1 with q = p / (partitions / VCNs) when partitions exceed VCNs, else q = p |

Resuming one partition runs, in this order, the GFXHUB resume (fault defaults, then GART enable of those XCCs, skipped on a VF), the
GFX resume (constants, RLC on bare metal, CP) and the SDMA resume of its engines; suspend runs the GFXHUB disable, GFX teardown
(KCQ unmap, KIQ teardown, MEC halt) and SDMA stop. VCN has no per-partition functions in Linux yet.

## 3. Initialisation order

1. Common block (during software init, before GMC): NBIO init (doorbell fence and BACO bits, Vega.md 1.5), HDP register remap
   (bare metal), doorbell aperture on (`BIFC_DOORBELL_ACCESS_EN_PF` = 0xFFFFF, `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN`
   = 1), then the SDMA doorbell ranges (section 7). The SDMA ranges must exist before any CP ring test because a doorbell write
   that matches no SDMA/IH/VCN range is routed to the CP.
2. GMC (during software init): memory ranges (section 9.1), GART, then hardware init: HDP init and flush, fault defaults of every
   GFXHUB and MMHUB, a legacy TLB flush of every hub, GART enable on the GFXHUBs then the MMHUBs (sections 4 and 5).
3. IH (section 6). On a VF the PSP comes first, then IH.
4. PSP (firmware load for RLC, MEC and SDMA unless loaded directly) and SMU.
5. GFX (section 3.1 and 8), then SDMA (section 7), then VCN/JPEG.

### 3.1 GFX hardware init (all XCCs)

1. Cleaner shader buffer filled (MEC firmware >= 153 on GC 9.4.3/9.4.4; see 8.9).
2. Golden settings, bare metal only (Vega.md 1.5).
3. Constants (8.1) on every XCC.
4. RLC resume (8.2) on every XCC; skipped entirely on a VF.
5. CP resume (8.3, 8.4) including the partition set-up.
6. Enable the privileged-register, privileged-instruction and bad-opcode interrupts (8.7). When kernel compute queues are disabled,
   the per-pipe end-of-pipe interrupts are enabled for user queues instead.

## 4. GFXHUB 1.2 (one per XCC)

The sequence is Vega.md 9.5 steps 1-8, run on each XCC of the mask with that XCC's GC registers. Differences:

1. GART context: START = vram_start when the VF supports XGMI page migration, else fb_start, for the PDB0 path; the PDB0 path is
   used when the GPU is attached to the CPU over XGMI or that VF migration is on.
2. System aperture: `MC_VM_AGP_BASE/BOT/TOP` are always written (through the RLC path, so a VF can write them); the aperture
   low/high, default page and protection-fault default address and `VM_L2_PROTECTION_FAULT_CNTL2` (ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY
   = 1, ENABLE_RETRY_FAULT_INTERRUPT = 1) only on bare metal. The aperture-disable values of Vega.md 9.5 step 2 are written only
   when the PDB0 path is used and the GPU is attached to the CPU.
3. `MC_VM_MX_L1_TLB_CNTL` as in Vega.md 9.5 step 3.
4. L2 (bare metal only): as Vega.md 9.5 step 4, with `VM_L2_CNTL4` VMC_TAP_PDE_REQUEST_PHYSICAL and VMC_TAP_PTE_REQUEST_PHYSICAL = 1
   when attached to the CPU over XGMI or when the part is an APU in native mode ("app APU", 9.1), else 0.
5. `VM_CONTEXT0_CNTL` as Vega.md 9.5 step 5.
6. Identity aperture off: bare metal only.
7. Contexts 1-15: as Vega.md 9.5 step 7, but RETRY_PERMISSION_OR_INVALID_PAGE_FAULT = 1 always on these parts (retry faults stay
   enabled so that XNACK can be turned on per process in the SQ), whatever the no-retry setting.
8. Invalidation engines 0-17: range LO 0xFFFFFFFF, HI 0x1F.

Fault defaults (`VM_L2_PROTECTION_FAULT_CNTL`): as Vega.md 9.5 (every *_ENABLE_DEFAULT = v, CRASH_ON_NO_RETRY_FAULT and
CRASH_ON_RETRY_FAULT = !v). Disable: as Vega.md 9.5 (contexts off, L1 TLB off, L2 off, `VM_L2_CNTL3` = 0); the L2 part is skipped on a VF.

XGMI information is read from XCC 0: `MC_VM_XGMI_LFB_CNTL` PF_MAX_REGION (bits 7:4) and PF_LFB_REGION (bits 3:0), `MC_VM_XGMI_LFB_SIZE`
PF_LFB_SIZE (bits 16:0, units of 16 MiB). XGMI is on when PF_MAX_REGION is non-zero or the GPU is attached to the CPU; then
nodes = PF_MAX_REGION + 1 (at most 8), this node's ID = PF_LFB_REGION (at most 7) and the node segment size = PF_LFB_SIZE << 24.
The VRAM base offset of PTEs is `MC_VM_FB_OFFSET` (XCC 0) << 24 plus node ID x segment size.

## 5. MMHUB 1.8 (one per AID)

`mmhub_v1_8.c` runs every step on each present AID i, with MMHUB instance i's registers. The framebuffer location is read from
MMHUB instance 0 (`MC_VM_FB_LOCATION_BASE/TOP` FB_BASE/FB_TOP, each << 24).

GART enable, in order:

1. Context 0 page-table base on every AID: the PDB0 table when the PDB0 path is used, else the GART table. START/END: with PDB0,
   START = (vram_start if VF migration is on, else fb_start) and END = gart_end; otherwise gart_start and gart_end (all >> 12 for
   LO32, >> 44 for HI32).
2. System aperture (skipped on a VF): `MC_VM_AGP_BASE` = 0, `MC_VM_AGP_BOT/TOP` = agp_start/agp_end >> 24, `MC_VM_SYSTEM_APERTURE_LOW_ADDR`
   = min(fb_start, agp_start) >> 18, `..._HIGH_ADDR` = max(fb_end, agp_end) >> 18. When the PDB0 path is used (whether or not the
   GPU is attached to the CPU, unlike GFXHUB 1.2): AGP_BOT = 0xFFFFFF, AGP_TOP = 0, FB_LOCATION_TOP = 0, FB_LOCATION_BASE =
   0x00FFFFFF, aperture LOW = 0x3FFFFFFF, HIGH = 0. Then default page address (`MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB/MSB` = scratch
   page physical address >> 12 / >> 44), protection-fault default address (dummy page >> 12 / >> 44) and
   `VM_L2_PROTECTION_FAULT_CNTL2.ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY` = 1 (no retry-fault interrupt bit on the MMHUB).
3. `MC_VM_MX_L1_TLB_CNTL`: ENABLE_L1_TLB 1, SYSTEM_ACCESS_MODE 3, ENABLE_ADVANCED_DRIVER_MODEL 1, SYSTEM_APERTURE_UNMAPPED_ACCESS 0,
   MTYPE UC, ATC_EN 1, on every AID. When the VF is told that this register is written indirectly, the value is built from AID 0's
   current value and sent once to the PSP with the "program register without ring" call and register ID 25 (`PSP_REG_MMHUB_L1_TLB_CNTL`;
   the IH IDs of the same list are 0, 1, 2 for rings 0-2).
4. L2 (skipped on a VF): as Vega.md 9.5 step 4 (`VM_L2_CNTL3` from reset value 0x80100007, `VM_L2_CNTL4` from 0xC1), with
   VMC_TAP_PDE/PTE_REQUEST_PHYSICAL = 1 when attached to the CPU or app APU.
5. SDMA snoop (skipped on a VF): in each of the five DAGBs (`DAGB0_WRCLI_GPU_SNOOP_OVERRIDE` index 0x60, `_VALUE` 0x61, DAGB stride
   0x80 dwords) set bit 15 (the SDMA client) in both registers, so SDMA writes probe-invalidate cached lines.
6. `VM_CONTEXT0_CNTL`: ENABLE_CONTEXT 1, PAGE_TABLE_DEPTH and PAGE_TABLE_BLOCK_SIZE of VMID 0 (PDB0: 1 and 12; else 0 and 0),
   RETRY_PERMISSION_OR_INVALID_PAGE_FAULT 0. This is done on a VF too.
7. Identity aperture off (skipped on a VF): Vega.md 9.5 step 6.
8. Contexts 1-15: ENABLE_CONTEXT 1, depth and block size as GFXHUB, all seven *_PROTECTION_FAULT_ENABLE_DEFAULT = 1,
   RETRY_PERMISSION_OR_INVALID_PAGE_FAULT = 1 always, START = 0, END = max_pfn - 1. Done on a VF too.
9. Invalidation engines 0-17: range LO 0xFFFFFFFF, HI 0x1F.

Fault defaults (bare metal only), on every AID: RANGE, PDE0, PDE1, PDE2, TRANSLATE_FURTHER, NACK, DUMMY_PAGE, VALID, READ, WRITE and
EXECUTE _PROTECTION_FAULT_ENABLE_DEFAULT = v; when v = 0 also CRASH_ON_NO_RETRY_FAULT = 1 and CRASH_ON_RETRY_FAULT = 1. When v = 1
the two CRASH bits keep whatever value they had (GFXHUB 1.2 clears them). Linux sets v = 0 only with the "stop on every VM fault"
debug option, so on a normal boot the CRASH bits keep their reset value on the MMHUB.

Disable: on every AID write `VM_CONTEXTn_CNTL` = 0 for n = 0-15; on bare metal clear `VM_L2_CNTL.ENABLE_L2_CACHE` and write
`VM_L2_CNTL3` = 0; then clear ENABLE_L1_TLB and ENABLE_ADVANCED_DRIVER_MODEL in `MC_VM_MX_L1_TLB_CNTL` (through the PSP when indirect).

There is no MMHUB golden table and no driver clock gating for MMHUB 1.8 (its clock-gating hooks do nothing).

## 6. Interrupts: one IH for all dies

### 6.1 Where interrupts go

Linux programs only OSSSYS instance 0 (on AID 0) and NBIO instance 0's IH doorbell range. Interrupts of every XCD and every AID
arrive in that one IH, and the IV entry's node ID (dword 3 bits 23:16, Vega.md 14.3) tells which die raised it:

| Node ID | Die | Physical instance it maps to |
|---:|---|---:|
| 0 | AID 0 | AID 0 |
| 1 | AID 0, XCD 0 | XCC 0 |
| 2 | AID 0, XCD 1 | XCC 1 |
| 4 | AID 1 | AID 1 |
| 5 | AID 1, XCD 0 | XCC 2 |
| 6 | AID 1, XCD 1 | XCC 3 |
| 8 | AID 2 | AID 2 |
| 9 | AID 2, XCD 0 | XCC 4 |
| 10 | AID 2, XCD 1 | XCC 5 |
| 12 | AID 3 | AID 3 |
| 13 | AID 3, XCD 0 | XCC 6 |
| 14 | AID 3, XCD 1 | XCC 7 |

So node = 4 x AID + {0: the AID itself, 1: its first XCD, 2: its second XCD}; node mod 4 = 3 is reserved. To turn a node into a
logical XCC: count the present XCCs among physical XCCs 0..node/2 and subtract 1. SDMA engines and the MMHUB report the AID's node.

### 6.2 Rings

| Ring | Size | Doorbell (64-bit slot, see 7.1) | Notes |
|---|---|---|---|
| 0 | 256 KiB | IH slot 0x1A0 (dword 0x340) | all interrupts; write-back slot for the write pointer |
| 1 | 4 KiB | 0x1A1 (dword 0x342) | retry page faults; RB_FULL_DRAIN_ENABLE = 1 |
| 2 | not created on OSSSYS 4.4.2 and 4.4.5 | | the 4.4.2 header has no ring-2 registers |
| soft ring | 16 KiB (512 retry-CAM entries) | memory only | faults re-queued by software |
| retry CAM | | 0x1A3 (dword 0x346) | acknowledges retry faults |

On an APU (GC 9.4.3 APU, OSSSYS 4.4.2) rings 0, 1 and the soft ring are addressed by MC address (`IH_RB_CNTL.MC_SPACE` = 4);
otherwise by bus address (MC_SPACE = 1).

### 6.3 IH initialisation (OSSSYS 4.4.2)

The steps of Vega.md 14.2 for the "Vega 20 IH" variant, with these values:

1. Disable all rings (each ring: RB_ENABLE 0, RB_GPU_TS_ENABLE 1, ENABLE_INTR 0 on ring 0; `IH_RB_RPTR` = `IH_RB_WPTR` = 0).
2. NBIO 7.9 IH control: `BIF_BX0_INTERRUPT_CNTL2` = dummy page bus address >> 8; `BIF_BX0_INTERRUPT_CNTL`: IH_DUMMY_RD_OVERRIDE = 0,
   IH_REQ_NONSNOOP_EN = 0.
3. Bare metal: read `IH_CHICKEN` (OSSSYS index 0x18D on 4.4.x; 0x18C in the 4.2.0 header the driver includes, so the driver
   defines the 4.4.x index itself), set MC_SPACE_GPA_ENABLE (bit 4) when the rings use bus addresses, write it back. The PSP does not
   program this register on these parts.
4. Rings 0 and 1: `IH_RB_BASE` = address >> 8, `IH_RB_BASE_HI` = (address >> 40) & 0xFF; `IH_RB_CNTL`: MC_SPACE (1 or 4),
   WPTR_OVERFLOW_CLEAR 1, WPTR_OVERFLOW_ENABLE 1, RB_SIZE = log2(bytes / 4), WPTR_WRITEBACK_ENABLE 1, MC_SNOOP 1, MC_RO 0, MC_VMID 0,
   plus RPTR_REARM = MSI enabled (ring 0) or RB_FULL_DRAIN_ENABLE 1 (ring 1). A VF sends this value to the PSP (IDs 0 and 1) instead.
   Ring 0 only: `IH_RB_WPTR_ADDR_LO/HI` = write-back address (high & 0xFFFF). Then `IH_RB_WPTR` = `IH_RB_RPTR` = 0 and
   `IH_DOORBELL_RPTR` = OFFSET doorbell dword | ENABLE.
5. NBIO doorbell range for the IH (bare metal; section 7.2).
6. Bus mastering on.
7. `IH_DOORBELL_RETRY_CAM` (0x88) = OFFSET 0x346 | ENABLE (bit 28); `IH_RETRY_INT_CAM_CNTL` (0xEA on 4.4.x) ENABLE (bit 16) = 1.
8. Enable each ring: RB_ENABLE 1, RB_GPU_TS_ENABLE 1, written with WPTR_OVERFLOW_CLEAR 0, then 1, then 0 together with ENABLE_INTR 1 on
   ring 0 (Vega.md 14.2 step 8); through the PSP on a VF.
9. Mark the soft ring enabled.

### 6.4 Retry faults with the CAM

A retry fault (IV src_data[1] bit 7) first arrives on ring 0 or ring 1. If it arrived on ring 0, it is copied to the soft ring (the
hardware did not delegate it). When processed from ring 1 or the soft ring: handle the fault (fill the page tables for that PASID and
address, using the node ID to find the partition), then write the CAM entry index (src_data[2] & 0x3FF) to the retry-CAM doorbell
(dword 0x346) to release the CAM entry, so that further faults on that page are delivered again. The fault address and status
decoding are those of Vega.md 9.7; the hub is MMHUB0(node / 4) for client VMC (0x12), and the GFXHUB of the logical XCC from the node
for the UTCL2 client.

### 6.5 Interrupt routing to compute partitions

Each KFD node (one per compute partition) accepts an IV when the node-ID bit is in its interrupt bitmap and the VMID belongs to the
node. The bitmap has, for every physical XCC m of the partition, bits (m odd ? 0b101 : 0b011) << (4 x (m / 2)): the XCD's own node and
its AID's node. On a single-AID part every IV goes to the first node.

### 6.6 Graphics and SDMA interrupt sources

CP interrupts use client GRBM_CP (0x14), the source IDs of Vega.md 14.4 and the ring-ID decode me = (ring_id & 0xC) >> 2, pipe =
ring_id & 3, queue = (ring_id & 0x70) >> 4; the XCC comes from the node ID (6.1). SDMA interrupts use clients SDMA0 (0x08), SDMA1
(0x09), SDMA2 (0x01) and SDMA3 (0x04) for the four engines of an AID, and the node ID to pick the AID (7.6). A VF that owns only XCC 0
(XCC mask 0x1) sees its two SDMA engines report as SDMA2 and SDMA3 and maps them to engines 0 and 1.

## 7. Doorbells and SDMA 4.4.2

### 7.1 Doorbell assignment (layout 1)

All values are 64-bit doorbell slots (the doorbell dword index is twice the slot; Vega.md 1.5 has the per-XCC block):

| Owner | Slot | Dword index |
|---|---|---|
| KIQ of XCC n | 0x000 + 0x20 n | (0x000 + 0x20 n) x 2 |
| Kernel compute ring r of XCC n | 0x008 + 0x20 n + r | x 2 |
| User queues of XCC n | 0x010-0x01F + 0x20 n | |
| SDMA engine e (logical) | 0x100 + 10 e | 0x200 + 20 e |
| IH ring 0 / ring 1 / retry CAM | 0x1A0 / 0x1A1 / 0x1A3 | 0x340 / 0x342 / 0x346 |
| VCN | 0x1B0-0x1E8 | |

Each SDMA engine owns a range of 20 dwords (10 slots); the SDMA ring uses the first slot.

### 7.2 NBIO 7.9 doorbell routing

Two registers route a doorbell range: a `DOORBELL0_CTRL_ENTRY_n` on NBIO instance 0 (range offset [9:0] in dwords, range size
[14:10], fence-enable [20:16]) and an `S2A_DOORBELL_ENTRY_n_CTRL` on the AID that owns the engine (ENABLE [0], AWID [5:1],
FENCE_ENABLE [6], RANGE_OFFSET [16:7], RANGE_SIZE [24:17], AWADDR_31_28_VALUE in the high bits; full field list in the register
companion). Written on bare metal only (a hypervisor programs them for a VF).

SDMA engine e (physical instance d = GET_INST(e), AID a = d / 4): `DOORBELL0_CTRL_ENTRY_k` at register offset + 4a (on NBIO 0) =
RANGE_OFFSET dword index (0x200 + 20 e) | RANGE_SIZE 20; S2A register on AID a = ENABLE 1 | RANGE_SIZE 20 | the per-slot values:

| d mod 4 | DOORBELL0 entry | S2A entry | AWID | S2A RANGE_OFFSET | AWADDR_31_28 |
|---:|---|---|---:|---:|---:|
| 0 | ENTRY_1 | ENTRY_1 | 0xE | 0xE | 0x1 |
| 1 | ENTRY_2 | ENTRY_2 | 0x8 | 0x8 | 0x2 |
| 2 | ENTRY_3 | ENTRY_5 | 0x9 | 0x9 | 0x8 |
| 3 | ENTRY_4 | ENTRY_6 | 0xA | 0xA | 0x9 |

(The driver builds every S2A value with the ENTRY_1 field layout; the six S2A registers share it.)

IH: `DOORBELL0_CTRL_ENTRY_0` = RANGE_OFFSET 0x340 | RANGE_SIZE 8; `S2A_DOORBELL_ENTRY_3_CTRL` = ENABLE 1, AWID 0, RANGE_OFFSET 0,
RANGE_SIZE 8, AWADDR_31_28 0; both on instance 0 only. Without doorbells both are written with size 0.

VCN on AID a: `DOORBELL0_CTRL_ENTRY_17` at register offset + a = RANGE_OFFSET (VCN doorbell) | RANGE_SIZE (0x9, or 0xB on GC 9.5.0)
| fence-enable 0x4 when a > 0; `S2A_DOORBELL_ENTRY_4_CTRL` on AID a = ENABLE 1, AWID 4, RANGE_OFFSET 4, RANGE_SIZE as above,
AWADDR_31_28 4.

Doorbell self-ring aperture: `BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_BASE_LOW/HIGH` = doorbell BAR bus address, `..._CNTL` = EN 1,
MODE 1, SIZE 0; written 0 to disable.

### 7.3 Engines and firmware

- Four engines per AID; logical engine e is physical d = GET_INST(e) on AID d / 4. Rings are named sdma<AID>.<d mod 4>.
- One firmware image serves every engine: `sdma_4_4_2.bin` (GC 9.4.3), `sdma_4_4_4.bin`, `sdma_4_4_5.bin` (GC 9.5.0).
- Golden settings, per engine: `SDMA_GB_ADDR_CONFIG` and `SDMA_GB_ADDR_CONFIG_READ`: NUM_BANKS = 4, PIPE_INTERLEAVE_SIZE = 0 (other
  fields kept).
- The page queue is never enabled on SDMA 4.4.2/4.4.5 (Linux's firmware check returns "no" for every version); only the gfx queue
  is used. VM PTE updates and buffer moves go through the gfx queue.
- Each engine's VM hub is MMHUB0(its AID).

### 7.4 Start (per engine mask)

1. Bare metal: if the firmware is loaded directly (not by the PSP) and this is not a restore after an engine reset: per engine halt
   (`SDMA_F32_CNTL.HALT` = 1), `SDMA_UCODE_ADDR` = 0, write the image dwords to `SDMA_UCODE_DATA`, `SDMA_UCODE_ADDR` = firmware version.
   Then un-halt (skipped when the PSP loads firmware) and enable context switching: `SDMA_CNTL.AUTO_CTXSW_ENABLE` = 1, optional
   phase quanta (Vega.md 13.1 step 3), `SDMA_UTCL1_TIMEOUT` = 0x00800080.
   VF: disable context switching, stop the queues and halt instead (Vega.md 13.1).
2. Per engine: `SDMA_SEM_WAIT_FAIL_TIMER_CNTL` = 0; gfx-queue resume (7.5); `SDMA_CNTL.UTC_L1_ENABLE` = 1; on SDMA below 4.4.5 also
   `SDMA_CNTL.CTXEMPTY_INT_ENABLE` = 1; bare metal with direct firmware load: `SDMA_F32_CNTL.HALT` = 0.
3. VF: context switching and un-halt now. Bare metal: no power-gating step (empty for 4.4.2).
4. Ring test on each engine.

### 7.5 Gfx-queue resume

1. `SDMA_GFX_RB_CNTL` = current value with RB_SIZE = log2(ring bytes / 4) (RB_ENABLE still 0).
2. `SDMA_GFX_RB_RPTR_ADDR_HI` = high 32 bits, `_LO` = low 32 bits & ~3 of the read-pointer write-back slot; RPTR_WRITEBACK_ENABLE = 1 is
   kept for the final RB_CNTL write.
3. `SDMA_GFX_RB_BASE` = ring address >> 8, `SDMA_GFX_RB_BASE_HI` = address >> 40.
4. `SDMA_GFX_MINOR_PTR_UPDATE` = 1; `RB_RPTR`, `RB_RPTR_HI`, `RB_WPTR`, `RB_WPTR_HI` = 0.
5. `SDMA_GFX_DOORBELL.ENABLE` = 1, `SDMA_GFX_DOORBELL_OFFSET.OFFSET` = doorbell dword index (0x200 + 20 e).
6. Write the current write pointer (bytes, 64-bit); `SDMA_GFX_MINOR_PTR_UPDATE` = 0.
7. `SDMA_GFX_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer poll slot; `SDMA_GFX_RB_WPTR_POLL_CNTL.F32_POLL_ENABLE` = 1 on a VF, 0 on bare metal.
8. `SDMA_GFX_RB_CNTL` with RB_ENABLE = 1 and RPTR_WRITEBACK_ENABLE = 1; `SDMA_GFX_IB_CNTL.IB_ENABLE` = 1.

Stop: RB_ENABLE = 0, IB_ENABLE = 0, `SDMA_CNTL.UTC_L1_ENABLE` = 0 (via the queue stop), doorbell off; then halt, except on bare metal
during a GPU reset, where the engine is left running because its firmware must answer the reset's FREEZE request.

### 7.6 Packets, interrupts, idle

- Packets are those of Vega.md 13.1. HDP flush: POLL_REGMEM with HDP_FLUSH = 1 on NBIO `BIF_BX_PF0_GPU_HDP_FLUSH_REQ/DONE`, reference
  and mask = the SDMA0 bit (10) shifted left by (engine mod 4): bits 10, 11, 12, 13 (SDMA0, SDMA1, RSVD_ENG0, RSVD_ENG1), poll interval
  10. Compute rings use CP2 (bit 2) shifted left by the pipe, the KIQ uses CP9 (bit 9), poll interval 0x20.
- Interrupt sources (client per engine slot, 6.6): trap 224, SRAM ECC 228, VM hole 242, doorbell invalid 244, poll timeout 246,
  SRBM write 247, context empty 243. Trap: `SDMA_CNTL.TRAP_ENABLE`. To find the engine: slot s from the client ID, then the engine
  among s, s + 4, s + 8, ... whose AID equals the node ID's physical AID. Ring ID 0 = gfx queue.
- Idle: `SDMA_STATUS_REG.IDLE` on every engine.
- Clock gating (flag SDMA_MGCG is set for these parts): clear `SDMA_CLK_CTRL` SOFT_OVERRIDE0-5 to enable, set them to disable.
  Light sleep (`SDMA_POWER_CNTL.MEM_POWER_OVERRIDE`) is not driver-controlled here (the SDMA_LS flag is not set).

### 7.7 Engine reset

Per-queue reset is offered on bare metal when the MEC firmware is at least 0xB0 (GC 9.4.3/9.4.4) or 0xF (GC 9.5.0) and the SMU
reports SDMA reset support:

1. Stop the queue (7.5 stop).
2. Ask the SMU to reset the engine: message `ResetSDMA` (PPSMC 0x4D, SMU 13.0.6) with parameter = 1 << physical engine.
3. Wait 50 us, then poll `SDMA_F32_CNTL.HALT` until 0 (the firmware restarted).
4. Run the start sequence (7.4) for that engine without reloading microcode, and ring-test it.

## 8. Graphics core per XCC

Every register below is the XCC's own copy. Queue, VMID and SE/SH selection go through that XCC's `GRBM_GFX_CNTL` (PIPEID [1:0],
MEID [3:2], VMID [7:4], QUEUEID [10:8]) and `GRBM_GFX_INDEX`; both are written through the RLC path (and shadowed on a VF).

### 8.1 Constants

1. Read the CU masks (8.8) and `DB_DEBUG2` of XCC 0.
2. XNACK chaining: allowed on GC 9.4.3 with MEC firmware >= 184 (bare metal, or a VF permitted to write `SQ_CONFIG1`), and on GC
   9.5.0 with MEC firmware >= 23. Not on GC 9.4.4 yet in Linux.
3. Per XCC, for VMID 0 and each kernel VMID (1 to first-KFD - 1, i.e. 1 and 2), with that VMID selected:
   - `SH_MEM_CONFIG`: ALIGNMENT_MODE = 3 (unaligned), RETRY_DISABLE = 1 when retry faults are off (the default on these GCs is
     "no retry"), ADDRESS_MODE 0.
   - `SH_MEM_BASES`: 0 for VMID 0; otherwise PRIVATE_BASE = 0x1000, SHARED_BASE = 0x2000 (the private and shared apertures at
     0x1000_0000_0000_0000 and 0x2000_0000_0000_0000, >> 48).
4. Per XCC, for the KFD VMIDs (first-KFD = 3 to 15): `SH_MEM_CONFIG` = ADDRESS_MODE 1 (64-bit) | ALIGNMENT_MODE 3; `SH_MEM_BASES` =
   0x60006000 (both apertures at 0x6000 << 48); `SPI_GDBG_PER_VMID_CNTL.TRAP_EN` = 1. Then clear `GDS_VMIDn_BASE` and `GDS_VMIDn_SIZE`
   (stride 2 registers), `GDS_GWS_VMIDn` and `GDS_OA_VMIDn` for those VMIDs.
5. Per XCC, for VMIDs 1-15: clear the same four GDS registers (there is no GDS memory on these parts; GWS 64 and OA 16 entries
   exist for the KFD).
6. When XNACK chaining is allowed: `SQ_CONFIG1.DISABLE_XNACK_CHECK_IN_RETRY_DISABLE` = 1 (read-modify-write).
   Linux reads this register from the physical XCC but writes it with the logical XCC number; the two differ only when the XCC mask
   has holes. Write it on the physical XCC, as every other per-XCC access does.
7. Restore `GRBM_GFX_CNTL` = 0 on the same XCC (Linux resets XCC 0's selection after the first loop and the XCC's own selection
   after the second; the end state is the same).

The first KFD VMID is 3 on every multi-AID part (1 when all kernel queues, VCN/JPEG kernel queues and SDMA kernel submission are
disabled).

### 8.2 RLC (bare metal only; a VF skips all of 8.2)

Per XCC:

1. Firmware loaded directly (not by the PSP):
   1. Stop: `RLC_CNTL.RLC_ENABLE_F32` = 0; clear CNTX_BUSY_INT_ENABLE, CNTX_EMPTY_INT_ENABLE and CMP_BUSY_INT_ENABLE in
      `CP_INT_CNTL_RING0`; for every SE and SH select it in `GRBM_GFX_INDEX` (instance broadcast) and poll
      `RLC_SERDES_CU_MASTER_BUSY` until 0; select broadcast again; poll `RLC_SERDES_NONCU_MASTER_BUSY` until SE_MASTER_BUSY,
      GC_MASTER_BUSY, TC0_MASTER_BUSY and TC1_MASTER_BUSY are all 0 (each poll 1 us steps, usual timeout). A timeout on a CU poll
      is reported, broadcast is selected again and the non-CU poll is skipped; a timeout on the non-CU poll is ignored. In both
      cases the load continues.
   2. Load: `RLC_GPM_UCODE_ADDR` = 0x2000; write every image dword to `RLC_GPM_UCODE_DATA`; `RLC_GPM_UCODE_ADDR` = firmware version.
   3. Start: `RLC_CNTL.RLC_ENABLE_F32` = 1; wait 50 us; on a discrete part set the three interrupt enables of step 1 again and wait
      50 us.
2. Enter RLC safe mode: `RLC_SAFE_MODE` = CMD (bit 0) | MESSAGE 1 (bits 4:1); poll until CMD reads 0 (1 us steps).
3. `RLC_CGCG_CGLS_CTRL` = 0 (coarse-grain gating off while setting up).
4. `RLC_SRM_CNTL.SRM_ENABLE` = 1 (save/restore machine on).
5. Exit safe mode: `RLC_SAFE_MODE` = CMD only (no wait).

Other RLC facts:

- Soft reset of the RLC: `GRBM_SOFT_RESET.SOFT_RESET_RLC` = 1, wait 50 us, = 0, wait 50 us.
- RLC "enabled" test: `RLC_CNTL.RLC_ENABLE_F32` of XCC 0.
- SPM VMID: `RLC_SPM_MC_CNTL.RLC_SPM_VMID` = 0xF at init, per XCC.
- Registers that must be written through the RLC path (RLCG) on a VF: `GRBM_GFX_INDEX` and `SQ_IND_INDEX`. The RLCG scratch interface
  per XCC is `SCRATCH_REG0`-`3`, `GRBM_GFX_CNTL`, `GRBM_GFX_INDEX` and `RLC_SPARE_INT` of that XCC (protocol: Vega.md 6.2).
- Firmware: `<prefix>_rlc.bin` (for example `gc_9_4_3_rlc.bin`).

### 8.3 MEC load and partition set-up

1. Partition (once, before the XCCs): a VF reads the mode (Vega.md 1.5) and the XCCs per partition from `CP_HYP_XCP_CTL`
   NUM_XCC_IN_XCP, then builds its partitions; bare metal restores the saved mode on resume, or, when the current mode reads as
   unknown, switches to the requested (or automatic) mode.
2. Per XCC, clear the three GUI-idle interrupt enables of 8.2.
3. Firmware loaded directly:
   1. `CPC_PSP_DEBUG.UTCL2IUGPAOVERRIDE` = 1.
   2. Halt the MEC: `CP_MEC_CNTL` = MEC_INVALIDATE_ICACHE | MEC_ME1_PIPE0-3_RESET | MEC_ME2_PIPE0-1_RESET | MEC_ME1_HALT | MEC_ME2_HALT;
      wait 50 us.
   3. `CP_CPC_IC_BASE_CNTL`: VMID 0, CACHE_POLICY 0. `CP_CPC_IC_BASE_LO` = image GPU address & 0xFFFFF000, `CP_CPC_IC_BASE_HI` = high
      32 bits (the image lives in a GTT buffer).
   4. `CP_MEC_ME1_UCODE_ADDR` = jump-table offset; write the jump-table dwords (jt_size of them, starting at jt_offset in the image) to
      `CP_MEC_ME1_UCODE_DATA`; `CP_MEC_ME1_UCODE_ADDR` = firmware version. MEC2 runs the same image and is not loaded separately.
4. Firmware loaded by the PSP: only halt the MEC (step 3.2).
5. KIQ (8.4), then the kernel compute queues (8.5), then a ring test of each compute ring of the XCC.
6. Set the GUI-idle interrupt enables again.

Firmware: `<prefix>_mec.bin`; a VF first tries `<prefix>_sjt_mec.bin`. The MEC2 version is taken to equal MEC1's.

### 8.4 KIQ per XCC

- Queue: walking the queue numbers (MEC x 32 + pipe x 8 + queue) downwards from the highest, the first one that is not a kernel
  compute queue, has queue index 0 and is not on MEC2 pipes 2-3; with the default ring set this is MEC2 (me 2), pipe 1, queue 0.
  Queue 0 is required because the RLC's idle/save/load commands work only on queue 0. Name `kiq_<xcc>.<me>.<pipe>.<queue>`; ring 1024 bytes; EOP buffer one
  4 KiB page in GTT; doorbell dword (0x000 + 0x20 xcc) x 2; VM hub GFXHUB(xcc).
- `RLC_CP_SCHEDULERS` (XCC's own, RLC path): low byte = (me << 5) | (pipe << 3) | queue, written with bit 7 set.
- MQD (Vega.md 10.5, `v9_mqd`): differences are only that `compute_static_thread_mgmt_se0`-`se3` are set to 0xFFFFFFFF (four SEs per
  XCC, not eight) and that `CP_HQD_PQ_DOORBELL_CONTROL.DOORBELL_MODE` (bit 0) = 1 in multi-VF SR-IOV mode. The MQD is filled with the
  queue selected on that XCC; a saved copy is restored on reset/resume as in Vega.md 10.6.
- HQD programming order: Vega.md 10.6 step 3, with the doorbell range per XCC: `CP_MEC_DOORBELL_RANGE_LOWER` = ((0x000 + 0x20 xcc)
  x 2) << 2 and `CP_MEC_DOORBELL_RANGE_UPPER` = ((0x01F + 0x20 xcc) x 2) << 2 (byte offsets of the XCC's first and last CP doorbell).
- Teardown (bare metal, not during reset or suspend): Vega.md 10.6 KIQ fini on that XCC's KIQ. A VF instead clears
  `CP_PQ_WPTR_POLL_CNTL.EN` so the CP stops polling the write-back slot.

### 8.5 Kernel compute queues per XCC

- MEC topology: 2 MECs, 4 pipes each, 8 queues per pipe. Default 8 kernel queues per XCC, spread over MEC1's pipes: queue i on
  pipe i mod 4, queue i / 4 (queues 0 and 1 of each pipe). Only the first compute ring of the device (ring 0 of XCC 0) is high
  priority (pipe priority HIGH, queue priority MAXIMUM); Linux's test compares against the first ring of the whole array, so the
  first rings of the other XCCs stay at normal priority.
- Ring r of XCC n: doorbell dword (0x008 + 0x20 n + r) x 2; EOP address = EOP buffer + (r + n x rings per XCC) x 4 KiB; ring size
  1024 bytes; name `comp_<n>.<me>.<pipe>.<queue>`; VM hub GFXHUB(n).
- Resume: un-halt the MEC (`CP_MEC_CNTL` = 0); build each MQD with the queue selected on that XCC (or restore the saved copy on
  reset/resume, clearing the ring); then on that XCC's KIQ: SET_RESOURCES with the 64-bit queue mask of the kernel queues and the
  cleaner-shader address, one MAP_QUEUES per ring (Vega.md 10.6), commit, KIQ ring test.
- Fini: UNMAP_QUEUES each kernel queue through the KIQ; on bare metal (not in reset/suspend) also dequeue each queue directly
  (Vega.md 10.6 KIQ fini sequence, per queue), then halt the MEC.

### 8.6 Packets and ring details

- Register offsets inside packets are XCC-local (Vega.md 1.5).
- Fence, IB, KIQ fence, QUERY_STATUS, UNMAP and INVALIDATE_TLBS packets are the GC 9 ones (Vega.md 10.6-10.7). Packet sizes used for
  ring budgeting: SET_RESOURCES 8 dwords, MAP_QUEUES 7, UNMAP_QUEUES 6, QUERY_STATUS 7, INVALIDATE_TLBS 2.
- Cache sync (ACQUIRE_MEM): SH_ICACHE, SH_KCACHE, TC, TCL1 and TC_WB actions, size 0xFFFFFFFF/0xFFFFFF, poll interval 0xA.
- HDP flush: WAIT_REG_MEM write-then-wait on the NBIO HDP flush request/done pair, mask from 7.6, poll interval 0x20.
- Ring test: SET_UCONFIG_REG to `SCRATCH_REG0` (XCC-local offset) with 0xDEADBEEF; IB test: WRITE_DATA (destination memory) of the
  same value.
- Wave limiting while a high-priority job runs, emitted as register writes on the ring: `SPI_WCL_PIPE_PERCENT_GFX` = 0x1F when
  limiting, 0x07FFFFFF when not; for each MEC1 pipe other than the ring's own, `SPI_WCL_PIPE_PERCENT_CS0`-`CS3` = 0x1 when limiting,
  0x7F when not.
- Soft recovery (kill waves of a VMID): `SQ_CMD` = CMD 3, MODE 1, CHECK_VMID 1, VM_ID = vmid.
- NOP 0x3FFF burst; ring alignment mask 0xFF.

### 8.7 Interrupt enables per XCC

- End of pipe: `CP_ME1_PIPEn_INT_CNTL.TIME_STAMP_INT_ENABLE` (MEC1 pipes only).
- Privileged register: `CP_INT_CNTL_RING0.PRIV_REG_INT_ENABLE` and PRIV_REG_INT_ENABLE in each `CP_ME1_PIPEn_INT_CNTL`.
- Bad opcode: `CP_INT_CNTL_RING0.OPCODE_ERROR_INT_ENABLE` and the same field in each `CP_ME1_PIPEn_INT_CNTL`.
- Privileged instruction: `CP_INT_CNTL_RING0.PRIV_INSTR_INT_ENABLE`.
Each enable is written on every XCC.

### 8.8 CU masks and harvesting

Per XCC, per SE and SH (selected in `GRBM_GFX_INDEX`): write the user disable mask into `GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_CUS`;
active CUs = NOT(`CC_GC_SHADER_ARRAY_CONFIG.INACTIVE_CUS` | `GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_CUS`) & the CU-count mask. When every
SE/SH of an XCC has the same CU count, set `CP_CPC_DEBUG.CPC_HARVESTING_RELAUNCH_DISABLE` and `CPC_HARVESTING_DISPATCH_DISABLE` on that
XCC.

### 8.9 Cleaner shader, watchdog, idle, reset

- Cleaner shader: used on GC 9.4.3/9.4.4 with MEC firmware >= 153 (Linux does not enable one on GC 9.5.0); its address goes into
  SET_RESOURCES; jobs that ask for it emit RUN_CLEANER_SHADER (one zero dword).
- Wave watchdog (bare metal only): `SQ_TIMEOUT_CONFIG` read from XCC 0, TIMEOUT_FATAL_DISABLE and PERIOD_SEL (1-0x23; 0x23 when
  out of range) set, then written on every XCC to each SE in turn (SE selected in `GRBM_GFX_INDEX`, SH and instance broadcast),
  and broadcast restored.
- Idle: `GRBM_STATUS.GUI_ACTIVE` = 0 on every XCC (GC 9.4.4: `GRBM_STATUS.SPI_BUSY`).
- Soft reset (XCC 0's `GRBM_SOFT_RESET`): SOFT_RESET_CP, SOFT_RESET_GFX, SOFT_RESET_RLC as on GC 9.
- Single compute-queue reset (bare metal, MEC firmware >= 155 on GC 9.4.3/9.4.4, >= 21 on GC 9.5.0, both queue and pipe reset):
  1. On the XCC's KIQ: UNMAP_QUEUES with action RESET_QUEUES for the queue, then a KIQ ring test.
  2. In RLC safe mode, with the queue selected in `GRBM_GFX_CNTL`, poll `CP_HQD_ACTIVE` bit 0 until 0 (1 us steps).
  3. If step 1 or 2 failed, reset the pipe: in safe mode read `CP_MEC_CNTL`, write it with MEC_ME1_PIPEp_RESET (MEC1, p = 0-3) or
     MEC_ME2_PIPEp_RESET (MEC2, p = 0-1) set, then write the original value back; then repeat step 2.
  4. Rebuild the MQD from its saved copy (ring cleared, write pointer 0), MAP_QUEUES it on the KIQ and ring-test the KIQ (a failure
     after a queue-level reset falls back to step 3); then ring-test the queue itself.
  The KIQ helper used by the KFD for the same purpose writes, in safe mode with the queue selected, `CP_HQD_DEQUEUE_REQUEST` = 2 and
  `SPI_COMPUTE_QUEUE_RESET` = 1, then polls `CP_HQD_ACTIVE`. (Linux passes the logical XCC to the queue selection there while the
  register writes use the physical one; the selection must name the physical XCC.)
- External revision ID (the chip revision reported to user mode, not a microcode version): PCI revision ID + 0x46 on GC
  9.4.3/9.4.4, + 0x50 on GC 9.5.0 (`soc15.c`).

### 8.10 Clock gating per XCC

Clock-gating flags set by the SOC code for this family: GFX_MGCG, GFX_CGCG, GFX_CGLS, GFX_FGCG, REPEATER_FGCG, SDMA_MGCG, VCN_MGCG,
JPEG_MGCG, IH_CG; power gating: VCN, VCN_DPG, JPEG. GFX power gating does nothing on these parts.

Per XCC, inside RLC safe mode:

1. Enable in the order FGCG (SRAM, then repeater), MGCG, CGCG; disable in the reverse order. Each register is written only when the
   new value differs from the old one.
2. FGCG: in `RLC_CGTT_MGCG_OVERRIDE` clear GFXIP_FGCG_OVERRIDE and GFXIP_REP_FGCG_OVERRIDE to enable, set them to disable.
3. MGCG enable: clear GRBM_CGTT_SCLK_OVERRIDE, GFXIP_MGCG_OVERRIDE, RLC_CGTT_SCLK_OVERRIDE and GFXIP_MGLS_OVERRIDE in
   `RLC_CGTT_MGCG_OVERRIDE`. The memory light-sleep enables (`RLC_MEM_SLP_CNTL.RLC_MEM_LS_EN`, `CP_MEM_SLP_CNTL.CP_MEM_LS_EN`) are set
   only with the GFX_MGLS plus RLC_LS / CP_LS flags, which these parts do not have, so they stay as they are. MGCG disable: set the
   four overrides, and clear the two light-sleep enables if they are set.
4. CGCG enable: clear GFXIP_CGCG_OVERRIDE and GFXIP_CGLS_OVERRIDE (the CGLS override is set instead when CGLS is not supported);
   `RLC_CGCG_CGLS_CTRL` = CGCG_EN | CGCG_GFX_IDLE_THRESHOLD 0x2710 (bits 26:8), plus CGLS_EN and CGLS_REP_COMPANSAT_DELAY 0xF;
   `CP_RB_WPTR_POLL_CNTL` = POLL_FREQUENCY 0x100 | IDLE_POLL_COUNT 0x3345 (0x33450100). CGCG disable: clear CGCG_EN and CGLS_EN in
   `RLC_CGCG_CGLS_CTRL` only (the overrides are left alone).

## 9. Memory partitions, NUMA and MTYPE

### 9.1 Memory ranges per partition

- "App APU" (APU in native mode): GC 9.4.3, SMUIO package type APU and a BAR 0 of length 0. It has no VRAM (VRAM size 0, the GART
  table lives in system memory), HBM 8192 bits wide, and its memory ranges come from ACPI: for each logical XCC the ACPI per-XCC
  memory information gives a NUMA node and size; each new node becomes one range; a "no NUMA node" answer makes a single range.
  Source: `amdgpu_gmc.c` with `amdgpu_acpi.c`.
- Discrete: the memory partition mode (Vega.md 1.5 NPS) sets the range count: NPS1 1, NPS2 2, NPS4 4 (3 on an APU in carve-out mode),
  NPS8 8. The ranges are read from the discovery NPS_INFO table (AmdgpuCore.md, discovery tables): version 1 holds the NPS type, a
  count and up to 12 {base address, limit address} pairs; the count must equal the expected range count, each base must be below its
  limit and ranges must not overlap; they are converted to page ranges relative to the VRAM base. After an NPS change (which needs a
  reset) the table is re-read from the copy the firmware leaves in VRAM. Without a usable table, the VRAM (+16 MiB) is split into
  equal page ranges. In both cases the last range is extended to the end of VRAM.
- Partition -> memory range: Vega.md 1.5.
- Supported NPS modes when the hardware does not report them (bare-metal dGPU, GC 9.4.3/9.4.4): NPS1 and NPS4.
- Other GMC facts: VM 256 TiB, 4 levels, block 9 bits, translate-further on; GART 512 MiB; DMA mask 48 bits; XGMI always marked
  supported on multi-AID parts; without a VBIOS, 280 MiB at the top of VRAM is reserved for firmware; VRAM type HBM (HBM3E on GC
  9.5.0, on GC 9.4.4 revision 3, and on GC 9.4.3 variants whose PCI device ID ends in 5); VRAM vendor = `BIF_BIOS_SCRATCH_4` & 0xF.

### 9.2 MTYPE for buffer mappings (amdgpu VM)

MTYPE values: NC 0, RW 1, CC 2, UC 3 (Vega.md 9.4). The local MTYPE "L" is RW by default; a module option selects NC (1) or CC (2).

A mapping first gets the MTYPE the caller requested (default NC). For a valid page of a buffer the driver then computes an MTYPE m
and, only when m is not NC, overwrites the requested one; SNOOPED is always set.

Locality: a buffer is "local" when it is system memory on an APU and the system has at most one possible NUMA node, or when it is VRAM
of this device in the same memory partition as the VM (the buffer's partition memory ID equals the VM's).

| Buffer | m |
|---|---|
| uncached | UC |
| extended-coherent | local: CC; else UC |
| APU, otherwise | local: L; else NC |
| dGPU, local | L |
| dGPU, system memory, GC 9.4.3 / 9.4.4 | UC |
| dGPU, other (remote VRAM; system memory on 9.5.0) | NC |

The plain "coherent" flag does not change the result on these GCs (only "extended-coherent" does).

### 9.3 Per-page NUMA override

Enabled only on an app APU (9.1) with more than one possible NUMA node, GC 9.4.3, and system RAM that is direct-mapped (so the NUMA node
of a page can be found from its DMA address). Applied to mappings that allow it (buffer mappings that are not uncached; SVM ranges):

1. Only PTEs whose MTYPE is NC or UC are considered; the VM must belong to a memory partition (otherwise nothing is done).
2. The page must be RAM (not a PCIe resource).
3. If the page's NUMA node equals the partition's NUMA node: NC becomes L (the local MTYPE), UC becomes CC.

The override is applied page by page when the PTEs are written from a page list, or once for a contiguous range.

### 9.4 MTYPE for shared virtual memory (KFD SVM ranges)

L here is CC for an extended-coherent range, else the module choice (RW by default). SNOOPED is always set.

| Range location | MTYPE |
|---|---|
| VRAM of this device, same memory partition (or either side has no partition) | L |
| VRAM in the same XGMI hive (other partition or other GPU), not extended-coherent | NC |
| VRAM across PCIe (not the same hive), GC 9.4.3 / 9.4.4 | UC |
| other remote VRAM | extended-coherent: UC; else NC |
| system memory, APU, at most one NUMA node | L |
| system memory, APU, several NUMA nodes | extended-coherent: UC; else NC (then the per-page override of 9.3) |
| system memory, dGPU | GC 9.4.3 / 9.4.4 or extended-coherent: UC; else NC |

### 9.5 TLB invalidation differences

- Before every flush (MMIO, KIQ per VMID, and KIQ PASID), the same flush is issued first with FLUSH_TYPE 2 (heavyweight), because of a
  race between TLB fills and concurrent accesses to the same cache line (Vega.md 9.6 does this only for Vega 20 in a hive).
- The invalidation semaphore is never used on multi-AID parts.
- PASID flushes go through the KIQ of the XCC concerned (each partition flushes on its own XCCs' KIQs); every hub in the hub mask
  (all GFXHUBs and MMHUBs) is flushed by the per-VMID path.
- At GMC init every hub gets one legacy flush of VMID 0 through MMIO (engine 17).

## 10. Open items

- Whether AIDs 1-3 expose their own OSSSYS (IH) instance that a driver could program is not known: Linux programs only instance 0 and
  routes every die's interrupts to it by node ID, and no MI300 discovery table is published. Searched: `vega20_ih.c`,
  `aqua_vanjaram.c`, `amdgpu_discovery.c`, every `OSSSYS` instance use in `drivers/gpu/drm/amd/amdgpu`, linux-firmware `amdgpu/`.
  Settle it by dumping the IP discovery table of a real MI300 (list of OSSSYS instances and their bases).
- The absolute register-BAR offsets of each XCC, AID and SDMA engine are known only from the on-chip discovery table; no published
  image or header gives them. Settle by the same dump.
