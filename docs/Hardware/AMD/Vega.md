# AMD GFX9: Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2, Renoir, Cezanne, Arcturus, Aldebaran

This document describes the ninth generation of the AMD graphics core ("GC 9.x", called GFX9 in user-mode drivers, Vega in marketing):
the discrete Vega 10, Vega 12 and Vega 20 chips, the Raven family of APUs (Raven, Picasso, Raven2 and its derivatives), the Renoir
family of APUs (Renoir, Cezanne / Green Sardine, Lucienne), and the compute-only accelerators Arcturus (Instinct MI100) and
Aldebaran (Instinct MI200). GC 9.4.3 and later (Aqua Vanjaram, Instinct MI300) shares the instruction set level but not the
partitioned multi-die organisation; it is only summarised here.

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

Long lists are in four companion files generated from the reference headers:

- [Vega.Registers.md](Vega.Registers.md): the 1652 graphics-core registers of GFX9 that user-mode drivers know (privileged, config,
  SH, context and user-config ranges), every bit field and enumerated value, plus the registers that GC 9.4.3 changes.
- [Vega.KernelRegisters.md](Vega.KernelRegisters.md): every register the kernel-side bring-up touches, per IP block (GC 9.0 including
  GFXHUB, SDMA 4.x, MMHUB 9.4.1, ATHUB, OSSSYS 4.2, SMUIO, PWR, MP0/MP1, DF 3.6), with segment, dword index, MMIO byte offset and fields.
- [Vega.GoldenRegisters.md](Vega.GoldenRegisters.md): the per-chip golden register tables (graphics core, SDMA, MMHUB, ATHUB) and the
  clear-state context register defaults.
- [Vega.Structures.md](Vega.Structures.md): the compute queue descriptor (`v9_mqd`, 512 dwords) and its allocation wrapper, the SDMA queue
  descriptor, and the constant-engine / draw-engine preemption state and metadata layouts.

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
| MMHUB | 9.0.0 | 9.3.0 | 9.4.0 | 9.1.0 | 9.2.0 | (discovery) | 9.4.1 | 9.4.2 |
| ATHUB | 9.0.0 | 9.3.0 | 9.4.0 | 9.1.0 | 9.2.0 | (discovery) | 9.4.1 | 9.4.2 |
| OSSSYS (IH) | 4.0.0 | 4.0.1 | 4.2.0 | 4.1.0 | 4.1.1 | 4.3.0 (unverified) | 4.2.1 | 4.4.0 |
| HDP | 4.0.0 | 4.0.1 | 4.2.0 | 4.1.0 | 4.1.1 | (discovery) | 4.2.1 | 4.4.0 |
| NBIO | 6.1.0 | 6.2.0 | 7.4.0 | 7.0.0 | 7.0.1 | 7.0.x (unverified) | 7.4.1 | 7.4.4 |
| DF | 2.1.0 | 2.5.0 | 3.6.0 | 2.1.0 | 2.1.1 | (discovery) | 3.6.1 | 3.6.2 |
| UMC | 6.0.0 x4 | 6.1.0 x4 | 6.1.1 x8 | 7.0.0 x2 | 7.5.0 x2 | (discovery) | 6.1.2 x8 | 6.7.0 x4 |
| MP0 (PSP) | 9.0.0 | 9.0.0 | 11.0.2 | 10.0.0 | 10.0.1 | 12.0.0 / 12.0.1 | 11.0.4 | 13.0.2 |
| MP1 (SMU) | 9.0.0 | 9.0.0 | 11.0.2 | 10.0.0 | 10.0.1 | 12.0.0 / 12.0.1 | 11.0.2 | 13.0.2 |
| THM / SMUIO | 9.0.0 / 9.0.0 | 9.0.0 / 9.0.1 | 11.0.2 / 11.0.2 | 10.0.0 / 10.0.0 | 10.1.0 / 10.0.1 | (discovery) | 11.0.3 / 11.0.3 | 13.0.2 / 13.0.2 |
| Display | DCE 12 (DCI 12.0.0) | DCE 12 (DCI 12.0.1) | DCE 12.1 (DCI 12.1.0) | DCN 1.0 | DCN 1.0.1 | DCN 2.1 | none | none |
| Video | UVD 7.0 + VCE 4.0 | UVD 7.0 + VCE 4.0 | UVD 7.2 x2 + VCE 4.1 | VCN 1.0 | VCN 1.0.1 | VCN 2.2 + JPEG 2.x | VCN 2.5 x2 | VCN 2.6 x2 |
| Other | | | | ISP 2.0 | ISP 2.0 | | | XGMI 6.1 |

