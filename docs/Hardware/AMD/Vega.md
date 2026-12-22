# AMD GFX9: Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2, Renoir, Cezanne, Arcturus, Aldebaran

This document describes the ninth generation of the AMD graphics core ("GC 9.x", called GFX9 in user-mode drivers, Vega in marketing):
the discrete Vega 10, Vega 12 and Vega 20 chips, the Raven family of APUs (Raven, Picasso, Raven2 and its derivatives), the Renoir
family of APUs (Renoir, Cezanne / Green Sardine, Lucienne), and the compute-only accelerators Arcturus (Instinct MI100) and
Aldebaran (Instinct MI200). GC 9.4.3 and later (Aqua Vanjaram, Instinct MI300) shares the instruction set level but not the
partitioned multi-die organisation; its partitioning, per-XCC access and doorbells are summarised in section 1.5.

GFX9 is the first generation built on the SOC15 register layout (each IP block has its own base address table), the first with the
two-hub virtual memory system (GFXHUB in the graphics core, MMHUB for everything else), the first with four-level page tables and
48-bit virtual addresses, the first with the 64 KiB swizzle modes and pipe/bank XOR addressing that GFX10 to GFX12 keep, and the
first to load all microcode through the platform security processor (PSP).

The parts shared with other amdgpu-era chips are in their own documents and are only summarised here:

- [AmdgpuCore.md](AmdgpuCore.md): device model, IP discovery, register access paths (MMIO, indirect, KIQ, RLCG, SR-IOV mailbox), the
  memory manager, PTE/PDE format, hub programming, TLB invalidation, the command submission interface, IH ring model, reset methods.
  [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md) lists every PM4 and SDMA packet layout, [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md)
  the NBIO, HDP, IH and hub registers, [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md) the interrupt source IDs,
  [AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md) every PCI ID, [AmdgpuCore.IpBlocks.md](AmdgpuCore.IpBlocks.md) the IP base tables,
  [AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md) the kernel-to-user interface.
- [FirmwarePspSmu.md](FirmwarePspSmu.md): firmware container formats, the PSP boot and load protocol (PSP 3.1, 10, 11, 12, 13), the SMU
  message interfaces (SMU 9, 10, 11, 12, 13), GFXOFF; [FirmwarePspSmu.FirmwareFiles.md](FirmwarePspSmu.FirmwareFiles.md) every file name.
- [AtomBios.md](AtomBios.md): the video BIOS tables (atomfirmware on every GFX9 part) and the command interpreter.
- [DisplayCore.md](DisplayCore.md): DCE 12 (Vega 10, 12, 20), DCN 1.0 (Raven family) and DCN 2.1 (Renoir family).
- [VideoCodecs.md](VideoCodecs.md): UVD 7, VCE 4, VCN 1.0, VCN 2.0/2.2, VCN 2.5/2.6 and JPEG.
- [GcnShaderIsa.md](GcnShaderIsa.md): the shader instruction set (GFX9 encoding, including the MI100/MI200 matrix instructions).
- [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) (GFX8, the predecessor) and [Navi1x.md](Navi1x.md) (GFX10, the successor)
  for comparison.

Long lists are in six companion files generated from the reference headers:

- [Vega.Registers.md](Vega.Registers.md): the 1652 graphics-core registers of GFX9 that user-mode drivers know (privileged, config,
  SH, context and user-config ranges), every bit field and enumerated value, plus the registers that GC 9.4.3 changes.
- [Vega.KernelRegisters.md](Vega.KernelRegisters.md): every register the kernel-side bring-up touches, per IP block (GC 9.0 including
  GFXHUB, SDMA 4.x, MMHUB 9.4.1, ATHUB, OSSSYS 4.2, SMUIO, PWR, MP0/MP1, DF 3.6), with segment, dword index, MMIO byte offset and fields.
- [Vega.GoldenRegisters.md](Vega.GoldenRegisters.md): the per-chip golden register tables (graphics core, SDMA, MMHUB, ATHUB) and the
  clear-state context register defaults.
- [Vega.Structures.md](Vega.Structures.md): the compute queue descriptor (`v9_mqd`, 512 dwords) and its allocation wrapper, the SDMA queue
  descriptor, and the constant-engine / draw-engine preemption state and metadata layouts.
- [Vega.SwizzleEquations.md](Vega.SwizzleEquations.md): the data swizzle equations of every swizzle mode and the DCC, HTILE and CMASK
  metadata equations, per chip configuration (11.6, 11.7).
- [Vega.Ras.md](Vega.Ras.md): the GFX, UTC and MMHUB EDC counter registers and fields of Vega 20, Arcturus and Aldebaran (15.8).

## 1. Scope and identification

### 1.1 Chips covered

All devices have PCI vendor ID `0x1002`. The full ID list (including the ones shared with other families) is in
[AmdgpuCore.PciIds.md](AmdgpuCore.PciIds.md).

| Chip | PCI device IDs | Products (typical) | Kind | GC version |
|---|---|---|---|---|
| Vega 10 | `0x6860`-`0x6864`, `0x6867`-`0x686F`, `0x687F` | Radeon RX Vega 56/64, Vega Frontier, Instinct MI25, Pro WX 8200/9100 | discrete, HBM2 | 9.0.1 |
| Vega 12 | `0x69A0`-`0x69A3`, `0x69AF` | Radeon Pro Vega 16/20 (MacBook Pro) | discrete, HBM2 | 9.2.1 |
| Vega 20 | `0x66A0`-`0x66A4`, `0x66A7`, `0x66AF` | Radeon VII, Instinct MI50/MI60, Pro VII | discrete, HBM2, XGMI | 9.4.0 |
| Raven | `0x15DD` (revision < 0x08) | Ryzen 2000G/2000U APUs | APU, DDR4 | 9.1.0 |
| Picasso | `0x15D8` (revision < 0x08) | Ryzen 3000G/3000U APUs | APU | 9.1.0 |
| Raven2 | `0x15D8` or `0x15DD` with revision >= 0x08 | Athlon 3000G, "Dali", "Pollock" | APU | 9.2.2 |
| Renoir | `0x1636`, `0x164C` (Lucienne) | Ryzen 4000/5000U APUs | APU, DDR4/LPDDR4X | 9.3.0 |
| Green Sardine (Cezanne) | `0x1638`, `0x15E7` (Barcelo) | Ryzen 5000G/5000H APUs | APU | 9.3.0 |
| Arcturus | `0x7388`, `0x738C`, `0x738E`, `0x7390` | Instinct MI100 | compute only, HBM2, XGMI | 9.4.1 |
| Aldebaran | `0x7408`, `0x740C`, `0x740F`, `0x7410` | Instinct MI210/MI250/MI250X | compute only, two dies, HBM2e, XGMI | 9.4.2 |
| Aqua Vanjaram (summary only) | see AmdgpuCore.PciIds.md | Instinct MI300 | compute (and APU), chiplets | 9.4.3 / 9.4.4 / 9.5.0 |

Raven-family flags: device `0x15DD` is Raven and `0x15D8` is Picasso; either becomes Raven2 when the PCI revision is 0x08 or higher
(Raven2 wins over both). GC 9.3.0 devices `0x1636` and `0x164C` are Renoir; every other GC 9.3.0 device (`0x1638`, `0x15E7`) is Green
Sardine. Picasso parts for the AM4 desktop socket are the revisions `0xC8`-`0xCF` and `0xD8`-`0xDF` of `0x15D8`; they need a different
RLC image (8.2).

### 1.2 Revision identifiers

The kernel reports an "external revision" that user space uses to select the chip inside a family. It is the PCI revision (read from
`RCC_DEV0_EPF0_STRAP0.STRAP_ATI_REV_ID` through NBIO, or from configuration space) plus a per-chip offset:

| Chip | External revision | Mesa family | Mesa range (low <= x < high) |
|---|---|---|---|
| Vega 10 | always 0x01 | `FAMILY_AI` 0x8D | 0x01-0x14 |
| Vega 12 | rev + 0x14 | AI | 0x14-0x28 |
| Vega 20 | rev + 0x28 | AI | 0x28-0x31 |
| Arcturus | rev + 0x32 | AI (Mesa `CHIP_MI100`) | |
| Aldebaran | rev + 0x3C | AI (Mesa `CHIP_MI200`) | |
| GC 9.4.3 / 9.4.4 | rev + 0x46 | AI (Mesa `CHIP_GFX940`) | |
| GC 9.5.0 | rev + 0x50 | AI | |
| Raven (rev 0) | rev + 0x01 | `FAMILY_RV` 0x8E | 0x01-0x81 |
| Raven (rev 1) | rev + 0x20 | RV | 0x01-0x81 |
| Picasso | rev + 0x41 | RV | 0x01-0x81 (treated as Raven) |
| Raven2 | rev + 0x79 | RV | 0x81-0x90 |
| Renoir | rev + 0x91 | RV | 0x91-0xFF |
| Green Sardine | rev + 0xA1 | RV | 0x91-0xFF (treated as Renoir) |

### 1.3 IP versions per chip

Vega 10, Vega 12, Vega 20, Raven, Arcturus and Aldebaran carry an IP discovery table on some boards but the driver does not need it:
the IP versions and base addresses are fixed per chip. Renoir and Green Sardine are identified only through the IP discovery table
(see [AmdgpuCore.md](AmdgpuCore.md) section 7).

| IP | Vega 10 | Vega 12 | Vega 20 | Raven | Raven2 | Renoir / Green Sardine | Arcturus | Aldebaran |
|---|---|---|---|---|---|---|---|---|
| GC | 9.0.1 | 9.2.1 | 9.4.0 | 9.1.0 | 9.2.2 | 9.3.0 | 9.4.1 | 9.4.2 |
| SDMA | 4.0.0 x2 | 4.0.1 x2 | 4.2.0 x2 | 4.1.0 x1 | 4.1.1 x1 | 4.1.2 x1 | 4.2.2 x8 | 4.4.0 x5 |
| MMHUB | 9.0.0 | 9.3.0 | 9.4.0 | 9.1.0 | 9.2.0 | 1.5.0 (derived) | 9.4.1 | 9.4.2 |
| ATHUB | 9.0.0 | 9.3.0 | 9.4.0 | 9.1.0 | 9.2.0 | 1.5.0 (derived) | 9.4.1 | 9.4.2 |
| OSSSYS (IH) | 4.0.0 | 4.0.1 | 4.2.0 | 4.1.0 | 4.1.1 | 4.3.0 (derived) | 4.2.1 | 4.4.0 |
| HDP | 4.0.0 | 4.0.1 | 4.2.0 | 4.1.0 | 4.1.1 | 4.1.2 (derived) | 4.2.1 | 4.4.0 |
| NBIO | 6.1.0 | 6.2.0 | 7.4.0 | 7.0.0 | 7.0.1 | 2.5.0 (derived) | 7.4.1 | 7.4.4 |
| DF | 2.1.0 | 2.5.0 | 3.6.0 | 2.1.0 | 2.1.1 | (discovery; a DF 1.7-driver version) | 3.6.1 | 3.6.2 |
| UMC | 6.0.0 x4 | 6.1.0 x4 | 6.1.1 x8 | 7.0.0 x2 | 7.5.0 x2 | (discovery; no UMC driver) | 6.1.2 x8 | 6.7.0 x4 |
| MP0 (PSP) | 9.0.0 | 9.0.0 | 11.0.2 | 10.0.0 | 10.0.1 | 12.0.0 / 12.0.1 | 11.0.4 | 13.0.2 |
| MP1 (SMU) | 9.0.0 | 9.0.0 | 11.0.2 | 10.0.0 | 10.0.1 | 12.0.0 / 12.0.1 | 11.0.2 | 13.0.2 |
| THM / SMUIO | 9.0.0 / 9.0.0 | 9.0.0 / 9.0.1 | 11.0.2 / 11.0.2 | 10.0.0 / 10.0.0 | 10.1.0 / 10.0.1 | (discovery) | 11.0.3 / 11.0.3 | 13.0.2 / 13.0.2 |
| Display | DCE 12 (DCI 12.0.0) | DCE 12 (DCI 12.0.1) | DCE 12.1 (DCI 12.1.0) | DCN 1.0 | DCN 1.0.1 | DCN 2.1 | none | none |
| Video | UVD 7.0 + VCE 4.0 | UVD 7.0 + VCE 4.0 | UVD 7.2 x2 + VCE 4.1 | VCN 1.0 | VCN 1.0.1 | VCN 2.2 + JPEG 2.x | VCN 2.5 x2 | VCN 2.6 x2 |
| Other | | | | ISP 2.0 | ISP 2.0 | | | XGMI 6.1 |

Raven-family APUs have one SDMA engine; Vega 10/12/20 have two. Arcturus has eight SDMA engines (two in the first register segment,
six in a second segment). Aldebaran has five per die.

The IP discovery images that linux-firmware ships for Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2, Arcturus and Aldebaran
(`amdgpu/<chip>_ip_discovery.bin`, parsed with the layout of Linux `include/discovery.h`: binary signature 0x28211407, IP table
signature 0x53445049 "IPDS", per-die lists of 8-byte IP entries {hardware ID u16, instance u8, base-address count u8, major, minor,
revision, harvest nibble} each followed by its 32-bit segment bases) list exactly the versions of this table for GC, SDMA, MMHUB,
ATHUB, OSSSYS, HDP, NBIF, DF, MP0, MP1, SMUIO, THM, UMC (Vega 20, Arcturus, Aldebaran), the display (DCI 12.x, DMU 1.0.x) and video
(UVD/VCE; VCN appears under the UVD hardware ID). The Vega 10, Vega 12, Raven and Picasso images carry no UMC entry and no image
carries an ISP entry; the UMC versions there and ISP 2.0 come from the driver's fixed per-chip tables. Picasso's image is identical
in versions to Raven's.

Renoir and Green Sardine have no discovery image in linux-firmware, so the "derived" versions above come from the driver's
per-version dispatch lists, by elimination (Linux `amdgpu_discovery.c`, `gmc_v9_0.c`, `nbio_v7_0.c`, `soc15.c`, `amdgpu_ucode.c`):
NBIO 2.5.0 is the only NBIO version handled by the NBIO 7.0 code that no other chip uses, and the NBIO 7.0 init clears bit 23 of the
`RCC_DEV0_EPF6_STRAP4` strap only for it; OSSSYS 4.3.0 is the only Vega 10 IH-driver version without another owner; HDP 4.1.2 and
SDMA 4.1.2 likewise (the SDMA firmware names for 4.1.2 are `renoir_sdma` / `green_sardine_sdma`); MMHUB 1.5.0 is the version the
GMC 9 code gives the Renoir MMHUB client-ID table (MMHUB 2.4.0, which shares that table, also appears in the GFX10 GMC and belongs to
a GFX10 APU); ATHUB 1.5.0 is the version the ATHUB 1.0 clock-gating code lists beside Raven's. The DF version is one of those the DF
1.7 code accepts (2.1.0, 2.1.1, 2.5.0, 3.5.1, 3.5.2), exactly which is not determinable from the driver; no UMC 6/7 RAS code runs on
Renoir. A driver does not need either value: every DF version the table may hold selects the same DF 1.7 programming, and Renoir
has no UMC programming at all. The Renoir segment bases are in 4.2.

### 1.4 What differs between the chips

CU counts here are typical product values; a driver reads the active CU masks (11.8).

- **Vega 10** (GC 9.0.1): 4 shader engines, 1 shader array (SH) per SE, up to 16 CUs per SH (64 CUs), 16 RBs, 2048-bit HBM2. The first
  GFX9; carries most hardware bugs listed in section 16 (LS VGPR init, scissor, small-primitive filter, POPS).
- **Vega 12** (GC 9.2.1): 4 SE, typically 20 CUs, 1024-bit HBM2, RB+ allowed. Uses its own GB_ADDR_CONFIG golden value. Its CMASK
  slices can be non-contiguous even for single-sample surfaces (11.7).
- **Vega 20** (GC 9.4.0): 7 nm Vega 10 with 64 CUs, 4096-bit HBM2, ECC on SRAM and HBM (RAS), XGMI links (up to 4 nodes), PCIe 4.0,
  fused-multiply mix instructions (FMA mix), DOT instructions. Uses the Vega 20 SOC15 doorbell layout and register bases (SDMA1 moves to
  segment base `0x1860`, MP1 to `0x16000`).
- **Raven, Picasso, Raven2** (GC 9.1.0, 9.2.2): APUs with up to 11 CUs (Raven/Picasso) or typically 3 CUs (Raven2), 1 SE, DDR4 system memory
  carved out as "VRAM". Picasso differs from Raven in firmware and quirks only. Raven2 has a smaller core, DCC constant encoding, no SMEM
  partial out-of-bounds bug. Raven and Raven2 cannot do a full ASIC reset (section 15).
- **Renoir, Green Sardine** (GC 9.3.0): 7 nm APUs, typically up to 8 CUs, DCN 2.1 display, VCN 2.2, MP 12. Golden settings are the Renoir
  table only; doorbell range may be enlarged with new ME firmware (10.2).
- **Arcturus** (GC 9.4.1): compute only. No graphics ring, no CE/PFP/ME firmware, no RB, no display. 8 SE x 1 SH, typically 120 CUs. Matrix
  (MFMA) instructions, 8 SDMA engines, two MMHUB instances (MMHUB0 and MMHUB1), VCN 2.5 x2, XGMI up to 8 nodes, KFD VMIDs start at 3.
- **Aldebaran** (GC 9.4.2): compute only, two graphics dies per package (each a separate PCI function), typically 110 CUs per die, wave
  "fault cleaner" shader, watchdog, power-brake sequence, packed FP32, 48-bit DMA mask, XGMI up to 16 nodes, KFD VMIDs start at 3.
- **GC 9.4.3, 9.4.4 and 9.5.0** (MI300 family): several XCDs (accelerated compute dies, one GC instance "XCC" each) on AIDs (active
  interposer dies), each XCC with its own copy of the GC registers, compute partitions and memory partitions. Its register map differs
  (see Vega.Registers.md, last part); section 1.5 covers partitioning, per-XCC register access and the doorbell layout, and
  [Vega.Mi300.md](Vega.Mi300.md) the bring-up (per-XCC RLC/KIQ/MEC, GFXHUB 1.2, MMHUB 1.8, SDMA 4.4.2, the IH, the NBIO 7.9 doorbell
  routing, memory ranges and MTYPE rules), with its registers in [Vega.Mi300Registers.md](Vega.Mi300Registers.md). The rest of this
  document describes GC 9.0-9.4.2 only.

### 1.5 GC 9.4.3 / 9.4.4 / 9.5.0 (MI300 family): XCCs, AIDs and partitions

Source: Linux `aqua_vanjaram.c`, `amdgpu_xcp.c`, `gfx_v9_4_3.c`, `nbio_v7_9.c`, `amdgpu_doorbell.h`, the `gc_9_4_3` and `nbio_7_9`
register headers.

- **Instances.** The IP discovery table lists one GC instance per XCC, one SDMA instance per engine, one VCN/JPEG instance per AID,
  and per-AID NBIO, MMHUB and SMUIO instances. The driver builds masks of the present XCCs (`xcc_mask`), SDMA engines and VCNs and
  numbers them logically from 0 in mask order (lowest set bit first); a register access to "XCC n" goes to the physical instance at
  the n-th set bit (`GET_INST`), using that instance's segment bases from the discovery table. Every per-queue, per-SE and per-VMID
  register is therefore programmed once per XCC.
- **AIDs.** Four SDMA engines per AID: the SDMA mask is walked in groups of 4 bits; AID 0 is always present, and AID i (i >= 1) is
  present when its group is 0xF, 0x3 or 0xC. One VCN and one JPEG instance per AID; harvest information is not used, instances are
  addressed by logical ID. NBIO init writes `XCC_DOORBELL_FENCE` (NBIO 7.9) = 0xFF & ~xcc_mask on AID 0, sets its SHUB_SLV_MODE bit
  on every other AID, writes `BIFC_GFX_INT_MONITOR_MASK` = 0x7FF, and (bare metal) clears BACO_EN and BACO_DUMMY_EN in each AID's
  `BIF_BX0_BACO_CNTL`. The MMIO remap hole is at byte 0x1A000 (pages of 4 KiB; otherwise the HDP flush register is used).
- **Compute partitions (XCP).** The XCCs are split into equal groups: SPX = 1 partition of all XCCs, DPX = 2, TPX = 3, QPX = 4, CPX =
  one per XCC (driver enum 0 to 4). The current mode: `BIF_BX_PF0_PARTITION_COMPUTE_STATUS` (NBIO 0x0163) PARTITION_MODE bits 7:4,
  which holds that enum value; the driver also derives it from `CP_HYP_XCP_CTL` (GC 0x5828) NUM_XCC_IN_XCP bits 6:3 of XCC 0 (XCCs
  per partition; 1 means CPX) and warns if the two differ. Supported modes: `BIF_BX_PF0_PARTITION_COMPUTE_CAP` bits 0-4 (SPX, DPX,
  TPX, QPX, CPX support), CPX_AVAILABILITY bits 17:10. A mode is valid only if the memory mode is compatible and SPX: any XCC count;
  DPX: XCC count divisible by 4; TPX: divisible by 3; QPX: at least 2 XCCs per partition; CPX: more than one XCC.
- **Switching** is done by the PSP when a PSP is present; otherwise each XCC i is written `CP_HYP_XCP_CTL` = NUM_XCC_IN_XCP (bits
  6:3) = XCCs per partition, VIRTUAL_XCC_ID (bits 2:0) = i mod XCCs per partition. The PSP request is a ring command (FirmwarePspSmu.md
  6.4) with command ID `GFX_CMD_ID_SRIOV_SPATIAL_PART` = 0x27 and a 4-dword body {mode, override_ips, override_xcds_avail,
  override_this_aid}: mode = the number of partitions (XCC count / XCCs per partition); the driver leaves the three override words 0
  (the command buffer is cleared before use). A VF never sends it (the host owns partitioning). Source: Linux `psp_gfx_if.h`,
  `amdgpu_psp.c` (`psp_spatial_partition`), `gfx_v9_4_3.c`.
  Each partition gets ceil(SDMA engines / partitions) SDMA engines and ceil(VCNs / partitions) VCNs (VCNs shared when there are more
  partitions than VCNs). "Auto" picks SPX for 1 memory partition, CPX when memory partitions = XCCs, CPX (TPX on APUs) when memory
  partitions = XCCs / 2, DPX for 2 memory partitions on a discrete part.
- **Memory partitions (NPS).** `BIF_BX_PF0_PARTITION_MEM_STATUS` (0x0164): NPS_MODE bits 11:4 one-hot (bit 0 of the field = NPS1, bit
  1 = NPS2, bit 3 = NPS4, ...; mode = position of the lowest set bit + 1), CHANGE_STATUE bits 3:0 (0x8 = a mode switch was requested
  and needs a reset). `BIF_BX_PF0_PARTITION_MEM_CAP` (0x0162): NPS1 bit 0, NPS2 bit 1, NPS3 bit 2, NPS4 bit 3, NPS6 bit 5, NPS8 bit
  7. Compatible compute modes: SPX with NPS1; DPX with NPS1/NPS2; TPX with NPS1/NPS4; QPX and CPX with NPS1/NPS4 (and NPS2 on GC
  9.5.0). A partition's memory range = (first XCC / XCCs per partition) / partitions per memory range, except on the APU in native
  mode, where it is taken from the ACPI NUMA information of the first XCC.
- **Interrupts.** An IH node ID maps to logical XCC = (number of present XCCs among physical XCCs 0..node/2) - 1.
- **Doorbells (layout 1, 64-bit units).** KIQ 0x000, HIQ 0x001, DIQ 0x002, MEC rings 0x008-0x00F, user queues 0x010-0x01F; this block
  of 0x20 repeats per XCC (XCC n adds n x 0x20). SDMA engines from 0x100, each owning 10 (a range of 20 dwords), up to 0x19F; IH
  0x1A0; VCN 0x1B0-0x1E8; maximum assignment 0x1E8.
- **GPU clock** (GC 9.4.3): write `RLC_CAPTURE_GPU_CLOCK_COUNT` = 1 on XCC 0, then read `RLC_GPU_CLOCK_COUNT_LSB`/`MSB` there.
- **Golden settings** (GC 9.4.3, bare metal only; a VF skips them): there is no golden table. On every XCC the driver writes
  `GB_ADDR_CONFIG` (GC index 0x063E) = 0x2A114042 and sets `TCP_UTCL1_CNTL2` (0x12B6) SPARE (bits 7:0) = 1, keeping the other fields.
  The same `GB_ADDR_CONFIG` value is used as the configuration (no register read).
