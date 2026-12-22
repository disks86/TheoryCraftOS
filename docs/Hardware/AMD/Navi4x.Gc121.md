# GC 12.1.0 (SoC v1.0): multi-die compute device

Companion to [Navi4x.md](Navi4x.md). Section 16.6 of the main document gives the differences of the graphics core (per XCC) against
GC 12.0, the partition switch registers, the doorbell map and the bring-up order of the graphics core. This file covers the rest of
the device as the Linux tree drives it: the die topology and how registers on other dies are reached, the IP blocks, compute and
memory partitions, the memory hubs and XGMI attachment, the interrupt handler, NBIO doorbell routing, SDMA 7.1 and LSDMA 7.1, HDP,
SMUIO, the PSP and SMU 15.0.8 interfaces, RAS, UALink and reset. Register offsets and fields are in
[Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md); the PM4 packet subset and the SDMA 7.1 packet differences are in
[Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md).

Register notation as in the main document: `segment:index`, byte offset `4 * (segment base + index)`, fields `NAME[hi:lo]`. Every
segment base comes from the IP discovery table of the device, so no absolute addresses are given.

## 1. Identification

| Item | Value | Source |
|---|---|---|
| GC IP version | 12.1.0 (Mesa level GFX12_1) | `amdgpu_discovery.c` |
| Family id | `AMDGPU_FAMILY_GC_12_0_0`, shared with Navi 4x; user space separates it by the GC minor version | `amdgpu_discovery.c` |
| SoC common block | `soc_v1_0` | `amdgpu_discovery.c` |
| Memory controller block | `gmc_v12_0` (GC 12.1 paths in `gmc_v12_1.c`), GFXHUB `gfxhub_v12_1`, MMHUB 4.2.0 | `gmc_v12_0.c` |
| Graphics block | `gfx_v12_1`, IMU `imu_v12_1`, MES `mes_v12_1` (MES and the MES KIQ always on) | `amdgpu_discovery.c` |
| DMA | SDMA 7.1.0 (`sdma_v7_1`), LSDMA 7.1.0 (`lsdma_v7_1`) | `amdgpu_discovery.c` |
| Firmware processors | MP0 15.0.8 (`psp_v15_0_8`), MP1 15.0.8 (`smu_v15_0_8_ppt`) | `amdgpu_discovery.c`, `amdgpu_psp.c` |
| SMUIO | 15.0.8 | `smuio_v15_0_8.c` |
| NBIO | 6.3.2 | `nbio_v6_3_2.c` |
| Video | VCN 5.0.2 (decode only), JPEG on the same instances | `soc_v1_0.c` |
| Link | UALink IP block `ualink_v1_0` (added for GC 12.1.0 only) | `amdgpu_discovery.c` |
| Memory | HBM4, width 384 x 64 bits, set by the driver (not read from the discovery table) | `gmc_v12_1.c` |
| Interrupt handler | OSSSYS version from the discovery table; see section 9 | `amdgpu_discovery.c` |

The sibling document [AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md) lists, for every hardware IP, which driver file each version
selects; the GC 12.1.0 rows there match this table.

## 2. Die topology and register access

### 2.1 Dies

The device is made of a MID (I/O die), AIDs (active interposer dies) and XCDs (accelerator complex dies). Each XCD carries XCCs, each a
complete compute core with its own GRBM, CP, RLC, IMU, GFXHUB and two SDMA engines. The driver groups XCCs four to an AID: the AID
mask is built from the XCC mask in groups of four bits (an AID is present when any of its four XCCs is). VCN and JPEG come two per AID;
no VCN instance is harvested by the driver.

The RAS layer sizes its tables for at most 16 AIDs per socket and 4 XCDs per AID on GC 12.1 (`amdgpu_ras_mgr.c`).

The die revision word is `MID << 8 | AID << 4 | XCD`, each a 4-bit revision. The MID and AID revisions come from the discovery table's
die information (`die_id` of die 0, bits 11:8 and 7:4); the XCD revision is taken from the PCI revision id (the code marks this as
provisional). The external revision values are in section 16.6 of the main document.

### 2.2 IH node ids

An interrupt carries a node id that names the die that raised it. With the OSSSYS 7.1.0 handler the driver decodes it as follows
(`ih_v7_0.c`, used in fault messages by `gmc_v12_1.c`):

| Node id bits 2:0 | Die (MID index = node id >> 3, 0 or 1) |
|---|---|
| 0 | MID n |
| 1 | AID n |
| 2..5 | XCD (value − 2) of AID n |
| 6, 7 | reserved |

A MID index above 1 is reported as unknown. The physical XCC of an interrupt is `(node & 7) − 2 + (node >> 3) * 4` (main document,
section 16.6).

### 2.3 Registers on other dies

Registers outside die 0 are reached through the 64-bit PCIe index/data pair (`PCIE_INDEX2`, `PCIE_DATA2`, `PCIE_INDEX2_HI` of NBIO
6.3.2). The upper bits of the 64-bit SMN address carry the die selector; the encoding is in section 16.6 of the main document. The
driver forms it from an "extended id" `socket << 6 | die`, where the die is the low two bits.

| Block | Instance | Access |
|---|---|---|
| GC (each XCC) | from the discovery table | direct MMIO through the XCC's segment bases |
| MMHUB 4.2.0 | instance 0 | direct MMIO |
| MMHUB 4.2.0 | instance 1 (on MID 1) | extended access: byte offset = register index × 4 + extension for extended id 3 (socket 0, die 3), that is `3 << 34 | 1 << 32` |
| MPNHT (UALink firmware mailbox) | one | 64-bit SMN through the PCIe index pair (section 16.4) |
| MP1 firmware flags | one | SMN 0x3010024 through the PCIe index pair (section 14) |

When the driver translates an address for its register-access helpers, it keeps only the low 16 bits for addresses in the XCC ranges
0x1260–0x3C00 and 0xA000–0x10000 (dword index), and only the low 18 bits for addresses in the MID 1 range 0x40000–0x80000
(`soc_v1_0.c`). Programs that only use the discovery bases do not need this normalisation.

### 2.4 Selecting an XCC queue

`soc_v1_0` selects ME, pipe, queue and VMID for register access by writing `GRBM_GFX_CNTL` through the RLC shadow path (the same
RLC-mediated write used for the other GC registers that are protected on this part), on the XCC concerned.

The set of registers user space may read through the register-read query is fixed: `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS3`,
`GRBM_STATUS_SE0`, `GRBM_STATUS_SE1`, `CP_STAT`, `CP_STALLED_STAT1`..`3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`,
`CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS` and `GB_ADDR_CONFIG_1`; the last returns the value the
driver cached at start-up.

## 3. Common block (`soc_v1_0`)

Early initialisation:

1. No clock-gating flags are set; the only power-gating flag is VCN dynamic power gating.
2. NBIO register initialisation (section 10.1).
3. A reset on init is never requested.

Late initialisation maps the doorbell self-ring aperture (section 10.2). Hardware init and fini enable and disable the doorbell
aperture.

Reference clock: 100 MHz when the device has no video BIOS, otherwise the SPLL reference clock from the BIOS.

Firmware carve-out ("UMF"): the discovery table's reserved-memory list holds a region with id 2 (master-die UMF). If the reserved
region with id 9 (specific-purpose) has a non-zero base, that base is taken as the VRAM base for the carve-out calculation. The driver
checks that the carve-out lies inside VRAM before reserving it. The region ids are listed in
[AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md).

## 4. Compute partitions (XCP)

The partition-mode encoding, the IMU registers and the MCM address table are in section 16.6 of the main document. This section
gives the rules the driver applies around them (`soc_v1_0.c`).

### 4.1 Current mode

1. The mode is derived from the XCC count: `num_xcc / xccs_per_partition`, with one XCC per partition meaning CPX, and 1, 2, 3, 4
   partitions meaning SPX, DPX, TPX, QPX.