Raven-family APUs have one SDMA engine; Vega 10/12/20 have two. Arcturus has eight SDMA engines (two in the first register segment,
six in a second segment). Aldebaran has five per die.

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
- **GC 9.4.3 and later** (MI300): several XCDs (accelerated compute dies) and AIDs (active interposer dies), each XCD with its own copy
  of the GC registers, compute partitions and memory partitions. Its register map differs (see Vega.Registers.md, last part); it is out
  of scope except where noted (unverified throughout).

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
  compute micro engines (MEC1 with 4 pipes x 8 queues, MEC2 with 4 pipes x 8 queues; MEC2 is not used by the kernel on most parts), the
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
| MP1 | 0x16200 | Vega 20: 0x16000 |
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
discovery table only to publish it in sysfs. Renoir and Green Sardine take their bases from the discovery table.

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
| 0x190 / 0x197 / 0x1D0 | second-XCC KIQ / MEC, second-AID SDMA (GC 9.4.3) |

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
SCRATCH_REG3. Which registers a hypervisor actually traps is host policy (unverified).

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
- The GPU clock counter: write 1 to `RLC_CAPTURE_GPU_CLOCK_COUNT`, then read LSB and MSB. On Vega 10 under SR-IOV the clock is read
  through the KIQ (a COPY_DATA with source "GPU clock count", 10.7). On Raven/Renoir APUs with GFXOFF enabled, GFXOFF is disabled around
  the read (unverified for the exact registers used; some parts read the SMUIO `GOLDEN_TSC` counter instead).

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
   - NBIO 7.4.0/7.4.1: see [AmdgpuCore.md](AmdgpuCore.md) for the NBIO 7.4 register details.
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
- Bit 52 (named "T" in some sources; meaning unverified) and bit 53 (SW, available to software) are not used by the driver on GC 9.

MTYPE choice for a user mapping:

- Default (GC 9.0 to 9.3): UC when the buffer is uncached or the mapping coherent, otherwise NC. System memory pages are SNOOPED.
- GC 9.4.1 and 9.4.2 (distinguish by locality):
  - VRAM of this GPU: UC if uncached; CC if coherent (or "extended coherent"); otherwise RW. On 9.4.2 attached to the CPU over XGMI,
    local VRAM is also SNOOPED.
  - VRAM of another GPU in the hive: UC if uncached or coherent, else NC; SNOOPED when in the same hive.
  - System memory: UC if uncached or coherent, else NC; always SNOOPED.
- GC 9.4.3 and later choose per NUMA node and partition (not covered).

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

Vega 20, Arcturus and Aldebaran support RAS (ECC with error counters per UMC channel, poison). The UMC register lists and error count
procedure are versioned (UMC 6.1, 6.7); they are not reproduced here (open gap). Memory type and width come from the VBIOS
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
| kiq | an MEC queue chosen by the driver | kiq << 1 | kernel interface queue: maps/unmaps queues, register access under SR-IOV |
| sdma<i> | SDMA engine "gfx" queue | sdma_engine[i] << 1 | |
| sdma<i> page | SDMA engine "page" queue | 10.12 | used for page-table updates and paging |

Ring sizes are a driver choice (power of two; the CP needs at least 4 KiB).

The kernel uses MEC1 only (num_mec = 1), except on GC 9.4.2 where num_mec = 2 (unverified use of the second MEC by the kernel). Each
MEC has 4 pipes x 8 queues. Queues are spread over pipes so that consecutive rings land on different pipes. The KFD owns the remaining
MEC queues and the whole of MEC2.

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