- **Register offsets inside packets** (WRITE_DATA, WAIT_REG_MEM and the like emitted on an XCC's own rings): the CP of each XCC sees
  its own GC registers at the XCC-local offset, so a register whose offset, masked to its low 16 bits, falls in 0x2000-0x33FF or
  0xA000-0xFFFF (the two GC apertures) is emitted as that low-16-bit value; any other register keeps its full offset.
- **Cleaner shader / fault cleaner**: the Aldebaran fault-cleaner dispatch of 15.4 is also run on each XCC of GC 9.4.3, 9.4.4 and
  9.5.0, with their own dispatch register table.

## 2. Sources

Linux kernel, `drivers/gpu/drm/amd/` (paths relative to that directory):

- Chip and SOC: `amdgpu/soc15.c`, `amdgpu/soc15.h`, `amdgpu/soc15_common.h`, `amdgpu/vega10_reg_init.c`, `amdgpu/vega20_reg_init.c`,
  `amdgpu/arct_reg_init.c`, `amdgpu/aldebaran_reg_init.c`, `amdgpu/amdgpu_discovery.c`, `amdgpu/amdgpu_doorbell.h`, `amdgpu/amdgpu_drv.c`.
- Graphics core: `amdgpu/gfx_v9_0.c`, `amdgpu/gfx_v9_4.c` (Arcturus RAS), `amdgpu/gfx_v9_4_2.c` (Aldebaran),
  `amdgpu/gfx_v9_0_cleaner_shader.h`,
  `amdgpu/clearstate_gfx9.h`, `amdgpu/soc15d.h` (PM4 opcodes and fields), `include/v9_structs.h`.
- Memory: `amdgpu/gmc_v9_0.c`, `amdgpu/gfxhub_v1_0.c`, `amdgpu/gfxhub_v1_1.c`, `amdgpu/mmhub_v1_0.c`, `amdgpu/mmhub_v1_7.c`,
  `amdgpu/mmhub_v9_4.c`, `amdgpu/athub_v1_0.c`, `amdgpu/hdp_v4_0.c`, `amdgpu/umc_v6_0.c`, `amdgpu/umc_v6_1.c`, `amdgpu/umc_v6_7.c`,
  `amdgpu/df_v1_7.c`, `amdgpu/df_v3_6.c`, `amdgpu/amdgpu_vm.h`, `amdgpu/amdgpu_gmc.h`.
- SDMA: `amdgpu/sdma_v4_0.c`, `amdgpu/vega10_sdma_pkt_open.h`.
- Interrupts: `amdgpu/vega10_ih.c`, `amdgpu/vega20_ih.c`, `amdgpu/amdgpu_ih.c`, `include/soc15_ih_clientid.h`, `include/ivsrcid/`.
- Bus: `amdgpu/nbio_v6_1.c`, `amdgpu/nbio_v7_0.c`, `amdgpu/nbio_v7_4.c`.
- Virtualisation: `amdgpu/mxgpu_ai.c`, `amdgpu/mxgpu_ai.h`.
- Firmware and power: `amdgpu/psp_v3_1.c`, `amdgpu/psp_v10_0.c`, `amdgpu/psp_v11_0.c`, `amdgpu/psp_v12_0.c`, `amdgpu/psp_v13_0.c`,
  `pm/powerplay/hwmgr/vega10_*.c`, `vega12_*.c`, `vega20_*.c`, `smu10_hwmgr.c`, `pm/swsmu/smu11/arcturus_ppt.c`,
  `pm/swsmu/smu12/renoir_ppt.c`, `pm/swsmu/smu13/aldebaran_ppt.c`.
- Video: `amdgpu/uvd_v7_0.c`, `amdgpu/vce_v4_0.c`, `amdgpu/vcn_v1_0.c`, `amdgpu/vcn_v2_0.c`, `amdgpu/vcn_v2_5.c`, `amdgpu/jpeg_v1_0.c`,
  `amdgpu/jpeg_v2_0.c`, `amdgpu/jpeg_v2_5.c`.
- Register headers: `include/asic_reg/gc/gc_9_0_*.h`, `gc_9_1_*.h`, `gc_9_2_1_*.h`, `gc_9_4_1_*.h`, `gc_9_4_2_*.h`,
  `include/asic_reg/sdma0/sdma0_4_*.h`, `mmhub/mmhub_1_0_*.h`, `mmhub/mmhub_9_4_1_*.h`, `athub/athub_1_0_*.h`, `oss/osssys_4_0_*.h`,
  `nbio/nbio_6_1_*.h`, `nbio/nbio_7_0_*.h`, `nbio/nbio_7_4_*.h`, `vega10_enum.h`, `vega10_ip_offset.h`, `vega20_ip_offset.h`,
  `arct_ip_offset.h`.

Mesa (commit 3a97c26), `src/amd/`:

- `addrlib/src/gfx9/gfx9addrlib.cpp`, `gfx9addrlib.h`, `addrlib/src/core/addrlib2.cpp`, `addrlib2.h`, `addrcommon.h`,
  `addrlib/src/amdgpu_asic_addr.h`: surface layout and swizzle addressing.
- `common/ac_gpu_info.c`: hardware bug and feature flags per chip.
- `common/ac_surface.c`: DCC/HTILE placement, display modifiers.
- `common/ac_descriptors.c`: image and buffer descriptors.
- `common/ac_cmdbuf.c`: graphics and compute preamble state.
- `registers/gfx9.json`, `registers/gfx940.json`: the register database (source of Vega.Registers.md).
- `gallium/drivers/radeonsi/gfx/si_state_shaders.cpp`: merged-stage shader registers.
- `common/ac_nir_surface.c`: shader-side metadata address assembly; `common/amdgpu_devices.c`: recorded register values of real
  boards (used for the Vega 20 and Renoir `GB_ADDR_CONFIG` in Vega.SwizzleEquations.md).

Added when the open gaps were closed (Linux paths as above):

- MI300 family: `amdgpu/aqua_vanjaram.c`, `amdgpu/amdgpu_xcp.c`, `amdgpu/gfx_v9_4_3.c`, `amdgpu/nbio_v7_9.c`, `amdgpu/amdgpu_doorbell.h`
  (layout 1), `include/asic_reg/nbio/nbio_7_9_*.h`.
- MI300 bring-up (Vega.Mi300.md, which lists them in full): `amdgpu/gfxhub_v1_2.c`, `amdgpu/mmhub_v1_8.c`, `amdgpu/sdma_v4_4_2.c`,
  `amdgpu/vega20_ih.c`, `amdgpu/amdgpu_gfx.c`, `amdgpu/amdgpu_gmc.c`, `amdgpu/amdgpu_vm.c`, `amdgpu/amdgpu_vm_cpu.c`,
  `amdgpu/amdgpu_vm_sdma.c`, `amdgpu/amdgpu_irq.c`/`.h`, `amdkfd/kfd_svm.c`, `amdkfd/kfd_device.c`, `amdkfd/kfd_priv.h`,
  `pm/swsmu/smu13/smu_v13_0_6_ppt.c`, `include/discovery.h`, and the register headers `gc/gc_9_4_3_*.h`, `mmhub/mmhub_1_8_0_*.h`,
  `sdma/sdma_4_4_2_*.h`, `oss/osssys_4_4_2_*.h`; the register table Vega.Mi300Registers.md is generated from these headers.
- Renoir: `include/renoir_ip_offset.h`; `amdgpu/nbio_v7_0.c`, `amdgpu/amdgpu_ucode.c` for the derived IP versions.
- SR-IOV: `amdgpu/amdgpu_virt.c`/`.h` (RLCG protocol), `amdgpu/mmsch_v1_0.h`, `amdgpu/amdgpu_psp.c`/`.h`, `amdgpu/psp_gfx_if.h`
  (PROG_REG), `amdgpu/amdgpu_reg_access.c`.
- SR-IOV KFD writes: `amdgpu/amdgpu_amdkfd_gfx_v9.c`. MI300 partition switch: `amdgpu/psp_gfx_if.h` (`GFX_CMD_ID_SRIOV_SPATIAL_PART`).
- RAS: `amdgpu/amdgpu_xgmi.c`, `include/asic_reg/xgmi/xgmi_4_0_0_*.h`, `include/asic_reg/wafl/wafl2_4_0_0_smn.h`, `amdgpu/amdgpu_umc.c`/`.h`, `include/asic_reg/umc/umc_6_1_*.h`,
  `umc_6_7_0_*.h`, `include/asic_reg/rsmu/rsmu_0_0_2_*.h`, `include/asic_reg/nbio/nbio_7_4_0_smn.h`,
  `pm/swsmu/inc/pmfw_if/smu13_driver_if_aldebaran.h`, `amdgpu/gfx_v9_4_2_cleaner_shader.asm`.
- GFXOFF: `pm/powerplay/inc/vega10_ppsmc.h`, `vega12_ppsmc.h`, `vega20_ppsmc.h`, `smu11_driver_if.h`,
  `pm/swsmu/inc/pmfw_if/aldebaran_ppsmc.h`.
- linux-firmware `amdgpu/<chip>_ip_discovery.bin` for Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2, Arcturus and Aldebaran: the
  IP discovery images, parsed with a script that reads only the table headers and IP entries (never executed or loaded); used to
  confirm the IP versions and segment bases of 1.3 and 4.2.
- LLVM `llvm-mc` (disassembler, GFX9/GFX90A targets) run on the shader dword arrays of `gfx_v9_0.c` and `gfx_v9_4_2.c` to describe
  the EDC shaders in 15.8.

## 3. Hardware overview

```
           PCIe (BAR0 VRAM aperture, BAR2 doorbells, BAR5 MMIO)
                          |
                 +--------+--------+
                 |  NBIO (BIF)     |---- HDP (host data path to VRAM, flush/invalidate)
                 +--------+--------+
                          |  data fabric (DF)
   +--------------+-------+-------+---------------+------------------+
   |              |               |               |                  |
 GFXHUB        MMHUB           ATHUB           OSSSYS (IH)       MP0 (PSP) / MP1 (SMU)
 (in GC)    (SDMA, video,     (ATS/ATC for      interrupt ring     security processor,
   |        display, HDP)      IOMMU path)                          power management
   |              |
 GC 9.x: CP (PFP, ME, CE, MEC1, MEC2, KIQ) - RLC - SPI - SE x N - RB - L2 (TCC)
                  |
          SDMA 4.x engines, UVD/VCE or VCN, DCE 12 / DCN 1 / DCN 2.1
                  |
              UMC (memory controllers) - HBM2 / DDR4
```

- **Graphics core (GC)**: command processor with a graphics pipe (prefetch parser PFP, micro engine ME, constant engine CE) and two
  compute micro engines (MEC1 with 4 pipes x 8 queues, MEC2 with 4 pipes x 8 queues; the kernel puts its compute rings on MEC1 and
  only the KIQ on MEC2, see 10.1), the
  RLC (run-list controller, which does power gating, save/restore and safe mode), shader engines with compute units (wave64, 4 SIMD16
  per CU, 64 KiB LDS per CU, scalar cache), render backends (RB) and the L2 cache (TCC). Arcturus and Aldebaran have no graphics pipe.
- **GFXHUB**: the GC's translation unit (UTCL2), 16 VMIDs, 18 invalidation engines. Programmed through GC registers.
- **MMHUB**: the translation unit for SDMA, video, display, HDP and other memory clients. Arcturus has two instances.
- **SDMA 4**: copy/fill engines with their own ring and IB format (see AmdgpuCore.Packets.md), a "gfx" queue and a "page" queue each.
- **IH (OSSSYS 4)**: the interrupt handler writing 32-byte IV entries to a ring in memory; up to three rings plus a soft ring.
- **PSP (MP0)**: loads every microcode image into its engine, owns the trusted memory zone (TMZ), and runs trusted applications.
- **SMU (MP1)**: clocks, voltages, power gating, BACO, thermal control.
- **NBIO**: PCIe endpoint, doorbell routing, HDP flush registers, mailbox for SR-IOV.
- **DF**: data fabric; on Vega 20 and later also the XGMI link to other GPUs and the address hashing used by TCP.

## 4. Bus resources

### 4.1 PCI BARs

| BAR | Contents |
|---|---|
| BAR0/1 (64-bit) | Frame buffer aperture (VRAM). Resizable BAR is supported; on APUs it is the carve-out. |
| BAR2/3 (64-bit) | Doorbell aperture (normally 8 MiB on discrete parts; 2 MiB minimum). |
| BAR5 (32-bit) | Register aperture (MMIO), 512 KiB. |
| I/O BAR | Legacy I/O for VGA; not used by the driver. |

Registers above the MMIO window are reached through the PCIe index/data pairs (see AmdgpuCore.md section 6.2: `PCIE_INDEX2`/`PCIE_DATA2`
on NBIO 6.1 and 7.x).

### 4.2 Register addressing (SOC15)

Each IP block has up to six "segments", each with a base dword address. A register is named by (block, instance, segment, index):

`MMIO byte offset = 4 x (segment base of the block + register index)`

Base addresses for the chips in this document (dword units; the same values are listed per chip in AmdgpuCore.IpBlocks.md):

| Block | Segment bases (Vega 10 / 12, Raven) | Differences |
|---|---|---|
| GC | 0x2000, 0xA000 | |
| SDMA0 | 0x1260 | |
| SDMA1 | 0x1460 | Vega 20 and Arcturus: 0x1860; Arcturus SDMA2-7 use segment 1 at `0x1E000 + 0x400 x n` (n = 0 to 5) |
| MMHUB | 0x1A000 | Arcturus: segments 0x12440, 0x1A000, 0x408800; its `mmhub_9_4_1` registers use segment 1 (0x1A000), so the addresses match |
| ATHUB | 0x0C20 | |
| HDP | 0x0F20 | |
| OSSSYS | 0x10A0 | |
| NBIO | 0x0000, 0x0014, 0x0D20, 0x10400 | |
| MP0 | 0x16000 | |
| MP1 | 0x16000 | all chips (see the note below) |
| SMUIO | 0x16800 | |
| PWR | 0x16A00 | |
| THM | 0x16600 | |
| DF | 0x7000 | |
| UVD | 0x7800, 0x7E00 | Arcturus adds segments 0x12180, 0x403000 (VCN 2.5) |
| VCE | Vega 10: 0x7E00, 0x48800 | Vega 20: 0x8800 |

Arcturus (`arct_ip_offset.h`) keeps the first-segment bases above for GC, ATHUB, HDP, OSSSYS, SDMA0, SDMA1 (0x1860), MP0, MP1
(0x16000), SMUIO, THM and DF, and adds extra segments to most blocks (for example GC 0x12160 and 0x402C00, OSSSYS 0x12500, HDP
0x12520; the GC 9.4.1 and OSSSYS 4.2 register headers only use the segments shared with Vega 20); UMC is at 0x132C0, 0x14000, 0x425800.

Arcturus and Aldebaran have their own fixed base tables (`arct_ip_offset.h`, `aldebaran_ip_offset.h`); the driver reads their
discovery table only to publish it in sysfs. Renoir and Green Sardine take their bases from the discovery table; the bases the
discovery table is expected to hold are those of Linux `include/renoir_ip_offset.h` (dword units, instance 0 unless stated):

| Block | Segment bases |
|---|---|
| GC | 0x2000, 0xA000, 0x02402C00 |
| SDMA0 | 0x1260, 0x0240A800 |
| MMHUB | 0x1A000, 0x02408800 |
| ATHUB | 0x0C20, 0x02408C00 |
| HDP | 0x0F20, 0x0240A400 |
| OSSSYS | 0x10A0, 0x0240A000 |
| NBIF0 | 0x0000, 0x0014, 0x0D20, 0x10400, 0x0241B000 |
| MP0 | 0x16000, 0x0243FC00, 0xDC0000, 0xE00000, 0xE40000 |
| MP1 | 0x16000, 0x02400400, 0xE80000, 0xEC0000, 0xF00000 |
| SMUIO | 0x16800, 0x16A00, 0x02401000, 0x00440000 |
| THM | 0x16600, 0x02400C00 |
| CLK | 0x16C00, 0x16E00, 0x17000, 0x17E00 |
| FUSE | 0x17400, 0x02401400 |
| DF | 0x7000, 0x0240B800 |
| UMC | 0x14000, 0x02425800 (instance 1: 0x54000, 0x02425C00) |
| UVD (VCN 2.2) | 0x7800, 0x7E00, 0x02403000 |
| DMU (DCN 2.1) | 0x0012, 0x00C0, 0x34C0, 0x9000, 0x02403C00 |
| DIO | 0x02404000 |
| ACP | 0x02403800, 0x00480000 |
| HDA | 0x02404800, 0x004C0000 |
| ISP | 0x18000, 0x0240B000 |
| IOHC0 | 0x10000, 0x02406000, 0x04EC0000 |
| PCIE0 | 0x02411800, 0x04440000 |
| USB0 | 0x0242A800, 0x05B00000 |

The segment-0 bases of GC, SDMA0, MMHUB, ATHUB, HDP, OSSSYS, NBIO, MP0, MP1, SMUIO, THM, DF and UVD equal Raven's (and Raven's
discovery image lists the same values).

MP1 note: the base structure the driver uses (`MP1_BASE` in `vega10_ip_offset.h`, also used for Raven) holds 0x16000, and the Vega 10,
Vega 12, Vega 20 and Raven discovery images list MP1 at 0x16000; the per-segment `MP1_BASE__INST0_SEG0` constant in the same header
(and in `renoir_ip_offset.h`) says 0x16200. The SMU mailbox registers are therefore at MP1 0x16000 + their index (an earlier edition
of this table gave 0x16200 for Vega 10/12/Raven, which matches only that constant).

Aldebaran base table (dword units), from `aldebaran_reg_init.c` / `aldebaran_ip_offset.h`:

| Block | Segment bases |
|---|---|
| GC | 0x2000, 0xA000 |
| MMHUB | 0x1A000 |
| ATHUB | 0x0C20 |
| HDP | 0x0F20 |
| OSSSYS | 0x10A0 |
| NBIO | 0x0000, 0x0014, 0x0D20, 0x10400 |
| MP0 / MP1 | 0x16000 / 0x16000 |
| SMUIO | 0x16800, 0x16A00 |
| THM | 0x16600 |
| UMC | 0x14000, 0x54000 |
| VCN | 0x7800, 0x7E00 |
| SDMA0 / SDMA1 | 0x1260 / 0x1860 (segment 0) |
| SDMA2 / SDMA3 / SDMA4 | segment 1: 0x1E000 / 0x1E400 / 0x1E800 |

On Arcturus and Aldebaran the driver addresses engines 0 and 1 through segment 0 and engines 2 and up through segment 1 of their
own block, with the same register indices as SDMA0.

### 4.3 Doorbells

A doorbell is a 32-bit or 64-bit slot in BAR2. The "doorbell index" below is in 64-bit units; the value written into engine registers
is the dword index (index << 1) and the BAR byte offset is index x 8.

Vega 10, Vega 12, Raven (and Renoir, which uses the same layout):

| Index | Use |
|---|---|
| 0x00 | KIQ |
| 0x01 | HIQ |
| 0x02 | DIQ |
| 0x03-0x0A | MEC rings 0-7 (kernel compute queues) |
| 0x0B-0x8A | user queues (KFD) |
| 0x8B | graphics ring 0 |
| 0xF0 / 0xF1 | SDMA0 / SDMA0 high-priority |
| 0xF2 / 0xF3 | SDMA1 / SDMA1 high-priority |
| 0xF4 / 0xF5 / 0xF6 | IH ring 0 / 1 / 2 |
| 0xF8-0xFB | UVD rings 0/1 to 6/7 (also VCN rings on Raven) |
| 0xFC-0xFF | VCE rings 0/1 to 6/7 |

The maximum assignment is 0xFF (dword index 0x1FE). The SDMA doorbell range size programmed in NBIO is 4 (dwords).

Vega 20, Arcturus, Aldebaran:

| Index | Use |
|---|---|
| 0x000 | KIQ |
| 0x001 / 0x002 | HIQ / DIQ |
| 0x003-0x00A | MEC rings 0-7 |
| 0x00B-0x08A | user queues |
| 0x08B | graphics ring 0 |
| 0x100, 0x10A, 0x114, 0x11E, 0x128, 0x132, 0x13C, 0x146 | SDMA engines 0-7 (each owns 10 indices) |
| 0x178 | IH (ring 0; rings 1, 2 and the retry CAM follow) |
| 0x188-0x18F | VCN / UVD (0x188-0x18B) and VCE (0x18C-0x18F) ring pairs |
| 0x190 / 0x197 / 0x1D0 | entries named for a second XCC's KIQ / MEC rings and a second AID's SDMA (0x1D0-0x1F7); GC 9.4.3 itself uses doorbell layout 1 (1.5) |

The maximum assignment is 0x1F7. The SDMA doorbell range size is 20 dwords per engine.

Doorbell routing rule: the NBIO routes a doorbell write to SDMA, IH, multimedia or the CP according to the ranges programmed in NBIO
(`BIF_SDMA0_DOORBELL_RANGE`, `BIF_SDMA1_DOORBELL_RANGE`, `BIF_IH_DOORBELL_RANGE`, `BIF_MMSCH0_DOORBELL_RANGE`). Anything outside those
ranges goes to the CP. The SDMA and IH ranges must therefore be programmed before the CP is started (7.1 step 4). The CP itself filters
with `CP_RB_DOORBELL_RANGE_LOWER/UPPER` (graphics) and `CP_MEC_DOORBELL_RANGE_LOWER/UPPER` (compute).

### 4.4 Memory apertures as seen by the GPU

See section 9.1. The frame buffer occupies MC (memory controller) addresses `FB_BASE .. FB_TOP` (from `MC_VM_FB_LOCATION_BASE/TOP`,
16 MiB units). The GART aperture and the AGP aperture are placed by the driver. Shaders see two extra 4 GiB apertures (shared/LDS
and private/scratch) selected by `SH_MEM_BASES`.

## 5. Register reference

The complete lists are in [Vega.KernelRegisters.md](Vega.KernelRegisters.md) (privileged), [Vega.Registers.md](Vega.Registers.md)
(state the command processor writes) and [AmdgpuCore.Registers.md](AmdgpuCore.Registers.md) (NBIO, HDP, IH, hub registers). This section
lists the registers that the bring-up sequences in this document depend on, with GC 9.0 offsets. Offsets on other GC 9.x versions are
the same unless the companion file says otherwise (GC 9.4.1 and 9.4.2 add registers; they do not move the ones below).

### 5.1 Graphics core control

| Register | Seg:idx | MMIO | Use |
|---|---|---|---|
| GRBM_CNTL | 0:0x000 | 0x08000 | READ_TIMEOUT [7:0]: set to 0xFF at init |
| GRBM_STATUS2 | 0:0x002 | 0x08008 | RLC_BUSY and per-ME busy bits |
| GRBM_STATUS | 0:0x004 | 0x08010 | busy bits of PA, SC, BCI, SX, TA, VGT, DB, CB, GDS, SPI, IA, CP, CP_COHERENCY, GUI_ACTIVE |
| GRBM_STATUS_SE0..3 | 0:0x005.. | 0x08014.. | per-SE busy |
| GRBM_SOFT_RESET | 0:0x008 | 0x08020 | SOFT_RESET_CP [0], SOFT_RESET_RLC [2], SOFT_RESET_GFX [16], CPF/CPC/CPG and others |
| GRBM_GFX_CNTL | 0:0x022 | 0x08088 | queue select for per-queue registers: PIPEID [1:0], MEID [3:2], VMID [7:4], QUEUEID [10:8] |
| GRBM_GFX_INDEX | 1:0x2200 | 0x30800 | broadcast/select: INSTANCE_INDEX [7:0], SH_INDEX [15:8], SE_INDEX [23:16], SH_BROADCAST_WRITES [29], INSTANCE_BROADCAST_WRITES [30], SE_BROADCAST_WRITES [31] |
| GB_ADDR_CONFIG | 0:0x63E | 0x098F8 | tiling configuration (5.3) |
| CC_RB_BACKEND_DISABLE / GC_USER_RB_BACKEND_DISABLE | 0:0x63D / 0:0x6DF | 0x098F4 / 0x09B7C | harvested and user-disabled RBs (per SE/SH through GRBM_GFX_INDEX) |
| CC_GC_SHADER_ARRAY_CONFIG / GC_USER_SHADER_ARRAY_CONFIG | 0:0x26F / 0:0x270 | 0x089BC / 0x089C0 | INACTIVE_CUS [31:16]: harvested and user-disabled CUs |
| SH_MEM_BASES | 0:0x30A | 0x08C28 | PRIVATE_BASE [15:0], SHARED_BASE [31:16]: bits 63:48 of the two shader apertures, per VMID |
| SH_MEM_CONFIG | 0:0x30D | 0x08C34 | ADDRESS_MODE [1:0] (1 = 64-bit), ALIGNMENT_MODE [4:3] (3 = unaligned), RETRY_DISABLE [12], per VMID |
| SQ_CMD | 0:0x37B | 0x08DEC | wave commands (kill, halt); soft recovery (10.8) |
| CP_STAT | 0:0x1A0 | 0x08680 | CP busy |
| CP_MEC_CNTL | 0:0x08D | 0x08234 | MEC halt and pipe resets (7.6) |
| CP_ME_CNTL | 0:0x1B6 | 0x086D8 | PFP/ME/CE halt, pipe resets, icache invalidate (7.5) |
| SCRATCH_REG0..7 | 1:0x2040.. | 0x30100.. | scratch; SCRATCH_REG0-3 also carry the SR-IOV RLCG protocol |

### 5.2 Command processor queues

| Register | Seg:idx | MMIO | Use |
|---|---|---|---|
| CP_RB0_BASE / _HI | 0:0x1040 / ... | 0x0C100 | graphics ring base >> 8 |
| CP_RB0_CNTL | 0:0x1041 | 0x0C104 | RB_BUFSZ [5:0] = log2(size in 8-byte units), RB_BLKSZ [13:8] = RB_BUFSZ - 2, BUF_SWAP, RB_NO_UPDATE, RB_RPTR_WR_ENA |
| CP_RB_DOORBELL_CONTROL | 0:0x1059 | 0x0C164 | DOORBELL_OFFSET [27:2], DOORBELL_EN [30] |
| CP_RB_DOORBELL_RANGE_LOWER / UPPER | 0:0x105A / 0x105B | 0x0C168 | doorbell range the graphics pipe accepts |
| CP_MEC_DOORBELL_RANGE_LOWER / UPPER | 0:0x105C / 0x105D | 0x0C170 / 0x0C174 | doorbell byte range the MEC accepts |
| CP_INT_CNTL_RING0 | 0:0x106A | 0x0C1A8 | graphics interrupt enables (14.4) |
| CP_PQ_WPTR_POLL_CNTL | 0:0x1083 | 0x0C20C | EN [31]: polling of the write pointer of all queues |
| CP_ME1_PIPE0..3_INT_CNTL | 0:0x1085.. | 0x0C214.. | MEC1 pipe interrupt enables |
| CP_VMID_RESET | 0:0x10B3 | 0x0C2CC | RESET_REQUEST [15:0]: per-VMID graphics queue reset |
| CPC_INT_STATUS | 0:0x10B5 | 0x0C2D4 | writing 0x20000000 raises the generic "KIQ fence" interrupt |
| CP_VMID_PREEMPT | 0:0x10B6 | 0x0C2D8 | per-VMID preemption request |
| CP_PQ_STATUS | 0:0x10B8 | 0x0C2E0 | DOORBELL_ENABLE [1] |
| CP_CPC_IC_BASE_LO / HI / CNTL | 0:0x10B9.. | 0x0C2E4 | MEC instruction-cache base (firmware location) |
| CP_MQD_BASE_ADDR / _HI | 0:0x1245 | 0x0C914 | per-queue descriptor address |
| CP_HQD_ACTIVE | 0:0x1247 | 0x0C91C | ACTIVE [0] |
| CP_HQD_PQ_DOORBELL_CONTROL | 0:0x1254 | 0x0C950 | DOORBELL_MODE [0], DOORBELL_BIF_DROP [1], DOORBELL_OFFSET [27:2], DOORBELL_SOURCE [28], DOORBELL_SCHD_HIT [29], DOORBELL_EN [30], DOORBELL_HIT [31] |
| CP_HQD_DEQUEUE_REQUEST | 0:0x125D | 0x0C974 | DEQUEUE_REQ [1:0] |
| GDS_COMPUTE_MAX_WAVE_ID | 0:0x1348 | 0x0CD20 | GDS ordered-append wave ID limit (11.7) |
| SPI_WCL_PIPE_PERCENT_GFX / _CS0..3 | 0:0x11C7.. | 0x0C71C.. | wave-launch limits per pipe (10.9) |
| CP_PFP_UCODE_ADDR / DATA | 1:0x5814 / 0x5815 | 0x3E050 | PFP microcode port |
| CP_ME_RAM_WADDR / DATA | 1:0x5816 / 0x5817 | 0x3E058 | ME microcode port |
| CP_CE_UCODE_ADDR / DATA | 1:0x5818 / 0x5819 | 0x3E060 | CE microcode port |
| CP_MEC_ME1_UCODE_ADDR / DATA | 1:0x581A / 0x581B | 0x3E068 | MEC jump-table port |

### 5.3 GB_ADDR_CONFIG

| Bits | Field | Decoded value |
|---|---|---|
| 2:0 | NUM_PIPES | pipes = 1 << value |
| 5:3 | PIPE_INTERLEAVE_SIZE | bytes = 256 << value (must be 0, 256 bytes, on GFX9) |
| 7:6 | MAX_COMPRESSED_FRAGS | 1 << value |
| 10:8 | BANK_INTERLEAVE_SIZE | |
| 14:12 | NUM_BANKS | banks = 1 << value |
| 18:16 | SHADER_ENGINE_TILE_SIZE | |
| 20:19 | NUM_SHADER_ENGINES | SEs = 1 << value |
| 23:21 | NUM_GPUS | |
| 25:24 | MULTI_GPU_TILE_SIZE | |
| 27:26 | NUM_RB_PER_SE | RBs per SE = 1 << value |
| 29:28 | ROW_SIZE | |
| 30 | NUM_LOWER_PIPES | |
| 31 | SE_ENABLE | |

Values the driver uses (user-mode drivers get this word through the device-info query and feed it to the address library):

| GC | GB_ADDR_CONFIG |
|---|---|
| 9.0.1 (Vega 10) | 0x2A114042 (fixed) |
| 9.2.1 (Vega 12) | 0x24104041 (fixed) |
| 9.1.0 (Raven, Picasso) | 0x24000042 (fixed) |
| 9.2.2 (Raven2) | 0x26013041 (fixed) |
| 9.4.0, 9.4.1, 9.4.2 | read the register, clear the bits of mask 0xF3E777FF, OR in 0x22014042 |
| 9.3.0 | read the register, clear the bits of mask 0xF3E777FF, OR in 0x22010042 |

The fixed values decode as follows (by the field table above, whose shifts match `gc_9_0_sh_mask.h`):

| Chip | Pipes | Interleave | Compressed frags | Banks (field) | SE tile | SEs | Multi-GPU tile | RBs per SE | Row size |
|---|---|---|---|---|---|---|---|---|---|
| Vega 10 (0x2A114042) | 4 | 256 B | 2 | 16 (4) | 1 | 4 | 2 | 4 | 2 |
| Vega 12 (0x24104041) | 2 | 256 B | 2 | 16 (4) | 1 | 4 | 0 | 2 | 2 |
| Raven (0x24000042) | 4 | 256 B | 2 | 1 (0) | 0 | 1 | 0 | 2 | 2 |
| Raven2 (0x26013041) | 2 | 256 B | 2 | 8 (3) | 1 | 1 | 2 | 2 | 2 |

For GC 9.3.0 and 9.4.x the mask 0xF3E777FF covers every field except NUM_SHADER_ENGINES (20:19) and NUM_RB_PER_SE (27:26) (and the
unused bits 11 and 15), so those two fields keep the value the hardware reports and all others come from the OR value.

### 5.4 RLC

| Register | Seg:idx | MMIO | Use |
|---|---|---|---|
| RLC_CNTL | 1:0x4C00 | 0x3B000 | RLC_ENABLE_F32 [0] |
| RLC_SAFE_MODE | 1:0x4C05 | 0x3B014 | CMD [0], MESSAGE [4:1], RESPONSE [11:8] (6.3) |
| RLC_JUMP_TABLE_RESTORE | 1:0x4C1E | 0x3B078 | CP jump table address >> 8 for power gating restore |
| RLC_GPU_CLOCK_COUNT_LSB / MSB | 1:0x4C24.. | 0x3B090 | 64-bit GPU clock counter (latch through RLC_CAPTURE_GPU_CLOCK_COUNT) |
| RLC_PG_CNTL | 1:0x4C43 | 0x3B10C | GFX_POWER_GATING_ENABLE, GFX_PIPELINE_PG_ENABLE, STATIC_PER_CU_PG_ENABLE, DYN_PER_CU_PG_ENABLE, CP_PG_DISABLE, SMU_CLK_SLOWDOWN_ON_PU/PD_ENABLE |
| RLC_CGTT_MGCG_OVERRIDE | 1:0x4C48 | 0x3B120 | medium-grain clock gating overrides (15.2) |
| RLC_CGCG_CGLS_CTRL | 1:0x4C49 | 0x3B124 | coarse-grain clock gating (15.2) |
| RLC_SERDES_CU_MASTER_BUSY | 1:0x4C61 | 0x3B184 | serdes busy (poll before stopping the RLC) |
| RLC_SPM_MC_CNTL | 1:0x4C71 | 0x3B1C4 | RLC_SPM_VMID [3:0]: VMID of the streaming performance monitor |
| RLC_SRM_CNTL | 1:0x4C80 | 0x3B200 | save/restore machine: SRM_ENABLE [0], AUTO_INCR_ADDR [1] |
| RLC_CSIB_ADDR_LO / HI / LENGTH | 1:0x4CA2.. | 0x3B288 | clear-state indirect buffer |
| RLC_CP_SCHEDULERS | 1:0x4CAA | 0x3B2A8 | scheduler0 [7:0]: queue that the RLC treats as KIQ |
| RLC_CGCG_CGLS_CTRL_3D | 1:0x4CC5 | 0x3B314 | 3D-pipe coarse-grain clock gating |
| RLC_GPM_UCODE_ADDR / DATA | 1:0x583C / 0x583D | 0x3E0F0 | RLC microcode port |

### 5.5 Engines outside GC

| Register | MMIO | Use |
|---|---|---|
| SDMA0_UCODE_ADDR / DATA | 0x04980 / 0x04984 | SDMA microcode port (engine 0; engine 1 at its own base) |
| SDMA0_POWER_CNTL | 0x049E8 | PG_CNTL_ENABLE [0], MEM_POWER_OVERRIDE, ON_OFF_CONDITION_HOLD_TIME, ON_OFF_STATUS_DURATION_TIME |
| SDMA0_CLK_CTRL | 0x049EC | SOFT_OVERRIDE0..7 [31:24] (clock gating overrides) |
| SDMA0_CNTL | 0x049F0 | TRAP_ENABLE [0], UTC_L1_ENABLE [1], AUTO_CTXSW_ENABLE, CTXEMPTY_INT_ENABLE, page-fault interrupt enables |
| SDMA0_STATUS_REG | 0x04A14 | IDLE [0] |
| SDMA0_F32_CNTL | 0x04A28 | HALT [0] |
| SDMA0_UTCL1_TIMEOUT | 0x04A9C | RD_XNACK_LIMIT [15:0], WR_XNACK_LIMIT [31:16] |
| SDMA0_GFX_RB_CNTL | 0x04B80 | RB_ENABLE [0], RB_SIZE [5:1], RPTR_WRITEBACK_ENABLE [12] |
| SDMA0_GFX_DOORBELL | 0x04BC8 | ENABLE [28] |
| IH_RB_CNTL | 0x04480 | (14.1) |
| IH_RB_BASE / _HI | 0x04484 | ring base >> 8 / >> 40 |
| IH_RB_RPTR / IH_RB_WPTR | 0x0448C / 0x04490 | OFFSET [17:2]; WPTR also RB_OVERFLOW [0] |
| IH_DOORBELL_RPTR | 0x0449C | OFFSET [25:0], ENABLE [28] |
| IH_CHICKEN | 0x048B0 | MC_SPACE_GPA_ENABLE [4] |
| PWR_MISC_CNTL_STATUS (Raven) | 0x5AE0C | PWR_GFX_RLC_CGPG_EN [0], PWR_GFXOFF_STATUS [2:1] |
| MP0_SMN_C2PMSG_81 | 0x58244 | PSP "sign of life": non-zero once the PSP secure OS runs |

SDMA engine n uses the same register indices at its own segment base (4.2), so SDMA1_F32_CNTL on Vega 10 is at
`4 x (0x1460 + 0x2A)` = 0x051A8.

### 5.6 SR-IOV mailbox (NBIO 6.1, Vega 10 VF)

The VF-to-host mailbox of GFX9 parts is in NBIO segment 2 (base 0x0D20):

| Register | Index | MMIO | Meaning |
|---|---|---|---|
| BIF_BX_PF0_MAILBOX_MSGBUF_TRN_DW0..3 | 0x136-0x139 | 0x03958-0x03964 | message to the host |
| BIF_BX_PF0_MAILBOX_MSGBUF_RCV_DW0..3 | 0x13A-0x13D | 0x03968-0x03974 | message from the host |
| BIF_BX_PF0_MAILBOX_CONTROL | 0x13E | 0x03978 | byte 0: transmit (bit 0 valid, bit 1 acknowledged); byte 1: receive (write 2 to acknowledge) |
| BIF_BX_PF0_MAILBOX_INT_CNTL | 0x13F | 0x0397C | VALID_INT_EN, ACK_INT_EN |

The protocol and message codes are those of AmdgpuCore.md section 6.7, with these GFX9 ("AI") timeouts: acknowledge poll 500 ms,
message poll 6 s, FLR completion 10 s, at most 11 message repetitions. GFX9 knows the requests 1-6, 200 (LOG_VF_ERROR),
201 (READY_TO_RESET), 202 (RAS_POISON) and 205 (REQ_RAS_BAD_PAGES), and the events 0-10, 15, 16, 17 and 255. The mailbox raises
interrupts from IH client BIF (0x03) with source ID 135 (message received) and 138 (acknowledge). The byte-wide control register is
written with 8-bit accesses: transmit byte at the register's byte offset, receive byte at offset + 1.

## 6. Access patterns

### 6.1 Selecting an SE/SH/instance and a queue

Many GC registers exist once per shader engine, shader array or render backend instance. A write to them goes to the units selected by
`GRBM_GFX_INDEX`:

- To select SE s, SH h, instance i: SE_INDEX = s, SH_INDEX = h, INSTANCE_INDEX = i, broadcast bits clear.
- "All" for any of the three is expressed by setting that field's broadcast bit instead of an index (the driver passes 0xFFFFFFFF).
- Always restore full broadcast (all three broadcast bits set, value 0xE0000000) when done. Hold a lock: the register is global.

Per-queue registers (all `CP_HQD_*`, `CP_MQD_*`) and per-VMID registers (`SH_MEM_CONFIG`, `SH_MEM_BASES`, `SPI_GDBG_PER_VMID_CNTL`) are
selected through `GRBM_GFX_CNTL` (ME, pipe, queue, VMID). Restore it to 0 when done. ME numbering: 0 = graphics, 1 = MEC1, 2 = MEC2.

### 6.2 Registers that must be written through the RLC