2. On bare metal with a PSP the driver also reads `PARTITION_COMPUTE_STATUS.PARTITION_MODE` from NBIO and warns when the two
   disagree. A virtual function, or a device without a PSP, uses the derived mode.

XCCs per partition for a mode: SPX all, DPX half, TPX a third, QPX a quarter, CPX one.

### 4.2 Automatic mode

When the user asks for "auto", the mode follows the memory partition count: one memory partition gives SPX, as many as the XCC count
gives CPX, two give DPX.

### 4.3 Valid combinations

| Compute mode | Allowed memory partitions (mp) | Further condition on the XCC count (n) |
|---|---|---|
| SPX | 1 | - |
| DPX | 1 or 2 | n even |
| TPX | 1 or 3 | n divisible by 3 |
| QPX | 1 or 4 | n / 4 ≥ 2 |
| CPX | 1 or 4 | n > 1 and n divisible by mp |

Compatible NPS modes offered per compute mode: SPX NPS1; DPX NPS1 or NPS2; TPX, QPX and CPX NPS1 or NPS4; each intersected with the
supported NPS modes of section 5.

### 4.4 Switch sequence

1. Pre-switch: stop the partitions that are changing.
2. Program the new mode: through the PSP spatial-partition command when a PSP is present, otherwise by writing
   `GFX_IMU_PARTITION_SWITCH` on every XCC (`imu_v12_1`, main document section 16.6). The register's 2-bit mode field has codes only
   for SPX, DPX, QPX and CPX, so TPX can be set only through the PSP.
3. Fill the MCM address table only when running in emulation; on hardware the firmware does it.
4. Rebuild the partition list and the resource split (section 4.5).
5. Post-switch: restart.

The memory partition of compute partition `p` is `p / (partitions per memory partition)`; on an APU in application mode it comes
from the ACPI NUMA information instead.

### 4.5 Resource split

| Resource | Per partition |
|---|---|
| XCC | as in 4.1 |
| SDMA engines | two per XCC; the engine count is divided by the partition count, rounded up |
| VCN, JPEG | instance count divided by the partition count, rounded up; when there are more partitions than VCN instances the VCN is shared (marked as shared resource) |
| JPEG rings | per-instance count times the rings per instance |

The resource report gives, per IP, the number of instances a partition owns (`max / partitions`, at least 1) and how many
partitions share one.

## 5. Memory partitions (NPS)

### 5.1 Modes

NPS (nodes per socket) splits HBM into separately addressed partitions. Mode numbers: NPS1 = 1, NPS2 = 2, NPS3 = 3, NPS4 = 4,
NPS6 = 6, NPS8 = 8 (`amdgpu_gmc.h`). The driver keeps a bit mask with bit `m` set for each supported mode `m`.

### 5.2 Reading the hardware state (NBIO 6.3.2)

| Register | Field | Meaning |
|---|---|---|
| `BIF_BX_PF0_PARTITION_MEM_STATUS` (2:0x0164) | `NPS_MODE` [11:4] | one-hot current mode; the mode number is the 1-based index of the set bit |
| `BIF_BX_PF0_PARTITION_MEM_STATUS` (2:0x0164) | `CHANGE_STATUS` [3:0] | value 8 means an NPS switch has been requested and is pending |
| `BIF_BX_PF0_PARTITION_MEM_CAP` (2:0x0162) | bits 0, 1, 2, 3, 5, 7 | NPS1, NPS2, NPS3, NPS4, NPS6, NPS8 supported (bit k means mode k + 1) |

Field widths are in [Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md), NBIO 6.3.2 section.

Supported-mode mask (`gmc_v12_1.c`):

1. A virtual function or an APU gets no NPS support (mask 0).
2. If the current mode is known and the capability register is non-zero, each capability bit k sets bit k + 1 of the mask, limited
   to the six known modes.
3. Otherwise, on GC 12.1.0, the mask is NPS1 | NPS2.

### 5.3 Changing the mode

1. The user writes the requested mode through the memory-partition sysfs file; the driver accepts only a mode in the mask.
2. On driver unload, if the requested mode differs from the current one: in an XGMI hive the request goes through the hive
   (all members switch together); otherwise the driver sends the PSP command `GFX_CMD_ID_FB_NPS_MODE` (0x48) with the mode number in
   the first dword of the command body (second dword reserved). The command list is in
   [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md).
3. The new mode takes effect after the driver is loaded again; the reload then runs with a reset of the NPS state
   (`AMDGPU_GMC_INIT_RESET_NPS`).

### 5.4 Partition address ranges

1. Partition count from the mode: NPS1 1, NPS2 2, NPS4 4 (3 on an APU), and in general the mode number.
2. The ranges come from the discovery table's NPS information table (version 1: an NPS type, a range count, then base/limit pairs).
   After an NPS reset the driver reads that table again from VRAM, at `VRAM size − DISCOVERY_TMR_OFFSET`, because the copy read at
   start-up describes the old mode.
3. Each range is checked: the count must match the partition count, every base must be below its limit, and ranges must not
   overlap. Valid ranges are converted to page numbers relative to `vram_base_offset`, and the last range is extended to the end of
   VRAM.
4. If the table is absent or invalid, VRAM (plus 16 MiB) is split into equal parts.
5. The mode found is accepted only if its bit is in the capability register and the partition count fits it: NPS1 needs 1, NPS2 2,
   NPS4 3 or 4, NPS8 8.

## 6. Memory hubs

### 6.1 Address map and apertures

| Item | GC 12.1.0 |
|---|---|
| Virtual address space | 57 bits, 5 levels; "translate further" when more than one level is used |
| PTE address mask | bits 51:12 (52-bit physical) |
| DMA mask | 52 bits |
| GART size | 512 MiB |
| Shared aperture | 0x2000_0000_0000_0000, 4 GiB |
| Private aperture | 0x1000_0000_0000_0000, 2^57 bytes |
| Memory hubs | one GFXHUB per XCC, one MMHUB per MMHUB instance |
| Page faults | VMC client: VM fault (source 0) and VM retry; UTCL2 client: fault (0) and retry (1) |
| ECC interrupt | client DF (`SOC_V1_0_IH_CLIENTID_DF`, 0x17), source 0; routed to the uniras handler |

The client ids are listed in [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md) (SOC v1.0 numbering).

PDB0 mode ("system VM"): enabled when the device is attached to the CPU over XGMI (`connected_to_cpu`, from SMUIO, section 13.2)
or when XGMI migration is enabled for a virtual function. Then VMID 0 uses one PDB0 level (depth 1, block size 12) that maps all of
VRAM and the GART, and the AGP and system apertures are closed. Otherwise VMID 0 uses a flat GART table (depth 0), VRAM is placed by
the generic placement code, the GART goes low, and an AGP aperture is set up only when requested by the module option. The PDB0
layout and the PTE format are described in [AmdgpuCore.md](AmdgpuCore.md) section 9.

VRAM base: the frame-buffer offset from the hub (`MC_VM_FB_OFFSET << 24`), plus `physical_node_id × node_segment_size` when the
device is an XGMI node. With the GPU attached to the CPU the CPU-visible aperture is that same address and the whole VRAM is
visible; otherwise it is BAR 0. A virtual function uses 0, and a "SPM" virtual function the aperture found in the ACPI SRAT.

VRAM size: the node segment size when attached to the CPU, otherwise `RCC_CONFIG_MEMSIZE` (MiB) from NBIO.

### 6.2 XGMI node information (MMHUB 4.2.0)

Read only when the device is attached to the CPU, from `MMMC_VM_XGMI_LFB_CNTL` and `MMMC_VM_XGMI_LFB_SIZE`:

| Item | Source field | Check |
|---|---|---|
| Physical node count | `PF_MAX_REGION` + 1 | at most 4 |
| This node's id | `PF_LFB_REGION` | at most 3 |
| Segment size | `PF_LFB_SIZE << 24` bytes; the aperture size instead on an SPM virtual function | - |