A small shader that clears LDS, VGPRs and SGPRs between processes. Its address >> 8 is given to the MEC in SET_RESOURCES (10.6); a
job that needs isolation emits RUN_CLEANER_SHADER(_9_0) before its IBs. The shader binary for GC 9 is common to 9.0.1-9.4.2 (the
"9.4.2" image, 90 dwords; the GC 9.0 array in the same Linux header is empty). The binary is not reproduced here (19).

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
   the tail) x block width; X-major: mip-chain height = height + the same rule applied to h0 x block height. RoundHalf(x) = (x + 1) / 2
   for x > 1, else 1 (unverified edge rule for x = 0). If even mip 0 is in the tail, the pitch and height become the tail dimensions.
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
equation exists when the mode is neither R nor a 256-byte mode. They are not tabulated here (open gap).

### 11.7 Metadata: DCC, HTILE, CMASK, FMASK

GFX9 metadata is addressed with its own equations that depend on whether the metadata is "pipe aligned" and "RB aligned"
(`CB_COLORn_ATTRIB.PIPE_ALIGNED/RB_ALIGNED`, image word 5 `META_PIPE_ALIGNED/META_RB_ALIGNED`):

- Number of pipes for metadata addressing = min(log2 pipes + log2 SEs, 5) when pipe aligned (capped at block bits - 8 for XOR modes),
  else 0.
- HTILE: 8x8 pixels per 4-byte entry; DCC: 1 byte per 256 bytes of color (per compressed block).
- The DCC key layout and the RB/pipe equations (GenMetaEquation) are not reproduced here (open gap; see Mesa `ac_surface.c` and the
  address library).