Under SR-IOV with exclusive access, writes to a group of GC registers must go through the RLCG protocol of AmdgpuCore.md 6.7 instead of
plain MMIO; on bare metal the same writes are plain MMIO. The GFX9 bring-up routes these writes through that path: CP_ME_CNTL,
CP_MEC_CNTL, SH_MEM_CONFIG, SH_MEM_BASES, GRBM_CNTL, every CP_HQD_* / CP_MQD_* register written during KIQ setup (10.6),
RLC_CP_SCHEDULERS, and RLC_CSIB_ADDR_LO/HI/LENGTH. GRBM_GFX_CNTL and GRBM_GFX_INDEX writes are shadowed in SCRATCH_REG2 and
SCRATCH_REG3.

The full list of GC registers the GFX9 VF writes through the RLCG path (Linux `gfx_v9_0.c`, `gfxhub_v1_0.c`,
`amdgpu_amdkfd_gfx_v9.c` for the KFD queue, SH_MEM and TCP_WATCH writes, `soc15_common.h` `*_RLC` macros): CP_ME_CNTL, CP_MEC_CNTL, CP_MQD_BASE_ADDR/_HI, CP_MQD_CONTROL, every CP_HQD_* written during queue setup or teardown
(including CP_HQD_DEQUEUE_REQUEST, CP_HQD_ACTIVE, CP_HQD_PQ_DOORBELL_CONTROL, CP_HQD_PQ_RPTR/WPTR and the EOP/IB registers),
RLC_CP_SCHEDULERS, RLC_CSIB_ADDR_LO/HI and RLC_CSIB_LENGTH, SH_MEM_CONFIG and SH_MEM_BASES, SQ_IND_INDEX, TCP_WATCH0-3_ADDR_H/L and
_CNTL, GRBM_GFX_INDEX, GRBM_GFX_CNTL and GRBM_CNTL, the GFXHUB aperture and L2 registers MC_VM_AGP_BASE/BOT/TOP,
MC_VM_SYSTEM_APERTURE_LOW_ADDR, MC_VM_MX_L1_TLB_CNTL and VM_L2_CNTL to VM_L2_CNTL4, and the four golden-table registers of 6.5.

Protocol (`amdgpu_virt_rlcg_reg_rw`): the guest writes the value to SCRATCH_REG0, then the register's dword offset ORed with a flag
in bits 31:28 to SCRATCH_REG1 (0x8 = the legacy GC write path used on GFX9, 0x0 = write, 0x1 = read, 0x2 = MMHUB write on later
parts), then writes 1 to RLC_SPARE_INT to interrupt the RLC. It polls SCRATCH_REG1 until bits 19:0 are cleared (up to 50000 polls
10 microseconds apart). If bits 27:24 are set the RLC refused the access: 0x4 in bits 27:24 (0x4000000) = the VF is gated
(VFGATE disabled), 0x2 (0x2000000) = wrong operation type, 0x1 (0x1000000) = register not in the allowed range. For a read the
value is then taken from SCRATCH_REG0. GRBM_GFX_CNTL and GRBM_GFX_INDEX never go through SCRATCH_REG0/1: their value is written to
SCRATCH_REG2 / SCRATCH_REG3, and on the legacy GFX9 path also written directly to the register. The GFX9 path is used only for
writes (reads stay plain MMIO) made while the VF has full access, on registers the driver flags as "RLC"; the debugfs register writer
additionally routes GRBM_GFX_INDEX and SQ_IND_INDEX through it (the GFX9 "RLCG access range" list holds exactly these two). The driver
decodes the error bits of SCRATCH_REG1 only when the host has reported indirect GC or MMHUB register access in its capabilities; in
every other case it treats a non-zero error field like a timeout. Which register ranges the RLC firmware itself accepts is decided by
that firmware and the host (see 19, hardware tests).

### 6.3 RLC safe mode

Before changing clock gating or power gating, or before register writes that race with the RLC's own save/restore, the driver puts the
RLC into "safe mode":

1. If `RLC_CNTL.RLC_ENABLE_F32` is 0, the RLC is not running: skip.
2. Enter: write `RLC_SAFE_MODE` = CMD (bit 0) | MESSAGE = 1 (bits 4:1 = 1), i.e. 0x3.
3. Poll `RLC_SAFE_MODE.CMD` every 1 microsecond until it reads 0 (the RLC clears it when it has acknowledged), up to the usual
   timeout (100 ms).
4. Exit: write `RLC_SAFE_MODE` = CMD only (MESSAGE = 0), i.e. 0x1. Do not wait.

Calls nest: count them and send the enter/exit messages only at the outermost level.

### 6.4 Register reads that need care

- `GRBM_STATUS*`, `CP_STAT`, `CP_*_BUSY_STAT`, `CP_*_STALLED_STAT*`, `CP_*_STATUS`, `SDMA*_STATUS_REG`, `GB_ADDR_CONFIG` and `DB_DEBUG2` are
  the registers user space may read through the read-register query (17.2); everything else is refused.
- `GB_ADDR_CONFIG` and `DB_DEBUG2` are returned from cached values, not read live.
- The GFXHUB `VM_L2_PROTECTION_FAULT_STATUS` and the invalidation request register need a dummy read of the same register before the
  real read/after the write on GC below 9.4.2 (9.6, 9.7): the UTCL2 can return stale data otherwise.
- The GPU clock counter (`gfx_v9_0_get_gpu_clock_counter`, `gfx_v9_4_3.c`):
  - GC 9.3.0 (Renoir) reads the SMUIO always-on counter instead, at 100 MHz: `GOLDEN_TSC_COUNT_UPPER` (SMUIO segment 1, index 0x25)
    then `GOLDEN_TSC_COUNT_LOWER` (index 0x26) then UPPER again; if the two UPPER reads differ, LOWER is read once more and the
    second UPPER value is used. No GFXOFF handling is needed because the counter is outside GC.
  - All other GC 9 parts: disallow GFXOFF (the SMU leaves GC powered while the count is taken), take the GPU clock lock, write 1 to
    `RLC_CAPTURE_GPU_CLOCK_COUNT`, read `RLC_GPU_CLOCK_COUNT_LSB` then `_MSB`, release, allow GFXOFF again.
  - GC 9.0.1 under SR-IOV at run time: read through the KIQ with a COPY_DATA whose source select is 9 (GPU clock count) and
    destination select 5 (memory), with COUNT_SEL (bit 16, 64-bit) and WR_CONFIRM (bit 20) set (10.7).
  - GC 9.4.3: the RLC capture on logical XCC 0 (1.5).

### 6.5 Golden register programming

A golden table is a list of (block, instance, segment, register, AND mask, OR value). Apply each entry:

- If the AND mask is 0xFFFFFFFF, write the OR value directly.
- Otherwise read the register, clear the bits of the AND mask, OR in (OR value AND the AND mask) and write it back, i.e.
  `new = (old & ~and) | (or & and)`. OR-value bits outside the mask are dropped.
- Four GC registers are written through the RLC path (6.2): PA_SC_BINNER_EVENT_CNTL_3, PA_SC_ENHANCE, PA_SC_ENHANCE_1 and
  SH_MEM_CONFIG. All other entries are plain MMIO writes.

Order per GC version (the tables are in [Vega.GoldenRegisters.md](Vega.GoldenRegisters.md)):

| GC | Tables, in order |
|---|---|
| 9.0.1 | gc_9_0, gc_9_0_vg10, then gc_9_x_common |
| 9.2.1 | gc_9_2_1, gc_9_2_1_vg12, then gc_9_x_common |
| 9.4.0 | gc_9_0, gc_9_0_vg20, then gc_9_x_common |
| 9.4.1 | gc_9_4_1_arct only |
| 9.1.0 (Raven, Picasso) | gc_9_1, gc_9_1_rv1, then gc_9_x_common |
| 9.2.2 (Raven2) | gc_9_1, gc_9_1_rv2, then gc_9_x_common |
| 9.3.0 | gc_9_1_rn only (no common table) |
| 9.4.2 | gc_9_4_2_alde, then gc_9_4_2_alde_die_0 or _die_1 according to the die ID read from SMUIO |

SDMA golden tables: sdma_4 then sdma_vg10 (Vega 10), sdma_4 then sdma_vg12 (Vega 12), sdma0_4_2_init then sdma0_4_2 and sdma1_4_2
(Vega 20), sdma_arct (Arcturus, applied to every instance), sdma_4_1 then sdma_rv1 or sdma_rv2 (Raven family), sdma_4_3 (Renoir),
sdma_aldebaran (Aldebaran). MMHUB and ATHUB golden tables: mmhub_1_0_0 then athub_1_0_0 on MMHUB 9.0.0 (Vega 10, bare metal only) and
MMHUB 9.4.0 (Vega 20); athub_1_0_0 alone on MMHUB 9.1.0 and 9.2.0 (Raven family). Other chips have none.

## 7. Initialization

Bring-up follows the IP block order of the SOC: common (NBIO), GMC, IH, PSP, SMU, display, GFX, SDMA, video. Each step below is what
the hardware needs; error handling is "stop and report".

### 7.1 Common block (NBIO)

1. Program ASPM (if enabled) and the NBIO version's init registers:
   - NBIO 6.1 (Vega 10, Vega 12): in SMN space, set `PCIE_CONFIG_CNTL` (SMN 0x11180044) bits 27 (CI_SWUS_MAX_READ_REQUEST_SIZE_MODE)
     and 28 (CI_SWUS_MAX_READ_REQUEST_SIZE_PRIV), and `PCIE_CI_CNTL` (SMN 0x11180080) bit 8 (CI_SLV_ORDERING_DIS). Write back only if
     the value changed.
   - NBIO 7.0 (Raven family, Renoir): nothing for these chips (the one strap change in that function is for NBIO 2.5.0).
   - NBIO 7.4.4 (Aldebaran, not a VF): clear `BACO_CNTL.BACO_DUMMY_EN` and `BACO_CNTL.BACO_EN` if either is set.
   - NBIO 7.4.0/7.4.1 (Vega 20, Arcturus): no init register writes (the full NBIO 7.4 register set the driver uses is in 7.1a).
   SMN registers are reached through the PCIE index/data pair `PCIE_INDEX2`/`PCIE_DATA2` (NBIO segment 0, indices 0x0E/0x0F).
2. Remap the HDP flush registers into the "KFD" hole of the MMIO space so that user mode can trigger an HDP flush (not on a VF):
   `REMAP_HDP_MEM_FLUSH_CNTL` (NBIO segment 2, index 0x12D) = remap offset + 0, `REMAP_HDP_REG_FLUSH_CNTL` (index 0x12E) = remap
   offset + 4. On bare metal with 4 KiB CPU pages the remap offset is byte 0x7F000 (0x80000 minus one page); with larger pages, or on a
   VF, no remap is set up and the HDP flush register is written at its normal address (10.4).
3. Enable the doorbell aperture: `RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN` (NBIO segment 2, index 0xC0, bit 0) = 1. NBIO 6.1 names
   the register `RCC_PF_0_0_RCC_DOORBELL_APER_EN`, at the same index.
4. Program the SDMA doorbell ranges (not on a VF; the host does it): for each SDMA engine i, `BIF_SDMAi_DOORBELL_RANGE` with OFFSET =
   engine doorbell index << 1 and SIZE = 4 (Vega 10 layout) or 20 (Vega 20 layout). This must happen before the CP rings are tested
   (4.3). Register indices (NBIO segment 2): SDMA0 0x1D0, SDMA1 0x1D1, IH 0x1D2, MMSCH0 0x1D3; field OFFSET starts at bit 2, SIZE at
   bit 16. On NBIO 7.4 the registers for SDMA engines 2 to 7 sit at index SDMA0 + engine + 4 (Arcturus), and on Aldebaran engine 4 at
   SDMA0 + engine + 5.
5. (Later, from IH init) the IH doorbell range: `BIF_IH_DOORBELL_RANGE` OFFSET = IH doorbell << 1, SIZE = 6 on NBIO 6.1, 2 on NBIO 7.0
   (Raven family, Renoir) and 8 on NBIO 7.4 (SIZE = 0 disables it).
6. (Late init, after any BAR resize) the doorbell self-ring aperture, NBIO 6.1 and 7.4: `DOORBELL_SELFRING_GPA_APER_BASE_LOW`
   (index 0xF4) and `_HIGH` (0xF3) = the doorbell BAR's bus address, and `DOORBELL_SELFRING_GPA_APER_CNTL` (0xF5) = EN (bit 0) |
   MODE (bit 1), SIZE (bits from 8) = 0 (NBIO 6.1 prefixes the names with `BIF_BX_PF0_`). NBIO 7.0 (Raven family, Renoir) has no
   self-ring setup. Disabling writes 0 to the CNTL register; this happens in fini and suspend.

### 7.1a NBIO 7.4 registers (Vega 20, Arcturus, Aldebaran)

Source: Linux `nbio_v7_4.c`, `nbio_7_4_offset.h`, `nbio_7_4_sh_mask.h`, `nbio_7_4_0_smn.h`. Indices are NBIO segment 2 (base 0x0D20)
unless an SMN address is given; Aldebaran moves a few registers, shown as "Ald".

| Register | Index | Use |
|---|---|---|
| RCC_DEV0_EPF0_STRAP0 | 0x011 (Ald 0x015) | revision ID = bits 27:24 (STRAP_ATI_REV_ID) |
| RCC_CONFIG_MEMSIZE | 0x0C3 | VRAM size in MiB, read at init |
| RCC_DOORBELL_APER_EN | 0x0C0 | bit 0 enables the doorbell BAR |
| INTERRUPT_CNTL / INTERRUPT_CNTL2 | 0x0F1 / 0x0F2 | IH setup: CNTL2 = dummy page address >> 8; in CNTL clear IH_DUMMY_RD_OVERRIDE (bit 0) and IH_REQ_NONSNOOP_EN (bit 3) |
| DOORBELL_SELFRING_GPA_APER_BASE_HIGH / LOW / CNTL | 0x0F3 / 0x0F4 / 0x0F5 | self-ring aperture (7.1 step 6) |
| BIF_DOORBELL_INT_CNTL | 0x0FD (Ald 0x0FE) | DOORBELL_INTERRUPT_DISABLE bit 24 (cleared to enable doorbell interrupts); RAS_CNTLR_INTERRUPT_STATUS bit 1 / CLEAR bit 17 / DISABLE bit 25; RAS_ATHUB_ERR_EVENT_INTERRUPT_STATUS bit 2 / CLEAR bit 18 / DISABLE bit 26 |
| BIF_FB_EN | 0x0FF | FB_READ_EN bit 0, FB_WRITE_EN bit 1; 0x3 enables CPU access to VRAM, 0 disables it |
| BIF_INTR_CNTL | 0x100 (Ald 0x101) | RAS_INTR_VEC_SEL bit 0 = 0 selects vector 1 (bare metal) |
| GPU_HDP_FLUSH_REQ / DONE | 0x106 / 0x107 | HDP flush request/acknowledge; bits CP0-CP9 = 0-9, SDMA0 = 10, SDMA1 = 11; bits 12-20 are reserved for firmware and must not be used |
| BACO_CNTL | 0x10B | BACO_EN bit 0, BACO_DUMMY_EN bit 2 (Aldebaran init clears both) |
| REMAP_HDP_MEM_FLUSH_CNTL / REG_FLUSH_CNTL | 0x12D / 0x12E | user-visible HDP flush remap (7.1 step 2) |
| BIF_SDMA0 / SDMA1_DOORBELL_RANGE | 0x1D0 / 0x1D1 | engines 2-7 at 0x1D0 + engine + 4; Aldebaran engine 4 at 0x1D0 + 9 |
| BIF_IH_DOORBELL_RANGE | 0x1D2 | SIZE 8 |
| BIF_MMSCH0_DOORBELL_RANGE / MMSCH1 | 0x1D3 / 0x1DC (Ald 0x1D8) | VCN instance 0/1 doorbells, SIZE 8; OFFSET bits 11:2, SIZE bits 20:16 |
| PCIE_INDEX2 / PCIE_DATA2 | segment 0, 0x00E / 0x00F | SMN index/data pair |

PCIE_BIF RAS (bare metal, `query_ras_error_count`; the RAS interrupts are not delivered through the IV ring because the BIF ring is
disabled for a hardware bug, so the driver polls the status bits from its interrupt path):

1. Read `RAS_GLOBAL_STATUS_LO` (SMN 0x13A20020; Aldebaran 0x13B20020): ParityErrCorr bit 0, ParityErrNonFatal bit 1, ParityErrFatal
   bit 2. Read `PARITY_ERROR_STATUS_UNCORR_GRP2` (SMN 0x13A20030; Aldebaran 0x13B20030).
2. Count one correctable error if bit 0 is set and one uncorrectable error if bit 2 is set.
3. If any of the three bits is set: read `BIFL_RAS_CENTRAL_STATUS` (SMN 0x10139040); write the global status value back to clear it;
   if fatal, write the parity status back as well; if BIFL_RasContller_Intr_Recv (bit 30) is set, write the central status back and
   set SMI_EOI (bit 0) in `IOHC_INTERRUPT_EOI` (SMN 0x13A10120).
4. Interrupt handling without the BIF ring: if `BIF_DOORBELL_INT_CNTL` RAS_CNTLR_INTERRUPT_STATUS is set, set its CLEAR bit, run the
   count above, then enter the global RAS handler (a fatal error); the ATHUB error-event status bit is cleared the same way and also
   goes to the global handler.
   The interrupts are registered as BIF-client source IDs (`NBIF_7_4__SRCID__RAS_CONTROLLER_INTERRUPT`,
   `__ERREVENT_ATHUB_INTERRUPT`; the values are in [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md)). Enabling them is done by the
   PSP bootloader when RAS is enabled; the driver only sets RAS_INTR_VEC_SEL.

Common hw_fini and suspend disable the doorbell aperture and the self-ring aperture. Common resume first resets the ASIC if a
suspend to RAM was aborted (the system came back without passing through firmware), then repeats hw_init.

### 7.2 Memory controller and hubs

See section 9 for the register values. Order:

1. Read the frame-buffer location: `MC_VM_FB_LOCATION_BASE/TOP` (MMHUB copy) << 24 give fb_start and fb_end; on XGMI systems add
   `physical_node_id x node_segment_size` (9.2).
2. Read `MC_VM_FB_OFFSET` << 24: the physical address of VRAM used in PTEs (vram_base_offset).
3. Size VRAM: NBIO `RCC_CONFIG_MEMSIZE` (in MiB). On APUs, VRAM is the BIOS carve-out.
4. Place GART and AGP apertures (9.1), allocate the GART table (num_gpu_pages x 8 bytes) in VRAM (or system memory on a part without
   VRAM).
5. Hardware init:
   1. Program the MMHUB and ATHUB golden registers (6.5).
   2. If the chip has display: `VGA_HDP_CONTROL.VGA_MEMORY_DISABLE` = 1 and `VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL` = 0, so that legacy VGA
      no longer scribbles on VRAM.
   3. Ask the SMU to power-gate the MMHUB when it is idle (Raven family; disabled on Picasso).
   4. HDP init: on HDP 4.2.1 (Arcturus) set `HDP_MMHUB_CNTL.HDP_MMHUB_GCC` = 1; then (not on a VF) set
      `HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE` = 1, on HDP 4.4.0 also `HDP_MISC_CNTL.READ_BUFFER_WATERMARK` = 2, and write
      `HDP_NONSURFACE_BASE` = vram_start >> 8, `HDP_NONSURFACE_BASE_HI` = vram_start >> 40. Then an HDP flush (10.4).
      HDP 4.x register indices (HDP segment 0): NONSURFACE_BASE 0x40, NONSURFACE_BASE_HI 0x42, READ_CACHE_INVALIDATE 0xD1,
      MISC_CNTL 0xD3, MEM_POWER_LS / MEM_POWER_CTRL 0xD4, MMHUB_CNTL 0xD5, EDC_CNT 0xD6. With HDP RAS, `HDP_EDC_CNT` holds the
      uncorrectable error count; it is cleared by writing 0 on HDP 4.4.0 and later and by reading it on earlier versions.
   5. Program the fault defaults (`VM_L2_PROTECTION_FAULT_CNTL`, 9.6).
   6. Flush VMID 0 on every hub.
   7. UMC init (RAS, ECC interrupt enables, 9.8).
   8. Enable GART: GFXHUB first, then MMHUB (9.5). On Arcturus also MMHUB1.

### 7.3 Interrupt handler (IH)

See section 14. IH comes before the PSP so that PSP and SMU interrupts can be taken.

### 7.4 PSP and SMU

The PSP loads the SMU firmware (discrete parts) and then every microcode image of the other engines (8.1). On Raven and Renoir the
SMU firmware is part of the platform BIOS. After PSP firmware load, the SMU is started (FirmwarePspSmu.md sections 7.3 and 7.6).
Direct (non-PSP) loading of GC, SDMA and video microcode is possible on Vega 10 only and only for debugging; the steps are given
below so that a driver can fall back to them.

Aldebaran's SMU 13.0.2 interface is documented in the firmware companions: its message IDs (`aldebaran_ppsmc.h`) in
[FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md), the driver tables (PPTable, metrics, ECC info, I2C) in
[FirmwarePspSmu.TablesSmu13.md](FirmwarePspSmu.TablesSmu13.md), and the driver's message, clock, feature and table maps of
`aldebaran_ppt.c` in [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md). The GC-relevant uses are the ECC table (9.8), the
GFXOFF messages (15.5), mode 1 / mode 2 reset (15.6) and the XGMI / DF C-state controls around RAS injection (9.2).

### 7.5 Graphics core

Order (GC 9.x, bare metal):

1. Write the cleaner shader into its buffer when it is enabled (10.10): on GC 9.0.1, 9.2.1, 9.4.0, 9.1.0, 9.2.2 and 9.3.0 when
   ME firmware >= 167, PFP >= 196 and MEC >= 474; on GC 9.4.2 when MEC >= 88.
2. Golden registers (6.5). Skipped on a VF.
3. Constants init:
   1. `GRBM_CNTL.READ_TIMEOUT` = 0xFF (skipped on an Aldebaran VF).
   2. Read the active RB mask: for each SE s and SH h, select (s, h, all instances), read `CC_RB_BACKEND_DISABLE` and
      `GC_USER_RB_BACKEND_DISABLE`, OR them, take the BACKEND_DISABLE field (bits 23:16), invert and keep the low (RBs per SE / SH per
      SE) bits; place the result at bit (s x SH per SE + h) x (RBs per SH). Restore broadcast. Only when a graphics ring exists.
   3. Read the CU information (11.8).
   4. Cache `DB_DEBUG2`.
   5. For VMID 0: `SH_MEM_CONFIG` = ALIGNMENT_MODE 3 (unaligned) | RETRY_DISABLE = (no-retry setting); `SH_MEM_BASES` = 0.
   6. For every graphics VMID v from 1 to first-KFD-VMID - 1: `SH_MEM_CONFIG` as above, `SH_MEM_BASES` = PRIVATE_BASE = private aperture
      start >> 48 (0x1000), SHARED_BASE = shared aperture start >> 48 (0x2000), i.e. 0x20001000.
   7. For every KFD VMID (first-KFD-VMID to 15): `SH_MEM_CONFIG` = ADDRESS_MODE 64-bit | ALIGNMENT_MODE unaligned, `SH_MEM_BASES` =
      0x60006000; clear `GDS_VMIDn_BASE`, `GDS_VMIDn_SIZE`, `GDS_GWS_VMIDn`, `GDS_OA_VMIDn` (the firmware assigns GDS to these VMIDs).
   8. Clear `GDS_VMIDn_BASE/SIZE`, `GDS_GWS_VMIDn`, `GDS_OA_VMIDn` for VMIDs 1 to 15.
   9. SQ configuration: GC 9.4.1 sets `SQ_CONFIG.DISABLE_BARRIER_WAITCNT` = 0 when the compiler inserts the barrier wait itself (1
      otherwise); GC 9.4.2 with MEC firmware >= 98 sets `SQ_CONFIG1.DISABLE_XNACK_CHECK_IN_RETRY_DISABLE` = 1.
4. TCP hash configuration (GC 9.4.1, 9.4.2): copy the data-fabric address-hash settings (64 KiB, 2 MiB, 1 GiB hashing, read from the
   DF 3.6 DRAM address map at DF init) into `TCP_ADDR_CONFIG` ENABLE64KHASH, ENABLE2MHASH, ENABLE1GHASH.
5. RLC resume (7.7).
6. CP resume (7.8).
7. GC 9.4.2 bare metal: power-brake sequence (15.4).
8. Enable the privileged-register, privileged-instruction and bad-opcode interrupts (14.4).

### 7.6 Stopping and starting the CP engines

Graphics pipe enable/disable (`CP_ME_CNTL`): to stop, set CE_INVALIDATE_ICACHE, PFP_INVALIDATE_ICACHE, ME_INVALIDATE_ICACHE,
CE_PIPE0_RESET, CE_PIPE1_RESET, PFP_PIPE0_RESET, PFP_PIPE1_RESET, ME_PIPE0_RESET, ME_PIPE1_RESET, ME_HALT, PFP_HALT and CE_HALT; to start,
clear all of them. Wait 50 microseconds after the write.

Compute enable/disable (`CP_MEC_CNTL`): to stop, write MEC_INVALIDATE_ICACHE | MEC_ME1_PIPE0..3_RESET | MEC_ME2_PIPE0..1_RESET |
MEC_ME1_HALT | MEC_ME2_HALT; to start, write 0. Wait 50 microseconds. Stopping the MEC also stops the KIQ.

### 7.7 RLC resume

1. On a VF: only program the clear-state buffer (step 4) and return.
2. Stop the RLC: `RLC_CNTL.RLC_ENABLE_F32` = 0; disable the GUI-idle interrupts (`CP_INT_CNTL_RING0` CNTX_BUSY, CNTX_EMPTY, CMP_BUSY,
   GFX_IDLE enables = 0); wait for the serdes: for each SE/SH poll `RLC_SERDES_CU_MASTER_BUSY` until 0, then poll
   `RLC_SERDES_NONCU_MASTER_BUSY` until SE_MASTER_BUSY, GC_MASTER_BUSY, TC0_MASTER_BUSY and TC1_MASTER_BUSY are all 0 (1 us steps,
   usual timeout; a timeout is logged, not fatal).
3. `RLC_CGCG_CGLS_CTRL` = 0 (coarse-grain clock gating off during setup).
4. Clear-state buffer: build it (7.9), then `RLC_CSIB_ADDR_HI` = address >> 32, `RLC_CSIB_ADDR_LO` = address & 0xFFFFFFFC,
   `RLC_CSIB_LENGTH` = size in bytes.
5. RLC v2.1 firmware (Vega 12, Raven2, and others whose RLC header is v2.1): on GC 9.2.1 and Raven2 load the save/restore list (7.10);
   then on every v2.1 part set `RLC_SRM_CNTL.SRM_ENABLE` = 1.
6. If any graphics power-gating feature is enabled (GFX PG, static/dynamic per-CU PG, CP PG, GDS PG, RLC-SMU handshake):
   `RLC_JUMP_TABLE_RESTORE` = CP table address >> 8, then the power-gating parameters (15.3).
7. If the firmware is not loaded by the PSP: RLC microcode load: `RLC_GPM_UCODE_ADDR` = 0x2000, write every microcode dword to
   `RLC_GPM_UCODE_DATA`, then write the firmware version to `RLC_GPM_UCODE_ADDR`.
8. Load-balancing per watt (LBPW): GC 9.1.0/9.2.2 program it and enable it unless disabled by option; GC 9.4.0 programs it and enables
   it only when asked (15.3).
9. `RLC_SPM_MC_CNTL.RLC_SPM_VMID` = 0xF.
10. Start the RLC: `RLC_CNTL.RLC_ENABLE_F32` = 1, wait 50 us; on discrete parts enable the GUI-idle interrupts and wait another 50 us.

### 7.8 CP resume

1. On discrete parts, disable the GUI-idle interrupts.
2. If the PSP does not load the firmware: load the graphics firmware (when there is a graphics ring) and the compute firmware (7.11).
3. Halt the graphics pipe (if any) and the MEC (7.6).
4. KIQ resume (10.6).
5. Graphics ring resume (10.3) and the clear-state preamble (7.9), when there is a graphics ring.
6. Compute queue resume: enable the MEC (`CP_MEC_CNTL` = 0), initialise each kernel compute queue's MQD (10.5), then map them all
   through the KIQ (SET_RESOURCES followed by one MAP_QUEUES per queue, 10.6).
7. Ring tests: graphics ring (required), compute rings (a failing compute ring is marked unusable but does not stop the bring-up).
8. Enable the GUI-idle interrupts.

### 7.9 Clear-state buffer and graphics preamble

The clear-state data ([Vega.GoldenRegisters.md](Vega.GoldenRegisters.md), "clear state") is a list of extents (start register, count,
values) for the context register range. The clear-state indirect buffer (CSB) given to the RLC is:

1. PREAMBLE_CNTL with BEGIN_CLEAR_STATE.
2. CONTEXT_CONTROL with load-enable dword 0x80000000 and shadow-enable dword 0x80000000.
3. For each context extent: SET_CONTEXT_REG(count) with (start register - 0xA000) and the values.
4. PREAMBLE_CNTL with END_CLEAR_STATE.
5. CLEAR_STATE with dword 0.

The graphics ring preamble after the ring is first started (skipped on an APU resuming from an aborted S3, where the state survived):

1. `CP_MAX_CONTEXT` = 7 (max hardware contexts 8, minus 1), `CP_DEVICE_ID` = 1.
2. Start the graphics pipe (7.6).
3. On the ring: the CSB contents above (steps 1-5), then SET_BASE with base index CE_PARTITION_BASE (3) and two dwords 0x8000 / 0x8000
   (CE RAM partition), then SET_UCONFIG_REG with the INDEX_TYPE flag for `VGT_INDEX_TYPE` and value 0. Commit.

Mesa adds its own preamble on top (11.2).

### 7.10 RLC save/restore list (RLC v2.1)

The RLC firmware file carries three tables: the register restore list (pairs of register and value), the register list format
(a direct list followed by indirect blocks ending in 0xFFFFFFFF), and offsets into the RLC scratch RAM. Loading:

1. Scan the indirect part of the format list: each block starts at an index recorded as a "start offset" (at most 10); inside a block,
   entries are triples, the third word of each is an indirect register; collect up to 8 distinct indirect registers.
2. Set `RLC_SRM_CNTL.AUTO_INCR_ADDR` = 1. `RLC_SRM_ARAM_ADDR` = 0, then write the whole restore list to `RLC_SRM_ARAM_DATA`.
3. `RLC_GPM_SCRATCH_ADDR` = format start (from the firmware header); write the direct part of the format list to
   `RLC_GPM_SCRATCH_DATA`. Then for the indirect part: an 0xFFFFFFFF marker is written as is; otherwise write the next two words, then
   the index (0-7) of the indirect register instead of the register itself.
4. `RLC_GPM_SCRATCH_ADDR` = restore list size location (from the header); write (restore list dwords / 2).
5. `RLC_GPM_SCRATCH_ADDR` = starting-offsets location; write the 10 start offsets.
6. For each of the (up to) 8 indirect registers r_i: `RLC_SRM_INDEX_CNTL_ADDR_i` = r_i & 0x3FFFF, `RLC_SRM_INDEX_CNTL_DATA_i` = r_i >> 20.

### 7.11 Direct microcode load (when the PSP does not load it)

Graphics (PFP, CE, ME), with the graphics pipe halted:

1. `CP_PFP_UCODE_ADDR` = 0; write every PFP dword to `CP_PFP_UCODE_DATA`; write the PFP version to `CP_PFP_UCODE_ADDR`.
2. Same for CE through `CP_CE_UCODE_ADDR/DATA`.
3. Same for ME through `CP_ME_RAM_WADDR/DATA`.

Compute (MEC), with the MEC halted:

1. Copy the MEC image into a GPU buffer (4 KiB aligned).
2. `CP_CPC_IC_BASE_CNTL` = VMID 0, CACHE_POLICY 0; `CP_CPC_IC_BASE_LO` = buffer address & 0xFFFFF000; `CP_CPC_IC_BASE_HI` = high 32 bits.
3. `CP_MEC_ME1_UCODE_ADDR` = the jump-table offset from the firmware header; write the jump-table dwords (jt_size of them, starting at
   jt_offset in the image) to `CP_MEC_ME1_UCODE_DATA`; then write the firmware version to `CP_MEC_ME1_UCODE_ADDR`.

RLC: 7.7 step 7. SDMA: 13.1 step 1.