The XGMI link width and speed reported to user space come from the SMU static metrics table (`MaxXgmiWidth`, `MaxXgmiBitrate`,
section 14). No source in the tree names the XGMI IP version of GC 12.1.0; the version-specific XGMI code handles 6.1.0, 6.4.0 and
6.4.1.

### 6.3 MMHUB 4.2.0 programming

Two instances exist; instance 1 is on MID 1 and uses extended access (section 2.3). The steps below run for each instance in the
instance mask, and are skipped on a virtual function where stated.

Frame-buffer location: base = `MMMC_VM_FB_LOCATION_BASE_LO32 << 24 | MMMC_VM_FB_LOCATION_BASE_HI32.FB_BASE_HI1 << 56`.

Enable (GART enable):

1. Page-table base of context 0: the GART table address (or PDB0) into `CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32`.
2. GART aperture: start = frame-buffer start when PDB0 is used, else GART start; end = GART end. Written as `address >> 12`
   (low part) and `address >> 44` (high part).
3. System aperture (bare metal only):
   - With PDB0: `FB_LOCATION_TOP` 0, `FB_LOCATION_BASE` 0xFFFFFFFF (low) and 1 (high), `AGP_TOP` 0, `AGP_BOT` 0xFFFFFFFF / 1,
     `SYSTEM_APERTURE_LOW_ADDR` 0xFFFFFFFF / 0x7F, `SYSTEM_APERTURE_HIGH_ADDR` 0 (apertures closed).
   - Without PDB0: AGP base, bottom and top (`>> 24`), system aperture low = min(VRAM start, AGP start) `>> 18`, high =
     max(VRAM end, AGP end) `>> 18`.
   - In both cases: default address = VRAM scratch page `>> 12` and `>> 44`; protection-fault default address = dummy page;
     `L2_PROTECTION_FAULT_CNTL2`: `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY` = 1, `ENABLE_RETRY_FAULT_INTERRUPT` = 1.
4. L1 TLB (`MC_VM_MX_L1_TLB_CNTL`): `ENABLE_L1_TLB` 1, `SYSTEM_ACCESS_MODE` 3, `ENABLE_ADVANCED_DRIVER_MODEL` 1,
   `SYSTEM_APERTURE_UNMAPPED_ACCESS` 0, `MTYPE` UC.
5. L2 cache (`VM_L2_CNTL`): `ENABLE_L2_CACHE` 1, `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` 1, PDE0 tag mode 0, PDE fault
   classification 0, `CONTEXT1_IDENTITY_ACCESS_MODE` 1, `IDENTITY_MODE_FRAGMENT_SIZE` 0. Then `VM_L2_CNTL3` from its default
   0x80100007 with `BANK_SELECT` 12 and `L2_CACHE_BIGK_FRAGMENT_SIZE` 9 when translate-further is on (else 9 and 6);
   `VM_L2_CNTL4` from 0xC1 with `VMC_TAP_PDE_REQUEST_PHYSICAL` and `VMC_TAP_PTE_REQUEST_PHYSICAL` = 1 when attached to the CPU or an
   APU in application mode (else 0); `VM_L2_CNTL5` from 0x3FE0 with `L2_CACHE_SMALLK_FRAGMENT_SIZE` 0.
6. Context 0: enabled, page-table depth and block size from the VMID 0 settings (section 6.1), retry-fault default 0.
7. Identity aperture closed: low 0xFFFFFFFF / 0x1FFF, high 0, physical offset 0.
8. Contexts 1–15: enabled, depth = level count (−1 when translate-further, so the hardware sees one level less), block size =
   page-table block size − 9; range, dummy-page, PDE0, valid, read, write and execute protection-fault defaults 1; retry-fault
   default = "retry allowed" (on GC 12.1 retry is always off, see 6.5); start address 0, end = last VM page.
9. Invalidation engines 0–17: address range covering everything (low 0xFFFFFFFF, high 0x3FFF).

Disable: write 0 to the control of all 16 contexts, turn off the L1 TLB and the L2 cache, write 0 to `VM_L2_CNTL3`.

Fault defaults (`set_fault_enable_default`): the range, PDE0, PDE1, PDE2, translate-further, NACK, dummy-page, valid, read, write and
execute protection-fault enables in `VM_L2_PROTECTION_FAULT_CNTL`; when faults are disabled, `CRASH_ON_NO_RETRY_FAULT` and
`CRASH_ON_RETRY_FAULT` are also set.

Invalidate request word: one bit per VMID in `PER_VMID_INVALIDATE_REQ`, `FLUSH_TYPE` 0, and invalidate L2 PTEs, PDE0, PDE1, PDE2,
PDE3 and L1 PTEs.

Fault status decode (`VM_L2_PROTECTION_FAULT_STATUS_LO32` / `HI32`): client id, read/write, more faults, walker error, permission
fault, mapping error (low word), and the FED flag (high word).

Clock gating: MGCG sets `MM_ATC_L2_MISC_CG.ENABLE` and the DAGB0/DAGB1 `CNTL_MISC2` read-return and write-return tap-chain gating;
light sleep sets `MEM_LS_ENABLE`. Both stay off because the common block sets no clock-gating flags.

Partitioning: the hub's suspend and resume entry points take an instance mask, so a compute partition can stop and restart the hubs
it owns.

MMHUB client ids used in fault messages (read side; write side additionally DBGU0 3, UTCL2_NHT 10, DBGU1 35, DBGU2 36, IH 40):

| Id | Client | Id | Client |
|---|---|---|---|
| 0 | VMC | 15 | LSDMA |
| 2 | MPNHT | 37 | MPRAS |
| 7 | MPIFOE | 38 | MP1 |
| 8 | MPIO | 39 | MP0 |
| 11 | JPEG0 | 43 | JPEG1 |
| 12 | VCN0 | 44 | VCN1 |
| 13 | VCNU0 | 45 | VCNU1 |
| 14 | VSCH0 | 46 | VSCH1 |

### 6.4 GFXHUB (per XCC, `gfxhub_v12_1`)

The GFXHUB follows the same steps as the MMHUB, once per XCC in the mask, with three differences:

- The L2 control registers (`GCVM_L2_CNTL`, `CNTL3`, `CNTL4`, `CNTL5`) and `GCMC_VM_MX_L1_TLB_CNTL` are written through the RLC
  (section 2.4); the others directly.
- `GCVM_L2_CNTL4` requests physical PDE/PTE fetches only when attached to the CPU (not for an application-mode APU).
- The L2 is turned off on disable only on bare metal.

### 6.5 VMIDs and retry faults

- The first VMID for compute (KFD) is 3; VMID 15 is reserved for the NPA space used by UALink (section 16) and is removed from the
  MMHUB pool and from the user-queue MMHUB mask. With kernel queues disabled the first compute VMID is 1.
- Retry faults are forced off (`noretry` = 1) on GC 12.1; a request for retry faults is refused with a warning.
- TTM uses one buffer-clear entity on GC 12.1.

## 7. Firmware loading summary

| Firmware | Who loads it | Notes |
|---|---|---|
| PSP TOC, RL, TA | driver to PSP | `psp_15_0_8_toc.bin` or `_toc_1.bin` (section 16.6 of the main document), `psp_15_0_8_rl.bin`, `psp_15_0_8_ta.bin` |
| IMU | PSP (part of the IFWI) | the driver skips IMU_I and IMU_D in PSP loading; with direct loading it writes the I-RAM and D-RAM through `GFX_IMU_I_RAM_ADDR/DATA` and `GFX_IMU_D_RAM_ADDR/DATA` on every XCC, then writes the firmware version into the address register |
| SDMA | PSP, one image | SDMA1–3 entries skipped (all engines run the same image) |
| MEC, RLC, unified MES | PSP | the driver starts the RLC autoload after the PSP has received the RLC_G image (bare metal) or the CP_MES1_DATA image (virtual function) |
| SMU | not loaded by the driver | the SMU 15.0.8 back end has no microcode-load step; it checks only that the MP1 firmware runs (section 14.2) |