- Display (scanout) DCC on GFX9 APUs: the display reads DCC that is neither RB- nor pipe-aligned. An APU with a single RB renders
  such unaligned DCC directly; an APU with more than 4 CUs renders aligned DCC and keeps a second, displayable copy that a compute pass
  "retiles" into the unaligned layout (Mesa's policy; whether the 1-RB / 4-CU limits are hardware rules is unverified). Constant-encode
  DCC is available on Raven2 and Renoir only.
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
(open gap: MMSCH descriptor table not covered).

### 13.3 ISP (Raven)

Raven family APUs have an image signal processor (ISP 2.0) that the kernel does not drive (open gap).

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

- **Power brake** (bare metal, after CP resume): with full broadcast in `GRBM_GFX_INDEX`, write `GC_THROTTLE_CTRL` = PATTERN_MODE 1 (other
  fields 0), `GC_THROTTLE_CTRL1` = PWRBRK_STALL_EN 1, then through the GC CAC indirect pair write `PWRBRK_STALL_PATTERN_CTRL` =
  PWRBRK_END_STEP 0x12 (`GC_CAC_IND_INDEX` = the register's indirect index, `GC_CAC_IND_DATA` = value).
- **SQ watchdog**: `SQ_TIMEOUT_CONFIG` on each SE: TIMEOUT_FATAL_DISABLE (when the watchdog should only report), PERIOD_SEL 1 to 0x23.
  Timeout status is read per CU through wave registers (open gap).
- **Debug traps**: for each KFD VMID, `SPI_GDBG_PER_VMID_CNTL` (selected through `GRBM_GFX_CNTL`) = TRAP_EN 1, EXCP_EN 0, EXCP_REPLACE 0;
  `SPI_GDBG_TRAP_DATA0/1` = 0. Older GC 9: `SPI_GDBG_TRAP_CONFIG` = VMID_SEL mask of KFD VMIDs | TRAP_EN; `SPI_GDBG_TRAP_MASK`,
  `SPI_GDBG_TRAP_DATA0/1` = 0.
- **EDC/GPR initialisation**: at late init, when RAS is supported for GFX, compute shaders write every VGPR and SGPR once so that the
  ECC state starts clean (GC 9.x with GFX RAS: one VGPR shader and SGPR shaders dispatched over SEs x CUs; Aldebaran has its own
  variant with VGPR, 112/96/64-SGPR shaders and a "fault cleaner" shader). A GDS clear (DMA_DATA fill of the GDS) runs first when GDS
  exists. The shader binaries and dispatch parameters are in the source (open gap).

### 15.5 GFXOFF

GFXOFF powers the whole graphics core down when idle. The driver uses it on the Raven family and Renoir, and lets the SMU handle it on
Vega 12; on the other GC 9 chips GFXOFF is not part of the power-gating set (unverified whether their SMU firmware supports it).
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

1. Identify the chip (1.1, 1.2) and its IP versions and register bases (1.3, 4.2); for Renoir parse the IP discovery table.
2. Map BAR5 (registers) and BAR2 (doorbells); size VRAM (9.1); reserve the VBIOS frame buffer (9.9).
3. NBIO common init: HDP remap, doorbell aperture, SDMA doorbell ranges (7.1).
4. GMC: golden registers, VGA disable, HDP init, fault defaults, VMID 0 flush, GART enable on GFXHUB then MMHUB(s) (7.2, 9.5).
5. IH: rings, NBIO IH doorbell range, enable (14.2).
6. PSP: start (discrete) and load the SMU image, then every engine image in order (8.2). Start the SMU (FirmwarePspSmu.md).
7. GFX: cleaner shader, golden registers, constants (SH_MEM per VMID, GDS clear, RB/CU masks), TCP hash, RLC resume (CSB, SRM list on
   RLC v2.1, power gating, LBPW), CP resume (KIQ, graphics ring + preamble, kernel compute queues), ring tests, interrupts (7.5-7.9).
8. SDMA: golden registers, un-halt, context switch, gfx and page queues, UTC L1, ring tests (13.1).
9. Enable clock gating and power gating per chip (15.2, 15.3); allow GFXOFF on APUs (15.5).
10. Implement job submission: memory sync, VM flush with semaphore, IBs, fences, HDP flush, preemption metadata (10.7, 10.9).
11. Implement fault handling, TLB flush by PASID, retry faults (9.6, 9.7).
12. Implement reset: soft reset, per-queue reset, mode 1 / mode 2 / BACO per 15.6.
13. Expose the user interface values (17); implement the swizzle and mip layout (11.3-11.6) for any CPU-side tiling or for the
    display path.
14. Display (DCE 12 / DCN 1.0 / DCN 2.1) and video per their documents.

## 19. Open gaps

- GC 9.4.3 / 9.4.4 / 9.5.0 (MI300 family): partitions, XCD/AID layout, per-XCC register access and memory partitions are not covered.
- Aldebaran: MMHUB 1.7, UMC 6.7 RAS, XGMI 6.1, SMU 13.0.2 details, the SQ watchdog status decoding, EDC/GPR initialisation shaders
  and dispatch parameters, the fault-cleaner shader.
- Arcturus: RAS (gfx_v9_4) counters.
- Renoir and Green Sardine: exact IP versions of MMHUB, ATHUB, OSSSYS, HDP, NBIO, DF, UMC (taken from the discovery table at run time;
  OSSSYS 4.3.0 and NBIO 7.0.x in 1.3 are inferred from the driver's version lists, not from a discovery table).
- DCC, HTILE, CMASK and FMASK addressing equations (RB/pipe equations, DCC key layout) and the bit-level swizzle equation tables
  (11.6, 11.7) are described only in outline.
- The cleaner shader binary (10.10): 90 dwords, in the Linux source as the GC 9.4.2 cleaner-shader array of
  `gfx_v9_0_cleaner_shader.h`; not reproduced here (it is a code blob). Its source-level behaviour is not documented.
- The EDC/GPR initialisation shaders and their dispatch register settings (15.4) are in `gfx_v9_0.c` and `gfx_v9_4_2.c`; not
  reproduced.
- PTE bit 52 naming and use on GC 9 (the Linux VM headers define no flag at bits 52 or 53).
- SR-IOV: the MMSCH 1.0 initialisation table for UVD/VCE, the PSP register-programming IDs for IH under SR-IOV, the exact list of
  RLCG-protected registers.
- NBIO 7.4 init details beyond what AmdgpuCore.md gives (this document covers 6.1, 7.0 and Aldebaran's 7.4.4).
- UMC 6.x RAS register lists and error-counting procedure.
- The exact GPU clock read path on APUs with GFXOFF.
- The ISP 2.0 block on Raven-family APUs.
- Nothing in this document was checked on hardware.