### 7.12 Hardware fini and suspend

Graphics core:

1. Release the privileged-register, privileged-instruction and bad-opcode interrupts.
2. Unless a RAS fatal interrupt has frozen the data fabric: unmap the kernel compute queues through the KIQ (UNMAP_QUEUES, action
   RESET_QUEUES, one per queue), so that the CPC no longer touches their memory.
3. On a VF: halt the graphics pipe, clear `CP_PQ_WPTR_POLL_CNTL.EN` (so that the CPC stops fetching write-back memory the host may
   unmap), and stop here.
4. On an APU about to take a mode-2 reset: deactivate every HQD (select each queue, request dequeue, poll `CP_HQD_ACTIVE` clear).
5. When unloading (not suspend or reset), or before an APU mode-2 reset: select the KIQ and run the KIQ fini sequence (10.6). Without it
   the KIQ hangs when the driver is loaded again; a mode-2 reset on APUs does not reset the HQD registers.
6. Halt the graphics pipe and the MEC (7.6).
7. Stop the RLC (7.7 step 2), except on GC 9.4.2 and later (the RLC controls the graphics clock there) and during a reset of a GPU
   attached to the CPU over XGMI.

Then SDMA (13.1.3), GMC (disable GART on both hubs, 9.5; release fault interrupts) and IH (disable the rings, 14.3), and last the
common block (doorbell and self-ring apertures off, 7.1). On Raven family DCN 1.0, save `DCHUBBUB_SDPIF_MMIO_CNTRL_0` before S3 and
restore it on resume (9.9).

## 8. Firmware

Container formats, header validation, PSP command protocol and the full file list are in [FirmwarePspSmu.md](FirmwarePspSmu.md) and
[FirmwarePspSmu.FirmwareFiles.md](FirmwarePspSmu.FirmwareFiles.md). This section gives what is specific to GFX9.

### 8.1 Firmware files per chip

The prefix is the chip name: `vega10`, `vega12`, `vega20`, `raven`, `picasso`, `raven2`, `renoir`, `green_sardine`, `arcturus`,
`aldebaran`. All files are under `amdgpu/`.

| Engine | Files | Notes |
|---|---|---|
| CP graphics | `<chip>_pfp.bin`, `<chip>_me.bin`, `<chip>_ce.bin` | not on Arcturus and Aldebaran (no graphics pipe) |
| CP compute | `<chip>_mec.bin`, `<chip>_mec2.bin` | MEC2 file optional; GC 9.3.0, 9.4.1 and 9.4.2 do not load a separate MEC2 image (MEC2 runs the MEC image and reports its version). Aldebaran under SR-IOV uses `aldebaran_sjt_mec.bin` / `aldebaran_sjt_mec2.bin` |
| RLC | `<chip>_rlc.bin` | Picasso AM4 parts (revisions 0xC8-0xCF, 0xD8-0xDF): `picasso_rlc_am4.bin`; Raven with SMU firmware >= 0x41E2B ("kicker" parts): `raven_kicker_rlc.bin` |
| SDMA | `<chip>_sdma.bin`, `<chip>_sdma1.bin` | Vega 10/12/20 have one file per engine; Raven family, Renoir, Arcturus and Aldebaran use one file for all engines |
| PSP | `<chip>_sos.bin`, `<chip>_asd.bin`, `<chip>_ta.bin`, `<chip>_cap.bin` | Vega 10: sos, asd, cap; Vega 12: sos, asd; Vega 20, Arcturus: sos, asd, ta; Aldebaran: sos, ta, cap; APUs: asd, ta only (the boot loader and secure OS are in the platform firmware) |
| SMU | `vega10_smc.bin`, `vega10_acg_smc.bin`, `vega12_smc.bin`, `vega20_smc.bin`, `arcturus_smc.bin` | APUs: in platform firmware. Vega 10 uses the ACG (adaptive clock generation) variant on device 0x687F with PCI revision 0xC0, 0xC1 or 0xC3 |
| Video | `vega10_uvd.bin`, `vega10_vce.bin`, `vega12_uvd.bin`, `vega12_vce.bin`, `vega20_uvd.bin`, `vega20_vce.bin`, `<apu>_vcn.bin`, `arcturus_vcn.bin`, `aldebaran_vcn.bin` | |
| Display | `raven_dmcu.bin` (DMCU) on Picasso and Raven2 only (original Raven and Vega 10/12/20 load no DMCU image); `renoir_dmcub.bin` (Renoir), `green_sardine_dmcub.bin` (Green Sardine) | see DisplayCore.md |
| GPU info | `vega10_gpu_info.bin`, `vega12_gpu_info.bin`, `raven_gpu_info.bin`, `picasso_gpu_info.bin`, `raven2_gpu_info.bin`, `arcturus_gpu_info.bin` | only when no IP discovery table: gives SE, SH, CU, RB counts, GPR count, GS threads, max waves, scan converter FIFO sizes |

### 8.2 Load procedure

Discrete chips: the PSP boot loader (in VBIOS on Vega 10/12, or loaded by the driver: `_sos`) starts the secure OS; the driver then
gives each microcode image to the PSP with the LOAD_IP_FW command, in the PSP's ID order (SMU first on parts whose SMU is not in the
VBIOS, then SDMA, CP CE, PFP, ME, MEC, MEC jump table, MEC2, MEC2 jump table, RLC (with the RLC save/restore lists of RLC v2.1),
UVD/VCE or VCN). The MEC and MEC2 jump tables are separate PSP loads. See FirmwarePspSmu.md section 7.2 for the PSP sequence and
section 8.6 for the buffer layout. After the PSP load the driver only un-halts the engines.

APUs (Raven, Picasso, Raven2, Renoir, Green Sardine): the PSP secure OS is started by the platform firmware; the driver loads the
ASD and TA and the same engine images. Under SR-IOV the host loads everything except what the VF must load itself.

Direct load (no PSP) is described in 7.11 and 13.1; it is only usable where the PSP is absent or disabled for debugging.

### 8.3 Firmware version requirements

| Feature | Requirement |
|---|---|
| CP generally | warning if MEC < 0x1A5 or MEC feature < 46 or PFP < 0xB7 or PFP feature < 46 (not checked on 9.4.1, 9.4.2) |
| Combined write-then-wait register packet on the graphics/ME side ("me_fw_write_wait") | 9.0.1: ME >= 0x9C, ME feature >= 42, PFP >= 0xB1, PFP feature >= 42. 9.2.1 and 9.4.0: ME >= 0x9C, ME feature >= 44, PFP >= 0xB2, PFP feature >= 44. 9.1.0/9.2.2: ME >= 0x9C, ME feature >= 42, PFP >= 0xB1, PFP feature >= 42. Others: always |
| Same on the compute side ("mec_fw_write_wait") | 9.0.1: MEC >= 0x193 and feature >= 42; 9.2.1: >= 0x196, 44; 9.4.0: >= 0x197, 44; 9.1.0/9.2.2: >= 0x192, 42. Others: always |
| GFXOFF on Raven (GC 9.1.0 non-Picasso, non-Raven2) | RLC firmware >= 531 (unless kicker), RLC feature >= 1, and RLC header v2.1; otherwise GFXOFF is disabled |
| Enlarged MEC doorbell range (GC 9.3.0) | ME >= 0xA5 and ME feature >= 52 (10.6) |
| Cleaner shader | 7.5 step 1 |
| SDMA page queue | SDMA 4.0.0: firmware >= 430; SDMA 4.2.0: >= 123; SDMA 4.0.1 never; never on a Vega 10 VF |
| SDMA context-switch flag in PUB_DUMMY_REG2 | SDMA 4.2.2 firmware >= 14 |
| 32-bit predication in user space | ME feature >= 52 |
| Aldebaran SQ XNACK chaining | MEC >= 98 |

When the write-then-wait support is missing, the driver replaces the combined packet by a register write followed by a separate wait
(10.7).

### 8.4 Jump tables and the CP table buffer

The RLC keeps the jump tables of the CP engines for restoring the CP after power gating: CE, PFP, ME, MEC and (where MEC2 has its own
image) MEC2, concatenated in that order, each `jt_size` dwords taken at `jt_offset` of its file. The buffer has room for
(96 x 5 x 4 bytes rounded up to 2 KiB) + 64 KiB of GDS backup. It is only needed when graphics power gating is enabled (Raven family,
Renoir). Its address goes into `RLC_JUMP_TABLE_RESTORE` (7.7 step 6). The number of tables is 5 when MEC2 has its own image, else 4.

## 9. Memory management

The common VM model (page-table walk, PTE/PDE format, hub programming steps, TLB invalidation, fault handling) is in AmdgpuCore.md
section 9, written for GC 9 to 12. This section gives the GC 9 specifics.

### 9.1 Address spaces and apertures

- MC (physical GPU) address space: 48 bits. PTE address mask 0x0000FFFFFFFFF000.
- DMA mask for system memory: 44 bits; 48 bits on GC 9.4.2 and later.
- VRAM: `fb_start .. fb_end` from `MC_VM_FB_LOCATION_BASE/TOP` (fields FB_BASE / FB_TOP, 16 MiB units, << 24). The VRAM physical base
  used inside PTEs is `MC_VM_FB_OFFSET` << 24.
- VRAM size: NBIO `RCC_CONFIG_MEMSIZE` in MiB. On APUs the visible aperture (BAR0) maps the carve-out and its size is the real VRAM size;
  the CPU can then access VRAM through the physical carve-out address instead of the BAR (FB offset).
- GART: 1 GiB on GC 9.1.0, 9.2.2 and 9.3.0; 512 MiB otherwise (module option overrides). The GART table is one level of 8-byte PTEs
  covering the aperture (num GPU pages x 8 bytes). GART PTE flags for kernel mappings: MTYPE UC | EXECUTABLE (plus VALID, SYSTEM, SNOOPED
  for system pages, READ/WRITE as needed).
- AGP aperture: a window that maps system memory linearly (MC = bus address + AGP offset), used for kernel objects in GTT when it fits;
  `MC_VM_AGP_BOT/TOP` in 16 MiB units.
- Shader apertures (per VMID, `SH_MEM_BASES`): shared (LDS) aperture 0x2000000000000000 and private (scratch) aperture
  0x1000000000000000, each 4 GiB. Flat addresses in these windows are redirected to LDS or scratch.
- VM size per process (GPUVM): see 9.3.

### 9.2 XGMI (Vega 20, Arcturus, Aldebaran)

GPUs in an XGMI hive share one physical address space: each node's VRAM appears at `node_id x node_segment_size`. The registers
are in the GFXHUB copy inside the GC block (GFXHUB 1.1, register definitions from `gc_9_2_1`), not in MMHUB:

| Register | GC segment 0 index: Vega 20, Arcturus / Aldebaran | Fields |
|---|---|---|
| MC_VM_XGMI_LFB_CNTL | 0x977 / 0x978 | PF_LFB_REGION [3:0]: this node's ID; PF_MAX_REGION [7:4]: number of nodes - 1 (0 = XGMI not used) |
| MC_VM_XGMI_LFB_SIZE | 0x978 / 0x979 | PF_LFB_SIZE [16:0]: segment size in 16 MiB units (<< 24 gives bytes) |

Maximum hive size: Vega 20 4, Arcturus 8, Aldebaran 16 nodes. fb_start and fb_end are offset by node_id x segment size. Vega 20 in
an XGMI hive (more than one physical node) needs an extra heavyweight (type 2) TLB flush issued before the requested one, for both
the per-VMID flush and the PASID flush (9.6).

The hive sizes are the largest physical node IDs the GFXHUB 1.1 code accepts (3, 7, 15). The generic XGMI code separately limits a hive
to `AMDGPU_MAX_XGMI_DEVICE_PER_HIVE` = 4 devices for its per-hive bookkeeping on these chips. Link power states sent to the SMU:
XGMI_STATE_DISABLE 0xD1, XGMI_STATE_LS0 0x81.

XGMI / WAFL link RAS (Linux `amdgpu_xgmi.c`, `xgmi_4_0_0_smn.h`/`_sh_mask.h`, `wafl/wafl2_4_0_0_smn.h`). The PCS error status registers are read over SMN; only
uncorrectable errors are counted:

| Chip | XGMI PCS status (SMN) | WAFL PCS status (SMN) | Non-correctable mask |
|---|---|---|---|
| Vega 20 | 0x11AF0210, +0x100000 | 0x11CF0210, +0x100000 | not used |
| Arcturus | 0x11AF0210 + 0, 0x100000, 0x500000, 0x600000, 0x700000, 0x800000 | as Vega 20 | not used |
| Aldebaran (XGMI 6.1.0, "XGMI3X16") | 0x11A0020C + n x 0x100000, n = 0..7 | 0x12200210, +0x100000 | XGMI 0x11A00218 + n x 0x100000; WAFL 0x12200218, +0x100000 |

Status bits, GOPX16/GOPX1 layout (Vega 20, Arcturus, and the WAFL links of all three): DataLossErr 0, TrainingErr 1, CRCErr 5,
BERExceededErr 6, TxMetaDataErr 7, ReplayBufParityErr 8, DataParityErr 9, ReplayFifoOverflowErr 10, ReplayFifoUnderflowErr 11,
ElasticFifoOverflowErr 12, DeskewErr 13, DataStartupLimitErr 15, FCInitTimeoutErr 16, RecoveryTimeoutErr 17, ReadySerialTimeoutErr
18, ReadySerialAttemptErr 19, RecoveryAttemptErr 20, RecoveryRelockAttemptErr 21; ClearBERAccum 23 and BERAccumulator 31:24 are not
error flags.

Status bits, XGMI3X16 layout (Aldebaran XGMI links): DataLossErr 0, TrainingErr 1, FlowCtrlAckErr 2, RxFifoUnderflowErr 3,
RxFifoOverflowErr 4, CRCErr 5, BERExceededErr 6, TxVcidDataErr 7, ReplayBufParityErr 8, DataParityErr 9, ReplayFifoOverflowErr 10,
ReplayFifoUnderflowErr 11, ElasticFifoOverflowErr 12, DeskewErr 13, FlowCtrlCRCErr 14, DataStartupLimitErr 15, FCInitTimeoutErr 16,
RecoveryTimeoutErr 17, ReadySerialTimeoutErr 18, ReadySerialAttemptErr 19, RecoveryAttemptErr 20, RecoveryRelockAttemptErr 21,
ReplayAttemptErr 22, SyncHdrErr 23, TxReplayTimeoutErr 24, RxReplayTimeoutErr 25, LinkSubTxTimeoutErr 26, LinkSubRxTimeoutErr 27,
RxCMDPktErr 28.

Query: for each status register that reads non-zero, on Aldebaran first remove the bits set in its non-correctable mask register, then
add one uncorrectable error per listed bit that is set. Reset: write 0xFFFFFFFF and then 0 to each status register. Error injection
goes through the PSP RAS TA; the driver disallows DF C-states and XGMI link power-down around it.

### 9.3 Page-table geometry and VMIDs

| GC | VM size | Levels (PDB2, PDB1, PDB0, PTB) | Block size | Translate-further |
|---|---|---|---|---|
| 9.1.0 / 9.2.2, PCI revision 0 or 1 (first Raven silicon) | 256 TiB (48 bits) | 4 (3 directory levels) | 9 bits | no |
| 9.1.0 / 9.2.2, later revisions | 128 TiB + 512 GiB (the driver requests 2^47 + 2^39) | as set by the size | 9 bits | yes, when more than one level |
| 9.0.1, 9.2.1, 9.4.0, 9.3.0 | 256 TiB | 4 | 9 bits | no |
| 9.4.1 | 256 TiB | 4 | 9 bits | yes (and adds the MMHUB1 hub) |
| 9.4.2 | 256 TiB | 4 | 9 bits | yes |

"Yes" means translate-further is on whenever the VM has more than one directory level, which is the case at these sizes. The Raven
rows keep the later revisions at three levels (PDB1, PDB0, PTB) so that the legacy 3-level layout still works.

Translate-further changes how PDB0 entries work (AmdgpuCore.md 9.5): PDB1 entries carry BFS = 9; a PDB0 entry with PDE_PTE (bit 54) has
it removed (and if it is not valid, bit 12 is set in the address so the walker sees a "further" page); other PDB0 entries get TF
(bit 56). The hub's context control then uses PAGE_TABLE_DEPTH = levels - 1 - 1 and PAGE_TABLE_BLOCK_SIZE = block size (9.5).

VMIDs: 16 per hub. VMID 0 is the kernel (GART) context. The first KFD VMID is 3 on GC 9.4.1 and 9.4.2 and 8 on the others; the VMIDs
from 1 to first-KFD - 1 are for graphics/compute submissions of the kernel driver, the rest for the KFD (compute user queues).

### 9.4 PTE flags and MTYPE

The PTE/PDE bit layout of GC 9 is in AmdgpuCore.md 9.4. GC 9 specifics:

- MTYPE is bits 58:57: NC 0, WC/RW 1, CC 2, UC 3.
- A PRT mapping sets PRT (bit 51) and clears VALID.
- Bits 52 and 53 are not used by the driver on GC 9: neither Linux `amdgpu_vm.h` nor Mesa defines a flag at bit 52 (the flags it
  defines are PRT 51, PDE-as-PTE 54, LOG 55, TF 56, MTYPE 58:57 for GC 9). Their hardware meaning is not documented in any source
  read (section 19). A driver does not need them: write them as 0, as Linux does for every mapping.

MTYPE choice for a user mapping:

- Default (GC 9.0 to 9.3): UC when the buffer is uncached or the mapping coherent, otherwise NC. System memory pages are SNOOPED.
- GC 9.4.1 and 9.4.2 (distinguish by locality):
  - VRAM of this GPU: UC if uncached; CC if coherent (or "extended coherent"); otherwise RW. On 9.4.2 attached to the CPU over XGMI,
    local VRAM is also SNOOPED.
  - VRAM of another GPU in the hive: UC if uncached or coherent, else NC; SNOOPED when in the same hive.
  - System memory: UC if uncached or coherent, else NC; always SNOOPED.
- GC 9.4.3, 9.4.4 and 9.5.0 choose by memory partition and NUMA node: local memory (VRAM of the VM's own memory partition, or
  system memory on a single-node APU) gets the "local" MTYPE (RW by default, NC or CC by option), extended-coherent mappings CC or
  UC, other VRAM NC (SVM ranges: UC across PCIe on 9.4.3/9.4.4), and system memory UC on a 9.4.3/9.4.4 dGPU, else NC; an APU with several NUMA
  nodes then upgrades pages on the partition's own node page by page. The full tables for buffer mappings and SVM ranges are in
  Vega.Mi300.md 9.2-9.4.

### 9.5 Hub programming (GFXHUB 1.0/1.1, MMHUB 1.0, 9.4)

The order and field values are those of AmdgpuCore.md 9.6. GC 9 differences:

1. GART context: `VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` = page-table base (the GART table's PDE); START = gart_start >> 12
   (HI32 >> 44), END = gart_end >> 12. When the PDB0 mode is in use (GPUs attached to the CPU over XGMI: VRAM mapped through a
   one-level table with 1 GiB pages), START = fb_start and END = gart_end instead.
2. System aperture (skipped on a VF, except on Vega 10 where the VF programs it):
   - `MC_VM_AGP_BASE` = 0, `MC_VM_AGP_BOT` = agp_start >> 24, `MC_VM_AGP_TOP` = agp_end >> 24.
   - `MC_VM_SYSTEM_APERTURE_LOW_ADDR` = min(fb_start, agp_start) >> 18.
   - `MC_VM_SYSTEM_APERTURE_HIGH_ADDR` = max(fb_end, agp_end) >> 18. Raven2, Renoir and Green Sardine have a hardware bug that makes the
     last 256 KiB of VRAM unreachable through the system aperture: use max((fb_end >> 18) + 1, agp_end >> 18).
   - `MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB/MSB` = scratch page >> 12 / >> 44; `VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32/HI32` = dummy
     page >> 12 / >> 44.
   - `VM_L2_PROTECTION_FAULT_CNTL2`: ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY = 1; ENABLE_RETRY_FAULT_INTERRUPT = 1 on GFXHUB only.
   - With PDB0: `MC_VM_FB_LOCATION_TOP` = 0, `MC_VM_FB_LOCATION_BASE` = 0x00FFFFFF, `MC_VM_AGP_TOP` = 0, `MC_VM_AGP_BOT` = 0xFFFFFF,
     `MC_VM_SYSTEM_APERTURE_LOW_ADDR` = 0x3FFFFFFF, `..._HIGH_ADDR` = 0 (apertures disabled; all accesses translate).
3. `MC_VM_MX_L1_TLB_CNTL`: ENABLE_L1_TLB 1, SYSTEM_ACCESS_MODE 3, ENABLE_ADVANCED_DRIVER_MODEL 1, SYSTEM_APERTURE_UNMAPPED_ACCESS 0,
   MTYPE UC, ATC_EN 1.
4. L2 (not on a VF):
   - `VM_L2_CNTL`: ENABLE_L2_CACHE 1, ENABLE_L2_FRAGMENT_PROCESSING 1 (GC 10 and later use 0), L2_PDE0_CACHE_TAG_GENERATION_MODE 0,
     PDE_FAULT_CLASSIFICATION 0, CONTEXT1_IDENTITY_ACCESS_MODE 1, IDENTITY_MODE_FRAGMENT_SIZE 0.
   - `VM_L2_CNTL2`: INVALIDATE_ALL_L1_TLBS 1, INVALIDATE_L2_CACHE 1.
   - `VM_L2_CNTL3`: start from the reset value 0x80100007, then BANK_SELECT = 12 and L2_CACHE_BIGK_FRAGMENT_SIZE = 9 with translate-further,
     else 9 and 6.
   - `VM_L2_CNTL4`: start from the reset value 0xC1; VMC_TAP_PDE_REQUEST_PHYSICAL and VMC_TAP_PTE_REQUEST_PHYSICAL = 1 only on a GPU
     attached
     to the CPU over XGMI, else 0.
5. `VM_CONTEXT0_CNTL`: ENABLE_CONTEXT 1, PAGE_TABLE_DEPTH and PAGE_TABLE_BLOCK_SIZE of VMID 0 (PDB0 mode: depth 1, block size 12;
   otherwise 0 and 0), RETRY_PERMISSION_OR_INVALID_PAGE_FAULT 0.
6. Identity aperture off (not on a VF): `VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32` = 0xFFFFFFFF, `_HI32` = 0xF,
   `..._HIGH_ADDR_LO32/HI32` = 0, `VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32/HI32` = 0.
7. Contexts 1-15: ENABLE_CONTEXT 1; PAGE_TABLE_DEPTH = levels - 1 (one less again with translate-further); every
   *_PROTECTION_FAULT_ENABLE_DEFAULT 1; PAGE_TABLE_BLOCK_SIZE = block size - 9 (or the translate-further block size);
   RETRY_PERMISSION_OR_INVALID_PAGE_FAULT = retry faults enabled (always 1 on Aldebaran); START = 0, END = max_pfn - 1.
8. Invalidation engines 0-17: ADDR_RANGE_LO32 = 0xFFFFFFFF, HI32 = 0x1F.

Disable: every `VM_CONTEXTn_CNTL` = 0; clear ENABLE_L1_TLB and ENABLE_ADVANCED_DRIVER_MODEL in `MC_VM_MX_L1_TLB_CNTL`;
`VM_L2_CNTL.ENABLE_L2_CACHE` = 0; `VM_L2_CNTL3` = 0.

Fault behaviour (`VM_L2_PROTECTION_FAULT_CNTL`, both hubs): every *_PROTECTION_FAULT_ENABLE_DEFAULT field = the chosen value v (1 to
redirect faulting accesses to the dummy page), CRASH_ON_NO_RETRY_FAULT and CRASH_ON_RETRY_FAULT = !v.

The GFXHUB copy of these registers is in the GC block (GFXHUB 1.0 on most chips, 1.1 on Vega 20/Arcturus/Aldebaran which adds the XGMI
registers); the MMHUB copy is in MMHUB (`mmhub_1_0`; for Arcturus the driver's `mmhub_v9_4` code with two instances whose registers
are 0x3000 dwords apart; for Aldebaran the `mmhub_v1_7` code).

MMHUB 1.7 (Aldebaran, MMHUB base 0x1A000, Linux `mmhub_v1_7.c`) follows the same steps with these differences:

- The PDB0 path of steps 1 and 2 is used when the GPU is attached to the CPU over XGMI (XGMI 6.1.0 with the connected-to-CPU bit
  reported by SMUIO): context 0 START = fb_start, and the apertures are disabled with the values listed in step 2.
- `VM_L2_PROTECTION_FAULT_CNTL2` (index 0xB88 in segment 0): only ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY (bit 18) = 1.
- Snoop override for the SDMA client: in each of the five `DAGBn_WRCLI_GPU_SNOOP_OVERRIDE` registers (DAGB0 index 0x5E, stride 0x80
  per DAGB) and the matching `_VALUE` registers (0x5F) set bit 15, so SDMA writes snoop the CPU caches.
- `VM_L2_CNTL4` (0xB97): VMC_TAP_PDE_REQUEST_PHYSICAL (bit 6) and VMC_TAP_PTE_REQUEST_PHYSICAL (bit 7) = 1 when attached to the
  CPU, else 0.
- 15 user VM contexts and 18 invalidation engines as on the other hubs (range LO 0xFFFFFFFF, HI 0x1F); `MC_VM_MX_L1_TLB_CNTL` with
  ATC_EN 1 and MTYPE UC.
- Its EDC counters and error-status registers (MMEA0-MMEA5) are listed in [Vega.Ras.md](Vega.Ras.md).

### 9.6 TLB invalidation

Request word for `VM_INVALIDATE_ENGn_REQ`: PER_VMID_INVALIDATE_REQ = 1 << vmid, FLUSH_TYPE (0 legacy, 1 lightweight, 2 heavyweight),
INVALIDATE_L2_PTES, INVALIDATE_L2_PDE0, INVALIDATE_L2_PDE1, INVALIDATE_L2_PDE2, INVALIDATE_L1_PTES = 1,
CLEAR_PROTECTION_FAULT_STATUS_ADDR = 0.

MMIO flush (engine 17 is reserved for it):

1. If the hub uses the semaphore, acquire it: poll `VM_INVALIDATE_ENG17_SEM` until bit 0 reads 1 (reading acquires it), with the usual
   timeout. The semaphore is used on MMHUB only, not on a VF, not on the original Picasso (pre-Raven2 9.1.0 parts with Picasso flags),
   and not on GC 9.4.2 or multi-die parts.
2. Write the request word to `VM_INVALIDATE_ENG17_REQ`.
3. GFXHUB on GC below 9.4.2: read `VM_INVALIDATE_ENG17_REQ` back once (a dummy read that works around a UTCL2 ordering bug).
4. Poll `VM_INVALIDATE_ENG17_ACK` until bit vmid is set (1 us steps, usual timeout).
5. Release the semaphore: write 0 to `VM_INVALIDATE_ENG17_SEM`.

Once the KIQ ring is ready (on bare metal, and on a VF only at runtime, not during its init), the per-VMID flush of either hub goes
through the KIQ instead, as a single write-then-wait packet (AmdgpuCore.md 6.8) on the same engine 17 REQ/ACK pair with the same
request word and ACK bit vmid. This path is also what keeps the flush working while GFXOFF is active. The MMIO path above is used
before the KIQ is up.

On Vega 20 in a hive (9.2), each flush request is preceded by the same flush with FLUSH_TYPE 2.

PASID flush through the KIQ (used on GC 9 whenever the KIQ ring is ready): PM4 `INVALIDATE_TLBS` (opcode 0x98, one body dword):
DST_SEL [0] = 1, ALL_HUB [4], PASID [20:5], FLUSH_TYPE [31:29]; followed by a polling fence on the KIQ ring. The driver waits
for the fence and retries the wait with back-off; a reset that becomes pending ends the wait (the reset flushes all TLBs anyway).
Without the KIQ the PASID flush falls back to the register walk below.

Ring-side flush (emitted in each job before switching VMIDs):

1. Semaphore wait on the engine's SEM register (WAIT_REG_MEM, equal to 1) if the hub uses it.
2. Write `VM_CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32` and `_HI32` (register stride 2 per context) with the job's page-directory address.
3. Write-then-wait on the engine's REQ/ACK (ACK bit vmid).
4. Release the semaphore (write 0).

PASID-based flush: for VMIDs 1-15 read `ATC_VMID0_PASID_MAPPING + vmid` (fields PASID [15:0] and VALID [31]) and flush every VMID whose
PASID matches. Mapping a PASID to a VMID on a ring: write `IH_VMID_0_LUT + vmid` (GFXHUB) or `IH_VMID_0_LUT_MM + vmid` (MMHUB) with the
PASID.

### 9.7 Faults

- Interrupt sources: client VMC (0x12) and UTCL2 (0x1B); Arcturus adds VMC1 (0x06) for MMHUB1. Source ID 0 for both. Retry faults
  arrive on IH ring 1 (and are filtered by the retry CAM on OSSSYS 4.2+).
- IV decode: fault address = src_data[0] << 12 | (src_data[1] & 0xF) << 44; src_data[1] bit 7 (0x80) retry fault, 0x40 read, 0x20 write,
  0x10 execute; retry CAM entry = src_data[2] & 0x3FF.
- Status: read `VM_L2_PROTECTION_FAULT_STATUS` of the hub (with the dummy read first on GFXHUB below 9.4.2): fields CID (client),
  RW, FED (fatal error detected, RAS poison), MORE_FAULTS, WALKER_ERROR, PERMISSION_FAULTS, MAPPING_ERROR, VMID. Clear it by setting
  bit 0 of `VM_L2_PROTECTION_FAULT_CNTL` (read-modify-write, other bits kept).
- Interrupt enable: in every `VM_CONTEXTn_CNTL` (n = 0..15) of each hub set RANGE, DUMMY_PAGE, PDE0, VALID, READ, WRITE and EXECUTE
  _PROTECTION_FAULT_ENABLE_INTERRUPT; clear them to disable.
- ECC interrupt (Vega 10 and Vega 12 only, UMC 6.0/6.1 without RAS firmware): set bits 0x7F in each UMC channel's MCUMC control and
  control-mask registers; it arrives from the DF client.
- Vega 10 with UMC 6.0 without RAS: the data-fabric "force partial-write read-modify-write" for ECC is disabled.

### 9.8 UMC and RAS

Vega 20, Arcturus and Aldebaran support RAS (ECC with error counters per UMC channel, poison). Source: Linux `umc_v6_1.c`,
`umc_v6_7.c`, `amdgpu_umc.c`/`.h`, `gmc_v9_0.c`, the `umc_6_1_1`, `umc_6_1_2`, `umc_6_7_0` and `rsmu_0_0_2` register headers,
`aldebaran_ppt.c`.

Geometry and addressing. All UMC registers are reached through the SMN index/data pair (`RREG32_PCIE`/`RREG64_PCIE` at byte address
4 x dword address); channel register offset = channel_offset x channel + 0x40000 x UMC instance (dwords, added to the UMC segment
base):

| | UMC 6.1.1 (Vega 20) | UMC 6.1.2 (Arcturus) | UMC 6.7.0 (Aldebaran) |
|---|---|---|---|
| UMC instances x channels | 8 x 4 = 32 | 8 x 4 = 32 | 4 x 8 = 32 per die |
| channel_offset (dwords) | 0x800 | 0x400 | 0x400; the 32 channels are addressed as 8 groups of 4: index = umc x 8 + ch, register UMC = index / 4, channel = index mod 4 |
| EccErrCntSel / EccErrCnt | 0x360 / 0x361 | 0x360 / 0x361 | 0x328 / 0x329 |
| MCUMC_STATUST0 / ADDRT0 (64-bit) | 0x3C2 / 0x3C4 | 0x3C2 / 0x3C4 | 0x3C2 / 0x3C4; also MISC0T0 0x3C6, IPIDT0 0x3CA, SYNDT0 0x3CC (logged only) |
| EccCtrl | | | 0x053: UCFatalEn bit 8 |

Fields: `EccErrCntSel` EccErrCntCsSel bits 3:0 (chip select 0 or 1), EccErrInt bits 13:12, EccErrCntEn bit 15; `EccErrCnt` count
bits 15:0. `MCUMC_STATUST0`: ErrorCode 15:0, ErrorCodeExt 21:16, ErrCoreId 37:32, Scrub 40, Poison 43, Deferred 44, UECC 45, CECC
46, Transparent 52, SyndV 53, TCC 55, ErrCoreIdVal 56, PCC 57, AddrV 58, MiscV 59, En 60, UC 61, Overflow 62, Val 63. `MCUMC_ADDRT0`:
ErrorAddr 55:0, LSB 61:56 (number of low address bits that are not valid) on UMC 6.1; the UMC 6.7 header has no LSB field (bits
63:56 reserved) and the UMC 6.7 code uses ErrorAddr as is.

Vega 20 / Arcturus RSMU index mode: `RSMU_UMC_INDEX_REGISTER_NBIF_VG20_GPU` (RSMU dword 0x0D91, via SMN) bit 31 RSMU_UMC_INDEX_MODE_EN.
If it is set, clear it before touching UMC registers and set it again afterwards. On Arcturus the driver also disallows DF C-states
(SMU message) for the duration of a query.

Counter initialisation (per channel): select chip select 0 (EccErrCntCsSel = 0) with EccErrInt = 1 (UMC 6.1), write EccErrCnt = 0
(the "initial" value, max 0xFFFF minus threshold 0xFFFF), select chip select 1, write 0 again.

Query (per channel):

1. Correctable: for chip select 0 and 1, select it and add EccErrCnt minus the initial value (0). UMC 6.1 also adds 1 if STATUST0 has
   ErrorCodeExt = 6, Val = 1 and CECC = 1 (an SRAM correctable error); UMC 6.7 adds 1 if Val = 1 and CECC = 1.
2. Uncorrectable: add 1 if Val = 1 and any of Deferred, UECC, PCC, UC or TCC is 1.
3. After all channels: reset the counters as in initialisation.
4. Error address (bad-page retirement): if STATUST0 is non-zero and Val = 1 and UECC = 1, read ADDRT0, take ErrorAddr (UMC 6.1 also
   clears the low LSB bits), build the physical address and record it; then write STATUST0 = 0 (also when no record buffer exists).

Address conversion (channel index from the tables below, err = the UMC-normalised address):

- UMC 6.1: physical address = ((err & ~0xFF) << 5) | (channel index << 8) | (err & 0xFF) (8 KiB blocks interleaved over 32 channels
  of 256 bytes).
- UMC 6.7: the same, then bit 12 is replaced by (channel index >> 4) XOR PA bit 20 (if the DF 64 KiB hash is on) XOR PA bit 25 (if the
  2 MiB hash is on) XOR PA bit 34 (if the 1 GiB hash is on). One error retires 16 pages: bits 19:17 (column C2-C4) cleared and then set
  to each of 0-7, each also with bit 34 (row R14) flipped.

Channel index tables (row = UMC instance, column = channel):

| UMC | UMC 6.1 (Vega 20, Arcturus) | UMC 6.7 die 0 (first) | UMC 6.7 die 1 (second) |
|---|---|---|---|
| 0 | 2, 18, 11, 27 | 19, 11, 15, 7, 3, 27, 31, 23 | 28, 20, 24, 16, 12, 4, 8, 0 |
| 1 | 4, 20, 13, 29 | 9, 1, 5, 29, 25, 17, 21, 13 | 6, 30, 2, 26, 22, 14, 18, 10 |
| 2 | 1, 17, 8, 24 | 28, 20, 24, 16, 12, 4, 8, 0 | 19, 11, 15, 7, 3, 27, 31, 23 |
| 3 | 7, 23, 14, 30 | 6, 30, 2, 26, 22, 14, 18, 10 | 9, 1, 5, 29, 25, 17, 21, 13 |
| 4 | 10, 26, 3, 19 | | |
| 5 | 12, 28, 5, 21 | | |
| 6 | 9, 25, 0, 16 | | |
| 7 | 15, 31, 6, 22 | | |

UMC 6.7 picks the second table when bit 0 of the SMUIO die ID is 1. It is used only when the GPU is not attached to the CPU over XGMI
(on a CPU-attached part the errors are handled by the CPU's MCA).

Firmware query path (Aldebaran): when the SMU firmware is 0x00442A00 or newer, the driver reads the SMU ECC table (`TABLE_ECCINFO` = 7)
instead of the registers: 32 entries of {mca_umc_status u64, mca_umc_addr u64, ce_count_lo_chip u16, ce_count_hi_chip u16, padding
u32}; from 0x00443700 (version 2) each entry adds mca_ceumc_addr u64 (the address of the last correctable error). Counting uses the
same STATUS rules; only the version-2 table yields correctable-error addresses.

Poison mode (UMC 6.7): poison consumption is enabled when `EccCtrl.UCFatalEn` of UMC 0 channel 0 is 0.

The GC, MMHUB and UTC EDC counters are in [Vega.Ras.md](Vega.Ras.md) (section 15.8 here), the XGMI/WAFL PCS counters in 9.2, the
PCIE_BIF counters in 7.1a.

Memory type and width come from the VBIOS
integrated-system or VRAM-info table. When the VBIOS gives no width, width = HBM channel count (from the data fabric) x 128 bits (x 64
on an APU). A Vega 10 VF cannot read the table and assumes 2048 bits.

### 9.9 Display-related memory items

- VBIOS frame-buffer reservation (memory the pre-OS display uses, kept until the driver takes over the display): if
  `D1VGA_CONTROL.D1VGA_MODE_ENABLE` is set, reserve the VGA allocation (9 MiB: 8 MiB for the VGA emulator plus 1 MiB of frame buffer); else
  viewport height x width x 4 bytes, from
  `HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION` on DCN 1.0 and 2.1, from `SCL0_VIEWPORT_SIZE` on DCE 12.
- Raven (DCN 1.0): save `DCHUBBUB_SDPIF_MMIO_CNTRL_0` before suspend and restore it on resume.

### 9.10 MMHUB clock gating

On Vega 10, Vega 12, Vega 20, Raven and Renoir:

- Medium grain: `ATC_L2_MISC_CG.ENABLE` = 1, and in `DAGB0_CNTL_MISC2` and `DAGB1_CNTL_MISC2` clear DISABLE_WRREQ_CG, DISABLE_WRRET_CG,
  DISABLE_RDREQ_CG, DISABLE_RDRET_CG, DISABLE_TLBWR_CG and DISABLE_TLBRD_CG (set them to disable). Raven uses the `DAGB0_CNTL_MISC2_RV`
  register and has no DAGB1.
- Light sleep: `ATC_L2_MISC_CG.MEM_LS_ENABLE`.

## 10. Command submission

Packet layouts are in [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md) (PM4 type 3 and SDMA). This section gives what the GFX9 kernel
driver emits and the hardware rules behind it.

### 10.1 Rings and queues

| Ring | Hardware | Doorbell (dword index) | Notes |
|---|---|---|---|
| gfx | graphics pipe 0 (ME 0, pipe 0) | gfx_ring0 << 1 | only one graphics ring; none on Arcturus and Aldebaran |
| comp_1.p.q | MEC1 pipe p queue q (HQD) | (mec_ring0 + i) << 1 | up to 8 kernel compute rings; 4 KiB EOP buffer each (EOP area = rings x 4 KiB) |
| kiq | MEC2 pipe 1 queue 0 (see below) | kiq << 1 | kernel interface queue: maps/unmaps queues, register access under SR-IOV |
| sdma<i> | SDMA engine "gfx" queue | sdma_engine[i] << 1 | |
| sdma<i> page | SDMA engine "page" queue | 10.12 | used for page-table updates and paging |

Ring sizes are a driver choice (power of two; the CP needs at least 4 KiB).

Every GC 9 part in this document has two MECs (num_mec = 2 for 9.0.1, 9.1.0, 9.2.1, 9.2.2, 9.3.0, 9.4.0, 9.4.1 and 9.4.2; also 9.4.3
per XCC), each with 4 pipes x 8 queues (Linux `gfx_v9_0.c` sw_init, `amdgpu_gfx.c`). The kernel's compute rings all sit on MEC1:
ring i uses pipe i mod 4, queue (i / 4) mod 8, for up to 8 rings, so consecutive rings land on different pipes; ring 0 is the
high-priority queue when there is more than one. The KIQ takes the highest-numbered free queue that has queue number 0 and is not on
MEC2 pipes 2 or 3 (those cause problems, and the power-gating CGPG commands work only on queue 0): in practice MEC2 pipe 1 queue 0.
The KFD gets every other queue of MEC1 and MEC2.

Write pointers are 64-bit dword counters. The graphics ring read pointer is 32 bits from the write-back slot; compute and SDMA read
pointers are 64-bit write-back values. Ring wrap: the ring size is a power of two and the pointer is masked by (size in dwords - 1).

Writing the write pointer: compute and the KIQ always through the doorbell (64-bit doorbell write with the dword write pointer).
Graphics: doorbell if enabled, else `CP_RB0_WPTR` and `CP_RB0_WPTR_HI`. SDMA: doorbell (byte offset = dwords << 2), else
`SDMA0_GFX_RB_WPTR` / `_HI`.

### 10.2 Write-back memory

GPU-visible system memory, in 8-byte slots, where the engines write read pointers and where the CPU puts write pointers that the engines
poll (`CP_RB_WPTR_POLL_ADDR`, `CP_HQD_PQ_WPTR_POLL_ADDR`,
`SDMA0_GFX_RB_WPTR_POLL_ADDR`). Also used for fences of the ring tests and for KIQ register reads.

### 10.3 Graphics ring start

1. `CP_RB_WPTR_DELAY` = 0, `CP_RB_VMID` = 0.
2. `CP_RB0_CNTL`: RB_BUFSZ = log2(ring bytes / 8), RB_BLKSZ = RB_BUFSZ - 2 (BUF_SWAP on big-endian hosts).
3. `CP_RB0_WPTR` = 0, `CP_RB0_WPTR_HI` = 0.
4. `CP_RB0_RPTR_ADDR` = low 32 bits of the read-pointer write-back address, `CP_RB0_RPTR_ADDR_HI` = high bits (masked to the field).
5. `CP_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer poll address.
6. Wait 1 ms, then write `CP_RB0_CNTL` again with the same value.
7. `CP_RB0_BASE` = ring address >> 8, `CP_RB0_BASE_HI` = upper 32 bits of (address >> 8).
8. `CP_RB_DOORBELL_CONTROL`: DOORBELL_OFFSET = doorbell dword index, DOORBELL_EN = 1 (or DOORBELL_EN = 0 without doorbell).
9. `CP_RB_DOORBELL_RANGE_LOWER` = the graphics doorbell index; `CP_RB_DOORBELL_RANGE_UPPER` = the field's full mask.
10. Run the preamble of 7.9.

### 10.4 HDP flush and invalidate

Before the GPU reads data the CPU wrote through BAR0, the HDP write cache must be flushed; before the CPU reads data the GPU wrote, the
HDP read cache must be invalidated.

Both are skipped on x86-64 APUs (unless passed through to a VM: the APU's memory is the CPU's, coherent) and on GPUs attached to
the CPU over XGMI. Around every job the driver emits a flush before the IBs and an invalidate after them.

Flush:

- MMIO (bare metal): write 0 to the remapped HDP memory-flush register (register BAR byte remap offset + 0, 7.1 step 2), then read
  `RCC_CONFIG_MEMSIZE` (NBIO segment 2, index 0xC3) as a posting read. Without a remap (VF, or CPU pages larger than 4 KiB) the
  normal `HDP_MEM_COHERENCY_FLUSH_CNTL` address of the NBIO version is used. On a VF at runtime the flush is first tried through the
  KIQ (a register write plus fence on the KIQ ring); the MMIO write is the fallback.
- On a CP ring: WAIT_REG_MEM with OPERATION = 1 (write, then wait), FUNCTION = 3 (equal), MEM_SPACE = register: register 0 = NBIO
  `GPU_HDP_FLUSH_REQ` (segment 2, index 0x106), register 1 = `GPU_HDP_FLUSH_DONE` (index 0x107), reference = mask = the ring's bit,
  poll interval 0x20.
  - graphics ring: bit CP0 << pipe, engine PFP (ENGINE_SEL 1);
  - compute rings: bit CP2 << pipe whatever the MEC, engine ME (0);
  - KIQ: bit CP9, engine ME.
  Bit layout of `GPU_HDP_FLUSH_REQ/DONE`, the same on NBIO 6.1, 7.0 and 7.4: CPn = bit n for n = 0 to 9, SDMA0 = bit 10,
  SDMA1 = bit 11.
- On an SDMA ring: POLL_REGMEM with HDP_FLUSH = 1, MEM_POLL = 0, FUNC = 3, addresses = DONE and REQ registers (byte offsets),
  reference = mask = SDMA0 bit << engine instance, RETRY_COUNT 0xFFF, interval 10.

Invalidate (HDP 4.x; not on HDP 4.4.0, 4.4.2 and 4.4.5, where it is not needed):

- MMIO: write 1 to `HDP_READ_CACHE_INVALIDATE` (HDP segment 0, index 0xD1), then read it back.
- On a ring: a register write of 1 to the same register (graphics/compute: WRITE_DATA, 5 dwords, which is what the frame budget
  reserves; SDMA: SRBM_WRITE, 3 dwords).

HDP 4 also invalidates its read cache on every flush when `HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE` is set (7.2).

### 10.5 Compute queue descriptor (MQD)

The MQD layout is [Vega.Structures.md](Vega.Structures.md) `v9_mqd`. It is allocated as `v9_mqd_allocation`: the MQD followed by the
dynamic CU mask and dynamic RB mask words, both initialised to 0xFFFFFFFF. Initial values for a kernel queue (fields not listed are 0;
fields marked "reg" start from the current register value, read with the queue selected):

| Field | Value |
|---|---|
| header | 0xC0310800 |
| compute_pipelinestat_enable | 1 |
| compute_static_thread_mgmt_se0..se7 | 0xFFFFFFFF |
| compute_misc_reserved | 3 |
| dynamic_cu_mask_addr_lo/hi | GPU address of the dynamic CU mask word in the allocation |
| cp_hqd_eop_base_addr_lo/hi | EOP buffer address >> 8 |
| cp_hqd_eop_control (reg) | EOP_SIZE = log2(4096 / 4) - 1 = 9 |
| cp_hqd_pq_doorbell_control (reg) | DOORBELL_OFFSET = doorbell dword index, DOORBELL_EN = 1, DOORBELL_SOURCE = 0, DOORBELL_HIT = 0 |
| cp_hqd_dequeue_request, cp_hqd_pq_rptr, cp_hqd_pq_wptr_lo/hi | 0 |
| cp_mqd_base_addr_lo/hi | MQD address (low & 0xFFFFFFFC) |
| cp_mqd_control (reg) | VMID = 0 |
| cp_hqd_pq_base_lo/hi | ring address >> 8 |
| cp_hqd_pq_control (reg) | QUEUE_SIZE = log2(ring bytes / 4) - 1, RPTR_BLOCK_SIZE = log2(4096 / 4) - 1 = 9, UNORD_DISPATCH 0, ROQ_PQ_IB_FLIP 0, PRIV_STATE 1, KMD_QUEUE 1 |
| cp_hqd_pq_rptr_report_addr_lo/hi | read-pointer write-back address (low & 0xFFFFFFFC, high & 0xFFFF) |
| cp_hqd_pq_wptr_poll_addr_lo/hi | write-pointer poll address (same masks) |
| cp_hqd_vmid | 0 |
| cp_hqd_persistent_state (reg) | PRELOAD_SIZE = 0x53 |
| cp_hqd_ib_control (reg) | MIN_IB_AVAIL_SIZE = 3 |
| cp_hqd_pipe_priority / cp_hqd_queue_priority | high-priority compute queues: pipe priority HIGH (2), queue priority MAXIMUM (15) |
| cp_hqd_quantum (reg) | QUANTUM_EN 1, QUANTUM_SCALE 1, QUANTUM_DURATION 1 |
| cp_hqd_active | 1 for the KIQ only (the KIQ is activated by register writes; other queues by MAP_QUEUES) |

On resume after a reset or suspend, the saved copy of the MQD is restored instead and the ring is cleared, write pointer 0.

### 10.6 KIQ setup and queue mapping

KIQ init:

1. Tell the RLC which queue is the KIQ: read `RLC_CP_SCHEDULERS`, replace its low byte with (me << 5) | (pipe << 3) | queue | 0x80
   (bit 7 marks the entry valid) and write it once, through the RLC path (6.2).
2. Fill the KIQ MQD (10.5) with the KIQ selected in `GRBM_GFX_CNTL`. During a GPU reset, when a saved copy of the KIQ MQD exists
   (its `cp_hqd_pq_control` is non-zero), copy the saved MQD back instead, set the write pointer to 0 and clear the ring, then go
   to step 3 (the MQD is not rebuilt; the copy also covers a probe-time reset that happens before the MQD was first built).
3. Program the HQD registers from the MQD, with the KIQ selected:
   1. `CP_PQ_WPTR_POLL_CNTL.EN` = 0.
   2. `CP_HQD_EOP_BASE_ADDR`, `_HI`, `CP_HQD_EOP_CONTROL`, `CP_HQD_PQ_DOORBELL_CONTROL` from the MQD.
   3. If `CP_HQD_ACTIVE` bit 0 is set: write `CP_HQD_DEQUEUE_REQUEST` = 1, poll `CP_HQD_ACTIVE` bit 0 until clear (1 us steps), then
      write `CP_HQD_DEQUEUE_REQUEST`, `CP_HQD_PQ_RPTR`, `CP_HQD_PQ_WPTR_LO`, `CP_HQD_PQ_WPTR_HI` from the MQD.
   4. `CP_MQD_BASE_ADDR`, `_HI`, `CP_MQD_CONTROL`, `CP_HQD_PQ_BASE`, `_HI`, `CP_HQD_PQ_CONTROL`, `CP_HQD_PQ_RPTR_REPORT_ADDR`, `_HI`,
      `CP_HQD_PQ_WPTR_POLL_ADDR`, `_HI` from the MQD.
   5. `CP_MEC_DOORBELL_RANGE_LOWER` = (kiq doorbell x 2) << 2 (byte offset of the KIQ doorbell); `CP_MEC_DOORBELL_RANGE_UPPER` =
      (userqueue_end x 2) << 2, or doorbell aperture size - 4 on GC 9.3.0 with new enough ME firmware (8.3).
   6. `CP_HQD_PQ_DOORBELL_CONTROL`, `CP_HQD_PQ_WPTR_LO`, `CP_HQD_PQ_WPTR_HI`, `CP_HQD_VMID`, `CP_HQD_PERSISTENT_STATE`, `CP_HQD_ACTIVE` from
      the MQD.
   7. With a doorbell: `CP_PQ_STATUS.DOORBELL_ENABLE` = 1.
4. Restore `GRBM_GFX_CNTL` to 0.

KIQ fini (with the KIQ selected): if `CP_HQD_ACTIVE` bit 0 is set, request dequeue (`CP_HQD_DEQUEUE_REQUEST` = 1), poll until inactive;
if it never goes inactive write `CP_HQD_ACTIVE` = 0; write `CP_HQD_DEQUEUE_REQUEST` = 0. Then clear `CP_HQD_IQ_TIMER`, `CP_HQD_IB_CONTROL`,
`CP_HQD_PERSISTENT_STATE`; write `CP_HQD_PQ_DOORBELL_CONTROL` = 0x40000000 then 0; clear `CP_HQD_PQ_RPTR`, `CP_HQD_PQ_WPTR_HI`,
`CP_HQD_PQ_WPTR_LO`.

Mapping the kernel compute queues (on the KIQ ring):

1. SET_RESOURCES (count 6): dword 1 = VMID_MASK 0 | QUEUE_TYPE 0; dwords 2-3 = 64-bit queue mask (bit (mec x 4 + pipe) x 8 + queue for
   every kernel queue); dwords 4-5 = cleaner shader address >> 8 (low, high); dword 6 = OAC mask 0; dword 7 = GDS heap base and size 0.
2. For each queue, MAP_QUEUES (count 5): dword 1 = QUEUE_SEL 0 | VMID 0 | QUEUE = q | PIPE = p | ME = 0 for MEC1, 1 for MEC2 |
   QUEUE_TYPE 0 (normal compute) | ALLOC_FORMAT 0 | ENGINE_SEL (0 compute, 4 graphics) | NUM_QUEUES 1; dword 2 = DOORBELL_OFFSET; dwords
   3-4 = MQD address; dwords 5-6 = write-pointer poll address.
3. Test the KIQ ring (and then each compute ring).

UNMAP_QUEUES (count 4): dword 1 = ACTION | QUEUE_SEL 0 | ENGINE_SEL | NUM_QUEUES 1; dword 2 = DOORBELL_OFFSET0; then for action
PREEMPT_QUEUES_NO_UNMAP: the ring's write pointer (masked), 0, 0; for the other actions: 0, 0, 0. Actions: 0 PREEMPT_QUEUES, 1 RESET_QUEUES,
2 DISABLE_PROCESS_QUEUES, 3 PREEMPT_QUEUES_NO_UNMAP (as in AmdgpuCore.md 10.7).

QUERY_STATUS and the KIQ fence: AmdgpuCore.md 10.7.

### 10.7 Kernel packets on the graphics and compute rings

All PM4 type-3. Dword counts are payload dwords after the header.

- **Indirect buffer (graphics)**: INDIRECT_BUFFER, or INDIRECT_BUFFER_CONST for a constant-engine IB, count 2: address low (dword
  aligned), address high, control = length in dwords | vmid << 24, plus PRE_ENB when the IB may be preempted and PRE_RESUME when it is
  resubmitted after preemption. A preemptible non-CE IB with vmid != 0 is preceded by the draw-engine metadata write (10.9).
- **Indirect buffer (compute)**: control = INDIRECT_BUFFER_VALID | length | vmid << 24. If the job uses GDS ordered append ("reset GDS
  wave ID"), first SET_CONFIG_REG `GDS_COMPUTE_MAX_WAVE_ID` = the chip value (11.7): this resets the wave-ID counters of the ME and the
  GDS and avoids a deadlock seen when 5 or more compute pipes use ordered append.
- **Fence**: RELEASE_MEM count 6:
  - dw1 = event CACHE_FLUSH_AND_INV_TS_EVENT, EVENT_INDEX 5, plus cache actions: TC_NC_ACTION_EN | TC_WB_ACTION_EN when only a
    write-back is requested, otherwise TCL1_ACTION_EN | TC_ACTION_EN | TC_MD_ACTION_EN | TC_WB_ACTION_EN; EXECUTE for an "exec" fence;
  - dw2 = DATA_SEL (1 = 32-bit value, 2 = 64-bit value) | INT_SEL (2 = interrupt after the write confirms, 0 = none);
  - dw3-4 = address (4-byte aligned for 32-bit, 8-byte for 64-bit); dw5-6 = sequence low/high; dw7 = 0.
- **Memory sync** (start of each job): ACQUIRE_MEM count 5: dw1 = CP_COHER_CNTL with SH_ICACHE_ACTION_ENA, SH_KCACHE_ACTION_ENA,
  TC_ACTION_ENA, TCL1_ACTION_ENA, TC_WB_ACTION_ENA; dw2 = size 0xFFFFFFFF; dw3 = size high 0xFFFFFF; dw4-5 = base 0; dw6 = poll interval
  0xA.
- **Pipeline sync** (wait for previous work): on graphics EVENT_WRITE VS_PARTIAL_FLUSH (event index 4) and PS_PARTIAL_FLUSH (4); always
  EVENT_WRITE CS_PARTIAL_FLUSH (4); then a WAIT_REG_MEM on the ring's fence address for the last sequence number (memory space, function
  "equal", engine PFP on graphics, interval 4).
- **VM flush**: 9.6 ring-side sequence; on graphics followed by PFP_SYNC_ME (count 0, dword 0) so that the PFP does not fetch with the old
  translation.
- **Register write**: WRITE_DATA count 3: control, register, 0, value. Control: graphics ENGINE_SEL 1 (PFP) | WR_CONFIRM; KIQ
  no-increment bit (bit 16) only; others WR_CONFIRM.
- **Register read** (KIQ): COPY_DATA count 3: dword 1 = SRC_SEL 0 (register) | DST_SEL 5 (memory) << 8 | WR_CONFIRM (bit 20); register;
  0; write-back address low/high.
- **Register wait**: WAIT_REG_MEM on a register, function equal, interval 0x20.
- **Write-then-wait on two registers**: a single WAIT_REG_MEM with OPERATION 1 when 8.3 allows it; otherwise a register write followed by
  a register wait.
- **KIQ fence**: WRITE_DATA DST_SEL 5 | WR_CONFIRM to the fence address, 32-bit sequence; if an interrupt is wanted, then WRITE_DATA
  DST_SEL 0 to `CPC_INT_STATUS` with 0x20000000, which raises source ID 178 (generic KIQ interrupt).
- **GDS switch** (per job, when the VMID's GDS/GWS/OA assignment changes; 20 dwords): four WRITE_DATA packets, each ENGINE_SEL 0
  (ME), DST_SEL 0 (register), no write confirm: `GDS_VMID0_BASE + 2 x vmid` = GDS base; `GDS_VMID0_SIZE + 2 x vmid` = GDS size;
  `GDS_GWS_VMID0 + vmid` = GWS size << 16 | GWS base; `GDS_OA_VMID0 + vmid` = (1 << (oa_size + oa_base)) - (1 << oa_base), i.e. a
  contiguous mask of OA counters.
- **SWITCH_BUFFER**: packet + 0 (two dwords).
- **FRAME_CONTROL**: FRAME_TMZ when the job is secure (TMZ), FRAME_CMD 0 at the start, 1 at the end of a frame.
- **CONTEXT_CONTROL** count 1 (emitted per graphics job, after the CE metadata): dw1 = 0x80000000 (load enable). On a context switch add
  0x8001 (load global config and global uconfig), 0x01000000 (load CS SH registers) and 0x10002 (load per-context state and gfx SH
  registers). Add 0x10000000 (load CE RAM) when there is a preamble IB, or when the preamble is new in this context. dw2 = 0.
- **COND_EXEC** count 3: address low, high, 0, then a placeholder dword that the driver patches with the number of dwords to skip when
  the value at the address is 0 (used to skip the rest of a job after preemption).
- **Cleaner shader**: RUN_CLEANER_SHADER on GC 9.4.2, RUN_CLEANER_SHADER_9_0 on the others; count 0 with one dword 0.
- **NOP padding**: the ring is aligned to 256 dwords (align mask 0xFF, NOP = PACKET3(NOP, 0x3FFF)); to insert n NOPs emit one NOP header
  with count min(n - 2, 0x3FFE) followed by (count + 1) filler dwords, then single NOPs for any remainder.

Worst-case frame size of a graphics job (dwords, used to reserve ring space): 242 plus 4 per IB, for at most 16 IBs: COND_EXEC 5,
pipeline sync 13, VM flush (5 x register write + 7 x wait) + 2, fence 8, GDS switch 20, double SWITCH_BUFFER 4, COND_EXEC 5, HDP flush 7,
VGT flush 4, CE metadata 14, DE metadata 31, CONTEXT_CONTROL 3, HDP invalidate 5, two user fences 8 + 8, SWITCH_BUFFER 2, memory sync 7,
cleaner shader 2 (the HDP invalidate and VM-flush fence entries are reserve only). Compute IB 7 dwords.

### 10.8 Recovery packets and resets of single queues

- **Soft recovery** (kill the waves of a hung job without a reset): in RLC safe mode write `SQ_CMD` = CMD 3 (kill) | MODE 1 (broadcast) |
  CHECK_VMID 1 | VM_ID = vmid.
- **Graphics queue reset by VMID**:
  1. Through the KIQ write `CP_VMID_RESET.RESET_REQUEST` = 1 << vmid (then wait for the KIQ fence).
  2. On the graphics ring: a fence, a WAIT_REG_MEM on that fence (engine ME, interval 4), write `CP_VMID_RESET` = 0, EVENT_WRITE
     ENABLE_LEGACY_PIPELINE, another fence, and a WAIT_REG_MEM on it with the PFP engine.
  3. Test the ring.
- **Compute queue reset**:
  1. KIQ UNMAP_QUEUES with action RESET_QUEUES for the queue.
  2. In RLC safe mode, select the queue and poll `CP_HQD_ACTIVE` bit 0 until clear.
  3. Rebuild the MQD (10.5) and MAP_QUEUES it again; test the ring.

### 10.9 Preemption (graphics, mid-command-buffer)

The context save area (CSA) is a per-VM buffer mapped at a fixed virtual address. The constant-engine (CE) and draw-engine (DE)
metadata are written into it before preemptible work (layouts `v9_ce_ib_state`, `v9_de_ib_state` and `v9_gfx_meta_data` in
Vega.Structures.md):

- CE metadata: WRITE_DATA with ENGINE_SEL 2 (CE), DST_SEL 8 (memory, through the CE), WR_CONFIRM, to CSA + offset of `ce_payload`;
  the payload is a zeroed `v9_ce_ib_state` (or the saved one on resume).
- DE metadata: ENGINE_SEL 1, DST_SEL 8, to CSA + offset of `de_payload`; payload `v9_de_ib_state` with the GDS backup address = the CSA
  address + CSA size - GDS size, aligned to a page. On resume the payload is copied from the CSA and `ib_completion_status` is set to
  PREEMPTED.
- Preempting the graphics ring:
  1. Set the ring's preemption condition (the COND_EXEC address) to "skip" and emit a trailing fence with EXECUTE | interrupt.
  2. KIQ UNMAP_QUEUES with action PREEMPT_QUEUES_NO_UNMAP for the graphics queue (ENGINE_SEL 4).
  3. Poll the trailing fence (usec timeout).
  4. Write `CP_VMID_PREEMPT` = 0 and clear the preemption condition.
- High-priority compute ("wave limit"): while a high-priority compute job runs, `SPI_WCL_PIPE_PERCENT_GFX` VALUE = 0x1F (about 25 % of the
  wave slots for graphics) and `SPI_WCL_PIPE_PERCENT_CS0..3` = 1 for every other compute pipe; restore the register defaults afterwards.

### 10.10 Cleaner shader

A small shader that clears LDS, VGPRs and SGPRs between processes (Linux `gfx_v9_0.c`, `gfx_v9_0_cleaner_shader.h`,
`gfx_v9_4_2_cleaner_shader.asm`, `soc15d.h`). Its address >> 8 is given to the MEC in SET_RESOURCES (10.6, dwords 4 and 5); a job
that needs isolation emits a two-dword packet before its IBs: PM4 type 3 opcode 0xD7 (`RUN_CLEANER_SHADER_9_0`) on GC 9.0.1-9.3.0,
opcode 0xD2 (`RUN_CLEANER_SHADER`) on GC 9.4.2, with one reserved body dword of 0. The firmware dispatches the shader itself.

- **Image.** One binary, the "9.4.2" image of 76 dwords (wave64, CS), serves 9.0.1, 9.1.0, 9.2.1, 9.2.2, 9.3.0, 9.4.0 and 9.4.2; the
  GC 9.0 array in the same header is empty. GC 9.4.1 (Arcturus) has no cleaner shader.
- **Firmware gates.** Enabled only with ME >= 167, PFP >= 196 and MEC >= 474 (GC 9.0.1-9.4.0, 9.1.0, 9.2.2, 9.3.0), or MEC >= 88
  (GC 9.4.2). With older firmware the packet must not be emitted.
- **Behaviour.** The firmware sets user SGPR 0 to 1 for the waves that are to clear VGPRs and LDS (it programs `COMPUTE_USER_DATA_3`).
  Such a wave: waits on a barrier; clears v0-v127 eight at a time through VGPR indexing; if it is the first wave of its work-group
  (bit 31 of s1, the TG_SIZE first-wave flag, since only `COMPUTE_PGM_RSRC2.TG_SIZE_EN` is set) it writes zeros over the 64 KiB LDS
  (each of the 64 lanes writes 4 x 8 bytes per step, 64 steps of 1 KiB); then it clears s0-s95 four at a time with relative moves
  from m0 = 0x5C down, flat_scratch, VCC and ttmp0-ttmp15, and ends. Any other wave halts itself (s_sethalt 1), clears s0-s95 the same
  way and flat_scratch, writes 0xEE to VCC and ends.
- The binary is not reproduced here; it is in Linux `gfx_v9_0_cleaner_shader.h` (`gfx_9_4_2_cleaner_shader_hex`).

### 10.11 SDMA queues

See section 13.1 for SDMA.

### 10.12 SDMA doorbells

- gfx queue: sdma_engine[i] << 1.
- page queue: on SDMA 4.0.x and 4.1.x, (sdma_engine[i] << 1) + 0x400 (the second page of doorbells); on SDMA 4.2.x and 4.4.0,
  (sdma_engine[i] + 1) << 1 (from Vega 20 the SDMA range in the first doorbell page reserves that slot for the page queue). In
  practice the page queue is created only on SDMA 4.0.0 and 4.2.0 with new enough firmware (8.3).
- Arcturus engines 5 to 7 translate through MMHUB1; engines 0 to 4 through MMHUB0.

## 11. Rendering and compute state

Every register user space sets is in [Vega.Registers.md](Vega.Registers.md); the shader ISA is in [GcnShaderIsa.md](GcnShaderIsa.md).
This section covers what is new in GFX9 and what a driver must compute itself: surface layout and swizzle addressing, the
merged shader stages, the preamble state, and the per-chip limits and bugs.

### 11.1 Pipeline changes from GFX8

- **Merged shader stages**: the hardware runs LS+HS as one stage ("HS", programmed through the LS program registers
  `SPI_SHADER_PGM_LO_LS` 0xB410 / `SPI_SHADER_PGM_HI_LS` 0xB414 and the HS resource registers `SPI_SHADER_PGM_RSRC1_HS` 0xB428 /
  `RSRC2_HS` 0xB42C) and ES+GS as one stage ("GS", programmed through `SPI_SHADER_PGM_LO_ES` 0xB210 / `HI_ES` 0xB214 and
  `SPI_SHADER_PGM_RSRC1_GS` 0xB228 / `RSRC2_GS` 0xB22C). The RSRC1 word carries LS_VGPR_COMP_CNT (HS) or GS_VGPR_COMP_CNT (GS);
  RSRC2 carries ES_VGPR_COMP_CNT, OC_LDS_EN, LDS_SIZE and USER_SGPR_MSB (bit 5 of the user SGPR count; up to 32 user SGPRs + the MSB).
  The separate LS and ES stages no longer exist; VS and PS are as before.
- **On-chip GS**: `VGT_GS_ONCHIP_CNTL` (ES_VERTS_PER_SUBGRP, GS_PRIMS_PER_SUBGRP, GS_INST_PRIMS_IN_SUBGRP), `VGT_GS_MAX_PRIMS_PER_SUBGROUP`
  and `VGT_ESGS_RING_ITEMSIZE` (ES output stride in dwords) describe the sub-groups of the merged GS stage. ESGS and GSVS ring sizes go in
  `VGT_ESGS_RING_SIZE` (0x30900) / `VGT_GSVS_RING_SIZE` (0x30904) (user-config).
- **Primitive binning** (DFSM, PBB): `PA_SC_BINNER_CNTL_0/1`; `PA_SC_BINNER_CNTL_1` MAX_ALLOC_COUNT = pbb_max_alloc_count - 1,
  MAX_PRIM_PER_BATCH = 1023. `DB_DFSM_CONTROL` PUNCHOUT_MODE = FORCE_OFF in the preamble.
- **Index registers moved to user-config**: `VGT_MAX_VTX_INDX` (0x30920), `VGT_MIN_VTX_INDX` (0x30924), `VGT_INDX_OFFSET` (0x30928),
  `VGT_INSTANCE_BASE_ID` (0x30968), `VGT_INDEX_TYPE`.
- **Surface descriptors**: SW_MODE (5 bits) replaces the GFX8 tile-mode index; PITCH ("epitch") and DEPTH in image word 4; metadata
  (DCC/HTILE) address in words 5 and 7 (11.6).
- **Raster configuration** (`PA_SC_RASTER_CONFIG`) is no longer programmed by drivers; RB+ (`SX_PS_DOWNCONVERT`, `SX_BLEND_OPT_*`) exists
  on chips with rbplus_allowed (11.9).

### 11.2 Preamble state (what user space sets once per context)

Values the Mesa drivers use on GFX9 (beyond the clear state):

| Register | Value |
|---|---|
| `PA_SC_GENERIC_SCISSOR_TL` / `_BR` | WINDOW_OFFSET_DISABLE = 1 / BR_X = BR_Y = 16384 |
| `VGT_HOS_MAX_TESS_LEVEL` | 64.0 (float) |
| `TA_BC_BASE_ADDR` / `_HI` | border-color table address >> 8 / >> 40 |
| `PA_SU_LINE_STIPPLE_VALUE` (0x30A00), `PA_SC_LINE_STIPPLE_STATE` (0x30A04) | 0 |
| `SPI_SHADER_PGM_RSRC3_PS` | CU_EN 0xFFFF... (masked by the enabled CUs), WAVE_LIMIT 0x3F |
| `SPI_SHADER_PGM_HI_LS`, `SPI_SHADER_PGM_HI_ES` | MEM_BASE = high 32 bits of the 32-bit-address window >> 8 |
| `VGT_TESS_DISTRIBUTION` | ACCUM_ISOLINE 12, ACCUM_TRI 30, ACCUM_QUAD 24, DONUT_SPLIT 24, TRAP_SPLIT 6 |
| `VGT_INSTANCE_STEP_RATE_0` | 1 |
| `VGT_MAX_VTX_INDX`, `VGT_MIN_VTX_INDX`, `VGT_INDX_OFFSET` | 0xFFFFFFFF, 0, 0 |
| `DB_DFSM_CONTROL` | PUNCHOUT_MODE FORCE_OFF |
| `SPI_SHADER_PGM_RSRC3_HS` | CU_EN 0xFFFF (masked), WAVE_LIMIT 0x3F |
| `PA_SC_BINNER_CNTL_1` | MAX_ALLOC_COUNT = pbb_max_alloc_count - 1, MAX_PRIM_PER_BATCH 1023 |
| `VGT_ESGS_RING_ITEMSIZE` | 1 |
| `VGT_INSTANCE_BASE_ID` | 0 |

Compute preamble (GFX9):

| Register | Value |
|---|---|
| `COMPUTE_PGM_HI` | address32_hi >> 8 |
| `COMPUTE_STATIC_THREAD_MGMT_SE0..3` | CU enable mask of that SE (0 for SEs that do not exist) |
| `CP_COHER_START_DELAY` (0x301EC) | 0 |
| `TA_CS_BC_BASE_ADDR` / `_HI` | border-color address >> 8 / >> 40 |

### 11.3 Swizzle modes

| Value | Mode | Block | Kind |
|---:|---|---|---|
| 0 | LINEAR | | linear, pitch aligned to 256 bytes |
| 1, 2, 3 | 256B_S, 256B_D, 256B_R | 256 B | micro-tiled standard / display / rotated |
| 4, 5, 6, 7 | 4KB_Z, 4KB_S, 4KB_D, 4KB_R | 4 KiB | no XOR |
| 8, 9, 10, 11 | 64KB_Z, 64KB_S, 64KB_D, 64KB_R | 64 KiB | no XOR |
| 12-15 | reserved (VAR modes, not on GFX9) | | |
| 16, 17, 18, 19 | 64KB_Z_T, 64KB_S_T, 64KB_D_T, 64KB_R_T | 64 KiB | PRT (partially resident) with XOR |
| 20, 21, 22, 23 | 4KB_Z_X, 4KB_S_X, 4KB_D_X, 4KB_R_X | 4 KiB | XOR |
| 24, 25, 26, 27 | 64KB_Z_X, 64KB_S_X, 64KB_D_X, 64KB_R_X | 64 KiB | XOR |
| 28-31 | reserved | | |
| 32 | LINEAR_GENERAL (address library only) | | linear with no pitch alignment |

Z = depth / Morton order; S = "standard" (shared with other engines); D = display; R = rotated. Thick (3D) surfaces use the S and Z
modes with 3D micro blocks; 256 B modes and R modes cannot be thick.

The address library is initialised from `GB_ADDR_CONFIG` (5.3): log2 pipes, pipe interleave (256 bytes on GFX9), log2 banks, log2 SEs,
log2 RBs per SE, max compressed fragments.

### 11.4 Block dimensions

Let `b` = log2(bytes per element), 0..4 for 1..16 bytes.

256-byte 2D micro block (width x height in elements) by b: (16,16), (16,8), (8,8), (8,4), (4,4).

1 KiB 3D micro block (w x h x d) by b: (16,8,8), (8,8,8), (8,8,4), (8,4,4), (4,4,4).

256-byte 3D blocks used by meta-data and some modes: S: 16x4x4, 8x4x4, 4x4x4, 2x4x4, 1x4x4; Z: 8x4x8, 4x4x8, 4x4x4, 4x2x4, 2x2x4.

Thin (2D) macro block of 2^n bytes (n = 8, 12 or 16): let k = n - 8. Width = W256 << (k / 2) (integer division), height = H256 << (k -
k / 2), where (W256, H256) is the 256-byte block. For MSAA surfaces (s = log2 samples), the block shrinks to keep its byte size: q = s /
2, r = s & 1; if n is odd, width >>= q and height >>= q + r; if n is even, width >>= q + r and height >>= q. (On GFX9 n is always even.)

Thick (3D) macro block of 2^n bytes: a = (n - 10) / 3, c = (n - 10) mod 3; width = W1K << a, height = H1K << (a + c / 2), depth =
D1K << (a + (c != 0 ? 1 : 0)).

### 11.5 Surface size, alignment and mip layout

1. Pitch alignment = block width (in elements). A display or rotated, single-mip, single-sample 2D surface is padded to a multiple of 32
   elements (unless the block is already wider).
2. Height is aligned to the block height; slices to the block depth (thick).
3. Base alignment: the block size for XOR modes; 256 bytes for the others. A textured color, depth or FMASK surface with metadata needs at
   least 256 x pipes x SEs. PRT surfaces need 64 KiB.
4. Linear: pitch aligned to 256 bytes / element size (LINEAR_GENERAL: 1); the mip chain is stacked vertically: the chain height is the sum
   of the aligned mip heights; a 1D array has height = number of mips.
5. Mip tail: the largest mip that fits in one block with one dimension halved:
   - thin: (block width / 2) x block height;
   - thick: by n mod 3: 0 halves the height, 1 halves the width, 2 halves the depth.
   A mip is in the tail when width <= tail width and height <= tail height (and depth <= tail depth for thick). Mips in the tail share one
   block; mip i of the tail (counting from the first tail mip) starts at byte offset MipTailOffset256B[i + 20 - n] x 256 inside the block,
   with the table {2048, 1024, 512, 256, 128, 64, 32, 16, 8, 6, 5, 4, 3, 2, 1, 0}.
6. Major mode of the mip chain: let w0, h0, d0 = mip 0 size in blocks. Y-major if w0 < h0, X-major otherwise; for thick surfaces Y-major
   additionally needs h0 >= d0 and X-major w0 >= d0, and if neither holds the chain is Z-major.
7. Mip-chain padding: Y-major: mip-chain pitch = pitch + (RoundHalf(w0) blocks, plus 1 if that is 1 and more than 2 mips lie outside
   the tail) x block width; X-major: mip-chain height = height + the same rule applied to h0 x block height. RoundHalf(x) =
   (x >> 1) + (x & 1), i.e. (x + 1) / 2 rounded down, so RoundHalf(1) = 1; addrlib asserts x != 0 and never calls it with 0, because a
   dimension in blocks is at least 1 (Mesa `addrcommon.h`). If even mip 0 is in the tail, the pitch and height become the tail
   dimensions.
8. "epitch" (the pitch field of descriptors and of `CB_MRTn_EPITCH`, `DB_Z_INFO2`) = mip-chain height - 1 when the chain is X-major or
   entirely in the tail, otherwise mip-chain pitch - 1. Linear surfaces with mips use the height form.
9. Position of mip m (in blocks), starting at (0, 0, 0) with (w, h, d) = mip 0 size in blocks, for i = 1..m: if i is 1 or 3, move
   along the minor axis (Y-major: x += w; otherwise y += h); else move along the major axis (X-major: x += w; Y-major: y += h; Z-major:
   z += d). After each step, check whether the next mip is in the tail: thin, n odd: w <= 2 and h == 1; thin, n even: w == 1 and h <= 2;
   thick by n mod 3: 0: w <= 2, h == 1, d <= 2; 1: w == 1, h <= 2, d <= 2; 2: w <= 2, h <= 2, d == 1. If so, mips from i on are in the
   tail at this position. Then halve w, h, d with RoundHalf.
10. Slice size = mip-chain pitch x mip-chain height x bytes per element x fragments; total size = slice size x slices (aligned).

### 11.6 Element address (the swizzle)

Input: x, y, slice (z), sample, mip; the surface's swizzle mode, element size, sample count, pipe-bank XOR value. Output: byte address.

Helpers:

- `Morton2d(a, b, n)`: interleave n bits; bit 2i = bit i of b, bit 2i+1 = bit i of a.
- `Morton3d(a, b, c, n)`: bit 3i = c_i, bit 3i+1 = b_i, bit 3i+2 = a_i.
- `Reverse(v, n)`: the low n bits of v in reverse order.
- `FoldXor2d(v, n)` = (v mod 2^n) XOR Reverse(v >> n, n).
- `DeMort(v, n)`: gather bits 0, 2, 4, ... of v into n bits.
- `FoldXor3d(v, n)` = (v mod 2^n) XOR Reverse(DeMort(v >> n, n), n) XOR Reverse(DeMort(v >> (n + 1), n), n).
- `pipeBits(n)` = min(n - 8, log2 pipes + log2 SEs); `bankBits(n)` = min(n - 8 - pipeBits, log2 banks).

Thin surfaces (2D, and 3D with thin modes):

1. In-block offset `o`:
   - Z modes: for 1- or 4-byte elements, let L = 6 - b, m = L / 2; o = Morton2d(y, x, m) | Morton2d(x >> m, y >> m, 9) << L. For other
     element sizes, o = Morton2d(y, x, 13). With MSAA: o = o x samples + sample. Finally o <<= b.
   - S, D, R modes: o = micro-block offset (below) | Morton2d(x / W256, y / H256, 12) << 8. Then with s = n - log2(samples): for _X
     modes o ^= sample << s; otherwise o = (o mod 2^s) | sample << s.
2. XOR modes (_X and _T): for _T, o mod 2^n first. Split o into interleave (low 8 bits), then pipe bits, then bank bits; replace the pipe
   part p by FoldXor2d(p_and_above, pipeBits) and the bank part similarly (FoldXor2d of the value above the pipe bits, bankBits);
   reassemble.
3. Add the mip-tail byte offset (OR; they never overlap).
4. _X modes with one sample: o ^= Reverse(slice, pipeBits) << 8 and o ^= Reverse(slice >> pipeBits, bankBits) << (8 + pipeBits).
5. XOR modes: apply the surface's pipe-bank XOR: o ^= (pbx mod 2^pipeBits) << 8, o ^= (pbx >> pipeBits) << (8 + pipeBits).
6. o mod 2^n.
7. Block index = (slice + mip_z) x (pitchBlocks x heightBlocks) + (y / blockH + mip_y) x pitchBlocks + (x / blockW + mip_x), where
   pitchBlocks and heightBlocks come from the mip-chain pitch and height and (mip_x, mip_y, mip_z) is the mip position from 11.5 step 9.
8. Address = o | block index << n.

Micro-block offsets inside 256 bytes (b = log2 element size, `xb` = x << b):

- S: o = (xb & 0xF) | (y & 3) << 4; if b < 3: o |= (y & 4) << 4, then if b == 0: o |= (y & 8) << 4, else o |= (xb & 0x10) << 3; if b >= 3:
  o |= (xb & 0x30) << 2.
- D: for b = 4: o = x0 << 4 | y0 << 5 | x1 << 6 | y1 << 7. Otherwise build t = bits 0-2 of x at position b, bits 1-2 of y at 3 + b, bit 3 of
  x at 5 + b, bit 3 of y at 6 + b; then o = (t & 0xF) | y0 << 4 | ((t >> 4) & 7) << 5.
- R: t = bits 0-2 of y at position b, bits 1-2 of x at 3 + b, bit 3 of x at 5 + b, bit 3 of y at 6 + b; o = (t & 0xF) | x0 << 4 | ((t >> 4)
  & 7) << 5; for b = 3 additionally o = (o & 0x3F) | (bits 1-2 of x) << 6.

("bits i-j of v at position p" means the field v[i..j] shifted so that bit i lands on bit p.)

Thick surfaces:

1. o = Morton3d(x / W1K, y / H1K, z / D1K, 8) << 10 | 3D micro offset.
2. 3D micro offset (1 KiB), S modes: a high part by b: b = 0 or 1: (z & 4) >> 2 | (y & 4) >> 1; b = 2: (y & 4) >> 2 | (x & 4) >> 1; b = 3:
   (x & 6) >> 1; b = 4: x & 3; shift it left by 8, then OR (xb & 0xF) | (y & 3) << 4 | (z & 3) << 6.
3. 3D micro offset, Z modes, by b (x, y, z bits named x0, y0, ...):
   - b = 0: t = x0 | y0 << 1 | x1 << 2 | y1 << 3 | (z & 3) << 4 | x2 << 6; xh = x >> 3, yh = y >> 2, zh = z >> 2.
   - b = 1: t = (x0 | y0 << 1 | x1 << 2 | y1 << 3) << 1 | (z & 3) << 5; xh = x >> 2, yh = y >> 2, zh = z >> 2.
   - b = 2: t = (x0 | y0 << 1 | x1 << 2 | z0 << 3) << 2 | y1 << 6; xh = x >> 2, yh = y >> 2, zh = z >> 1.
   - b = 3: t = (x0 | y0 << 1 | z0 << 2 | x1 << 3) << 3; xh = x >> 2, yh = y >> 1, zh = z >> 1.
   - b = 4: t = (x0 | y0 << 1 | z0 << 2) << 4; xh = x >> 1, yh = y >> 1, zh = z >> 1.
   Then t |= (Morton3d(xh, yh, zh, 1) << 7) & 0x380.
4. XOR modes: as for thin, with FoldXor3d instead of FoldXor2d; no per-slice XOR step.
5. Mip-tail offset, pipe-bank XOR, o mod 2^n as for thin. Block index = zb x sliceBlocks + yb x pitchBlocks + xb with zb = z / blockD +
   mip_z etc.
6. Address = o | block index << n.

Per-surface pipe-bank XOR (a value user space chooses to spread surfaces over channels; it goes into the low bits of the descriptor base
address / `CB_COLORn_BASE` as "tile swizzle"):

1. index = surface index & (2^bankBits - 1).
2. If bankBits = 4: bank XOR = table[index] with the table {0,7,4,3,8,15,12,11,1,6,5,2,9,14,13,10} for elements of 32 bits or less and
   {0,7,8,15,4,3,12,11,1,6,9,14,5,2,13,10} for larger elements. Otherwise bank XOR = (index x max(1, 2^(bankBits - 1) - 1)) &
   (2^bankBits - 1).
3. pipeBankXor = bank XOR << pipeBits (the pipe part is 0).
4. For a single slice of an array taken as its own surface: slice pipe-bank XOR = pbx XOR (Reverse(slice, pipeBits) | Reverse(slice >>
   pipeBits, bankBits) << pipeBits).

The bit-level "equations" (which address bit takes which x/y/z/sample bit, with XOR terms) that Mesa uses for compute-shader copies are
derived from the same rules. A 2D equation exists when the element is smaller than 16 bytes or the mode is neither R nor Z; a 3D
equation exists when the mode is neither R nor a 256-byte mode. They are tabulated per chip configuration in
[Vega.SwizzleEquations.md](Vega.SwizzleEquations.md) section 3 (every mode and element size; the non-XOR modes are the same on
all chips, the XOR modes depend on the pipe, SE and bank counts of `GB_ADDR_CONFIG`).

### 11.7 Metadata: DCC, HTILE, CMASK, FMASK

GFX9 metadata is addressed with its own equations that depend on whether the metadata is "pipe aligned" and "RB aligned"
(`CB_COLORn_ATTRIB.PIPE_ALIGNED/RB_ALIGNED`, image word 5 `META_PIPE_ALIGNED/META_RB_ALIGNED`):

- Number of pipes for metadata addressing = min(log2 pipes + log2 SEs, 5) when pipe aligned (capped at block bits - 8 for XOR modes),
  else 0.
- HTILE: 8x8 pixels per 4-byte entry; DCC: 1 byte per 256 bytes of color (per compressed block).
- The metadata equations (the address library's GenMetaEquation: which metadata nibble holds the key of which pixel, with the pipe
  and RB XOR terms) are tabulated in [Vega.SwizzleEquations.md](Vega.SwizzleEquations.md) section 4 for each chip: DCC for 2D 64KB_*_X
  surfaces (1-16 byte elements, 1-8 samples, aligned and unaligned, with and without mips), DCC for thick 3D surfaces, HTILE for
  64KB_Z_X depth (2- and 4-byte depth) and CMASK. The byte address of a key = (nibble address >> 1) XOR ((pipe-bank XOR of the data
  surface & (2^metadata pipe bits - 1)) << 8), which is how Mesa's shader-side address calculation (`ac_nir_surface.c`) assembles it.
  Mesa uses only the DCC and CMASK equations (CMASK always pipe- and RB-aligned; FMASK is a swizzled data surface addressed with the
  data equations when MSAA is used).
- Display (scanout) DCC on GFX9 APUs: the display engine (DCN 1.0/2.1) reads only DCC that is neither RB- nor pipe-aligned, written
  with INDEPENDENT_64B_BLOCKS = 1 and MAX_COMPRESSED_BLOCK_SIZE = 64 bytes; Mesa allows it only for 4-byte elements (16- and 64-bit
  formats are excluded as untested, not as a hardware limit). Mesa's policy (`ac_gpu_info.c`, `ac_surface.c`): an APU with a single RB
  (`max_render_backends` = 1) renders such unaligned DCC directly; any other APU renders aligned DCC and, when it has more
  than 4 CUs, keeps a second displayable copy that a compute pass "retiles" into the unaligned layout (with 4 CUs or fewer, displayable
  DCC is not used, for power). The 4-CU limit is a performance choice, not a hardware rule. Whether the hardware can render unaligned
  DCC correctly with more than one RB is not stated in any source; Mesa never does it (section 19, hardware tests). The modifier
  encoding of these layouts is the `AMD_FMT_MOD` DCC / DCC_RETILE / PIPE_XOR_BITS / BANK_XOR_BITS fields of Linux `drm_fourcc.h`.
  Constant-encode DCC is available on Raven2 and Renoir only (Mesa enables it for APUs newer than Raven, or Raven with external
  revision 0x81 or later, i.e. Raven2).
- Image descriptor metadata fields: word 5 `META_DATA_ADDRESS` [24:17] = metadata address bits 47:40, `META_PIPE_ALIGNED`,
  `META_RB_ALIGNED`; word 6 `COMPRESSION_EN` = 1, `ALPHA_IS_ON_MSB`; word 7 = metadata address >> 8.
- Depth with TC-compatible HTILE and stencil: the stencil view of Z24S8 or Z32S8 uses data format S8_32; of Z16S8 uses S8_16.
- CMASK slice grouping (derived by Mesa from the metadata equations, not from documentation): on Vega 10 and Vega 20 with 8 samples
  (32-bit FMASK), with c = ceil(width / 1024) x ceil(height / 1024), consecutive slices share CMASK in groups of 8 / gcd(c, 8). On
  Vega 12, with c = ceil(width / 1024) x ceil(height / 512), groups are 4 / gcd(c, 4) for 8 samples and 2 / gcd(c, 2) otherwise
  (including 1 sample). All other cases have contiguous CMASK slices. A user that needs contiguous slices must do without FMASK there.
- Word 0 of the image descriptor carries the tile swizzle (pipe-bank XOR) in its low bits (address >> 8 | swizzle).

DRM format modifiers for scanout (TILE_VERSION GFX9): 64K_D_X and 64K_S_X with DCC (pipe aligned, independent 64-byte blocks, max
compressed block 64 B, constant encode where supported, PIPE_XOR_BITS and BANK_XOR_BITS from 11.6, PIPE and RB counts), the same without
DCC, 4K_D_X, and LINEAR. 32-bit formats also get a DCC_RETILE variant.

### 11.8 Shader engines, CUs and GDS

CU discovery (per SE s, SH h, with `GRBM_GFX_INDEX` selecting them): write the user disable mask (from the module option) into
`GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_CUS`; active CUs = NOT(`CC_GC_SHADER_ARRAY_CONFIG` OR `GC_USER_SHADER_ARRAY_CONFIG`).INACTIVE_CUS
masked to max_cu_per_sh bits. At most 16 SE x SH combinations are reported. Arcturus has 8 SE x 1 SH: SEs 4-7 are reported in
column 1 of the bitmap (bitmap[se mod 4][se / 4]). The "always on" CU mask (ao_cu_mask) covers SE 0-1, SH 0-1 at bit
(se x 16 + sh x 8).

Always-on CUs for power gating (15.3): the first 2 active CUs of each SH (always) and up to 4 (APU), 8 (Vega 12) or 12 (others)
active CUs in `RLC_LB_ALWAYS_ACTIVE_CU_MASK`.

GDS, GWS and OA:

| GC | GDS size | GDS_COMPUTE_MAX_WAVE_ID |
|---|---|---|
| 9.0.1 | 64 KiB | 0x7FF |
| 9.2.1 | 64 KiB | 0x27F |
| 9.4.0 | 64 KiB | 0x7FF |
| 9.1.0 / 9.2.2 | 4 KiB | Raven2 0x77, Raven 0x15F |
| 9.4.1 | 4 KiB | 0xFFF |
| 9.4.2 | 0 | 0 |

GWS (global wave sync) 64 entries, OA (ordered append) 16 on all.

### 11.9 Per-chip feature and bug flags (user mode)

| Flag | Chips |
|---|---|
| LS VGPR initialisation bug (merged HS sees wrong VGPRs when LS has no work) | Vega 10, Raven |
| Scissor bug (scissor state must be re-emitted after context rolls) | Vega 10, Raven |
| Small-primitive filter sample-location bug | Vega 10, Raven |
| POPS missed-overlap bug | Vega 10, Raven |
| Scalar-memory partial out-of-bounds bug | all GFX9 except Raven2 and Renoir |
| HTILE TC Z-clear bug with stencil | all GFX9 |
| SRAM ECC enabled | Vega 20, Arcturus, Aldebaran, GC 9.4.3 |
| FMA mix instructions | Vega 12, Vega 20, Arcturus |
| DCC constant encode | Raven2, Renoir |
| ETC2 texture formats | Vega 10, Raven, Raven2 (APUs and Vega 10 only) |
| RB+ allowed | Vega 12, Raven, Raven2, Renoir |
| Out-of-order rasterization | GFX9 with 2 or more SEs |
| LOAD_CONTEXT_REG packet, CLEAR_STATE | yes |
| 32-bit predication | ME firmware feature >= 52 |
| SDMA sparse support | SDMA 4.0 and later |
| Trap handler for user space | not available |

Limits:

| Limit | Value |
|---|---|
| Parameter cache lines | 2048 on Vega 10, 12, 20; 1024 on Raven, Raven2, Renoir |
| pbb_max_alloc_count | min(128, pc_lines / (4 x SEs)) |
| Tessellation workgroups per SE | 128 on Vega 12 and Vega 20, 127 on other GFX9 |
| Max hardware contexts | 8 |
| Scan converter FIFOs | prim front-end 0x20, back-end 0x100, HiZ tile 0x30 (0x80 on 9.3.0), early-Z tile 0x4C0 |

## 12. Display

Display is described in [DisplayCore.md](DisplayCore.md) and its register companions. Per chip:

| Chip | Display engine | Notes |
|---|---|---|
| Vega 10 | DCE 12.0 | register list in DisplayCore.RegistersDce.md |
| Vega 12, Vega 20 | DCE 12.1 | |
| Raven, Picasso, Raven2 | DCN 1.0 / 1.0.1 | DMCU firmware for PSR/ABM; Raven2 is 1.0.1 |
| Renoir, Green Sardine | DCN 2.1 | DMCUB firmware |
| Arcturus, Aldebaran | none | |

Items in the memory controller that belong to display are in 9.9. Scanout surface rules (displayable swizzle modes, DCC) are in 11.7.

## 13. Video and other engines

### 13.1 SDMA 4

Packets: [AmdgpuCore.Packets.md](AmdgpuCore.Packets.md). Registers: [Vega.KernelRegisters.md](Vega.KernelRegisters.md). Each engine has
a "gfx" queue and a "page" queue with identical register sets (`SDMA0_GFX_*`, `SDMA0_PAGE_*`) plus RLC queues used by the KFD.

Start sequence:

1. If the PSP does not load the firmware (direct load): for each engine, halt it (`SDMA0_F32_CNTL.HALT` = 1), write
   `SDMA0_UCODE_ADDR` = 0, write every microcode dword to `SDMA0_UCODE_DATA`, then write the firmware version to `SDMA0_UCODE_ADDR`.
2. Un-halt: `SDMA0_F32_CNTL.HALT` = 0.
3. Context switching: `SDMA0_CNTL.AUTO_CTXSW_ENABLE` (bit 18) = 1 (for preemption between queues); when a time slice is
   configured (driver default 32, in units of 1K clock cycles), first write the same value to `SDMA0_PHASE0_QUANTUM`,
   `SDMA0_PHASE1_QUANTUM` and `SDMA0_PHASE2_QUANTUM`. Encoding: UNIT [3:0], VALUE [23:8], PREFER [30]; the slice is VALUE << UNIT
   (in 1K clocks). To encode n: while n > 0xFFFF, n = (n + 1) >> 1 and UNIT += 1; if UNIT would exceed 15, clamp to VALUE 0xFFFF,
   UNIT 15. Default 32 encodes as 0x2000. On SDMA 4.2.2 with firmware >= 14 write `SDMA0_PUB_DUMMY_REG2` = 1 (enables the
   utilisation counter); `SDMA0_UTCL1_TIMEOUT` = 0x00800080 (RD_XNACK_LIMIT [15:0] and WR_XNACK_LIMIT [31:16] = 0x80; a longer
   page-fault timeout avoids an interrupt storm).
4. For each engine:
   1. `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
   2. Resume the gfx queue (below), then the page queue if supported (8.3).
   3. `SDMA0_CNTL.UTC_L1_ENABLE` = 1; `SDMA0_F32_CNTL.HALT` = 0 (again, after the queues are set).
5. Power gating init (SDMA 4.1.x APUs, 13.1.2).
6. Ring tests (and IB tests).

On a VF the order differs: steps 1-3 are replaced by disabling context switching and halting the engines (stopping the gfx and
page queues first), step 4 runs without the un-halt, and context switching and un-halt (`F32_CNTL.HALT` = 0) are done after all
queues are set; there is no power-gating init.

Queue resume (gfx queue shown; the page queue uses the `PAGE_` registers):

1. `RB_CNTL`: RB_SIZE = log2(ring bytes / 4), RPTR_WRITEBACK_ENABLE = 1 (later step), RB_ENABLE = 0 for now.
2. `RB_RPTR`, `RB_RPTR_HI`, `RB_WPTR`, `RB_WPTR_HI` = 0.
3. `RB_RPTR_ADDR_HI` = high 32 bits and `RB_RPTR_ADDR_LO` = low 32 bits & ~3 of the read-pointer write-back address; set
   `RB_CNTL.RPTR_WRITEBACK_ENABLE` = 1.
4. `RB_BASE` = ring address >> 8, `RB_BASE_HI` = address >> 40.
5. `MINOR_PTR_UPDATE` = 1 (while the write pointer is set).
6. `DOORBELL.ENABLE` = 1 (with doorbell), `DOORBELL_OFFSET.OFFSET` = doorbell dword index.
7. Write the current write pointer (`RB_WPTR`, `RB_WPTR_HI`, byte units = dwords << 2); `MINOR_PTR_UPDATE` = 0.
8. `RB_WPTR_POLL_ADDR_LO/HI` = write-pointer poll address; `RB_WPTR_POLL_CNTL.F32_POLL_ENABLE` = 1 only on a VF (the hypervisor may
   ignore doorbells while the VF is not scheduled).
9. `RB_CNTL.RB_ENABLE` = 1; `IB_CNTL.IB_ENABLE` = 1.

Packets the kernel emits (dwords):

- IB: pad with NOPs so that the IB packet ends on an 8-dword boundary ((2 - wptr) & 7 NOPs), then INDIRECT with VMID, IB address low
  (32-byte aligned, & ~0x1F), high, length in dwords, CSA address low, high (0, 0).
- HDP flush: POLL_REGMEM as in 10.4.
- Fence: FENCE (address low, high, sequence low); for a 64-bit fence a second FENCE to address + 4 with the high half; then TRAP with
  INT_CONTEXT 0.
- Register write: SRBM_WRITE with BYTE_EN 0xF, register, value.
- Register wait: POLL_REGMEM on a register (FUNC equal, retry 0xFFF, interval 10).
- Pipeline sync: POLL_REGMEM on memory: the fence address, the last sequence, mask 0xFFFFFFFF, interval 4.
- NOP: with firmware that supports it, one burst NOP with COUNT = n - 1; otherwise n single NOPs. IBs are padded to a multiple of 8.
- Ring alignment mask 0xFF. Frame budget: HDP flush 6, invalidate 3, pipeline sync 6, VM flush (3 x register write + 6 x wait), three
  fences 10 each; IB 7 + 6.
- Ring test: write 0xCAFEDEAD to a write-back slot, submit WRITE_LINEAR of 0xDEADBEEF to it, poll the slot.

SDMA interrupts (client SDMA0 0x08, SDMA1 0x09, SDMA2 0x01, SDMA3 0x04, SDMA4 0x05, SDMA5 0x11, SDMA6 0x13, SDMA7 0x18 on Arcturus):

| Source ID | Meaning |
|---:|---|
| 217 | atomic return done |
| 218 | atomic timeout |
| 219 | IB preempted |
| 220 | ECC error |
| 221 | page fault |
| 222 | page null |
| 223 | XNACK |
| 224 | trap (fence) |
| 225 | semaphore incomplete |
| 226 | semaphore wait fail |
| 228 | SRAM ECC |
| 240 | preempt |
| 242 | VM hole |
| 243 | context empty |
| 244 | invalid doorbell |
| 245 | frozen |
| 246 | poll timeout |
| 247 | SRBM write |

Enable the trap with `SDMA0_CNTL.TRAP_ENABLE`. In the trap IV, ring_id 0 is the gfx queue; the page queue is ring_id 1 on SDMA 4.2.0
and 3 otherwise. Engine idle: `SDMA0_STATUS_REG.IDLE` on every engine.

#### 13.1.1 SDMA clock gating

- Medium grain: clear SOFT_OVERRIDE0-7 in `SDMA0_CLK_CTRL` (set them to disable).
- Light sleep: `SDMA0_POWER_CNTL.MEM_POWER_OVERRIDE` = 1 (enable) / 0.

#### 13.1.2 SDMA power gating (SDMA 4.1.x, Raven family and Renoir)

`SDMA0_POWER_CNTL.PG_CNTL_ENABLE` = 1, `SDMA0_CNTL.CTXEMPTY_INT_ENABLE` = 1, `SDMA0_POWER_CNTL` ON_OFF_CONDITION_HOLD_TIME and
ON_OFF_STATUS_DURATION_TIME = their register defaults. On APUs the SMU is asked to power SDMA up before init and down after fini.

#### 13.1.3 SDMA fini

Disable context switching (`AUTO_CTXSW_ENABLE` = 0), disable the queues (`RB_ENABLE` = 0, `IB_ENABLE` = 0), then halt
(`SDMA0_F32_CNTL.HALT` = 1).

### 13.2 Video

| Chip | Engine | Doc |
|---|---|---|
| Vega 10, Vega 12 | UVD 7.0 (decode + 2 encode rings) and VCE 4.0 (3 encode rings) | VideoCodecs.md |
| Vega 20 | UVD 7.2 x2 and VCE 4.1 | |
| Raven family | VCN 1.0 (decode, 2 encode rings, JPEG 1.0) | |
| Renoir family | VCN 2.2 with JPEG 2.0 | |
| Arcturus | VCN 2.5 x2 (decode and encode; no display output) | |
| Aldebaran | VCN 2.6 x2 | |

UVD 7 has a harvesting fuse `UVD_PG0_CC_UVD_HARVESTING.UVD_DISABLE` (bit 1) per instance. Under SR-IOV UVD and VCE expose 1 encode
ring (VCE) and 1 encode ring (UVD) instead of 3 and 2. The SR-IOV multimedia scheduler (MMSCH 1.0) initialises UVD/VCE on Vega 10 VFs
from a descriptor table the VF writes into memory (13.2a).

### 13.2a MMSCH 1.0 descriptor table (Vega 10 VF)

Source: Linux `mmsch_v1_0.h`, `uvd_v7_0.c` (`uvd_v7_0_sriov_start`, `_mmsch_start`), `vce_v4_0.c` (`vce_v4_0_sriov_start`,
`_mmsch_start`), the `uvd_7_0` and `vce_4_0` register headers.

Table layout (one buffer, little-endian dwords):

- Header, 8 dwords: version (1), header_size in dwords (8), VCE init status, UVD init status, VCE table offset, VCE table size, UVD
  table offset, UVD table size (offsets and sizes in dwords from the start of the buffer). The engine whose table is built first starts
  right after the header; the second starts at the end of the first.
- Commands: a header dword with the register dword offset in bits 27:0 and the command type in bits 31:28, followed by:

| Type | Name | Body |
|---|---|---|
| 0 | direct write | value |
| 2 | direct poll | mask, wait value (poll until (register & mask) = wait value) |
| 3 | direct read-modify-write | data, mask (in that order in memory) |
| 8 | indirect write | value; the header holds the register offset in bits 19:0 and an index space in bits 27:20 (not used by GFX9) |
| 0xF | end | none |

  For the read-modify-write, the masks the driver passes are the bits to keep (for example mask = ~DYN_CLOCK_MODE with data 0 to clear
  that bit, mask = ~STALL_ARB_UMC with data = STALL_ARB_UMC to set it), so the intended result is (old & mask) | data.
- Start: write the table's bus address to `VCE_MMSCH_VF_CTX_ADDR_LO/HI` (VCE dword 0x10CC/0x10CD), clear VF_CTX_VMID (bits 3:0) of
  `VCE_MMSCH_VF_VMID` (0x10CB; VMID 0), write the total size in dwords (header + VCE + UVD tables) to `VCE_MMSCH_VF_CTX_SIZE` (0x10CE),
  write 0 to `VCE_MMSCH_VF_MAILBOX_RESP` (0x10D3), zero the UVD encode-ring doorbell and write pointer, write 0x10000001 to
  `VCE_MMSCH_VF_MAILBOX_HOST` (0x10D2), then poll RESP until (RESP & 0x10000002) = 0x10000002, 1000 times 10 microseconds apart.

UVD 7.0 table, per unharvested instance (registers of that instance; `fw` = firmware size + 4 rounded up to a GPU page):

1. RMW `UVD_STATUS` mask 0xFFFFFFFF data 0x4.
2. Cache windows: PSP-loaded firmware: `UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW/HIGH` = the firmware's TMR address, `UVD_VCPU_CACHE_OFFSET0` =
   0 (instance 0's register), window offset 0; otherwise BAR = the UVD buffer address, OFFSET0 = 256 >> 3, window offset = fw.
   `UVD_VCPU_CACHE_SIZE0` = fw; `CACHE1_64BIT_BAR` = buffer + offset, `OFFSET1` = 1 << 21, `SIZE1` = 256 KiB (heap); `CACHE2_64BIT_BAR`
   = buffer + offset + 256 KiB, `OFFSET2` = 2 << 21, `SIZE2` = 200 KiB + 40 x 50 KiB (stack plus 40 sessions); `UVD_GP_SCRATCH4` = the
   maximum number of sessions.
3. RMW `UVD_CGC_CTRL` keep ~bit 0, data 0 (dynamic clock mode off); RMW `UVD_MASTINT_EN` keep ~bit 1, data 0; RMW `UVD_LMI_CTRL2`
   keep ~bit 8, data bit 8 (stall the UMC arbiter).
4. Write `UVD_SOFT_RESET` = 0x20EF (RBC, LBSI, LMI, VCPU, CSM, CXW, TAP, LMI_UMC); write `UVD_LMI_CTRL` = 0x302340 (write-clean timer
   0x40 and enable, request mode, data coherency, VCPU data coherency, bit 20); write `UVD_SOFT_RESET` = 0x8 (all but VCPU out of
   reset); write `UVD_VCPU_CNTL` = 0x200 (CLK_EN).
5. RMW `UVD_MASTINT_EN` keep ~0x6, data 0x6 (VCPU and SYS interrupts on); RMW `UVD_STATUS` keep ~0x4, data 0.
6. Write `UVD_RBC_RB_CNTL` = RB_BUFSZ (bits 4:0) = log2(ring bytes) | RB_NO_FETCH (bit 16); write `UVD_RB_BASE_LO/HI` = encode ring 0
   address, `UVD_RB_SIZE` = ring bytes / 4.
7. Write `UVD_SOFT_RESET` = 0 (boot the VCPU); RMW `UVD_LMI_CTRL2` keep ~bit 8, data 0; poll `UVD_STATUS` mask 0x2 value 0x2.
8. End command; UVD table size = dwords written.

VCE 4.0 table:

1. Write `VCE_RB_BASE_LO/HI` = ring 0 address, `VCE_RB_SIZE` = ring bytes / 4.
2. Write `VCE_LMI_CTRL` = 0x398000; RMW `VCE_LMI_CACHE_CTRL` keep ~bit 0, data 0; write `VCE_LMI_SWAP_CNTL`, `_SWAP_CNTL1` and
   `VCE_LMI_VM_CTRL` = 0.
3. Window 0: PSP-loaded: `VCE_LMI_VCPU_CACHE_40BIT_BAR0` = TMR address >> 8, `_64BIT_BAR0` = (TMR address >> 40) & 0xFF,
   `VCE_VCPU_CACHE_OFFSET0` = 0; otherwise the VCE buffer address the same way and OFFSET0 = 256 (bits 27:24 cleared). BAR1 and BAR2 =
   the VCE buffer address in the same two forms. `SIZE0` = 384 KiB; offset = 0 (PSP) or 256 + 384 KiB; `OFFSET1` = offset | 1 << 24,
   `SIZE1` = 64 KiB (stack); offset += 64 KiB; `OFFSET2` = offset | 2 << 24, `SIZE2` = 16 KiB x 16 handles + 52 KiB = 308 KiB.
4. RMW `VCE_LMI_CTRL2` keep ~bit 8, data 0; RMW `VCE_SYS_INT_EN` mask 0x8 data 0x8 (trap interrupt).
5. RMW `VCE_STATUS` mask JOB_BUSY (bit 0), data ~JOB_BUSY; RMW `VCE_VCPU_CNTL` keep ~0x200001, data CLK_EN (bit 0); RMW
   `VCE_SOFT_RESET` keep ~ECPU_SOFT_RESET (bit 0), data 0.
6. Poll `VCE_STATUS` mask 0x2 value 0x2 (firmware loaded); RMW `VCE_STATUS` keep ~bit 0, data 0 (clear busy). End command.

Note on step 5: with the (old & mask) | data reading, the first VCE_STATUS entry keeps bit 0 and sets every other bit, which is the
mirror image of the bare-metal start (which sets JOB_BUSY); either the MMSCH applies the two words the other way round for this entry
or the entry is ineffective. The bare-metal sequences are in [VideoCodecs.md](VideoCodecs.md). Settling this needs a Vega 10 VF
(section 19).

PSP register programming under SR-IOV (Linux `amdgpu_psp.c`, `psp_gfx_if.h`, `vega10_ih.c`, `vega20_ih.c`): a VF cannot write some
registers directly and asks the PSP with `GFX_CMD_ID_PROG_REG` (0x0B), whose command body is {register value u32, register ID u32}.
IDs: 0 = `IH_RB_CNTL`, 1 = `IH_RB_CNTL_RING1`, 2 = `IH_RB_CNTL_RING2`, 25 = `MMHUB MC_VM_MX_L1_TLB_CNTL`. The OSSSYS 4.x IH code uses it
for every `IH_RB_CNTL*` write on a VF (on Vega 20 class parts only when the host reports that IH registers are indirect), including
the WPTR_OVERFLOW_CLEAR 0-then-1 pulse.

### 13.3 ISP (Raven)

Raven family APUs have an image signal processor; the driver's fixed IP table gives it version 2.0.0 on Raven, Picasso and Raven2
(Linux `amdgpu_discovery.c`). Renoir reads its version from the on-chip discovery table (not available in any source), and its base
table places the ISP at segments 0x18000 and 0x0240B000 (4.2). No source read
describes its registers or programming model: Linux drives only ISP 4.1.x (`isp_v4_1_0.c`, `isp_v4_1_1.c`, later APUs) and has no
ISP 2.0 code, Mesa has none, and the Raven discovery images carry no ISP entry. It stays an open gap (section 19).

## 14. Interrupts

The IH ring model, the IV entry and the general enable/acknowledge rules are in AmdgpuCore.md section 14 (written for OSSSYS 6). GFX9
uses OSSSYS 4.x, programmed as follows. Source IDs per client are in [AmdgpuCore.IrqSources.md](AmdgpuCore.IrqSources.md).

### 14.1 IH 4.x versions and rings

Two variants:

- "Vega 10 IH": OSSSYS 4.0.0, 4.0.1, 4.1.0, 4.1.1 and 4.3.0 (Vega 10, Vega 12, Raven family, Renoir).
- "Vega 20 IH": OSSSYS 4.2.0, 4.2.1, 4.4.0, 4.4.2 and 4.4.5 (Vega 20, Arcturus, Aldebaran, GC 9.4.3 parts); adds the retry-fault CAM.

| Ring | Size | Use | Doorbell (dword index) |
|---|---|---|---|
| 0 | 256 KiB | all interrupts | ih << 1 |
| 1 | one page (4 KiB) | retry page faults (discrete chips only on the Vega 10 variant) | (ih + 1) << 1 |
| 2 | one page | self-interrupts / overflow of ring 1 (discrete only on the Vega 10 variant) | (ih + 2) << 1 |
| soft ring | 16 KiB | in memory only, for faults re-queued by software | |
| retry CAM (Vega 20 variant) | | | (ih + 3) << 1 |

On the Vega 20 variant, ring 2 is not created on OSSSYS 4.4.2 and 4.4.5, and APUs with OSSSYS 4.4.2 put rings 0 and 1 at MC
addresses instead of bus addresses. Only ring 0 has a write-back slot for its write pointer.

Register indices (OSSSYS segment 0). The two variants differ from ring 1 on:

| Register | OSSSYS 4.0 (Vega 10 variant) | OSSSYS 4.2 (Vega 20 variant) |
|---|---|---|
| IH_RB_CNTL / BASE / BASE_HI / RPTR / WPTR | 0x80 / 0x81 / 0x82 / 0x83 / 0x84 | same |
| IH_RB_WPTR_ADDR_HI / _LO | 0x85 / 0x86 | same |
| IH_DOORBELL_RPTR | 0x87 | same |
| IH_DOORBELL_RETRY_CAM | (none) | 0x88 |
| IH_RB_CNTL_RING1 / BASE / BASE_HI / RPTR / WPTR | 0x88 / 0x89 / 0x8A / 0x8B / 0x8C | 0x8C / 0x8D / 0x8E / 0x8F / 0x90 |
| IH_DOORBELL_RPTR_RING1 | 0x8F | 0x93 |
| IH_RB_CNTL_RING2 / BASE / BASE_HI / RPTR / WPTR | 0x90 / 0x91 / 0x92 / 0x93 / 0x94 | 0x98 / 0x99 / 0x9A / 0x9B / 0x9C |
| IH_DOORBELL_RPTR_RING2 | 0x97 | 0x9F |
| IH_CNTL | 0xC0 | 0xC0 |
| IH_RETRY_INT_CAM_CNTL | (none) | 0xE9 (Aldebaran and later 4.4.x: 0xEA) |
| IH_CHICKEN | 0x18C | 0x18C (Aldebaran and later 4.4.x: 0x18D) |
| IH_VMID_0_LUT / IH_VMID_0_LUT_MM | 0x00 / 0x10 | |

`IH_RB_CNTL` (and `IH_RB_CNTL_RING1/2`) fields:

| Field | Value |
|---|---|
| RB_ENABLE [0] | set in the enable step |
| RB_SIZE [5:1] | log2(ring bytes / 4) |
| RB_GPU_TS_ENABLE [7] | 1 when enabling |
| WPTR_WRITEBACK_ENABLE [8] | 1 |
| RB_FULL_DRAIN_ENABLE [9] | ring 1: 1 (drop retry faults when full) |
| WPTR_OVERFLOW_ENABLE [16] | 1 |
| ENABLE_INTR [17] (ring 0 only) | set in the enable step |
| MC_SNOOP [20] | 1 |
| RPTR_REARM [21] (ring 0) | 1 when MSI is enabled |
| MC_RO [22] | 0 |
| MC_VMID [27:24] | 0 |
| MC_SPACE [30:28] | 1 when the ring is in system memory addressed by bus address (GPA), 4 for an MC address |
| WPTR_OVERFLOW_CLEAR [31] | 1 (write-one pulse to clear an overflow) |

`IH_RB_WPTR`: RB_OVERFLOW bit 0, OFFSET from bit 2. `IH_RB_RPTR`: OFFSET from bit 2. `IH_DOORBELL_RPTR` (and the retry-CAM
doorbell register): OFFSET from bit 0, ENABLE bit 28. `IH_CHICKEN.MC_SPACE_GPA_ENABLE` is bit 4; `IH_RETRY_INT_CAM_CNTL.ENABLE`
is bit 16.

### 14.2 IH initialization

1. Disable all rings (14.3, last item).
2. NBIO interrupt control: `INTERRUPT_CNTL2` = dummy page bus address >> 8; `INTERRUPT_CNTL`: IH_DUMMY_RD_OVERRIDE = 0, IH_REQ_NONSNOOP_EN
   = 0 (snooped IH writes).
3. GPA mode: on Renoir (Vega 10 IH variant) when the rings use bus addresses set `IH_CHICKEN.MC_SPACE_GPA_ENABLE` = 1; the Vega 20 variant
   does it on OSSSYS 4.2.1 when firmware is loaded directly; Aldebaran's `IH_CHICKEN` is at OSSSYS index 0x18D.
4. For each ring present:
   1. `IH_RB_BASE` = ring address >> 8, `IH_RB_BASE_HI` = (address >> 40) & 0xFF.
   2. `IH_RB_CNTL` as above (RB_ENABLE = 0 for now). Under SR-IOV `IH_RB_CNTL` cannot be written by the VF; it is sent to the PSP
      (PSP "program register" command with the IH_RB_CNTL ID; ring 1 and 2 have their own IDs).
   3. Ring 0 only: `IH_RB_WPTR_ADDR_LO` = write-back address low, `IH_RB_WPTR_ADDR_HI` = high & 0xFFFF.
   4. `IH_RB_WPTR` = 0, `IH_RB_RPTR` = 0.
   5. `IH_DOORBELL_RPTR`: OFFSET = ring doorbell, ENABLE = 1 (with doorbells), else 0.
5. NBIO `BIF_IH_DOORBELL_RANGE` (not on a VF): OFFSET = IH doorbell << 1, SIZE = 6 (NBIO 6.1), 2 (NBIO 7.0) or 8 (NBIO 7.4).
6. Enable PCI bus mastering.
7. Vega 20 variant, always: `IH_DOORBELL_RETRY_CAM` = OFFSET (ih + 3) << 1 | ENABLE, then `IH_RETRY_INT_CAM_CNTL.ENABLE` = 1
   (OSSSYS 4.4.x uses the register at index 0xEA).
8. Enable: for each ring read its CNTL and set RB_ENABLE = 1 and RB_GPU_TS_ENABLE = 1. The Vega 20 variant then writes the value
   three times: once with WPTR_OVERFLOW_CLEAR = 0, once with it = 1 (clears any stale overflow), and a third time with it = 0 again
   and, on ring 0, ENABLE_INTR = 1. The Vega 10 variant writes once, with ENABLE_INTR = 1 on ring 0 (the field exists only in ring
   0's register). On a VF every CNTL write goes through the PSP. The Vega 20 variant also resets each ring's software overflow flag.
9. The in-memory soft ring is marked enabled.

### 14.3 Reading the ring

- The IV entry is 8 dwords (32 bytes):

  | Dword | Bits | Field |
  |---|---|---|
  | 0 | 7:0 | client ID |
  | 0 | 15:8 | source ID |
  | 0 | 23:16 | ring ID |
  | 0 | 27:24 | VMID |
  | 0 | 31 | VMID type (1 = MMHUB VMID) |
  | 1 | 31:0 | timestamp bits 31:0 |
  | 2 | 15:0 | timestamp bits 47:32 |
  | 2 | 31 | timestamp source |
  | 3 | 15:0 | PASID |
  | 3 | 23:16 | node ID (XGMI / partition) |
  | 4-7 | | source data 0-3 |

- Write pointer: from the write-back slot (ring 0) or the `IH_RB_WPTR*` register. If RB_OVERFLOW is set: re-read the register, report it,
  set the read pointer to (wptr + 32) & mask (skip the oldest entry, which may be overwritten), and pulse WPTR_OVERFLOW_CLEAR in the
  ring's CNTL.
- Read pointer update: through the ring's doorbell (32-bit write of the byte offset; the value is also stored in the ring's
  read-pointer slot in memory), or `IH_RB_RPTR` without doorbells. On a VF, after the doorbell write, up to 10 times: read
  `IH_RB_RPTR`; if it is below the ring size and differs from the new read pointer, write the doorbell again, otherwise stop.
- On the Vega 20 variant under SR-IOV, the RB_OVERFLOW bit is not cleared from the returned write pointer; the ring is marked
  overflowed in software instead.
- Self-interrupt: client IH (0x00), source 0, with ring ID 1 or 2 means "ring 1 / ring 2 has entries"; process that ring.
- Disable: for each ring clear RB_ENABLE (and ENABLE_INTR on ring 0), keep RB_GPU_TS_ENABLE = 1, then write `IH_RB_RPTR` = `IH_RB_WPTR`
  = 0; the driver waits 1 ms after disabling before reprogramming.

### 14.4 Graphics interrupt sources and enables

| Source | ID (client GRBM_CP 0x14) | Enable |
|---|---:|---|
| CP end-of-pipe (fence) | 181 | graphics: `CP_INT_CNTL_RING0.TIME_STAMP_INT_ENABLE`; compute pipe p of MEC1: `CP_ME1_PIPEp_INT_CNTL.TIME_STAMP_INT_ENABLE` |
| bad opcode | 183 | `OPCODE_ERROR_INT_ENABLE` in the same registers |
| privileged register access | 184 | `PRIV_REG_INT_ENABLE` |
| privileged instruction | 185 | `PRIV_INSTR_INT_ENABLE` (graphics ring register only) |
| CP ECC error | 197 | `CP_ECC_ERROR_INT_ENABLE` |
| FUE (firmware unrecoverable error) | 201 | |
| KIQ generic interrupt (via CPC_INT_STATUS) | 178 | |

Only MEC1 pipes are driven by the kernel; the KFD owns the others. Decoding the ring ID of a CP interrupt: ME = (ring_id & 0xC) >> 2,
pipe = ring_id & 3, queue = (ring_id & 0x70) >> 4. ME 0 is the graphics ring; ME 1 and 2 are the MECs.

Other sources used on GFX9: VMC/UTCL2 faults (9.7), SDMA (13.1), THM 9 thermal (source 0: temperature rose above `CG_THERMAL_INT`
DIG_THERM_INTH, 1: fell below DIG_THERM_INTL), SMUIO, UVD 7 / VCE 4 / VCN 1.0 (see AmdgpuCore.IrqSources.md), BIF mailbox (5.6),
DF ECC (9.7).

## 15. Power, clocks, thermal, reset

The SMU message interfaces (SMU 9 for Vega 10/12, SMU 11 for Vega 20 and Arcturus, SMU 10 for Raven, SMU 12 for Renoir, SMU 13.0.2 for
Aldebaran), DPM tables, fan control and GFXOFF protocol are in [FirmwarePspSmu.md](FirmwarePspSmu.md) and
[FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md). This section covers what the graphics, memory and SDMA blocks do.

### 15.1 Reference clock

The GPU timestamp counter (and the "xclk" reported to user space) runs at the SPLL reference clock from the VBIOS, except: MP1 10.0.x
(Raven family): reference clock / 4; MP1 12.0.x (Renoir family) and 13.0.6/13.0.12/13.0.14: fixed 100 MHz (10000 in 10 kHz units).

### 15.2 Clock gating

Per-chip clock-gating features (what the driver enables):

| Chip | Graphics | Others |
|---|---|---|
| Vega 10 | MGCG, MGLS, RLC LS, CP LS, 3D CGCG, 3D CGLS, CGCG, CGLS | BIF MGCG/LS, HDP LS, DRM MGCG/LS, ROM MGCG, DF MGCG, SDMA MGCG/LS, MC MGCG/LS |
| Vega 12, Vega 20 | MGCG, MGLS, CGCG, CGLS, 3D CGCG, 3D CGLS, CP LS | MC LS/MGCG, SDMA MGCG/LS, BIF MGCG/LS, HDP MGCG/LS, ROM MGCG, VCE MGCG, UVD MGCG |
| Raven | MGCG, MGLS, RLC LS, CP LS, 3D CGLS, CGCG, CGLS | BIF MGCG/LS, HDP MGCG/LS, DRM MGCG/LS, MC MGCG/LS, SDMA MGCG/LS, VCN MGCG |
| Picasso | MGCG, MGLS, CP LS, 3D CGLS, CGCG, CGLS | BIF LS, HDP LS, MC MGCG/LS, SDMA MGCG/LS, VCN MGCG |
| Raven2 | MGCG, MGLS, CP LS, 3D CGCG, 3D CGLS, CGCG, CGLS | BIF LS, HDP LS, MC MGCG/LS, SDMA MGCG/LS, VCN MGCG |
| Renoir family | MGCG, MGLS, 3D CGCG, 3D CGLS, CGCG, CGLS, CP LS | MC MGCG/LS, SDMA MGCG/LS, BIF LS, HDP LS, VCN MGCG, JPEG MGCG, IH CG, ATHUB LS/MGCG, DF MGCG |
| Arcturus | MGCG, MGLS, CGCG, CGLS, CP LS | HDP MGCG/LS, SDMA MGCG/LS, MC MGCG/LS, IH CG, VCN MGCG, JPEG MGCG |
| Aldebaran | MGCG, MGLS, CP LS | HDP LS, SDMA MGCG/LS, IH CG, VCN MGCG, JPEG MGCG |

Power-gating features: Vega 10/12/20 none (except what the SMU does on its own); Raven family SDMA and VCN (plus GFX PG, CP PG and the
RLC-SMU handshake when GFXOFF is enabled, 15.5); Renoir SDMA, VCN, JPEG, VCN DPG (plus the GFXOFF set); Arcturus VCN and VCN DPG;
Aldebaran VCN DPG.

Graphics clock-gating sequences (all inside RLC safe mode, 6.3; skipped on a VF; enable in the order MGCG, 3D CGCG, CGCG; disable in
the reverse order):

- **MGCG enable**: in `RLC_CGTT_MGCG_OVERRIDE` clear CPF_CGTT_SCLK_OVERRIDE (not on GC 9.2.1), GRBM_CGTT_SCLK_OVERRIDE,
  GFXIP_MGCG_OVERRIDE and GFXIP_MGLS_OVERRIDE, and set RLC_CGTT_SCLK_OVERRIDE (the RLC's own clock stays ungated; the source notes this
  is meant for Vega 10 and Raven but applies it to every GC 9 part). If MGLS is supported: `RLC_MEM_SLP_CNTL.RLC_MEM_LS_EN` = 1 (when RLC LS
  is supported) and
  `CP_MEM_SLP_CNTL.CP_MEM_LS_EN` = 1 (when CP LS is supported).
  **MGCG disable**: set all those override bits and clear the two LS enables.
- **3D CGCG** (only with a graphics ring): clear `RLC_CGTT_MGCG_OVERRIDE.GFXIP_GFX3D_CG_OVERRIDE`; `RLC_CGCG_CGLS_CTRL_3D`:
  CGCG_GFX_IDLE_THRESHOLD = 0x36 and CGCG_EN = 1 (if 3D CGCG), plus CGLS_REP_COMPANSAT_DELAY = 0xF and CGLS_EN = 1 (if 3D CGLS);
  `CP_RB_WPTR_POLL_CNTL`: POLL_FREQUENCY = 0x100, IDLE_POLL_COUNT = 0x90. Disable: clear CGCG_EN and CGLS_EN of the 3D register.
- **CGCG**: clear GFXIP_CGCG_OVERRIDE; GFXIP_CGLS_OVERRIDE = 0 if CGLS is supported, else 1. `RLC_CGCG_CGLS_CTRL`: CGCG_GFX_IDLE_THRESHOLD
  = 0x2000 on GC 9.4.1, 0x36 otherwise, CGCG_EN = 1; with CGLS also CGLS_REP_COMPANSAT_DELAY = 0xF and CGLS_EN = 1. Same
  `CP_RB_WPTR_POLL_CNTL` write. Disable: clear CGCG_EN and CGLS_EN.
- MMHUB: 9.10. SDMA: 13.1.1.
- NBIO 6.1 medium grain: in `CPM_CONTROL` (SMN 0x11180460) set (enable) or clear bits 0 LCLK_DYN_GATE_ENABLE, 1
  TXCLK_DYN_GATE_ENABLE, 2 TXCLK_PERM_GATE_ENABLE, 5 TXCLK_LCNT_GATE_ENABLE, 6 TXCLK_REGS_GATE_ENABLE, 7 TXCLK_PRBS_GATE_ENABLE and
  8 REFCLK_REGS_GATE_ENABLE. NBIO 6.1 light sleep: in `PCIE_CNTL2` (SMN 0x11180070) bits 16 SLV_MEM_LS_EN, 18 MST_MEM_LS_EN and 19
  REPLAY_MEM_LS_EN. Write back only when the value changed.
- HDP light sleep (register `HDP_MEM_POWER_LS` / `HDP_MEM_POWER_CTRL`, both HDP segment 0 index 0xD4):
  - HDP 4.0.0, 4.0.1, 4.1.0, 4.1.1 (Vega 10/12, Raven family): `HDP_MEM_POWER_LS.LS_ENABLE` (bit 0) = enable.
  - Other HDP 4.x (Vega 20, Renoir, Arcturus, Aldebaran): in `HDP_MEM_POWER_CTRL` set or clear together bits 0
    IPH_MEM_POWER_CTRL_EN, 1 IPH_MEM_POWER_LS_EN, 16 RC_MEM_POWER_CTRL_EN and 17 RC_MEM_POWER_LS_EN.
  Only when the chip's clock-gating flags include HDP LS.

### 15.3 Graphics power gating (Raven family, Renoir)

Initialisation (when any of GFX PG, static/dynamic per-CU PG is enabled):

1. `CP_RB_WPTR_POLL_CNTL.IDLE_POLL_COUNT` = 0x60.
2. `RLC_PG_DELAY` = POWER_UP_DELAY 0x10 | POWER_DOWN_DELAY 0x10 | CMD_PROPAGATE_DELAY 0x10 | MEM_SLEEP_DELAY 0x40.
3. `RLC_PG_DELAY_2.SERDES_CMD_DELAY` = 4.
4. `RLC_PG_DELAY_3.CGCG_ACTIVE_BEFORE_CGPG` = 0xFF.
5. `RLC_AUTO_PG_CTRL.GRBM_REG_SAVE_GFX_IDLE_THRESHOLD` = 0x55F0.
6. Except on GC 9.3.0: let the RLC control CGPG: `PWR_MISC_CNTL_STATUS.PWR_GFX_RLC_CGPG_EN` = 1, then PWR_GFXOFF_STATUS = 2.

Runtime (GC 9.1.0, 9.2.2, 9.3.0), when power gating is turned on or off:

1. When ungating: disable GFXOFF immediately (synchronously) first.
2. `RLC_PG_CNTL.SMU_CLK_SLOWDOWN_ON_PU_ENABLE` and `SMU_CLK_SLOWDOWN_ON_PD_ENABLE` = enable, when the RLC-SMU handshake is supported.
3. `RLC_PG_CNTL.CP_PG_DISABLE` = !enable, when CP PG is supported.
4. GFX PG (in safe mode): `RLC_PG_CNTL.GFX_POWER_GATING_ENABLE` = enable; `GFX_PIPELINE_PG_ENABLE` = enable if pipeline PG is supported (a
   read of `DB_RENDER_CONTROL` follows the disable, to wake the pipeline).
5. Static per-CU PG: `RLC_PG_CNTL.STATIC_PER_CU_PG_ENABLE`; dynamic per-CU PG: `DYN_PER_CU_PG_ENABLE`.
6. When gating: re-allow GFXOFF.

GC 9.2.1 (Vega 12) only toggles GFXOFF through the SMU.

Load balancing per watt (LBPW), GC 9.1.0/9.2.2 values (GC 9.4.0 in parentheses where different):

| Register | Value |
|---|---|
| `RLC_LB_THR_CONFIG_1` | 0x0000007F |
| `RLC_LB_THR_CONFIG_2` | 0x0333A5A7 (0x033388F8) |
| `RLC_LB_THR_CONFIG_3` | 0x00000077 |
| `RLC_LB_THR_CONFIG_4` | 0x02FA4030 (0x02FA2710): bits 7:0 = 0x30, 15:8 = 0x40, 31:16 = 0x2FA (0x10, 0x27, 0x2FA) |
| `RLC_LB_CNTR_INIT` | 0 |
| `RLC_LB_CNTR_MAX` | 0x500 (0x800) |
| `RLC_LB_INIT_CU_MASK` | 0xFFFFFFFF (with broadcast) |
| `RLC_LB_PARAMS` | FIFO_SAMPLES 3, PG_IDLE_SAMPLES 0x10, PG_IDLE_SAMPLE_INTERVAL 0x33F |
| `RLC_GPM_GENERAL_7` | keep bits 15:0, bits 31:16 = 0x00C0 |
| `RLC_LB_CNTL` | LB_CNT_SPIM_ACTIVE 1, CU_MASK_USED_OFF_HYST 0x09, RESERVED 0x80000 |
| always-on CU masks | 11.8 (`RLC_PG_ALWAYS_ON_CU_MASK` = first 2 CUs per SH, `RLC_LB_ALWAYS_ACTIVE_CU_MASK` = first 4/8/12) |

Enable or disable with `RLC_LB_CNTL.LOAD_BALANCE_ENABLE`.

### 15.4 Aldebaran specifics

Source: Linux `gfx_v9_4_2.c` and the `gc_9_4_2` register headers (GC segment 0 indices).

- **Power brake** (bare metal, after CP resume): with full broadcast in `GRBM_GFX_INDEX`, write `GC_THROTTLE_CTRL` (0x129B) =
  PATTERN_MODE (bit 3) 1, other fields 0; `GC_THROTTLE_CTRL1` (0x1292) = PWRBRK_STALL_EN (bit 20) 1; then through the GC CAC indirect
  pair write `PWRBRK_STALL_PATTERN_CTRL` (indirect index 0x143) = PWRBRK_END_STEP (bits 19:15) 0x12 (`GC_CAC_IND_INDEX` 0x129C =
  0x143, `GC_CAC_IND_DATA` 0x129D = value).
- **SQ config**: with MEC firmware 98 or newer, set `SQ_CONFIG1` (0x37A) DISABLE_XNACK_CHECK_IN_RETRY_DISABLE (bit 12).
- **SQ watchdog** (enabled at late init after the EDC initialisation): `SQ_TIMEOUT_CONFIG` (0x30B) = PERIOD_SEL (bits 5:0) |
  TIMEOUT_FATAL_DISABLE (bit 6), written once per SE (SE selected, SH and instance broadcast). With TIMEOUT_FATAL_DISABLE = 1 the
  watchdog only reports and PERIOD_SEL must be 1 to 0x23 (0x23 is used if out of range); with it 0 a timeout is fatal (a RAS event).
  Reporting: for every SE, SH and CU, select it in `GRBM_GFX_INDEX` and read `SQ_TIMEOUT_STATUS` (0x30C); if it is non-zero, the driver
  walks i = 0 to 31 and, for each i where (i << 1) & status is non-zero, takes SIMD = i / waves-per-SIMD and wave = i mod waves-per-SIMD
  and dumps that wave; it writes 0 to the status of every CU it visits, non-zero or not, to clear it. The `gc_9_4_2` (and
  `gc_9_4_3`) header gives the register a single field, WAVE_TIMEOUT, bits 31:0, which suggests one bit per wave slot; the driver's
  test (i << 1) & status does not look at single bits, so which bit belongs to which SIMD and wave is not settled by any source (see
  section 19).
- **Wave register reads** for that dump: write `SQ_IND_INDEX` (0x378; through the RLC path under SR-IOV) = WAVE_ID (bits 3:0) | SIMD_ID
  (bits 5:4) | FORCE_READ (bit 13) | INDEX (bits 31:16) = the wave register, then read `SQ_IND_DATA` (0x379). Other fields: THREAD_ID
  11:6, AUTO_INCR 12, READ_TIMEOUT 14, UNINDEXED 15. Wave register indices: STATUS 0x12, IB_STS 0x17, PC_LO/HI 0x18/0x19, INST_DW0/1
  0x1A/0x1B, EXEC_LO/HI 0x27E/0x27F.
- **Debug traps**: for each KFD VMID, `SPI_GDBG_PER_VMID_CNTL` (selected through `GRBM_GFX_CNTL`) = TRAP_EN 1, EXCP_EN 0, EXCP_REPLACE 0;
  `SPI_GDBG_TRAP_DATA0/1` = 0. Older GC 9: `SPI_GDBG_TRAP_CONFIG` = VMID_SEL mask of KFD VMIDs | TRAP_EN; `SPI_GDBG_TRAP_MASK`,
  `SPI_GDBG_TRAP_DATA0/1` = 0.
- **EDC/GPR initialisation**: at late init, when RAS is supported for GFX, compute shaders write every VGPR, SGPR and LDS location once
  so that the ECC state starts clean. The full procedure for all GC 9 RAS parts is in 15.8.

### 15.5 GFXOFF

GFXOFF powers the whole graphics core down when idle. The driver uses it on the Raven family and Renoir, and lets the SMU handle it on
Vega 12; on the other GC 9 chips GFXOFF is not part of the power-gating set. What the SMU interfaces show for those (Linux
`powerplay`, `swsmu`):

| Chip | SMU interface | Driver use |
|---|---|---|
| Vega 10 (SMU 9) | no GFXOFF feature bit or message in `vega10_ppsmc.h` | none |
| Vega 12 (SMU 9, `vega12_ppsmc.h`) | feature bit 26 (FEATURE_GFXOFF_BIT), messages AllowGfxOff 0x51 / DisallowGfxOff 0x52 | sent only when the GFXOFF feature mask is set |
| Vega 20 (SMU 11.0.2) | the same feature bit 26 and messages 0x51 / 0x52 | the powerplay code names the feature and marks it driver-controlled, but never allows it; GC 9.4.0 has no GFXOFF in its power-gating flags |
| Arcturus (SMU 11.0.2) | no GFXOFF feature in its interface | none (no graphics pipe) |
| Aldebaran (SMU 13.0.2) | messages EnterGfxoff 0x36 / ExitGfxoff 0x37 | mapped but never sent |

So the Vega 20 and Aldebaran firmware interfaces define GFXOFF control, but whether the firmware honours it on those chips has never
been exercised by a driver (section 19).
Requirements and quirks on GC 9.1.0/9.2.2: see 8.3 (RLC firmware), and these boards always have GFXOFF disabled (PCI vendor:device,
subsystem vendor:device, revision):

| Device | Subsystem | Revision |
|---|---|---|
| 1002:15DD | 1002:15DD | 0xC8 |
| 1002:15DD | 103C:83E7 | 0xD3 |
| 1002:15DD | 1002:15DD | 0xC6 (VBIOS 113-RAVEN-114) |
| 1002:69AF | 106B:019A | 0xC0 (MacBook Pro 15" 2019, Vega 20 graphics = Vega 12 die) |
| 1002:15D8 | 17AA:318F | any |
| 1002:15D8 | 19E5:3E14 | 0xC2 |
| 1002:15DD | 103C:8464 | 0xD6 |

When GFXOFF is allowed on GC 9.1.0/9.2.2/9.3.0, the driver adds GFX PG, CP PG and the RLC-SMU handshake to the power-gating set. While
GFXOFF is active, register accesses to GC fail; disable GFXOFF before touching GC registers from the CPU:

- Raven family (SMU 10): send the "disable GFXOFF" message, then poll `PWR_MISC_CNTL_STATUS.PWR_GFXOFF_STATUS` (bits 2:1, PWR
  segment 0 index 0x183) every 1 ms until it reads 2. The driver has no timeout on this poll.
- Renoir family (SMU 12): send the "disallow GFXOFF" message, then poll `SMUIO_GFX_MISC_CNTL.PWR_GFXOFF_STATUS` (bits 2:1, SMUIO
  12.0 segment 0 index 0xC8) every 1 ms until it reads 2, giving up after 500 ms.

PWR_GFXOFF_STATUS encoding: 0 = in GFXOFF (graphics powered down), 1 = leaving GFXOFF, 2 = not in GFXOFF (graphics on), 3 =
entering GFXOFF.

### 15.6 Reset

Reset method chosen automatically (unless forced by option; a GPU attached to the CPU over XGMI always uses mode 2):

| MP1 version (chips) | Method |
|---|---|
| 10.0.x (Raven family), 12.0.x (Renoir family) | mode 2 (SMU resets the graphics and multimedia blocks, not the memory controller) |
| 9.0.0 (Vega 10/12), 11.0.2 (Vega 20, Arcturus) | BACO (bus active, chip off) if the SMU supports it; on Vega 20 only with PSP sOS >= 0x80067, and not with RAS enabled when the SMU firmware is <= 0x283400; otherwise mode 1 |
| 13.0.2 (Aldebaran) | mode 2 when attached to the CPU, otherwise mode 1 |
| others | mode 1 (PSP whole-chip reset) |

- Original Raven has no working full ASIC reset, so the request is dropped on some Raven-family parts. The driver flags device
  0x15DD as "Raven", device 0x15D8 as "Picasso", and any part with PCI revision >= 8 additionally as "Raven2". The result:
  - device 0x15DD (Raven and Raven2 on that ID): the ASIC reset is never performed (returns success without resetting);
  - device 0x15D8 with revision < 8 (Picasso): reset normally;
  - device 0x15D8 with revision >= 8 (Raven2-class parts on the Picasso ID): reset only when resuming from an aborted suspend to
    RAM (S3 entered, but the system came back without the firmware resume path), otherwise dropped.
  A hang on a part whose reset is dropped therefore needs a reboot.
- Aborted S3: common resume (7.1) resets the ASIC first whenever an S3 suspend was entered and the resume did not come through
  firmware, then reinitialises.
- BACO reset on a chip with RAS: disable the NBIO doorbell interrupt during the reset and re-enable it after BACO exit.
- Reset on init: needed when the GMC reports it (APU carve-out changed), when the PSP TOS must be reloaded, or, in pass-through mode on
  discrete chips, when `MP0_SMN_C2PMSG_81` is non-zero (the PSP secure OS is already running from a previous owner).
- Mode 1 and mode 2 sequences, BACO enter/exit and the recovery steps: AmdgpuCore.md section 15 and FirmwarePspSmu.md.
- Soft reset of the graphics core (used for a hung CP before a full reset): read `GRBM_STATUS`; if any of PA, SC, BCI, SX, TA, VGT, DB,
  CB, GDS, SPI, IA, IA_NO_DMA is busy request SOFT_RESET_CP and SOFT_RESET_GFX; if CP or CP_COHERENCY is busy request SOFT_RESET_CP; if
  `GRBM_STATUS2.RLC_BUSY` request SOFT_RESET_RLC. Then stop the RLC, halt the CP, set the bits in `GRBM_SOFT_RESET`, read it back, wait
  50 us, clear the bits, read back, wait 50 us. RLC-only reset: SOFT_RESET_RLC 1, 50 us, 0, 50 us.

### 15.7 Thermal

THM 9 (Vega 10/12) and THM 11 (Vega 20, Arcturus) raise source 0/1 on temperature thresholds programmed in `CG_THERMAL_INT`
(DIG_THERM_INTH / DIG_THERM_INTL); the current temperature comes from the THM status register or the SMU metrics table (register names
per THM version in FirmwarePspSmu.md 5.5). Fan control and thresholds: FirmwarePspSmu.md 15.4-15.5.

### 15.8 GFX RAS: EDC initialisation, error counters, fault cleaner

Source: Linux `gfx_v9_0.c` (`gfx_v9_0_ecc_late_init`, `_do_edc_gds_workarounds`, `_do_edc_gpr_workarounds`, the EDC counter tables
and query), `gfx_v9_4.c` (Arcturus), `gfx_v9_4_2.c` (Aldebaran), `gfx_v9_4_3.c`. Applies to Vega 20, Arcturus and Aldebaran when RAS
is enabled for the GFX block (the other chips have no GFX RAS). The register and field lists of every counter are generated into
[Vega.Ras.md](Vega.Ras.md).

**GDS clear** (cold boot only, not on resume, when the chip has GDS): write `GDS_VMID0_BASE` = 0 and `GDS_VMID0_SIZE` = GDS size, then
on compute ring 0 emit DMA_DATA (count 5) with CP_SYNC, DST_SEL 1 (GDS), SRC_SEL 2 (immediate data, value 0), ENGINE 0, addresses 0,
and the byte count = GDS size with RAW_WAIT; wait until the ring's read pointer reaches the write pointer; write `GDS_VMID0_SIZE` = 0.
The CP firmware of several boards does not update the read pointer when this runs during resume, hence cold boot only.

**GPR initialisation, GC 9.4.0 and 9.4.1** (skipped when compute ring 0 is not ready). One IB holds three dispatches followed by the two
shaders (each 256-byte aligned). Each dispatch: SET_SH_REG of the register list below (only the first SEs + 6 entries: the six fixed
registers and one STATIC_THREAD_MGMT per SE), SET_SH_REG `COMPUTE_PGM_LO/HI` = shader address >> 8, DISPATCH_DIRECT (x, 1, 1, initiator
COMPUTE_SHADER_EN), then EVENT_WRITE type 7 index 4 (CS partial flush). N = SEs x CUs per SH x SHs per SE.

| Dispatch | Shader | NUM_THREAD X/Y/Z | PGM_RSRC1 | PGM_RSRC2 | STATIC_THREAD_MGMT_SEn | x |
|---|---|---|---|---|---|---|
| VGPR | VGPR shader (38 dwords; Arcturus 548) | 64 / 4 / 1 | 0x3F (Arcturus 0xBF) | 0x400000 (64 KiB LDS) | 0xFFFFFFFF | 2 N |
| SGPR 1 | SGPR shader (14 dwords) | 64 / 8 / 1 | 0x240 (80 SGPRs) | 0 | 0x000000FF | N / 2 x 5 |
| SGPR 2 | same shader | 64 / 8 / 1 | 0x240 | 0 | 0x0000FF00 | N / 2 x 5 |

`COMPUTE_RESOURCE_LIMITS` = 0 in all three. What the shaders do (disassembled for this document from the binary arrays in
`gfx_v9_0.c`; the binaries are not reproduced): the VGPR shader zeroes v0-v255 through VGPR indexing, eight registers per loop step
from 248 down, then each wave zeroes its share of LDS with 64-bit pair stores (the lane address is lane x 8 plus a per-wave offset from
the hardware wave ID); the Arcturus variant first writes 0 to all 256 accumulation registers (a0-a255). The SGPR shader zeroes the
SGPRs five at a time with relative moves, counting m0 down from 95.

**GPR initialisation, GC 9.4.2 (Aldebaran)**. Skipped during a GPU reset. A write-back buffer of 1 + SEs x 16 x 4 x 10 dwords (one per
possible SE, CU, SIMD, wave slot) is used to make sure every SIMD gets waves. `run_shader` is as above plus SET_SH_REG
`COMPUTE_USER_DATA_0..2` = write-back address low, high and a pattern, and dispatches x workgroups. Each shader computes its slot =
SE (HW_ID bits 15:13) x 640 + CU (bits 11:8) x 40 + SIMD (bits 5:4) x 10 + wave (bits 3:0), stores the pattern at dword slot + 1, spins
(with s_sleep) until dword 0 holds 0xDEADBEAF, then increments the pattern, stores it, waits on a barrier and zeroes its registers.
C = number of active CUs.

| Step | Shader | Ring | NUM_THREAD Y | PGM_RSRC1 / RSRC2 / RSRC3 | x | Wait for |
|---|---|---|---|---|---|---|
| 1 | 112-SGPR (133 dwords): zeroes m0, VCC, flat_scratch, xnack_mask, exec and s8-s101 (the 96- and 64-SGPR variants: s8-s89, s8-s57) | compute 0 | 8 | 0x340 / 0x6 / 0 | C | waves 0-1 of every SIMD (mask 0b11): C x 4 x 2 slots holding pattern 1 |
| 2 | 96-SGPR (121 dwords) | compute 1 | 12 | 0x2C0 / 0x6 / 0 | 2 C | waves 2-7 (mask 0b11111100): C x 4 x 6 slots holding 5 |
| - | write 0xDEADBEAF to dword 0, wait for both fences | | | | | |
| 3 | 64-SGPR (89 dwords) | compute 0 | 16 | 0x1C0 / 0x6 / 0 | C | waves 0-3 (mask 0b1111): C x 4 x 4 slots holding 0xA; then release |
| 4 | VGPR (565 dwords): reports its slot, waits on a barrier, zeroes a0-a255, v0-v255 and the LDS | compute 0 | 4 | 0xBF / 0x400006 / 0x3F (accumulation offset 256) | C | wave 0 (mask 0b1): C x 4 slots |

All use NUM_THREAD_X 64, Z 1, RESOURCE_LIMITS 0 and STATIC_THREAD_MGMT_SEn = 0xFFFFFFFF. The wait polls the buffer up to 2000 times
1 ms apart; if not all waves report, the driver logs the slot map and releases the waves anyway.

**Fault cleaner** (Aldebaran and GC 9.4.3/9.4.4/9.5.0; requested by the KFD to clear fault state; refused when kernel queues are
disabled): a 6-dword shader that counts s0 down from 0x1000 and ends, dispatched on each XCC's first compute ring with x = C x 4 x 10
(one wave per slot), NUM_THREAD 64 / 1 / 1, pattern 0xA. Registers on Aldebaran: PGM_RSRC1 0xAF0000, RSRC2 0xC8, RSRC3 0xEA4FAC; on
GC 9.4.3+: RSRC1 0xAF0000, RSRC2 0xC0, RSRC3 0, and four STATIC_THREAD_MGMT registers.

**Counter query, Vega 20 / Arcturus / Aldebaran.** For each counter register, each SE j and each instance k listed for it in
Vega.Ras.md: select SE j, SH 0, instance k in `GRBM_GFX_INDEX`, read the register, and for every SEC/DED (or SED) field of that register
add the field value to the correctable/uncorrectable total; restore full broadcast (0xE0000000). Then read the UTC (VML2, walker,
UTCL2, ATC L2) counters through their index/count register pairs, and on Aldebaran the error-status registers. The counters clear on
read (Vega 20, Arcturus); Aldebaran clears them by writing 0 (the procedure per chip is in Vega.Ras.md). MMHUB counters are in the
same companion; UMC in 9.8, XGMI in 9.2, PCIE_BIF in 7.1a.

## 16. Quirks and workarounds

| Quirk | Chips | Handling |
|---|---|---|
| UTCL2 returns stale data for GFXHUB register reads | GC < 9.4.2 | dummy read of the invalidation request and fault status registers (9.6, 9.7) |
| Invalidation semaphore needed on MMHUB | all except VF, original Picasso, 9.4.2+ | acquire/release `VM_INVALIDATE_ENG*_SEM` around MMIO and ring flushes |
| System aperture cannot reach the last 256 KiB of VRAM | Raven2, Renoir, Green Sardine | program HIGH_ADDR one unit higher (9.5) |
| XGMI hive needs an extra heavyweight flush | Vega 20 in a hive of more than one node | issue a type-2 flush before every requested flush (per-VMID and PASID) |
| GDS ordered-append deadlock with 5+ pipes | GFX9 | write `GDS_COMPUTE_MAX_WAVE_ID` before such IBs (10.7) |
| MMHUB power gating unstable | Picasso | not enabled |
| GFXOFF unstable on some boards | see 15.5 | GFXOFF disabled |
| Old Raven RLC firmware | Raven (not kicker) < 531 | GFXOFF disabled |
| Raven "kicker" silicon | Raven with SMU >= 0x41E2B | use `raven_kicker_rlc.bin` |
| Picasso AM4 boards | 15D8 rev 0xC8-0xCF, 0xD8-0xDF | use `picasso_rlc_am4.bin` |
| No full ASIC reset | device 0x15DD; 0x15D8 with revision >= 8 except on aborted S3 | 15.6 |
| KIQ hangs after unload/rebind or mode-2 reset | all, APUs for mode 2 | KIQ fini sequence before unload (10.6) |
| CPC keeps polling write-back after teardown under SR-IOV | VF | clear `CP_PQ_WPTR_POLL_CNTL.EN` in fini |
| SDMA doorbells may be dropped while a VF is descheduled | VF | enable `RB_WPTR_POLL_CNTL.F32_POLL_ENABLE` |
| NBIF can hang on RAS recovery during BACO | Vega 20 etc. with RAS | disable the doorbell interrupt around BACO |
| Legacy VGA writes into VRAM | discrete | `VGA_HDP_CONTROL.VGA_MEMORY_DISABLE` = 1 at GMC init |
| Old CP firmware lacks combined write-then-wait | 8.3 | emit write + wait separately |
| Hardware bugs visible to user mode | 11.9 | user-mode drivers apply workarounds |
| Renoir golden settings | 9.3.0 | do not apply the common GC 9 golden table |
| Vega 10 VF cannot read memory width | Vega 10 VF | assume 2048 bits |
| DCN 1.0 loses `DCHUBBUB_SDPIF_MMIO_CNTRL_0` over S3 | Raven family | save/restore (9.9) |
| Debug: RLC debug microcode | any (only with a driver debug build option) | `RLC_GPM_GENERAL_6` = 0x108 identifies a debug RLC build; it expects `RLC_GPM_TIMER_INT_3` = 0x9C4 and `RLC_GPM_GENERAL_12` = 0x100 |

## 17. Kernel-to-user interface

The ioctl interface is common to all amdgpu chips and is described in [AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md) (device info,
memory info, buffer objects, VM mapping, command submission, fences, contexts) and the KFD interface for compute queues.
GFX9-specific values:

- Device info family: 141 (AI) for Vega 10/12/20, Arcturus, Aldebaran and GC 9.4.3; 142 (RV) for the Raven and Renoir families. The
  external revision of 1.2 selects the chip.
- `gb_addr_config` in device info is the value of 5.3; user mode derives pipes, banks, SEs, RBs per SE and max compressed fragments
  from it.
- Registers readable through the read-register query (all others are refused): `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3`,
  `SDMA0_STATUS_REG`, `SDMA1_STATUS_REG`, `CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`,
  `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `GB_ADDR_CONFIG`, `DB_DEBUG2` (the last two from cache).
- Hardware IP rings exposed: GFX 1 (none on Arcturus/Aldebaran), COMPUTE up to 8, DMA = SDMA engines (page queues are kernel-only), UVD
  and VCE or VCN/JPEG per 13.2.
- Firmware versions are queryable per engine (ME, PFP, CE, MEC, MEC2, RLC, RLC save/restore lists, SDMA, SOS, ASD, TA, SMC, UVD/VCE/VCN).
- Shader apertures for KFD processes: shared 0x2000000000000000, private 0x1000000000000000 (9.1); the KFD sets `SH_MEM_BASES` to
  0x60006000 for its VMIDs at init and per process later.
- The CU bitmap reported to user space is [SE][SH] with the Arcturus remap of 11.8; the always-on CU mask is reported as well.
- GDS, GWS and OA sizes: 11.8.


## 18. Implementation checklist

1. Identify the chip (1.1, 1.2) and its IP versions and register bases (1.3, 4.2); for Renoir parse the IP discovery table and check
   it against the expected Renoir bases of 4.2.
2. Map BAR5 (registers) and BAR2 (doorbells); size VRAM (9.1); reserve the VBIOS frame buffer (9.9).
3. NBIO common init: HDP remap, doorbell aperture, SDMA doorbell ranges (7.1; NBIO 7.4 registers and PCIE_BIF RAS in 7.1a).
4. GMC: golden registers, VGA disable, HDP init, fault defaults, VMID 0 flush, GART enable on GFXHUB then MMHUB(s) (7.2, 9.5; MMHUB
   1.7 differences for Aldebaran in 9.5).
5. IH: rings, NBIO IH doorbell range, enable (14.2); on a VF write `IH_RB_CNTL*` through PSP PROG_REG (13.2a).
6. PSP: start (discrete) and load the SMU image, then every engine image in order (8.2). Start the SMU (FirmwarePspSmu.md).
7. GFX: cleaner shader (10.10, only with the firmware versions listed there), golden registers, constants (SH_MEM per VMID, RB/CU
   masks), TCP hash, RLC resume (CSB, SRM list on RLC v2.1, power gating, LBPW), CP resume (KIQ on MEC2 pipe 1 queue 0, graphics ring +
   preamble, kernel compute queues on MEC1), ring tests, interrupts (7.5-7.9, 10.1). On a VF route the RLCG-protected writes (6.2).
8. SDMA: golden registers, un-halt, context switch, gfx and page queues, UTC L1, ring tests (13.1).
9. Video: bare metal per VideoCodecs.md; on a Vega 10 VF build the MMSCH table and start it (13.2a).
10. Enable clock gating and power gating per chip (15.2, 15.3); allow GFXOFF on APUs (15.5).
11. RAS chips (Vega 20, Arcturus, Aldebaran): GDS clear and GPR initialisation at late init, SQ watchdog on Aldebaran (15.4, 15.8);
    UMC counter init and query (9.8); XGMI/WAFL PCS (9.2); GFX/MMHUB counters (Vega.Ras.md); PCIE_BIF (7.1a).
12. Implement job submission: memory sync, VM flush with semaphore, IBs, fences, HDP flush, preemption metadata (10.7, 10.9).
13. Implement fault handling, TLB flush by PASID, retry faults (9.6, 9.7).
14. Implement reset: soft reset, per-queue reset, mode 1 / mode 2 / BACO per 15.6.
15. Expose the user interface values (17); implement the swizzle and mip layout (11.3-11.6, equations in Vega.SwizzleEquations.md)
    for any CPU-side tiling or for the display path; displayable DCC per 11.7.
16. Display (DCE 12 / DCN 1.0 / DCN 2.1) and video per their documents.
17. GC 9.4.3 and later: per-XCC programming, partitions and doorbell layout 1 (1.5), then the bring-up of Vega.Mi300.md (init order
    3, hubs 4-5, IH 6, doorbell routing and SDMA 7, per-XCC GC 8, MTYPE 9) before reusing anything else here.

## 19. Open gaps


Each remaining gap is listed under the reason it is still open.

Needs a hardware test (the documented behaviour is recorded above; only a run on a real board can confirm it):

- **SQ_TIMEOUT_STATUS bit layout (Aldebaran, 15.4).** The header gives one 32-bit WAVE_TIMEOUT field; the driver's test
  (i << 1) & status does not pick single bits. Searched: `gfx_v9_4_2.c`, `gc_9_4_2_sh_mask.h`, `gc_9_4_3_sh_mask.h`, Mesa `src/amd`,
  igt-gpu-tools. Experiment: with the watchdog in report-only mode (TIMEOUT_FATAL_DISABLE = 1, short PERIOD_SEL), launch one
  never-ending wave on a known SIMD and slot and read the status register of its CU.
- RLCG register access on a Vega 10 / Vega 20 VF (6.2): that the RLC firmware accepts every register of the list and reports
  0x1000000 (not in range) for others.
- MMSCH 1.0 table (13.2a): the read-modify-write combination rule ((old & mask) | data) and the VCE_STATUS entry whose words look
  swapped compared with bare metal; run on a Vega 10 VF and read back UVD_STATUS / VCE_STATUS after init.
- GFXOFF on Vega 20 (AllowGfxOff 0x51) and Aldebaran (EnterGfxoff 0x36): the SMU interfaces define the messages, but no driver ever
  sends them; check `PWR_MISC_CNTL_STATUS` / SMUIO GFXOFF status after sending them on an idle GPU.
- Rendering unaligned (non-RB-, non-pipe-aligned) DCC on a GFX9 APU with more than one RB (11.7): Mesa never does it; render a test
  pattern with unaligned DCC and compare with an uncompressed render.
- The swizzle and metadata equations of Vega.SwizzleEquations.md were checked only against the address library's own algorithm
  (3840 configurations, no mismatch) and the worked examples of 11.6; a CPU-side readback of GPU-written surfaces on each chip would
  confirm them. Boards with harvested SEs or RBs (Vega 20, Renoir) need their own `GB_ADDR_CONFIG` read and the tables regenerated.
- Fault cleaner and GPR initialisation on partially harvested Aldebaran boards (15.8): the driver itself notes the algorithm does not
  work for every CU configuration (it is skipped during reset).
- Nothing in this document or its companions was checked on hardware.

No public source:

- **ISP 2.0 (Raven family).** No register header, driver or specification for ISP 2.0 is available (Linux drives only ISP 4.1.x;
  Mesa has none; the discovery images carry no ISP entry). The version and segment bases are in 13.3. The graphics, compute, display
  and video paths do not use it; only a camera driver would. Experiment: none possible without documentation; reading the ISP
  segment (0x18000 / 0x0240B000 on Renoir) on hardware would only show reset values.

Hardware internals a driver does not need (stated where they occur):

- **PTE bits 52 and 53 (9.4).** Neither Linux nor Mesa defines them on GC 9 and no public specification read here names them; Linux
  writes them as 0 for every mapping, and so should any driver. Searched: `amdgpu_vm.h`, `gmc_v9_0.c`, Mesa `src/amd`.
- **Renoir / Green Sardine DF and UMC versions (1.3).** No discovery image for these chips is in linux-firmware; every DF version the
  driver accepts for them selects the same DF 1.7 code, and Renoir has no UMC programming, so a driver works without the exact
  values (it reads them from the on-chip discovery table anyway). Searched: `amdgpu_discovery.c`, `df_v1_7.c`, `gmc_v9_0.c`,
  linux-firmware `amdgpu/`.
- **OSSSYS (IH) instances on MI300 AIDs 1-3 (Vega.Mi300.md 6.1).** Linux programs only OSSSYS instance 0 on AID 0, and interrupts of
  every die reach it tagged with their node ID, so a driver works with that one IH. Whether the other AIDs have their own IH block,
  and the absolute segment bases of every MI300 instance, are not known: no MI300 discovery image is published and Linux has no
  `*_ip_offset.h` for the family. Searched: `vega20_ih.c`, `aqua_vanjaram.c`, `amdgpu_discovery.c`, the OSSSYS instance uses in
  `drivers/gpu/drm/amd/amdgpu`, linux-firmware `amdgpu/`. Experiment: dump the IP discovery table of a real MI300 and list its
  OSSSYS instances and bases.

Covered by another document:

- SMU 13.0.6 / 13.0.12 / 13.0.14 (MI300 class): messages in [FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md)
  (`smu_v13_0_6_ppsmc.h`), driver tables in [FirmwarePspSmu.TablesSmu13.md](FirmwarePspSmu.TablesSmu13.md), maps in
  [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md), bring-up in [FirmwarePspSmu.md](FirmwarePspSmu.md).