File names are in [FirmwarePspSmu.FirmwareFiles.md](FirmwarePspSmu.FirmwareFiles.md); the firmware-type mapping of PSP 15.0.8 is in
[FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 29.

## 8. Reset

Only mode 2 is used. It is chosen when XGMI is supported and the device is attached to the CPU, or when MP1 is 15.0.8; a reset-method
module option is ignored. The reset is performed by the SMU (section 14.3). Driver sequence:

1. Ungate clock gating, then suspend the IP blocks in reverse order, limited to GFX, MES and IH (SDMA is not suspended).
2. Send the SMU mode-2 reset (section 14.3) and wait for the acknowledgement.
3. Resume the IH first, then initialise the GFXHUB and enable the GART.
4. Resume GFX, MES and SDMA, run late initialisation, gate clock gating again, resume RAS, and run the indirect-buffer tests.

## 9. Interrupt handler

The handler is chosen from the OSSSYS version in the discovery table: 7.0.0 and 7.1.0 use `ih_v7_0.c`, 8.0.1 uses `ih_v8_0.c`. The
register differences of the two versions are in [Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md) (OSSSYS 7.1.0 against 7.0.0,
and 8.0.1 against 7.1.0).

What `ih_v7_0.c` does for OSSSYS 7.1.0 differently from 7.0.0 (Navi 4x):

- `IH_CHICKEN` and the ring-1 client configuration index/data registers are at the moved offsets 0x129, 0x122 and 0x123.
- The retry-fault CAM (doorbell `IH_DOORBELL_RETRY_CAM` = IH doorbell + 2, CAM size 0xF) is enabled for 7.1.0 even on an APU; for
  7.0.0 it is enabled only on a discrete part.
- The node-id decoder of section 2.2 is defined only for 7.1.0 (for other versions it returns no name).

What `ih_v7_0.c` does for both 7.0.0 and 7.1.0: besides the hardware rings it creates three software rings, the soft ring, a
4 KiB PSP ring that receives replayed PSP interrupts (section 12.3) and a 256 KiB UALink ring (section 16.5), each drained by a work
item. On Navi 4x the PSP and UALink rings are allocated but nothing feeds them.

Behaviour of `ih_v8_0.c` (OSSSYS 8.0.1): flood control is enabled through `IH_FUNC_CNTL.FLOOD_CNTL_ENABLE` instead of
`IH_INT_FLOOD_CNTL`; there is no retry CAM set-up, no PSP or UALink ring and no node-id decoder; the soft-reset entry is empty.

Which OSSSYS version GC 12.1.0 reports is not stated anywhere (main document, Open gaps). The evidence points two ways: the 8.0.1 and
HDP 8.0.1 code has no other user, while the GC 12.1-only features (the PSP delegation ring that PSP 15.0.8 feeds, the UALink ring,
the die names that `gmc_v12_1.c` asks for) exist only in `ih_v7_0.c`, and the die-name decoder there is restricted to 7.1.0. A
driver for this part should support both and select by the discovery version, as Linux does.

## 10. NBIO 6.3.2

### 10.1 Register initialisation

`XCD_DOORBELL_FENCE_1`: the `XCD_n_DOORBELL_DISABLE` bits (15:8, one per XCC slot) are set for every XCC that is absent:
`(0xFF & ~xcc_mask) << 8`.

### 10.2 Doorbells

- Doorbell access: `GDC0_DOORBELL_ACCESS_EN_PF` = 0xFFFFF, then `RCC_DOORBELL_APER_EN` set.
- Self-ring aperture (`BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_*`): enable 1, mode 1, size 0, base = doorbell BAR address (low,
  high).
- `BIF_DOORBELL_INT_CNTL`: the doorbell interrupt is disabled.

Doorbell routing goes through the S2A entries of `GDC_S2A0`; each entry has a control word (`ENABLE` [0], `AWID` [5:1],
`FENCE_ENABLE` [6], `RANGE_OFFSET` [16:7], `RANGE_SIZE` [24:17], `64BIT_SUPPORT_DIS` [25], `NEED_DEDUCT_RANGE_OFFSET` [26], `DROP_EN`
[27], `AWADDR_31_28_VALUE` [31:28]) and a second word (`TARGET_PORT_TYPE` [1:0], `TARGET_DIEID` [3:2], `TARGET_PORT_ID` [5:4],
`OVERRIDE_POISON_DATA` [6], `4K_PAGE_DECODE_DISABLE` [7]):

| Entry | Client | Control word | Second word |
|---|---|---|---|
| 0 | GC | 0x30000007: enable, AWID 3, offset 0, size 0, AWADDR 3 | 0x3: port type 3, die 0, port 0 |
| 1 | IH | enable, AWID 0, offset = IH doorbell index, size 8, AWADDR 0 | port type 3, die 0, port 0 |
| 2..5 | VCN instance 0..3 | enable, AWID and AWADDR 0x7 for the odd instance of an AID and 0x4 for the even one, offset = doorbell index, size 11 | port type 3, die 3 for instances on the second AID (instance ≥ instances per AID) else 0, port 0 |
| 6 | SDMA (programmed once, for instance 0) | enable, AWID 0xE, offset = doorbell index, size = SDMA doorbell range × engine count, AWADDR 0xE | port type 3, die 0, port 0 |

### 10.3 Other functions

| Function | Register |
|---|---|
| Revision id | `STRAP_ATI_REV_ID_DEV0_F0` |
| Memory size (MiB) | `RCC_CONFIG_MEMSIZE` |
| ROM offset | `REGS_ROM_OFFSET_CTRL.ROM_OFFSET` + 1 |
| Frame-buffer access enable | `BIF_FB_EN` (read and write enable together) |
| IH control | `INTERRUPT_CNTL2` = dummy page `>> 8`; `INTERRUPT_CNTL`: `IH_DUMMY_RD_OVERRIDE` 0, `IH_REQ_NONSNOOP_EN` 0 |
| Compute partition | `PARTITION_COMPUTE_STATUS.PARTITION_MODE` |
| Memory partition | section 5.2 |

## 11. SDMA 7.1

### 11.1 Layout

Two engines per XCC. Their registers live in the GC segments of the XCC that owns them:

- Register index below 0x450 (`SDMA0_SDMA_IDX_0_END`): GC segment 0; the second engine of an XCC adds 0x600.
- Index 0x450 and above (hypervisor-decoded registers): GC segment 1; the second engine adds 0x30.

Rings are named `sdma<xcc>.<engine>` and use the GFXHUB of their XCC. Each ring uses a doorbell (`sdma_engine[i] << 1` in dword
units). Trap interrupts arrive on the GFX client with source 49 (`GFX_12_1_0__SRCID__SDMA_TRAP`); the engine is
`ring_id[7:4] + physical XCC × 2` (the XCC is found from the node id), the queue `ring_id[3:0]`, and only queue 0 is a kernel ring.
User queues and user submission on SDMA are off by default.

### 11.2 Start sequence (bare metal)

1. Direct loading only: copy the firmware into a VRAM buffer per engine; `SDMA_IC_CNTL.GPA` = 0; `SDMA_IC_BASE_LO/HI` = buffer
   address; set `SDMA_IC_OP_CNTL.PRIME_ICACHE`; wait until `SDMA_IC_OP_CNTL.ICACHE_PRIMED` and `SDMA_STATUS_REG.UCODE_INIT_DONE` are
   both 1.
2. Un-halt the engines and enable context switching (preemption).
3. Per engine, queue 0:
   1. `QUEUE0_RB_CNTL`: `RB_SIZE` = log2(ring dwords), `RB_PRIV` 1.
   2. Read and write pointers to 0 (or to the saved write pointer × 4 when restoring).
   3. Write-pointer poll address, read-pointer write-back address (low address aligned to 4).
   4. `RPTR_WRITEBACK_ENABLE` 1, `WPTR_POLL_ENABLE` 0 (1 on a virtual function), `MCU_WPTR_POLL_ENABLE` 1.
   5. `QUEUE0_RB_BASE` = address `>> 8`, `RB_BASE_HI` = address `>> 40`.
   6. `QUEUE0_MINOR_PTR_UPDATE` = 1, write the write pointer (bare metal), then `MINOR_PTR_UPDATE` = 0.
   7. Doorbell: `QUEUE0_DOORBELL.ENABLE` 1 and `QUEUE0_DOORBELL_OFFSET.OFFSET`; for engine 0 also the NBIO SDMA doorbell entry
      (section 10.2).
   8. `SDMA_WATCHDOG_CNTL`: `QUEUE_HANG_COUNT` 0 and `CMD_TIMEOUT_COUNT` 0 (the hang watchdog is disabled in this driver version).
   9. `SDMA_UTCL1_CNTL`: `RESP_MODE` 3, `REDO_DELAY` 9.
   10. `SDMA_UTCL1_PAGE`: keep only the bits of mask 0xFF0FFF (bits 12–15 and 24–31 cleared), then read policy 2 (no-allocate) at bit 12 and write
       policy 3 (bypass) at bit 14.
   11. `SDMA_MCU_CNTL`: `HALT` 0, `RESET` 0.
   12. `RB_ENABLE` 1; `QUEUE0_IB_CNTL.IB_ENABLE` 1.
4. Ring and indirect-buffer tests.

Per-queue reset is supported on bare metal unless the module option disables ring reset.

### 11.3 Packets

The opcode set is identical to SDMA 6.0/7.0 (main document section 10.6). Three packets change: COPY_LINEAR, PTEPDE_COPY and
GCR_REQ; [Navi4x.Gc121Packets.md](Navi4x.Gc121Packets.md) section 2 lists every changed field. The memory-sync packet the kernel emits
before a fence is a GCR request covering all addresses with GL2 invalidate and write-back, GLM invalidate, GL1, GLV and GLK
invalidate and GLI invalidate mode 1 (bits as in the GCR control word of `sdma_v7_1_0_pkt_open.h`: SEQ 17:16, GL2_WB 15, GL2_INV 14,
GL2_DISCARD 13, GL2_RANGE 12:11, GL2_US 10, GL1_INV 9, GLV_INV 8, GLK_INV 7, GLK_WB 6, GLM_INV 5, GLM_WB 4, GL1_RANGE 3:2, GLI_INV
1:0).

## 12. LSDMA 7.1, HDP 8.0.1, PSP 15.0.8

### 12.1 LSDMA 7.1

LSDMA is the single-engine copy and fill unit the kernel uses through register writes (no ring). Its registers are listed in
[Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md); the PIO registers move from index 0x70–0x7A (LSDMA 7.0, Navi 4x) to 0x80–0x8A (`LSDMA_PIO_SRC_ADDR_LO` 0x70 to 0x80,
`LSDMA_PIO_COMMAND` 0x74 to 0x84, `LSDMA_PIO_CONSTFILL_DATA` 0x75 to 0x85, `LSDMA_PIO_CONTROL` 0x76 to 0x86, `LSDMA_PIO_STATUS` 0x7A to
0x8A).

Copy:

1. `LSDMA_PIO_SRC_ADDR_LO/HI`, `LSDMA_PIO_DST_ADDR_LO/HI` = addresses.
2. `LSDMA_PIO_CONTROL` = 0.
3. `LSDMA_PIO_COMMAND`: `COUNT` [25:0] = byte count, `RAW_WAIT` [30] 0, `CONSTANT_FILL` [31] 0.
4. Wait until `LSDMA_PIO_STATUS` has `PIO_IDLE` [31] and `PIO_FIFO_EMPTY` [28] both set.
5. Check the error bits `ERROR_INVALID_ADDR` [11], `ERROR_ZERO_COUNT` [12], `ERROR_DRAM_ECC` [13], `ERROR_WRRET_NACK_GEN_ERR` [15] and
   `ERROR_RDRET_NACK_GEN_ERR` [16]. If any is set, write exactly those bits back to clear them and fail the operation.

Fill: the same with `LSDMA_PIO_CONSTFILL_DATA` = the 32-bit pattern, no source address, and `CONSTANT_FILL` = 1.

Against LSDMA 7.0: the command word loses the separate source/destination location, address-increment and overlap bits (7.0 has
`BYTE_COUNT` [25:0], `SRC_LOCATION` [26], `DST_LOCATION` [27], `SRC_ADDR_INC` [28], `DST_ADDR_INC` [29], `OVERLAP_DISABLE` [30],
`CONSTANT_FILL` [31]); the status word grows `CMD_PROCESSING` from 5 bits (7:3) to 7 bits (9:3) and moves `ERROR_INVALID_ADDR`, `ERROR_ZERO_COUNT`,
`ERROR_DRAM_ECC` and `ERROR_SRAM_ECC` from bits 8–11 to 11–14 (the NACK error bits stay at 15–18), adding `ERROR_REQ_DROP` [19]; and the 7.0 driver checks no error bits.

### 12.2 HDP 8.0.1

Flush uses the common HDP flush routine of the driver (`amdgpu_hdp_generic_flush`). Clock gating, only if one of the
HDP light-sleep, deep-sleep or shutdown flags is set (none is on GC 12.1):

1. Set `HDP_CLK_CNTL.RC_MEM_CLK_SOFT_OVERRIDE`.
2. Clear all atomic and read-cache memory power enables in `HDP_MEM_POWER_CTRL` (`ATOMIC_MEM_POWER_CTRL_EN`, `_LS_EN`, `_DS_EN`,
   `_SD_EN`, `RC_MEM_POWER_CTRL_EN`, `_LS_EN`, `_DS_EN`, `_SD_EN`).
3. When enabling: set the shutdown pair, else the light-sleep pair, else the deep-sleep pair (atomic and read-cache), then both
   `*_CTRL_EN` bits.
4. Clear `RC_MEM_CLK_SOFT_OVERRIDE`.

### 12.3 PSP 15.0.8

The mailbox registers, the ring protocol and the RAS capability word are in [FirmwarePspSmu.md](FirmwarePspSmu.md) sections 5.1,
6.3 and 14.3. Points specific to this device:

- Ring creation (bare metal): wait for `C2PMSG_64` bit 31, write the ring address into `C2PMSG_69` (low) and `C2PMSG_70` (high), the
  size into `C2PMSG_71`, the ring type `<< 16` into `C2PMSG_64`, wait 20 ms, then wait for bit 31 with the status bits 15:0 zero.
  The write pointer is `C2PMSG_67`. A virtual function uses `C2PMSG_101`–`103` instead.
- PSP-to-driver interrupt: client MP0, source 0xFF. Enable by writing `MPASP_SMN_IH_SW_INT.ID` = 0xFE, `VALID` = 0 and clearing
  `MPASP_SMN_IH_SW_INT_CTRL.INT_MASK`; acknowledge by setting `INT_ACK`. The handler copies the 8-dword entry onto the PSP software
  ring (section 9) and returns; a work item then dispatches on the event id in the first context dword.
- Event ids (`psp_gfx_if.h`): category in bits 31:24 (0x01 command from the PSP that the driver must execute, 0x02 notification),
  command id in bits 7:0. Commands: 0x01000001 UALink configuration update, 0x01000002 UALink pause, 0x01000003 UALink resume
  (section 16.3).

## 13. SMUIO 15.0.8

### 13.1 Registers used

| Function | Register | Use |
|---|---|---|
| ROM access | `ROM_INDEX`, `ROM_DATA` | video BIOS reads |
| GPU clock counter | `GOLDEN_TSC_COUNT_UPPER`, `GOLDEN_TSC_COUNT_LOWER` | read upper, lower, upper; if the two upper reads differ, read lower again; result is lower + second upper `<< 32` |
| ROM clock gating | `CGTT_ROM_CLK_CTRL0.SOFT_OVERRIDE0` | state query only; the gating call does nothing |
| Package information | `SMUIO_MCM_CONFIG` | below |

### 13.2 `SMUIO_MCM_CONFIG`

| Field | Use |
|---|---|
| `DIE_ID` [1:0] | die id |
| `SOCKET_ID` [12:8] | socket id (also tags RAS records) |
| `TOPOLOGY_ID` [23:19] | bit 0 of this field set: the GPU is attached to the host CPU over XGMI (`connected_to_cpu`, which enables PDB0, section 6.1) |
| `PKG_TYPE` [5:2] | bits 3:2 of the raw field value: 0 = baseboard (BB) package, 2 (value 0x8) = CEM card, other = unknown |

The source also defines, but does not compile, two more tests: topology bit 3 for an Ethernet switch and package-type bit 0 for
custom HBM. They are not used.

## 14. SMU 15.0.8

The message map, the table layouts and the feature bits are in [FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md),
[FirmwarePspSmu.TablesSmu14Smu15.md](FirmwarePspSmu.TablesSmu14Smu15.md) and [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md).
Points specific to this back end (`smu_v15_0_8_ppt.c`):

### 14.1 Mailbox

Message register `MP1_SMN_C2PMSG_40`, response `C2PMSG_41`, four argument registers `C2PMSG_42`–`45` (all in MP1 segment 2,
indices 0x68–0x6D). Default time-out 20 × the driver's register time-out; the unload message uses 5 s. The enabled-feature query
returns its mask in the argument registers.

### 14.2 Start-up checks

1. Firmware running: read SMN 0x3010024 (`MP1_FIRMWARE_FLAGS`) through the PCIe index pair; bit `INTERRUPTS_ENABLED` must be set,
   else the start fails.
2. Driver interface version `SMU15_DRIVER_IF_VERSION_SMU_V15_0_8` is checked against the firmware.
3. Capabilities:
   - NPM (node power management): only on XGMI physical node 0; ask `GetSystemMetricsVersion` (0x2D); if the version is at least 2,
     read the system metrics table and enable NPM when its `NpmSupported` field is set.
   - Node unload: enabled when the firmware program number (`version >> 24`) is 2 and the firmware version is at least 0x027D0C00
     (2.125.12.0).
4. The static metrics table gives the XGMI link width and speed (section 6.2).

### 14.3 Messages with special handling

| Message | Id | Use |
|---|---|---|
| `GfxDriverReset` | 0x3 | mode-2 reset: send with argument `SMU_RESET_MODE_2` without waiting, sleep 200 ms, then poll the response up to 10 more times with 0.5–1 ms pauses while it reports a time-out |
| `GetEnabledSmuFeatures` | 0x8 | enabled-feature mask (first 64 of 128 bits used) |
| `PrepareForDriverUnload` | 0x16 | sent on feature disable (driver unload) unless a reset is in progress; its result is ignored |
| `GetSystemMetricsVersion` | 0x2D | NPM capability |
| `PrepareNodeForUnload` | 0x41 | when node unload is supported: sent once, by the primary device of the hive, before the first member unloads; every member is then marked so it is not sent again |

A virtual function does not control features and does not register the interrupt.

### 14.4 SMU interrupt

Client MP1 (`SOC_V1_0_IH_CLIENTID_MP1`, 0x1F), source 0xFF. Enable and acknowledge exactly as for the PSP, with
`MP1_SMN_IH_SW_INT` and `MP1_SMN_IH_SW_INT_CTRL`. The first context dword selects the event; the thermal-throttling event increments
the throttle counter and, rate-limited and only when logging is enabled, stores the throttle status from the second context dword
and schedules the log.

## 15. RAS

### 15.1 Which code runs

GC 12.1.0 uses the unified RAS layer (`ras/`, "uniras") instead of the per-IP RAS code. Configuration (`amdgpu_ras_mgr.c`):

| Part | GC 12.1.0 |
|---|---|
| ACA (error-bank) version | 5.0.0 |
| AIDs per socket / XCDs per AID | 16 / 4 |
| PSP RAS interface | `ras_psp_v15_0` (MP0 15.0.8) |
| MP1 RAS interface | `ras_mp1_v15_0` (MP1 15.0.8); early-init service enabled |
| GFX RAS functions | none yet (the GC 12.1.0 case is marked "TBD") |
| NBIO RAS functions | none yet (NBIO 6.3.2 marked "TBD for dGPU") |
| RAS EEPROM over I2C | not used (only MP1 13.0.x bare-metal dGPUs); bad pages are kept by the MP1 firmware (15.4) |
| UMC | the UMC version from the discovery table selects 12.0, 13.1 or 15.0 address functions; which one GC 12.1.0 reports is not stated |

The feature list the driver reports for GC 12.1 and later is the full block mask from the RAS trusted application, not the reduced
32-bit form older parts use (`amdgpu_ras.c`).

### 15.2 RAS capability word (`MPASP_SMN_C2PMSG_127`)

Two readings of this register exist in the tree:

| Reader | Bits 0–29 | Bit 24 | Bit 30 | Bit 31 |
|---|---|---|---|---|
| `psp_v15_0_8.c` (amdgpu core) | bits 23:0 = enabled RAS blocks (amdgpu numbering) | poison mode supported | - | - |
| `ras_psp_v15_0.c` (uniras) | one bit per RAS-TA block id (table below) | TA block 24 (PCS_XGMI) | flex MCA enabled | poison mode supported |

Mainline follows the uniras reading for GC 12.1 and later, because the RAS manager (not the amdgpu core RAS path) owns RAS there.
[FirmwarePspSmu.md](FirmwarePspSmu.md) section 5.1 gives the amdgpu-core reading.

RAS-TA MPASP block ids (bit numbers of the word, `enum ras_ta_mpasp_block` in `ras/core/ta_if.h`), with the driver block they enable:

| Bit | TA block | Bit | TA block | Bit | TA block |
|---|---|---|---|---|---|
| 0 | UMC | 10 | IH | 20 | NBIF |
| 1 | GFX | 11 | MP5 | 21 | NBIO |
| 2 | SDMA | 12 | ATU | 22 | OXRP |
| 3 | MMHUB | 13 | DACC_BE | 23 | PCIE_PL |
| 4 | ATHUB | 14 | ECLR | 24 | PCS_XGMI |
| 5 | PCIE (driver: PCIE_BIF) | 15 | KPX_SERDES | 25 | PIE |
| 6 | SMN | 16 | LSDMA | 26 | CS |
| 7 | MP0 | 17 | MPART | 27 | SHUB |
| 8 | MP1 | 18 | MPIFOE | 28 | SSBDCI |
| 9 | VCN | 19 | MPRAS | 29 | UCIE_PCS |

### 15.3 Error banks (ACA 5.0)

Banks reach the driver in two ways: machine-check events from the CPU (the GPU's SMCA banks are banks 32–63, the CPU's 0–31; the
driver queues GPU banks in a FIFO of 1024 entries and hands out at most one batch per query), and the MP1 path for corrected and
uncorrected polling. `ras_mp1_v15_0` does not provide bank count or bank dump functions, so on GC 12.1 the bank contents come from
the machine-check path.

A bank is 16 64-bit registers: CTL 0, STATUS 1, ADDR 2, MISC0 3, CONFIG 4, IPID 5, SYND 6, DESTAT 8, DEADDR 9, CTL_MASK 10.

STATUS fields: VAL 63, OVERFLOW 62, UC 61, EN 60, MISCV 59, ADDRV 58, PCC 57, ERRCOREIDVAL 56, TCC 55, SYNDV 53, CECC 46, UECC 45,
DEFERRED 44, POISON 43, SCRUB 40, ERRCOREID 37:32, ADDRLSB 29:24, ERRORCODEEXT 21:16, ERRORCODE 15:0. IPID: ACA type 63:48,
instance id high 47:44, hardware id 43:32, instance id low 31:0. MISC0: VALID 63, OVRFLW 48, ERRCNT 43:32. SYND: error information
17:0.

Bank owner by IPID hardware id and ACA type:

| Hardware id | ACA types | Block |
|---|---|---|
| 0x01 | 0x01 | SMU |
| 0x50 | 0x00 | PCS_XGMI |
| 0x96 | 0x00 | UMC |
| 0x0B | 0x00, 0x01 | GFX (AID) |
| 0x2E2 | 0x00–0x10, 0x12–0x14 | GFX (XCD) |
| 0x2E2 | 0x11 | SDMA (inside the XCD) |
| 0x15A | 0x00 | SDMA |
| 0x73 | 0x00 | MMHUB |
| 0x1FD | 0x00 | MPIFOE |
| 0x1E1 | 0x00 | PCIE_PL |
| 0x164 | 0x00 | DACC_BE |
| 0x16C | 0x00 | UCIE_PCS |
| 0x346 | 0x00 | LSDMA |

Classification:

- UMC: deferred if poison mode is on and the bank is valid and DEFERRED (count = MISC0.ERRCNT, at least 1); else uncorrectable if
  valid with PCC, UC or TCC; else correctable if valid with CECC, or UECC without UC, or an extended error code of 0x5 or 0xB (data
  parity in replay mode). For UE and CE the count is 1 when the extended error code is non-zero, else MISC0.ERRCNT. A
  machine-check bank that matched nothing falls back to: DEFERRED → deferred; UC, PCC or TCC → uncorrectable; CECC or UECC →
  correctable (count 1 each); a machine-check bank with DEFERRED set is always one deferred error.
- XGMI (PCS): uncorrectable count = MISC0.ERRCNT when the extended error code is 0, 1 or 9 (else 0); correctable count =
  MISC0.ERRCNT only for extended error code 6.
- Others: POISON or DEFERRED → one deferred error; otherwise an uncorrectable bank counts 1 and a correctable or machine-check bank
  counts MISC0.ERRCNT.

### 15.4 MP1 RAS messages (`ras_mp1_v15_0.c`)

These use the same MP1 mailbox (section 14.1). During RAS early initialisation the RAS layer writes the mailbox itself: clear
`C2PMSG_41`, write up to two input dwords into `C2PMSG_42`/`43`, write the message id into `C2PMSG_40`, poll `C2PMSG_41` at 1 µs
intervals (at most 100 000 polls, about 100 ms) until it is non-zero, require response 1, then read up to two output dwords from
`C2PMSG_42`/`43`. After early initialisation the same message ids are sent through the SMU driver's message path
(`amdgpu_ras_mp1.c` maps them to the SMU 15.0.8 messages of the same ids, `smu_v15_0_8_ppsmc.h`). `GetBadPagePaAddr` and
`GetRasPolicy` have no entry in that map, so they can be sent only during early initialisation.

| Id | Message | Input | Output |
|---|---|---|---|
| 0x1F | GetRasTableVersion | - | table version |
| 0x20 | GetRmaStatus | - | non-zero when the board must be returned (RMA) |
| 0x21 | GetBadPageCount | - | number of stored bad-page records |
| 0x22 | GetBadPageMcaAddr | record index | 64-bit MCA address |
| 0x23 | GetBadPagePaAddr | record index | 64-bit physical address (defined, not used) |
| 0x24 | SetTimestamp | 64-bit time | - |
| 0x25 | GetTimestamp | record index | 64-bit time of the record |
| 0x26 | GetRasPolicy | - | policy word (defined, not used) |
| 0x27 | GetBadPageIpId | record index | 64-bit IPID of the bank that reported it |
| 0x28 | EraseRasTable | - | result |

A record is read as timestamp, MCA address, IPID, in that order.

## 16. UALink

UALink connects accelerators of several nodes into "pods" so that one GPU can map memory of another through a network physical
address (NPA). On GC 12.1 the link is managed by an MPNHT firmware (client `nHT`, 0x1C) and configured through the PSP.

### 16.1 Concepts and limits

| Item | Value |
|---|---|
| Accelerator ids | up to 256 in a pod; up to 8 local accelerators per node (16 in the PSP structure) |
| Stations | up to 64; ports per station 1 (800 Gb/s), 2 (2 × 400 Gb/s) or 4 (4 × 200 Gb/s) |
| Link type | 0 UALoE (over Ethernet), 1 UALink |
| NPA addressing mode | 0 source aliasing, 1 source identification |
| NPA layout | GPU id in address bits 50:41 (bits 38:29 of the page number); offset in the low 41 bits; 2 MiB of each 2 TiB range (512 pages) reserved for the remote-interrupt rings |
| NPA VMID | 15 (section 6.5) |
| Accelerator states | unconfigured, physical pod configured, virtual pod configured, ready, active, error |

### 16.2 PSP commands

Command ids (`psp_gfx_if.h`): 0x53 get interface version, 0x54 get configuration, 0x55 set physical-pod configuration, 0x56 set
virtual-pod configuration, 0x57 set station configuration, 0x59 set NPA configuration, 0x5A completion acknowledgement (the full id
list is in [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md)). Command bodies (offsets in bytes, all fields little-endian):

Set physical pod (0x55), 96 bytes:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | accelerator id |
| 0x04 | 16 | physical pod id (UUID) |
| 0x14 | 4 | pod size (GPU count) |
| 0x18 | 4 | bandwidth |
| 0x1C | 4 | latency |
| 0x20 | 64 | 16 local accelerator ids, in socket-id order |

Set virtual pod (0x56), 140 bytes:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | virtual pod id (0 = invalid) |
| 0x04 | 4 | virtual pod size |
| 0x08 | 128 | active-accelerator bit map (32 dwords, 1024 bits) |
| 0x88 | 4 | NPA addressing mode |

Set stations (0x57), 68 bytes: station count (1 byte, only that many lane maps are processed), flags (1 byte; bits 3:0 ports per
station), 2 reserved bytes, then 64 lane-enable bytes in logical station order.

Get configuration (0x54): the command gives a buffer (address high, address low, size, address type, 16 bytes); the response word is
the size written. The buffer receives 180 bytes:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | link type |
| 0x04 | 4 | accelerator id |
| 0x08 | 16 | physical pod id |
| 0x18 | 4 | physical pod size |
| 0x1C | 4 | bandwidth |
| 0x20 | 4 | latency |
| 0x24 | 4 | virtual pod id |
| 0x28 | 4 | virtual pod size |
| 0x2C | 128 | active-accelerator bit map |
| 0xAC | 4 | NPA addressing mode |
| 0xB0 | 4 | configuration state: 0 idle, 1 physical pod, 2 virtual pod, 3 paused, 4 stations, 5 complete, 0xFF invalid |

Set NPA (0x59), 8 bytes: VMID, then 1 to enable NPA translation. Completion (0x5A), 8 bytes: the id of the PSP command interrupt
being answered (1, 2 or 3), then a status (0 success, non-zero failure). Interface version response: bits 31:16 major, 15:0 minor.

### 16.3 Sequences

Start-up:

1. Hardware init: ask the interface version (0x53). On failure mark UALink as failed (later PSP requests are then answered with
   status 1).
2. Late init: read the configuration (0x54) and act on its state.
3. Physical-pod, virtual-pod and station settings are written by an administrator through sysfs and passed on with 0x55, 0x56 and
   0x57; after each the configuration is read back.
4. When a virtual pod becomes active, the NPA space is set up (0x59 with VMID 15), the metadata of 16.4 is loaded into the MPNHT
   firmware, and the driver greets each other active accelerator (16.5).

PSP-initiated events (section 12.3): a configuration update re-reads the configuration, answers 0x5A with status 0, and moves the
accelerator state; pause and resume are acknowledged with 0x5A. If the driver is not initialised it answers at once (status 1 if its
start failed, else 0).

### 16.4 MPNHT firmware mailbox and metadata

Mailbox registers (SMN, reached through the PCIe index pair): command 0xAE10958, data 0xAE1095C, address low 0xAE10960, address high
0xAE10964, status 0xAE10968. Status values: 0xA0 pre-init, 0xA1 ready, 0xA2 halted, 0xA3 error, 0xF0 fatal.

| Command | Id | Sequence |
|---|---|---|
| Load metadata | 1 | write address high, address low, data = 256 << 8 (accelerator count), command; poll status every 1 ms, up to 2000 times, for 0xA1 |
| Halt | 2 | write command; poll for 0xA2 the same way |

Metadata is accepted only while the status is pre-init or halted. It is an array of 256 entries of 40 bytes (one per accelerator id,
in pinned system memory, page aligned); entries for this accelerator and inactive ones stay zero:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | header 0x4E485446 |
| 0x04 | 4 | bits 3:0 ring size as log2(entries) with 64-byte entries (6 for 4 KiB); bits 11:8 VMID; others reserved |
| 0x08 | 8 | remote-interrupt ring address |
| 0x10 | 8 | TLB-shootdown ring address |
| 0x18 | 8 | remote-interrupt write-pointer address |
| 0x20 | 8 | shootdown write-pointer address |

Buffers (pinned VRAM): per remote accelerator two 4 KiB rings, the shootdown ring first and the interrupt ring after it. With source
identification each accelerator also has a 4 KiB page holding the two write pointers (interrupt at 0, shootdown at 8) followed by the
write-back block; with source aliasing the pointers of all accelerators share this accelerator's own ring slot (16 bytes per
accelerator), and a separate buffer holds the write-back blocks (two of 16 bytes per accelerator). Write-back block: last completed
sequence number (4 bytes), completion status (4 bytes), read pointer (8 bytes, updated by the firmware).

### 16.5 Remote commands and protocol messages

A command to a remote accelerator is a 64-byte ring entry written into the remote ring through NPA by an SDMA job of three copies
(entry, write pointer, doorbell) separated by two NOPs so that they execute in order. Entry header (dword 0): operation in the low
bits (1 TLB invalidate, 2 interrupt, 3 update write-back address), bit 28 update head pointer, bit 29 write back; dword 1 the
sequence number to write back.

| Operation | Payload |
|---|---|
| TLB invalidate | dwords 8–9: address with the range-size field covering bits 51:11 (always a full flush) and the flush type in the low bits |
| Interrupt | dwords 8–11 overwritten by the firmware (sender GPU id); dwords 12–15 the four interrupt context dwords delivered to the remote IH |
| Update write-back | dword 2 = NPA of the write-back block bits 31:2, dword 3 = bits 51:32 |

The sender checks space first (`wptr + 1 − rptr` must stay below the ring size, `rptr` from the write-back block) and waits for the
write-back sequence to reach its own, up to 2 s. Firmware status codes: 1 FIFO overflow, 2 invalid ring command, 3 time-out, 4
invalid metadata entry, 5 ring overflow, 6 invalid write-pointer address, 7 interrupt send failure, 8 invalid ring address, 9
invalid write-back address. Commands are refused unless the accelerator is active.

Protocol messages travel as interrupt payloads (four dwords), message type in bits 9:0 of dword 0:

| Type | Message | Payload |
|---|---|---|
| 1 | Hello | dword 0 bits 19:10 receiver id, bits 29:20 sender id |
| 2 | Hello acknowledge | - |
| 3 | NPA request | the 128-bit export handle (its low 10 bits replaced by the type) |
| 4 | NPA response | handle low 64 bits; dword 2 size; dword 3 NPA |
| 5 | NPA failure | handle low 64 bits; dword 2 reason: 1 no space, 2 invalid handle, 3 duplicate, 4 error |
| 6 | NPA revoke | the handle |
| 7 | NPA release | the handle |

Interrupts from the link arrive on client `nHT` (0x1C), source 0 (`MPNHT_15_0__SRCID__REMOTE_INTERRUPT`), and are moved to the
UALink software ring (section 9). Buffer export and import from user space use `DRM_AMDGPU_UALINK_HANDLE`
([AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md)).

## 17. Video

VCN 5.0.2 is decode only; the capability table (`soc_v1_0.c`):

| Codec | Maximum size | Maximum level |
|---|---|---|
| H.264 | 4096 × 4096 | 52 |
| HEVC | 8192 × 4352 | 186 |
| JPEG | 16384 × 16384 | - |
| VP9 | 8192 × 4352 | - |
| AV1 | 8192 × 4352 | - |

Programming follows VCN 5.0 in [VideoCodecs.md](VideoCodecs.md); doorbell routing is section 10.2.

## 18. Open items

These are listed with their class in the main document's Open gaps (section 19):

- The OSSSYS and HDP versions GC 12.1.0 reports (section 9).
- The UMC version and therefore the address-conversion functions (section 15.1); GFX and NBIO RAS functions are still marked
  "TBD" in the tree.
- The XGMI IP version (section 6.2).
- The memory width is a constant in the driver (section 1), not read from the discovery table.
- The segment base of the AID registers of the `gc_12_1_1` header ([Navi4x.Gc121Registers.md](Navi4x.Gc121Registers.md)).
- What the MPNHT and PSP firmware do internally with the UALink configuration.
- Every sequence above is as the Linux tree performs it; none was run on this hardware.

## Sources

Linux (`drivers/gpu/drm/amd/`, commit 21eda3ea):

- `amdgpu/soc_v1_0.c`, `amdgpu/soc_v1_0.h`, `amdgpu/amdgpu_discovery.c`: identification, register normalisation, partitions,
  reset, carve-out, video capabilities.
- `amdgpu/gmc_v12_0.c`, `amdgpu/gmc_v12_1.c`, `amdgpu/gfxhub_v12_1.c`, `amdgpu/mmhub_v4_2_0.c`, `amdgpu/amdgpu_gmc.c`,
  `amdgpu/amdgpu_gmc.h`: memory hubs, PDB0, NPS.
- `amdgpu/ih_v7_0.c`, `amdgpu/ih_v8_0.c`, `amdgpu/amdgpu_irq.c`, `amdgpu/amdgpu_ih.h`: interrupts.
- `amdgpu/nbio_v6_3_2.c`: doorbells and partition status.
- `amdgpu/sdma_v7_1.c`, `amdgpu/sdma_v7_1_0_pkt_open.h`, `amdgpu/sdma_common.h`, `amdgpu/lsdma_v7_1.c`, `amdgpu/lsdma_v7_0.c`:
  DMA.
- `amdgpu/hdp_v8_0.c`, `amdgpu/smuio_v15_0_8.c`, `amdgpu/imu_v12_1.c`.
- `amdgpu/psp_v15_0_8.c`, `amdgpu/amdgpu_psp.c`, `amdgpu/psp_gfx_if.h`: PSP.
- `pm/swsmu/smu15/smu_v15_0_8_ppt.c`, `pm/swsmu/smu15/smu_v15_0_8_ppt.h`, `pm/swsmu/inc/pmfw_if/smu_v15_0_8_ppsmc.h`,
  `pm/swsmu/inc/pmfw_if/smu_v15_0_8_pmfw.h`: SMU.
- `ras/ras_mgr/amdgpu_ras_mgr.c`, `ras/core/aca_v5_0.c`, `ras/core/aca_v5_0.h`, `ras/core/aca.h`, `ras/core/ras_mce.c`,
  `ras/core/ras_mp1.c`, `ras/core/ras_mp1_v15_0.c`, `ras/core/ras_psp.c`, `ras/core/ras_psp_v15_0.c`, `ras/core/ras_umc.c`,
  `ras/core/ras_gfx.c`, `ras/core/ras_nbio.c`, `ras/core/ta_if.h`, `amdgpu/amdgpu_ras.c`: RAS.
- `amdgpu/amdgpu_ualink.c`, `amdgpu/amdgpu_ualink.h`, `amdgpu/ualink_v1_0.c`, `include/ivsrcid/mpnht/irqsrcs_mpnht_15_0.h`:
  UALink.
- `include/soc_v1_0_ih_clientid.h`, `include/ivsrcid/gfx/irqsrcs_gfx_12_1_0.h`: interrupt clients and sources.
